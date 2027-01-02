/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The display list of libpdf: the items a page's content draws, gathered
 * while the content is interpreted (content.c) and handed to the program
 * that renders the page.
 *
 * The paths of all items share one verb array and one point array, which
 * grow while the page is read; each item keeps where its path starts until
 * the list is finished and the arrays no longer move.  Every array is
 * bounded (internal.h), so a page cannot make the list grow without end.
 * Finishing the list also records how far each fill, image and pattern
 * reaches, which lets the rasterizer pass over those outside its target.
 * The list also holds the soft masks its fills, images and patterns are
 * drawn through.
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <pdf.h>

#include "internal.h"

/* The first capacity of each of the builder's arrays. */
#define PDF_DISPLAY_INITIAL 64

/* The farthest from the origin a coordinate may be, in points, for its item's reach to be recorded. */
#define PDF_DISPLAY_BOUNDS_LIMIT 1e9

static int grow_items(struct pdf_display_builder *builder);
static int grow_verbs(struct pdf_display_builder *builder, size_t more);
static int grow_points(struct pdf_display_builder *builder, size_t more);
static int grow_images(struct pdf_display_builder *builder);
static void find_bounds(struct pdf_display_builder *builder);
static void bound_path(const struct pdf_display_item *item, struct pdf_display_bounds *bounds);
static void bound_image(const struct pdf_display_item *item, struct pdf_display_bounds *bounds);
static int take_point(struct pdf_display_bounds *bounds, double x, double y);
static size_t next_capacity(size_t capacity, size_t needed, size_t limit);

/*
 * Frees a display list and everything it owns.
 */
void
pdf_display_list_destroy(
	struct pdf_display_list *list)
{
	struct pdf_display_builder *builder;

	/* Nothing to free for no list. */
	if (list == NULL)
		return;

	/* The list is the first member of the builder that made it. */
	builder = (struct pdf_display_builder *)list;
	pdf_display_free(builder);
}

/*
 * Makes an empty builder.
 */
int
pdf_display_create(
	struct pdf_display_builder **builder)
{
	struct pdf_display_builder *created;

	/* Allocates the builder with every array empty. */
	created = calloc(1, sizeof(*created));
	if (created == NULL)
		return ENOMEM;

	/* Succeeded: the builder holds nothing yet. */
	*builder = created;
	return 0;
}

/*
 * Frees a builder, its arrays and the pixels of its images.
 */
void
pdf_display_free(
	struct pdf_display_builder *builder)
{
	size_t index;

	/* Nothing to free for no builder. */
	if (builder == NULL)
		return;

	/* Frees each image's pixels. */
	for (index = 0; index < builder->images_count; index++)
		free(builder->images[index]);

	/* Frees the arrays and the builder itself. */
	free(builder->bounds);
	free(builder->item_masks);
	free(builder->images);
	free(builder->items);
	free(builder->verb_starts);
	free(builder->point_starts);
	free(builder->verbs);
	free(builder->points);
	free(builder);
}

/*
 * Appends a fill or a clip push whose path is given in the page's shown
 * space.
 *
 * style supplies the rule, and for a fill the colour, alpha and blend mode;
 * its other fields are ignored.  The path is copied.
 */
int
pdf_display_add_path(
	struct pdf_display_builder *builder,
	enum pdf_item_type type,
	const unsigned char *verbs,
	size_t verb_count,
	const struct pdf_point *points,
	size_t point_count,
	const struct pdf_display_item *style)
{
	struct pdf_display_item *item;
	int error;

	/* Makes room for the item. */
	error = grow_items(builder);
	if (error != 0)
		return error;

	/* Makes room for its verbs. */
	error = grow_verbs(builder, verb_count);
	if (error != 0)
		return error;

	/* Makes room for its points. */
	error = grow_points(builder, point_count);
	if (error != 0)
		return error;

	/* Copies the path to the end of the shared arrays (an empty path, a clip of nothing, copies nothing). */
	if (verb_count > 0)
		memcpy(builder->verbs + builder->verbs_count, verbs, verb_count);
	if (point_count > 0)
		memcpy(builder->points + builder->points_count, points, point_count * sizeof(*points));

	/* Fills in the item, which remembers where its path starts. */
	item = &builder->items[builder->items_count];
	memset(item, 0, sizeof(*item));
	item->type = type;
	item->rule = style->rule;
	item->verb_count = verb_count;
	item->point_count = point_count;
	item->red = style->red;
	item->green = style->green;
	item->blue = style->blue;
	item->alpha = style->alpha;
	item->blend = style->blend;
	builder->verb_starts[builder->items_count] = builder->verbs_count;
	builder->point_starts[builder->items_count] = builder->points_count;

	/* Gives the item the soft mask in use; a clip is not drawn, so that it takes none. */
	builder->item_masks[builder->items_count] = builder->mask_number;
	if (type == PDF_ITEM_CLIP_PUSH)
		builder->item_masks[builder->items_count] = 0;

	/* Publishes the item and its path. */
	builder->verbs_count += verb_count;
	builder->points_count += point_count;
	builder->items_count++;

	/* Succeeded: the item is the list's last. */
	return 0;
}

/*
 * Appends an image, taking its pixels (RGBA, malloc'd) over.
 *
 * style supplies the size, the matrix, the alpha, the blend mode and
 * whether to interpolate.  The pixels are the builder's even when the
 * image is refused.
 */
int
pdf_display_add_image(
	struct pdf_display_builder *builder,
	unsigned char *pixels,
	const struct pdf_display_item *style)
{
	struct pdf_display_item *item;
	size_t pixel_count;
	int error;

	/* Keeps the pixels first, so that they are freed whatever happens next. */
	error = grow_images(builder);
	if (error != 0) {
		free(pixels);
		return error;
	}

	/* The list owns the pixels from here on. */
	builder->images[builder->images_count] = pixels;
	builder->images_count++;

	/* Refuses more pixels than one list may hold. */
	pixel_count = style->image_width * style->image_height;
	if (pixel_count > PDF_DISPLAY_PIXELS_MAX - builder->pixels_count)
		return ENOMEM;

	/* Makes room for the item. */
	error = grow_items(builder);
	if (error != 0)
		return error;

	/* Fills in the item. */
	item = &builder->items[builder->items_count];
	memset(item, 0, sizeof(*item));
	item->type = PDF_ITEM_IMAGE;
	item->alpha = style->alpha;
	item->blend = style->blend;
	item->pixels = pixels;
	item->image_width = style->image_width;
	item->image_height = style->image_height;
	memcpy(item->matrix, style->matrix, sizeof(item->matrix));
	item->interpolate = style->interpolate;
	builder->verb_starts[builder->items_count] = 0;
	builder->point_starts[builder->items_count] = 0;
	builder->item_masks[builder->items_count] = builder->mask_number;

	/* Publishes the item and counts its pixels. */
	builder->items_count++;
	builder->pixels_count += pixel_count;

	/* Succeeded: the image is the list's last item. */
	return 0;
}

/*
 * Takes pixels (RGBA, malloc'd) over for the list, which items then share
 * (ws216-p002: one tile of a tiling pattern, drawn by every fill of the
 * pattern), counting them once against the list's limit.  The pixels are
 * the builder's even when they are refused.
 */
int
pdf_display_keep_pixels(
	struct pdf_display_builder *builder,
	unsigned char *pixels,
	size_t width,
	size_t height)
{
	size_t pixel_count;
	int error;

	/* Keeps the pixels first, so that they are freed whatever happens next. */
	error = grow_images(builder);
	if (error != 0) {
		free(pixels);
		return error;
	}

	/* The list owns the pixels from here on. */
	builder->images[builder->images_count] = pixels;
	builder->images_count++;

	/* Refuses more pixels than one list may hold. */
	pixel_count = width * height;
	if (pixel_count > PDF_DISPLAY_PIXELS_MAX - builder->pixels_count)
		return ENOMEM;

	/* Counts them. */
	builder->pixels_count += pixel_count;

	/* Succeeded: the pixels are the list's. */
	return 0;
}

/*
 * Appends a pattern's fill (ws216-p002): a path in the page's shown space,
 * painted with pixels the list keeps (pdf_display_keep_pixels()) repeated.
 *
 * style supplies the rule, the alpha, the blend mode, the pixels and their
 * size, the matrix of one repeat and whether to interpolate.  The path is
 * copied; the pixels are not.
 */
int
pdf_display_add_pattern(
	struct pdf_display_builder *builder,
	const unsigned char *verbs,
	size_t verb_count,
	const struct pdf_point *points,
	size_t point_count,
	const struct pdf_display_item *style)
{
	struct pdf_display_item *item;
	int error;

	/* Appends the path as a fill would. */
	error = pdf_display_add_path(builder, PDF_ITEM_PATTERN, verbs, verb_count, points, point_count, style);
	if (error != 0)
		return error;

	/* Adds what the pattern paints with. */
	item = &builder->items[builder->items_count - 1];
	item->pixels = style->pixels;
	item->image_width = style->image_width;
	item->image_height = style->image_height;
	memcpy(item->matrix, style->matrix, sizeof(item->matrix));
	item->interpolate = style->interpolate;

	/* Succeeded: the pattern's fill is the list's last item. */
	return 0;
}

/*
 * Appends the end of the innermost clip.
 */
int
pdf_display_add_clip_pop(
	struct pdf_display_builder *builder)
{
	struct pdf_display_item *item;
	int error;

	/* Makes room for the item. */
	error = grow_items(builder);
	if (error != 0)
		return error;

	/* Fills in the item, which has no path. */
	item = &builder->items[builder->items_count];
	memset(item, 0, sizeof(*item));
	item->type = PDF_ITEM_CLIP_POP;
	builder->verb_starts[builder->items_count] = 0;
	builder->point_starts[builder->items_count] = 0;
	builder->item_masks[builder->items_count] = 0;
	builder->items_count++;

	/* Succeeded: the clip ends here. */
	return 0;
}

/*
 * Adds a soft mask to the list, taking its levels (malloc'd, width * height
 * bytes) over, and reports the number items are given to be drawn through it.
 *
 * mask supplies everything but the levels, which are the builder's or freed
 * even when the mask is refused.  levels may be NULL for a mask without
 * pixels, which is its outside level everywhere.  Reports ENOTSUP past the
 * most masks a list may hold, EINVAL for a parent that is not one of the
 * list's masks and ENOMEM past the pixels a list may hold.
 */
int
pdf_display_add_mask(
	struct pdf_display_builder *builder,
	unsigned char *levels,
	const struct pdf_display_mask *mask,
	unsigned char *number)
{
	struct pdf_display_mask *added;
	int error;

	/* Refuses a mask past the most a list may hold. */
	if (builder->masks_count >= PDF_DISPLAY_MASKS_MAX) {
		free(levels);
		return ENOTSUP;
	}

	/* Refuses a parent that is not an earlier mask, so that a chain of parents ends. */
	if (mask->parent > builder->masks_count) {
		free(levels);
		return EINVAL;
	}

	/* Refuses a size whose pixels could not be counted without overflowing. */
	if (mask->height != 0 && mask->width > PDF_DISPLAY_PIXELS_MAX / mask->height) {
		free(levels);
		return ENOMEM;
	}

	/* Refuses pixels without their levels. */
	if (levels == NULL && mask->width != 0 && mask->height != 0)
		return EINVAL;

	/* Hands the levels to the list, which counts them with its pixels. */
	if (levels != NULL) {
		error = pdf_display_keep_pixels(builder, levels, mask->width, mask->height);
		if (error != 0)
			return error;
	}

	/* Records the mask with the levels the list now owns. */
	added = &builder->masks[builder->masks_count];
	*added = *mask;
	added->levels = levels;
	builder->masks_count++;

	/* Succeeded: the mask's number is one more than its index. */
	*number = (unsigned char)builder->masks_count;
	return 0;
}

/*
 * Chooses the soft mask the items added from now on are drawn through: a
 * number pdf_display_add_mask() reported, or 0 for none.
 */
void
pdf_display_use_mask(
	struct pdf_display_builder *builder,
	unsigned char number)
{
	/* The items added next take this number. */
	builder->mask_number = number;
}

/*
 * Turns the items' path offsets into pointers and publishes the items in
 * the list.
 *
 * The builder takes no more items afterwards.
 */
void
pdf_display_finish(
	struct pdf_display_builder *builder)
{
	struct pdf_display_item *item;
	size_t index;

	/* Points each path item at its verbs and points, which no longer move. */
	for (index = 0; index < builder->items_count; index++) {
		item = &builder->items[index];
		if (item->type == PDF_ITEM_FILL ||
		    item->type == PDF_ITEM_CLIP_PUSH ||
		    item->type == PDF_ITEM_PATTERN) {
			item->verbs = builder->verbs + builder->verb_starts[index];
			item->points = builder->points + builder->point_starts[index];
		}
	}

	/* Records how far each item reaches, now that the points no longer move. */
	find_bounds(builder);

	/* Publishes the items. */
	builder->list.items = builder->items;
	builder->list.count = builder->items_count;
}

/* Makes room for one more item, within the limit. */
static int
grow_items(
	struct pdf_display_builder *builder)
{
	struct pdf_display_item *items;
	size_t *verb_starts;
	size_t *point_starts;
	unsigned char *item_masks;
	size_t capacity;

	/* Nothing to do while there is room. */
	if (builder->items_count < builder->items_capacity)
		return 0;

	/* Refuses an item past the limit. */
	capacity = next_capacity(builder->items_capacity, builder->items_count + 1, PDF_DISPLAY_ITEMS_MAX);
	if (capacity == 0)
		return ENOMEM;

	/* Grows the items. */
	items = realloc(builder->items, capacity * sizeof(*items));
	if (items == NULL)
		return ENOMEM;
	builder->items = items;

	/* Grows where their verbs start. */
	verb_starts = realloc(builder->verb_starts, capacity * sizeof(*verb_starts));
	if (verb_starts == NULL)
		return ENOMEM;
	builder->verb_starts = verb_starts;

	/* Grows where their points start. */
	point_starts = realloc(builder->point_starts, capacity * sizeof(*point_starts));
	if (point_starts == NULL)
		return ENOMEM;
	builder->point_starts = point_starts;

	/* Grows their soft masks' numbers; only now do all four arrays have the room. */
	item_masks = realloc(builder->item_masks, capacity * sizeof(*item_masks));
	if (item_masks == NULL)
		return ENOMEM;
	builder->item_masks = item_masks;
	builder->items_capacity = capacity;

	/* Succeeded: one more item fits. */
	return 0;
}

/* Makes room for more verbs, within the limit. */
static int
grow_verbs(
	struct pdf_display_builder *builder,
	size_t more)
{
	unsigned char *verbs;
	size_t capacity;

	/* Refuses verbs past the limit. */
	if (more > PDF_DISPLAY_POINTS_MAX - builder->verbs_count)
		return ENOMEM;

	/* Nothing to do while there is room. */
	if (builder->verbs_count + more <= builder->verbs_capacity)
		return 0;

	/* Grows the array. */
	capacity = next_capacity(builder->verbs_capacity, builder->verbs_count + more, PDF_DISPLAY_POINTS_MAX);
	verbs = realloc(builder->verbs, capacity);
	if (verbs == NULL)
		return ENOMEM;
	builder->verbs = verbs;
	builder->verbs_capacity = capacity;

	/* Succeeded: the verbs fit. */
	return 0;
}

/* Makes room for more points, within the limit. */
static int
grow_points(
	struct pdf_display_builder *builder,
	size_t more)
{
	struct pdf_point *points;
	size_t capacity;

	/* Refuses points past the limit. */
	if (more > PDF_DISPLAY_POINTS_MAX - builder->points_count)
		return ENOMEM;

	/* Nothing to do while there is room. */
	if (builder->points_count + more <= builder->points_capacity)
		return 0;

	/* Grows the array. */
	capacity = next_capacity(builder->points_capacity, builder->points_count + more, PDF_DISPLAY_POINTS_MAX);
	points = realloc(builder->points, capacity * sizeof(*points));
	if (points == NULL)
		return ENOMEM;
	builder->points = points;
	builder->points_capacity = capacity;

	/* Succeeded: the points fit. */
	return 0;
}

/* Makes room for one more image's pixels. */
static int
grow_images(
	struct pdf_display_builder *builder)
{
	unsigned char **images;
	size_t capacity;

	/* Nothing to do while there is room. */
	if (builder->images_count < builder->images_capacity)
		return 0;

	/* Refuses an image past the item limit, which bounds the images too. */
	capacity = next_capacity(builder->images_capacity, builder->images_count + 1, PDF_DISPLAY_ITEMS_MAX);
	if (capacity == 0)
		return ENOMEM;

	/* Grows the array. */
	images = realloc(builder->images, capacity * sizeof(*images));
	if (images == NULL)
		return ENOMEM;
	builder->images = images;
	builder->images_capacity = capacity;

	/* Succeeded: one more image fits. */
	return 0;
}

/*
 * Chooses a capacity of at least needed, doubling the old one, within a
 * limit; 0 when needed is past the limit.
 */
static size_t
next_capacity(
	size_t capacity,
	size_t needed,
	size_t limit)
{
	/* Refuses a need past the limit. */
	if (needed > limit)
		return 0;

	/* Doubles from the first capacity until the need fits. */
	if (capacity == 0)
		capacity = PDF_DISPLAY_INITIAL;
	while (capacity < needed)
		capacity *= 2;

	/* Keeps the capacity within the limit. */
	if (capacity > limit)
		capacity = limit;

	/* Succeeded: the new capacity. */
	return capacity;
}

/*
 * Records how far each item reaches.  Without the memory for it the list
 * keeps none, and the rasterizer then draws every item.
 */
static void
find_bounds(
	struct pdf_display_builder *builder)
{
	const struct pdf_display_item *item;
	struct pdf_display_bounds *bounds;
	size_t index;

	/* An empty list has nothing to record. */
	if (builder->items_count == 0)
		return;

	/* Allocates one record an item; their number is within the item limit. */
	bounds = malloc(builder->items_count * sizeof(*bounds));
	if (bounds == NULL)
		return;

	/* Records each item's reach; a clip may reach anywhere, so that it is never skipped. */
	for (index = 0; index < builder->items_count; index++) {
		item = &builder->items[index];
		bounds[index].bounded = 0;
		switch (item->type) {
		case PDF_ITEM_FILL:
		case PDF_ITEM_PATTERN:
			bound_path(item, &bounds[index]);
			break;
		case PDF_ITEM_IMAGE:
			bound_image(item, &bounds[index]);
			break;
		case PDF_ITEM_CLIP_PUSH:
		case PDF_ITEM_CLIP_POP:
			break;
		}
	}
	builder->bounds = bounds;
}

/* Records the reach of a fill's or a pattern's path: the box of all its points. */
static void
bound_path(
	const struct pdf_display_item *item,
	struct pdf_display_bounds *bounds)
{
	size_t index;
	int usable;

	/* A path that does not begin with a move also covers ground from the target's corner, wherever its points are. */
	if (item->verb_count == 0 || item->verbs[0] != PDF_PATH_MOVE)
		return;

	/* Takes every point in, control points included: a curve stays within their hull. */
	for (index = 0; index < item->point_count; index++) {
		usable = take_point(bounds, item->points[index].x, item->points[index].y);
		if (!usable) {
			bounds->bounded = 0;
			return;
		}
	}
}

/* Records the reach of an image: the box of the four corners of its parallelogram. */
static void
bound_image(
	const struct pdf_display_item *item,
	struct pdf_display_bounds *bounds)
{
	size_t corner;
	double u;
	double v;
	double x;
	double y;
	int usable;

	/* Takes in where the matrix puts each corner of the unit square. */
	for (corner = 0; corner < 4; corner++) {
		u = (double)(corner & 1U);
		v = (double)((corner >> 1) & 1U);
		x = item->matrix[0] * u + item->matrix[2] * v + item->matrix[4];
		y = item->matrix[1] * u + item->matrix[3] * v + item->matrix[5];
		usable = take_point(bounds, x, y);
		if (!usable) {
			bounds->bounded = 0;
			return;
		}
	}
}

/*
 * Widens a reach to take a point in; 0 for a point that is not a finite
 * number or is far past any page, which leaves the item unbounded.
 */
static int
take_point(
	struct pdf_display_bounds *bounds,
	double x,
	double y)
{
	/* Refuses a coordinate the box cannot be trusted with. */
	if (!(x > -PDF_DISPLAY_BOUNDS_LIMIT && x < PDF_DISPLAY_BOUNDS_LIMIT))
		return 0;
	if (!(y > -PDF_DISPLAY_BOUNDS_LIMIT && y < PDF_DISPLAY_BOUNDS_LIMIT))
		return 0;

	/* The first point is the whole box. */
	if (!bounds->bounded) {
		bounds->left = x;
		bounds->right = x;
		bounds->top = y;
		bounds->bottom = y;
		bounds->bounded = 1;
		return 1;
	}

	/* A later one widens it. */
	if (x < bounds->left)
		bounds->left = x;
	if (x > bounds->right)
		bounds->right = x;
	if (y < bounds->top)
		bounds->top = y;
	if (y > bounds->bottom)
		bounds->bottom = y;

	/* Succeeded: the box holds the point. */
	return 1;
}
