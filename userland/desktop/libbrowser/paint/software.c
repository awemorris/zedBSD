/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The CPU reference renderer: a display list drawn into a bitmap in
 * memory, for the headless --render mode and the tests.
 *
 * The coverage rules are the ones the GPU renderer follows: a rectangle
 * covers each pixel by the area of the pixel square it overlaps, and a
 * glyph's coverage bitmap is placed with its pen position rounded to the
 * nearest whole pixel.  Colors are blended over the bitmap as straight
 * (not premultiplied) alpha, and the canvas is opaque.  The one exception
 * is a video that a layer below the window shows: its rectangle is a hole,
 * transparent, and what is drawn over a hole stays premultiplied by the
 * alpha it leaves there.
 */

#include "paint/blend.h"
#include "paint/paint.h"
#include "paint/mapping.h"
#include "canvas/canvas-log.h"
#include "svg/svg-filter-program.h"
#include "vector/vec-rrect.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The color a translucent canvas is laid over: white. */
#define SOFTWARE_BACKDROP	0xffffffffU

/* How many columns a blur works down at a time. */
#define SOFTWARE_BLUR_STRIP	64

/* The largest standard deviation a blur is drawn with, in pixels (a wider one looks the same on a screen). */
#define SOFTWARE_BLUR_SIGMA_MAX	128.0f

/* How many rows a blurred shadow's coverage is summed over where the window meets a corner (the midpoint rule). */
#define SOFTWARE_SHADOW_ROWS	8

/* How many columns of a blurred shadow's piece share one table of what depends on the column. */
#define SOFTWARE_SHADOW_RUN	256

/* The farthest a drop shadow's offset grows a group's rectangle, in pixels (a farther one is off any screen). */
#define SOFTWARE_SHIFT_MAX	16384.0f

/*
 * What the url() programs a frame runs on the CPU may cost: pixels times the steps' weights (svg_filter_program_weight,
 * a unit about ten nanoseconds a pixel, so about a third of a second a frame at most).  Which of them run is decided
 * from the page and the window's size alone (paint_budget_open), so that a scroll changes none.  A program counts no
 * fewer pixels than the least, as its tables and pictures cost that much however small its box.
 */
#define SOFTWARE_BUDGET_MAX		(1ULL << 25)
#define SOFTWARE_PROGRAM_PIXELS_LEAST	4096ULL

/*
 * The budget is kept for each band of scroll positions (by the window's bottom edge): a band is the window's height
 * over the divisor, no lower than the least, in pixels, and wider where a page would need more bands than the most.
 */
#define SOFTWARE_BUDGET_BAND_DIVISOR	8
#define SOFTWARE_BUDGET_BAND_LEAST	16
#define SOFTWARE_BUDGET_BANDS_MAX	4096

/* The most columns, rows and weight a group counts, so that their product stays within 64 bits. */
#define SOFTWARE_BUDGET_SIDE_MAX	(1 << 20)

/* The farthest a turned group's rows are taken to reach, in layout units (a farther one is off any page). */
#define SOFTWARE_BUDGET_REACH_MAX	1.0e9

/* A group's answer in a frame's budget. */
#define SOFTWARE_BUDGET_UNDECIDED	0
#define SOFTWARE_BUDGET_RUNS		1
#define SOFTWARE_BUDGET_REFUSED		2

/* The largest pixel coordinate clamped float-to-int conversions produce, past any layout coordinate yet safe to add. */
#define SOFTWARE_PIXEL_LIMIT	(1 << 28)

/* The turns in a radian, for a conic ramp's place (as the gradient shader's). */
#define SOFTWARE_TURNS_PER_RADIAN	0.15915494309189535f

/*
 * The drawings of the groups inside a group, by the index of each group's first item.  A group's color and coverage do
 * not depend on what it is drawn over, so the two passes of the outer group (over black and over white) share one
 * drawing of each group inside, and the time grows with the depth of the groups, not with its power of two.
 */
struct software_memo_entry {
	size_t start;
	int first_x;
	int first_y;
	int width;
	int height;
	float *colors;
	float *coverage;
};

struct software_memo {
	struct wb_vector entries;
	/* What the pass is drawn over where nothing is yet: 0 black, 1 white. */
	int ground;
};

/*
 * One group with a url() program in a frame's budget: the rows of the page it is seen in and what it costs there, and
 * whether its programs run.  Rows are in layout units, so that a page moved by a part of a pixel counts the same.
 */
struct software_budget_group {
	const struct css_filter *filters;
	/* The rows it is seen in, and how far it reads past the window's bottom (before) and top (after). */
	int64_t top;
	int64_t bottom;
	int64_t before;
	int64_t after;
	/* The most rows of it computed at once: its own height, which a turned group's rows may be more than. */
	int64_t tall;
	/* The columns it computes, in pixels, and its programs' weight a pixel. */
	uint64_t width;
	uint64_t weight;
	/* Set for a box that stays with the window (fixed, sticky), seen at every scroll, and for one the CPU draws. */
	int pinned;
	int cpu;
	int state;
	/* Where the group is in the list, for the answers. */
	layout_unit x;
	layout_unit y;
};

/*
 * Where a group drawn apart goes in the result (first_x, first_y, width, height) and the part drawn apart that its
 * filters take pixels from (source_x, ...); turned says both are by the group's map, run that its url() programs run.
 */
struct software_place {
	int turned;
	int run;
	int first_x;
	int first_y;
	int width;
	int height;
	int source_x;
	int source_y;
	int source_width;
	int source_height;
};

/* A blurred shadow's rounded rectangle for the coverage sum: its Gaussian's scale, how far it reaches, and the bands where a window meets no corner. */
struct software_shadow {
	struct vec_rrect shape;
	float k;
	float reach;
	float band_top;
	float band_bottom;
	float band_left;
	float band_right;
};

/* What the pixels of one row of a blurred shadow share. */
struct software_shadow_row {
	int empty;
	int plain;
	float value;
	float step;
	float left[SOFTWARE_SHADOW_ROWS];
	float right[SOFTWARE_SHADOW_ROWS];
	float weight[SOFTWARE_SHADOW_ROWS];
};

/* What the pixels of one column of a blurred shadow share. */
struct software_shadow_column {
	int plain;
	float value;
};

/* Where a place falls along one axis of an image's texels: the texel before it, the one after (the last repeats at the edge), and the nearness to the one after by 256ths. */
struct software_texel_axis {
	int first;
	int second;
	int weight;
};

static void software_rect(struct paint_bitmap *bitmap, const struct paint_item *item, layout_unit scroll_y, const struct paint_clip *clip);
static void software_shadow_rect(struct paint_bitmap *bitmap, const struct paint_item *item, layout_unit scroll_y, const struct paint_clip *clip);
static void software_shadow_span(const struct vec_rrect *shape, float y, float *left, float *right);
static float software_shadow_erf(float x);
static void software_shadow_prepare(struct software_shadow *shadow, float sigma);
static void software_shadow_columns(const struct software_shadow *shadow, int first, int count, struct software_shadow_column *columns);
static void software_shadow_row(const struct software_shadow *shadow, float py, struct software_shadow_row *row);
static float software_shadow_cover(const struct software_shadow *shadow, const struct software_shadow_row *row, const struct software_shadow_column *column, float px);
static int software_text(struct paint_bitmap *bitmap, struct text_system *text, const struct paint_item *item, layout_unit scroll_y, const struct paint_clip *clip);
static int software_glyph_pixel(const struct paint_item *item, const struct text_glyph *glyph, size_t at, float *coverage, uint32_t *color);
static void software_image(struct paint_bitmap *bitmap, const struct paint_item *item, layout_unit scroll_y, const struct paint_clip *clip);
static void software_image_run(struct paint_bitmap *bitmap, int y, int from, int to, const uint32_t *texels, uint32_t fade);
static void software_image_pixel(struct paint_bitmap *bitmap, const struct paint_item *item, const struct paint_clip *clip, int x, int y, uint32_t texel, float coverage_x, float coverage_y, float plain_from, float plain_to);
static void software_ramp(struct paint_bitmap *bitmap, const struct paint_item *item, layout_unit scroll_y, const struct paint_clip *clip);
static float software_ramp_u(const struct img_ramp *ramp, float x, float y);
static void software_texel_axis(float place, int size, struct software_texel_axis *axis);
static uint32_t software_bilinear(const uint32_t *row0, const uint32_t *row1, const struct software_texel_axis *across, const struct software_texel_axis *down);
static void software_video(struct paint_bitmap *bitmap, const struct paint_item *item, layout_unit scroll_y, const struct paint_clip *clip, struct paint_video_state *video);
static int software_backdrop(struct paint_bitmap *bitmap, const struct paint_item *item, layout_unit scroll_y, const struct paint_clip *clip);
static size_t software_group_end(const struct paint_list *list, size_t start, size_t last);
static int software_items(const struct paint_list *list, struct text_system *text, size_t first, size_t last, const struct paint_scroll *scroll, struct paint_bitmap *bitmap, struct paint_video_state *video, struct software_memo *memo, const struct paint_clip *base);
static void software_group_split(const struct paint_bitmap *dark, const struct paint_bitmap *light, int first_x, int first_y, int width, int height, float *pixels, float *alpha);
static int software_group_works(const struct paint_item *group);
static int software_page_picture(const struct paint_list *list, struct text_system *text, const struct paint_item *rect, size_t count, const struct paint_item *filtered, const struct paint_scroll *scroll, int target_width, int target_height, const struct paint_clip *clip, const struct paint_video_state *video, struct paint_group_picture *out);
static int software_mask_cover(const struct paint_list *list, struct text_system *text, size_t start, size_t mask_end, const struct paint_scroll *scroll, const struct paint_video_state *video, int left, int top, int width, int height, float *cover);
static int software_group_single(const struct paint_list *list, size_t start, size_t end, uint32_t *color);
static int software_group_front(const struct paint_list *fronts, struct text_system *text, const struct paint_scroll *scroll, struct paint_video_state *video, int width, int height, float *colors);
static float software_mask_join(int composite, float layer, float under);
static int software_group_turned(const struct paint_list *list, struct text_system *text, size_t start, size_t end, const struct paint_scroll *scroll, const struct paint_clip *clip, const struct paint_video_state *video, const struct software_place *place, float **colors, float **coverage);
static int software_unmap(const float *map, const float *inverse, float x, float y, float *out_x, float *out_y);
static int software_budget_collect(struct paint_budget *budget, const struct paint_list *list, int width, paint_budget_gpu gpu_draws, void *context);
static void software_budget_record(struct software_budget_group *record, const struct paint_item *group, const struct paint_item *turned, int width);
static void software_budget_turned(struct software_budget_group *record, const struct paint_item *turned, int64_t left, int64_t top, int64_t right, int64_t bottom);
static int software_budget_bands(struct paint_budget *budget, int height);
static int software_budget_table(struct paint_budget *budget);
static size_t software_budget_slot(const struct paint_budget *budget, const struct css_filter *filters);
static struct software_budget_group *software_budget_find(const struct paint_budget *budget, const struct css_filter *filters);
static uint64_t software_budget_cost(const struct paint_budget *budget, const struct software_budget_group *record, size_t band);
static void software_budget_admit(struct paint_budget *budget, struct software_budget_group *record);
static int software_group_place(const struct paint_list *list, const struct paint_item *group, const struct paint_scroll *scroll, const struct paint_bitmap *bitmap, const struct paint_clip *clip, struct software_place *place);
static int software_place_at(const struct paint_item *group, const struct paint_scroll *scroll, const struct paint_bitmap *bitmap, const struct paint_clip *clip, int run, struct software_place *place);
static int software_place_turned(const struct paint_item *group, const struct paint_scroll *scroll, const struct paint_bitmap *bitmap, const struct paint_clip *clip, int run, struct software_place *place);
static int software_group(const struct paint_list *list, struct text_system *text, size_t start, size_t end, const struct paint_scroll *scroll, struct paint_bitmap *bitmap, const struct paint_clip *clip, const struct paint_video_state *video, struct software_memo *memo);
static void software_group_over(struct paint_bitmap *bitmap, int first_x, int first_y, int width, int height, const float *pixels, const float *alpha);
static int software_filter_colors(float *pixels, float *alpha, int width, int height, const struct css_filter *filters, int filter_count, int run, float origin_x, float origin_y);
static int software_filter_program(float *pixels, float *alpha, int width, int height, const struct svg_filter_program *program, float origin_x, float origin_y);
static int software_program_box(const struct svg_filter_program *program, int box[4]);
static void software_group_fade(const struct paint_item *group, float *alpha, size_t count);
static int software_faded(const struct paint_list *list, struct text_system *text, size_t start, size_t end, const struct paint_scroll *scroll, struct paint_bitmap *bitmap, const struct paint_clip *clip, struct paint_video_state *video, struct software_memo *memo);
static void software_filter_outset(const struct css_filter *filters, int filter_count, int run, int *left, int *top, int *right, int *bottom);
static float software_sigma(float length);
static int software_blur_boxes(float sigma, int boxes[3][2]);
static int software_blur_gaussian(float sigma, float weights[7], int *radius);
static int software_blur_small(float *data, int channels, int width, int height, const float *weights, int radius, int mirror);
static int software_blur(float *data, int channels, int width, int height, float sigma, int mirror);
static int software_blur_cover(const uint32_t *pixels, float *alpha, int width, int height, float sigma);
static void software_box_row(const float *in, float *out, float *ext, int count, int channels, int left, int right, int mirror);
static void software_box_columns(const float *in, float *out, double *sums, int rows, int length, int left, int right, int mirror);
static int software_mirror(int at, int count);
static int software_drop_shadow(float *pixels, float *alpha, int width, int height, const struct css_filter *filter);
static float software_units_to_px(int64_t units);
static int software_floor_int(float value);
static int software_ceil_int(float value);
static int software_region(const struct paint_bitmap *bitmap, const struct paint_item *item, layout_unit scroll_y, const struct paint_clip *clip, int *first_x, int *first_y, int *width, int *height);
static int software_region_touched(const struct paint_bitmap *bitmap, const struct paint_item *item, layout_unit scroll_y, const struct paint_clip *clip, int *first_x, int *first_y, int *width, int *height);
static void software_blend(struct paint_bitmap *bitmap, int x, int y, uint32_t color, float coverage, int nearest);
static void software_group_mix(struct paint_bitmap *bitmap, int first_x, int first_y, int width, int height, const float *pixels, const float *alpha, int mode, int ground);
static uint32_t software_alpha(uint32_t alpha_byte, uint32_t target_alpha);
static float software_overlap(float start, float end, int pixel);
static void software_clip_plain(const struct paint_clip *clip, int y, float *from, float *to);
static float software_clip_within(const struct paint_clip *clip, int x, int y, float edge);
static float software_clip_share(const struct paint_clip *clip, int x, int y);

/*
 * Allocates a bitmap of a size, cleared to black.
 */
int
paint_bitmap_create(
	struct paint_bitmap *bitmap,
	int width,
	int height)
{
	/* Refuses a bitmap of no pixels. */
	memset(bitmap, 0, sizeof(*bitmap));
	if (width <= 0 || height <= 0)
		return EINVAL;

	/* The pixels, row after row. */
	bitmap->pixels = calloc((size_t)width * (size_t)height, sizeof(uint32_t));
	if (bitmap->pixels == NULL)
		return ENOMEM;

	/* Succeeded: the bitmap has its size. */
	bitmap->width = width;
	bitmap->height = height;
	return 0;
}

/*
 * Frees a bitmap's pixels.
 */
void
paint_bitmap_release(
	struct paint_bitmap *bitmap)
{
	/* The pixels, and the size that described them. */
	free(bitmap->pixels);
	memset(bitmap, 0, sizeof(*bitmap));
}

/* Finds the end of the group that starts at an index (the last item when it is not closed). */
static size_t
software_group_end(
	const struct paint_list *list,
	size_t start,
	size_t last)
{
	const struct paint_item *item;
	size_t depth;
	size_t index;

	depth = 0;
	for (index = start; index < last; index++) {
		item = wb_vector_at(&list->items, index);
		if (item->kind == PAINT_GROUP)
			depth++;
		else if (item->kind == PAINT_GROUP_END && --depth == 0)
			return index;
	}
	return last - 1;
}

/* Draws the items from an index up to (not including) another, in painting order, inside the clips the list starts and ends. */
static int
software_items(
	const struct paint_list *list,
	struct text_system *text,
	size_t first,
	size_t last,
	const struct paint_scroll *scroll,
	struct paint_bitmap *bitmap,
	struct paint_video_state *video,
	struct software_memo *memo,
	const struct paint_clip *base)
{
	const struct paint_item *item;
	const struct paint_item *closing;
	struct paint_clips clips;
	layout_unit item_scroll;
	size_t index;
	size_t end;
	int only;
	int error;

	/* The whole target is drawn into, or the part the caller needs (base). */
	paint_clips_init(&clips, bitmap->width, bitmap->height);
	if (base != NULL)
		clips.stack[0] = *base;
	for (index = first; index < last; index++) {
		item = wb_vector_at(&list->items, index);

		/* An item of a group's mask is not drawn itself (the group covers its pixels by it). */
		if (item->masking)
			continue;
		item_scroll = paint_item_scroll(scroll, item);

		/* A clip starts. */
		if (item->kind == PAINT_CLIP) {
			paint_clips_push(&clips, item, item_scroll);
			continue;
		}

		/* The end of a clip. */
		if (item->kind == PAINT_UNCLIP) {
			paint_clips_pop(&clips);
			continue;
		}

		/* A rectangle. */
		if (item->kind == PAINT_RECT) {
			software_rect(bitmap, item, item_scroll, paint_clips_top(&clips));
			continue;
		}

		/* An image. */
		if (item->kind == PAINT_IMAGE) {
			software_image(bitmap, item, item_scroll, paint_clips_top(&clips));
			continue;
		}

		/* A video: a hole where a layer shows it, black elsewhere. */
		if (item->kind == PAINT_VIDEO) {
			software_video(bitmap, item, item_scroll, paint_clips_top(&clips), video);
			continue;
		}

		/* A filtered group: what is inside is painted apart, filtered and laid over the page.  A group that changes nothing, or that holds a video a layer shows, is only its items. */
		if (item->kind == PAINT_GROUP) {
			if (!paint_group_draws(item))
				continue;

			/* A group still open at last (the page drawn up to an item inside it) holds its last item too. */
			end = software_group_end(list, index, last);
			closing = wb_vector_at(&list->items, end);
			if (closing->kind != PAINT_GROUP_END)
				end = last;
			if (paint_group_shows_layer(list, index, end, video))
				continue;
			only = paint_group_only_fades(item);
			if (!only && memo == NULL)
				only = paint_group_masks_backdrop(list, index, end);
			if (only)
				error = software_faded(list, text, index, end, scroll, bitmap, paint_clips_top(&clips), video, memo);
			else
				error = software_group(list, text, index, end, scroll, bitmap, paint_clips_top(&clips), video, memo);
			if (error != 0)
				return error;
			index = end;
			continue;
		}
		if (item->kind == PAINT_GROUP_END || item->kind == PAINT_FRAME)
			continue;

		/* The filters of a backdrop-filter, over what is drawn so far (not over a layer's hole). */
		if (item->kind == PAINT_BACKDROP) {
			if (paint_video_hole_meets(item, item_scroll, video))
				continue;
			error = software_backdrop(bitmap, item, item_scroll, paint_clips_top(&clips));
			if (error != 0)
				return error;
			continue;
		}

		/* A run of glyphs. */
		error = software_text(bitmap, text, item, item_scroll, paint_clips_top(&clips));
		if (error != 0)
			return error;
	}

	return 0;
}

/*
 * Draws a display list into a bitmap, the document scrolled up by scroll_y.
 * video (or NULL, which shows no layer) tells which layers have a picture
 * and takes the holes made for them.
 */
int
paint_software(
	const struct paint_list *list,
	struct text_system *text,
	layout_unit scroll_y,
	struct paint_bitmap *bitmap,
	struct paint_video_state *video)
{
	struct paint_scroll scroll;
	int error;

	/* Every item at the one scroll. */
	memset(&scroll, 0, sizeof(scroll));
	scroll.scroll_y = scroll_y;
	scroll.pin_scroll = scroll_y;
	error = paint_software_at(list, text, &scroll, bitmap, video);
	return error;
}

/*
 * Draws a display list into a bitmap as paint_software does, each item
 * scrolled up as the scroll says (paint_item_scroll).
 */
int
paint_software_at(
	const struct paint_list *list,
	struct text_system *text,
	const struct paint_scroll *scroll,
	struct paint_bitmap *bitmap,
	struct paint_video_state *video)
{
	struct paint_budget budget;
	struct paint_list frame;
	uint32_t canvas;
	size_t count;
	size_t index;
	int error;

	/* The canvas: its color laid over white, so the bitmap starts opaque. */
	count = (size_t)bitmap->width * (size_t)bitmap->height;
	canvas = paint_canvas_pixel(list->canvas_color);
	for (index = 0; index < count; index++)
		bitmap->pixels[index] = canvas;

	/* No hole is made yet. */
	if (video != NULL)
		video->count = 0;

	/* Which url() programs the frame runs, decided before anything is drawn; a budget that cannot be made runs none. */
	frame = *list;
	frame.budget = &budget;
	(void)paint_budget_open(&budget, &frame, bitmap->width, bitmap->height, NULL, NULL);

	/* Draws each item in painting order, inside the clips the list starts and ends. */
	error = software_items(&frame, text, 0, frame.items.count, scroll, bitmap, video, NULL, NULL);
	bitmap->answers = budget.answers;
	paint_budget_release(&budget);
	if (error != 0)
		return error;

	/* Succeeded: the bitmap shows the page. */
	return 0;
}

/*
 * Draws a display list again inside a part of a bitmap that holds a
 * picture of it, as paint_software_at would draw those pixels: the part
 * (whole pixels) is cleared to the canvas and every item is drawn inside
 * it, the pixels outside left as they are.
 */
int
paint_software_part(
	const struct paint_list *list,
	struct text_system *text,
	const struct paint_scroll *scroll,
	struct paint_bitmap *bitmap,
	struct paint_video_state *video,
	const struct paint_clip *part)
{
	struct paint_budget budget;
	struct paint_list frame;
	uint32_t canvas;
	size_t at;
	int error;
	int x;
	int y;

	/*
	 * The budget is the whole frame's, as if it were drawn whole.  Where it leaves out other url() programs than the
	 * kept picture was drawn with, a part outside may not match the part inside, so the whole is drawn.
	 */
	frame = *list;
	frame.budget = &budget;
	(void)paint_budget_open(&budget, &frame, bitmap->width, bitmap->height, NULL, NULL);
	if (budget.answers != bitmap->answers) {
		paint_budget_release(&budget);
		error = paint_software_at(list, text, scroll, bitmap, video);
		return error;
	}

	/* The part: its color laid over white, as the whole canvas starts. */
	canvas = paint_canvas_pixel(list->canvas_color);
	for (y = part->pixel_top; y < part->pixel_bottom; y++) {
		at = (size_t)y * (size_t)bitmap->width;
		for (x = part->pixel_left; x < part->pixel_right; x++)
			bitmap->pixels[at + (size_t)x] = canvas;
	}

	/* No hole is made yet. */
	if (video != NULL)
		video->count = 0;

	/* Each item in painting order, inside the part. */
	error = software_items(&frame, text, 0, frame.items.count, scroll, bitmap, video, NULL, part);
	paint_budget_release(&budget);
	return error;
}

/* Draws one rectangle over a picture of a list: what a view shows over the page apart from its list (the rectangle is from the bitmap's top left). */
void
paint_software_over(
	struct paint_bitmap *bitmap,
	const struct paint_item *rect)
{
	struct paint_clips clips;

	/* The whole bitmap may be drawn into. */
	paint_clips_init(&clips, bitmap->width, bitmap->height);
	software_rect(bitmap, rect, 0, paint_clips_top(&clips));
}

/*
 * Reports the opaque pixel a canvas color makes over white: the color the
 * CPU renderer starts from and the GPU renderer clears to.
 */
uint32_t
paint_canvas_pixel(
	uint32_t color)
{
	struct paint_bitmap pixel;
	uint32_t value;

	/* A one-pixel bitmap, white, with the color blended over it. */
	value = SOFTWARE_BACKDROP;
	pixel.pixels = &value;
	pixel.width = 1;
	pixel.height = 1;
	software_blend(&pixel, 0, 0, color, 1.0f, 1);

	/* Reports the blended pixel. */
	return value;
}

/*
 * Writes a bitmap as a binary PPM (P6) file.
 */
int
paint_write_ppm(
	const struct paint_bitmap *bitmap,
	const char *path)
{
	struct wb_buffer out;
	uint32_t pixel;
	size_t count;
	size_t index;
	int error;

	/* The header: the magic, the size and the largest sample. */
	wb_buffer_init(&out);
	error = wb_buffer_printf(&out, "P6\n%d %d\n255\n", bitmap->width, bitmap->height);
	if (error != 0) {
		wb_buffer_release(&out);
		return error;
	}

	/* Reserves the samples: three bytes a pixel. */
	count = (size_t)bitmap->width * (size_t)bitmap->height;
	error = wb_buffer_reserve(&out, count * 3U);
	if (error != 0) {
		wb_buffer_release(&out);
		return error;
	}

	/* Each pixel's red, green and blue. */
	for (index = 0; index < count; index++) {
		pixel = bitmap->pixels[index];
		wb_buffer_append_byte(&out, (unsigned char)(pixel >> 16));
		wb_buffer_append_byte(&out, (unsigned char)(pixel >> 8));
		wb_buffer_append_byte(&out, (unsigned char)pixel);
	}

	/* Writes the file. */
	error = wb_file_write(path, out.data, out.length);
	wb_buffer_release(&out);
	if (error != 0)
		return error;

	/* Succeeded: the file holds the picture. */
	return 0;
}

/*
 * Finds the pixels of an item's rectangle (as the box's edges snap), cut to the clip and the bitmap; reports whether any
 * is left.  None left gives a width and a height of 0 (a rectangle past the clip or the bitmap on both axes would
 * otherwise give two negative sizes, whose product looks like a count of pixels).
 */
/* Converts a 64-bit sum of layout units to pixels without signed 32-bit overflow. */
static float
software_units_to_px(
	int64_t units)
{
	return (float)units / (float)LAYOUT_UNIT;
}

/* Converts a pixel coordinate to int with floorf, clamped before the cast to avoid overflow. */
static int
software_floor_int(
	float value)
{
	float floored;

	if (value != value)
		return 0;
	if (value >= (float)SOFTWARE_PIXEL_LIMIT)
		return SOFTWARE_PIXEL_LIMIT;
	if (value <= -(float)SOFTWARE_PIXEL_LIMIT)
		return -SOFTWARE_PIXEL_LIMIT;
	floored = floorf(value);
	if (floored >= (float)SOFTWARE_PIXEL_LIMIT)
		return SOFTWARE_PIXEL_LIMIT;
	if (floored <= -(float)SOFTWARE_PIXEL_LIMIT)
		return -SOFTWARE_PIXEL_LIMIT;
	return (int)floored;
}

/* Converts a pixel coordinate to int with ceilf, clamped before the cast to avoid overflow. */
static int
software_ceil_int(
	float value)
{
	float ceiled;

	if (value != value)
		return 0;
	if (value >= (float)SOFTWARE_PIXEL_LIMIT)
		return SOFTWARE_PIXEL_LIMIT;
	if (value <= -(float)SOFTWARE_PIXEL_LIMIT)
		return -SOFTWARE_PIXEL_LIMIT;
	ceiled = ceilf(value);
	if (ceiled >= (float)SOFTWARE_PIXEL_LIMIT)
		return SOFTWARE_PIXEL_LIMIT;
	if (ceiled <= -(float)SOFTWARE_PIXEL_LIMIT)
		return -SOFTWARE_PIXEL_LIMIT;
	return (int)ceiled;
}

static int
software_region(
	const struct paint_bitmap *bitmap,
	const struct paint_item *item,
	layout_unit scroll_y,
	const struct paint_clip *clip,
	int *first_x,
	int *first_y,
	int *width,
	int *height)
{
	float left;
	float top;
	float right;
	float bottom;
	int last_x;
	int last_y;

	left = layout_to_px(item->x);
	top = software_units_to_px((int64_t)item->y - (int64_t)scroll_y);
	right = software_units_to_px((int64_t)item->x + (int64_t)item->width);
	bottom = software_units_to_px((int64_t)item->y - (int64_t)scroll_y + (int64_t)item->height);
	if (left < clip->left)
		left = clip->left;
	if (top < clip->top)
		top = clip->top;
	if (right > clip->right)
		right = clip->right;
	if (bottom > clip->bottom)
		bottom = clip->bottom;
	*first_x = software_floor_int(left + 0.5f);
	*first_y = software_floor_int(top + 0.5f);
	last_x = software_floor_int(right + 0.5f);
	last_y = software_floor_int(bottom + 0.5f);
	if (*first_x < 0)
		*first_x = 0;
	if (*first_y < 0)
		*first_y = 0;
	if (last_x > bitmap->width)
		last_x = bitmap->width;
	if (last_y > bitmap->height)
		last_y = bitmap->height;
	*width = last_x - *first_x;
	*height = last_y - *first_y;
	if (*width <= 0 || *height <= 0) {
		*width = 0;
		*height = 0;
		return 0;
	}
	return 1;
}

/*
 * Finds the pixels an item's rectangle cut to the clip touches (a fractional edge's pixel is kept, for its share of
 * the clip to cut), cut to the bitmap; reports whether any is left, as software_region does.
 */
static int
software_region_touched(
	const struct paint_bitmap *bitmap,
	const struct paint_item *item,
	layout_unit scroll_y,
	const struct paint_clip *clip,
	int *first_x,
	int *first_y,
	int *width,
	int *height)
{
	float left;
	float top;
	float right;
	float bottom;
	int last_x;
	int last_y;

	left = layout_to_px(item->x);
	top = software_units_to_px((int64_t)item->y - (int64_t)scroll_y);
	right = software_units_to_px((int64_t)item->x + (int64_t)item->width);
	bottom = software_units_to_px((int64_t)item->y - (int64_t)scroll_y + (int64_t)item->height);
	if (left < clip->left)
		left = clip->left;
	if (top < clip->top)
		top = clip->top;
	if (right > clip->right)
		right = clip->right;
	if (bottom > clip->bottom)
		bottom = clip->bottom;
	*first_x = software_floor_int(left);
	*first_y = software_floor_int(top);
	last_x = software_ceil_int(right);
	last_y = software_ceil_int(bottom);
	if (*first_x < 0)
		*first_x = 0;
	if (*first_y < 0)
		*first_y = 0;
	if (last_x > bitmap->width)
		last_x = bitmap->width;
	if (last_y > bitmap->height)
		last_y = bitmap->height;
	*width = last_x - *first_x;
	*height = last_y - *first_y;
	if (*width <= 0 || *height <= 0) {
		*width = 0;
		*height = 0;
		return 0;
	}
	return 1;
}

/*
 * Applies filter functions to the colors of a rectangle of pixels (three floats in 0..1 a pixel, not premultiplied, row
 * after row), as the filter effects module defines them.  With alphas (a group) an opacity() function scales them, a
 * blur spreads the colors over transparent pixels around and a drop shadow is laid under them; without (a backdrop,
 * opaque) a blur mirrors the pixels at the rectangle's edges, as the other browsers do, and a drop shadow is hidden
 * under the opaque pixels.  A url() with a program is run on a group (its lengths from origin_x, origin_y, the box's
 * border box's top left in the pixels) when run is nonzero (the frame's budget has room for it); one without, and any
 * on a backdrop, is not drawn.
 */
static int
software_filter_colors(
	float *pixels,
	float *alpha,
	int width,
	int height,
	const struct css_filter *filters,
	int filter_count,
	int run,
	float origin_x,
	float origin_y)
{
	const struct css_filter *filter;
	float amount;
	float red;
	float green;
	float blue;
	float cosine;
	float sine;
	float matrix[9];
	float mixed;
	float sigma;
	int count;
	int index;
	int error;
	int y;

	/* Each function in order. */
	count = width * height;
	for (index = 0; index < filter_count; index++) {
		filter = &filters[index];
		amount = filter->amount;

		if (filter->kind == CSS_FILTER_BLUR) {
			sigma = software_sigma(amount);

			/* A backdrop is opaque: its colors are blurred as they are, the pixels outside mirrored. */
			if (alpha == NULL) {
				error = software_blur(pixels, 3, width, height, sigma, 1);
				if (error != 0)
					return error;
				continue;
			}

			/* A group is blurred over premultiplied colors, so that the transparent pixels around add no color. */
			for (y = 0; y < count; y++) {
				pixels[3 * y] *= alpha[y];
				pixels[3 * y + 1] *= alpha[y];
				pixels[3 * y + 2] *= alpha[y];
			}
			error = software_blur(pixels, 3, width, height, sigma, 0);
			if (error == 0)
				error = software_blur(alpha, 1, width, height, sigma, 0);

			/* Back to colors that are not premultiplied, and every value kept in 0..1. */
			for (y = 0; y < 3 * count; y++) {
				mixed = 0.0f;
				if (alpha[y / 3] > 0.0f)
					mixed = pixels[y] / alpha[y / 3];
				if (mixed < 0.0f)
					mixed = 0.0f;
				if (mixed > 1.0f)
					mixed = 1.0f;
				pixels[y] = mixed;
			}
			for (y = 0; y < count; y++) {
				if (alpha[y] < 0.0f)
					alpha[y] = 0.0f;
				if (alpha[y] > 1.0f)
					alpha[y] = 1.0f;
			}
			if (error != 0)
				return error;
			continue;
		}

		/* A drop shadow is laid under a group's pixels; a backdrop is opaque and hides it. */
		if (filter->kind == CSS_FILTER_DROP_SHADOW) {
			if (alpha == NULL)
				continue;
			error = software_drop_shadow(pixels, alpha, width, height, filter);
			if (error != 0)
				return error;
			continue;
		}

		/* A url() is its <filter>'s program, over a group; one without, or over a backdrop, is not drawn. */
		if (filter->kind == CSS_FILTER_URL) {
			if (filter->program == NULL || alpha == NULL || !run)
				continue;
			error = software_filter_program(pixels, alpha, width, height, filter->program, origin_x, origin_y);
			if (error != 0)
				return error;
			continue;
		}
		if (filter->kind == CSS_FILTER_OPACITY) {
			/* Over a group it makes the group translucent. */
			if (alpha != NULL) {
				amount = filter->amount > 1.0f ? 1.0f : filter->amount;
				for (y = 0; y < count; y++)
					alpha[y] *= amount;
			}
			continue;
		}

		/* The color matrix of the others (rows of red, green and blue). */
		matrix[0] = 1.0f; matrix[1] = 0.0f; matrix[2] = 0.0f;
		matrix[3] = 0.0f; matrix[4] = 1.0f; matrix[5] = 0.0f;
		matrix[6] = 0.0f; matrix[7] = 0.0f; matrix[8] = 1.0f;
		if (filter->kind == CSS_FILTER_GRAYSCALE || filter->kind == CSS_FILTER_SEPIA) {
			if (amount > 1.0f)
				amount = 1.0f;
			mixed = 1.0f - amount;
			if (filter->kind == CSS_FILTER_GRAYSCALE) {
				matrix[0] = 0.2126f + 0.7874f * mixed; matrix[1] = 0.7152f - 0.7152f * mixed; matrix[2] = 0.0722f - 0.0722f * mixed;
				matrix[3] = 0.2126f - 0.2126f * mixed; matrix[4] = 0.7152f + 0.2848f * mixed; matrix[5] = 0.0722f - 0.0722f * mixed;
				matrix[6] = 0.2126f - 0.2126f * mixed; matrix[7] = 0.7152f - 0.7152f * mixed; matrix[8] = 0.0722f + 0.9278f * mixed;
			} else {
				matrix[0] = 0.393f + 0.607f * mixed; matrix[1] = 0.769f - 0.769f * mixed; matrix[2] = 0.189f - 0.189f * mixed;
				matrix[3] = 0.349f - 0.349f * mixed; matrix[4] = 0.686f + 0.314f * mixed; matrix[5] = 0.168f - 0.168f * mixed;
				matrix[6] = 0.272f - 0.272f * mixed; matrix[7] = 0.534f - 0.534f * mixed; matrix[8] = 0.131f + 0.869f * mixed;
			}
		} else if (filter->kind == CSS_FILTER_SATURATE) {
			matrix[0] = 0.213f + 0.787f * amount; matrix[1] = 0.715f - 0.715f * amount; matrix[2] = 0.072f - 0.072f * amount;
			matrix[3] = 0.213f - 0.213f * amount; matrix[4] = 0.715f + 0.285f * amount; matrix[5] = 0.072f - 0.072f * amount;
			matrix[6] = 0.213f - 0.213f * amount; matrix[7] = 0.715f - 0.715f * amount; matrix[8] = 0.072f + 0.928f * amount;
		} else if (filter->kind == CSS_FILTER_HUE_ROTATE) {
			cosine = cosf(amount * 3.14159265f / 180.0f);
			sine = sinf(amount * 3.14159265f / 180.0f);
			matrix[0] = 0.213f + cosine * 0.787f - sine * 0.213f; matrix[1] = 0.715f - cosine * 0.715f - sine * 0.715f; matrix[2] = 0.072f - cosine * 0.072f + sine * 0.928f;
			matrix[3] = 0.213f - cosine * 0.213f + sine * 0.143f; matrix[4] = 0.715f + cosine * 0.285f + sine * 0.140f; matrix[5] = 0.072f - cosine * 0.072f - sine * 0.283f;
			matrix[6] = 0.213f - cosine * 0.213f - sine * 0.787f; matrix[7] = 0.715f - cosine * 0.715f + sine * 0.715f; matrix[8] = 0.072f + cosine * 0.928f + sine * 0.072f;
		}
		for (y = 0; y < count; y++) {
			red = pixels[3 * y];
			green = pixels[3 * y + 1];
			blue = pixels[3 * y + 2];
			if (filter->kind == CSS_FILTER_INVERT) {
				if (amount > 1.0f)
					amount = 1.0f;
				red = red * (1.0f - amount) + (1.0f - red) * amount;
				green = green * (1.0f - amount) + (1.0f - green) * amount;
				blue = blue * (1.0f - amount) + (1.0f - blue) * amount;
			} else if (filter->kind == CSS_FILTER_BRIGHTNESS) {
				red *= amount;
				green *= amount;
				blue *= amount;
			} else if (filter->kind == CSS_FILTER_CONTRAST) {
				red = (red - 0.5f) * amount + 0.5f;
				green = (green - 0.5f) * amount + 0.5f;
				blue = (blue - 0.5f) * amount + 0.5f;
			} else {
				mixed = matrix[0] * red + matrix[1] * green + matrix[2] * blue;
				cosine = matrix[3] * red + matrix[4] * green + matrix[5] * blue;
				sine = matrix[6] * red + matrix[7] * green + matrix[8] * blue;
				red = mixed;
				green = cosine;
				blue = sine;
			}
			pixels[3 * y] = red < 0.0f ? 0.0f : (red > 1.0f ? 1.0f : red);
			pixels[3 * y + 1] = green < 0.0f ? 0.0f : (green > 1.0f ? 1.0f : green);
			pixels[3 * y + 2] = blue < 0.0f ? 0.0f : (blue > 1.0f ? 1.0f : blue);
		}
	}
	return 0;
}

/*
 * Runs a <filter>'s program on a group's pixels (colors not premultiplied, and
 * alphas), the SourceGraphic cut to the filter region, the result cut to it.
 * origin_x and origin_y are where the program's lengths start in the pixels.
 * The program computes on the part of the pixels it can draw in or read
 * (software_program_box); the others turn transparent, as it leaves them.
 */
static int
software_filter_program(
	float *pixels,
	float *alpha,
	int width,
	int height,
	const struct svg_filter_program *program,
	float origin_x,
	float origin_y)
{
	struct svg_filter_image picture;
	float *pixel;
	size_t count;
	size_t index;
	size_t at;
	float cover;
	float value;
	int box[4];
	int region[4];
	int at_x;
	int at_y;
	int left;
	int top;
	int right;
	int bottom;
	int channel;
	int bounded;
	int error;
	int x;
	int y;

	/* A picture of no pixel has nothing to filter (the frame's budget keeps a large one out). */
	count = (size_t)width * (size_t)height;
	if (count == 0U)
		return 0;

	/* A program that is not applied leaves the pixels. */
	if (program->refused)
		return 0;

	/* The origin on a whole pixel, kept within what a picture's place may be. */
	if (!(origin_x > -1.0e7f && origin_x < 1.0e7f) || !(origin_y > -1.0e7f && origin_y < 1.0e7f))
		return 0;
	at_x = (int)lroundf(origin_x);
	at_y = (int)lroundf(origin_y);

	/* The part of the pixels the program computes on; a program with no step draws nothing. */
	left = 0;
	top = 0;
	right = width;
	bottom = height;
	bounded = software_program_box(program, box);
	if (bounded) {
		if (box[0] + at_x > left)
			left = box[0] + at_x;
		if (box[1] + at_y > top)
			top = box[1] + at_y;
		if (box[2] + at_x < right)
			right = box[2] + at_x;
		if (box[3] + at_y < bottom)
			bottom = box[3] + at_y;
	}
	if (program->step_count == 0 || right <= left || bottom <= top) {
		memset(pixels, 0, count * 3U * sizeof(float));
		memset(alpha, 0, count * sizeof(float));
		return 0;
	}

	/* The pixels of that part as the program's picture: premultiplied. */
	error = svg_filter_image_make(&picture, right - left, bottom - top);
	if (error != 0)
		return error;
	for (y = top; y < bottom; y++) {
		for (x = left; x < right; x++) {
			index = (size_t)y * (size_t)width + (size_t)x;
			at = (size_t)(y - top) * (size_t)picture.width + (size_t)(x - left);
			pixel = &picture.pixels[4U * at];
			for (channel = 0; channel < 3; channel++)
				pixel[channel] = pixels[3U * index + (size_t)channel] * alpha[index];
			pixel[3] = alpha[index];
		}
	}

	/* The SourceGraphic is what is inside the filter region. */
	svg_filter_program_region_box(program, region);
	region[0] += at_x - left;
	region[1] += at_y - top;
	region[2] += at_x - left;
	region[3] += at_y - top;
	svg_filter_crop(&picture, region);
	error = svg_filter_program_run(program, &picture, at_x - left, at_y - top);
	if (error != 0) {
		svg_filter_image_free(&picture);
		return error;
	}

	/* Back to colors that are not premultiplied, every value in 0..1; outside the part all is transparent. */
	memset(pixels, 0, count * 3U * sizeof(float));
	memset(alpha, 0, count * sizeof(float));
	for (y = top; y < bottom; y++) {
		for (x = left; x < right; x++) {
			index = (size_t)y * (size_t)width + (size_t)x;
			at = (size_t)(y - top) * (size_t)picture.width + (size_t)(x - left);
			pixel = &picture.pixels[4U * at];
			cover = pixel[3];
			if (!(cover > 0.0f))
				cover = 0.0f;
			if (cover > 1.0f)
				cover = 1.0f;
			alpha[index] = cover;
			for (channel = 0; channel < 3; channel++) {
				value = cover > 0.0f ? pixel[channel] / cover : 0.0f;
				if (!(value > 0.0f))
					value = 0.0f;
				if (value > 1.0f)
					value = 1.0f;
				pixels[3U * index + (size_t)channel] = value;
			}
		}
	}
	svg_filter_image_free(&picture);

	/* Succeeded: the pixels are the filter's result. */
	return 0;
}

/*
 * Finds the box from its origin that a program computes on (left, top, right,
 * bottom): its filter region and each step's box (a scaled one may stand past
 * the scaled region by the rounding), widened by its shadows' offsets, as a
 * shadow blurs before it moves and so reads that far outside.  Returns 0 for
 * one that computes on the whole of any picture (a step with no box of its
 * own, or an offset past any screen).
 */
static int
software_program_box(
	const struct svg_filter_program *program,
	int box[4])
{
	const struct svg_filter_step *steps;
	const struct svg_filter_step *step;
	float shift_x;
	float shift_y;
	int grow_x;
	int grow_y;
	int index;

	/* The region, then what each step draws and reads. */
	svg_filter_program_region_box(program, box);
	steps = svg_filter_program_steps(program);
	grow_x = 0;
	grow_y = 0;
	for (index = 0; index < program->step_count; index++) {
		step = &steps[index];
		if (!step->cropped)
			return 0;
		if (step->box[2] > step->box[0] && step->box[3] > step->box[1]) {
			if (step->box[0] < box[0])
				box[0] = step->box[0];
			if (step->box[1] < box[1])
				box[1] = step->box[1];
			if (step->box[2] > box[2])
				box[2] = step->box[2];
			if (step->box[3] > box[3])
				box[3] = step->box[3];
		}
		if (step->kind != SVG_FILTER_STEP_SHADOW)
			continue;

		/* How far the shadow is read from past what it is laid on. */
		shift_x = fabsf(step->shift[0]);
		shift_y = fabsf(step->shift[1]);
		if (!(shift_x < SOFTWARE_SHIFT_MAX) || !(shift_y < SOFTWARE_SHIFT_MAX))
			return 0;
		if ((int)ceilf(shift_x) > grow_x)
			grow_x = (int)ceilf(shift_x);
		if ((int)ceilf(shift_y) > grow_y)
			grow_y = (int)ceilf(shift_y);
	}

	/* The shadows' reach on each side. */
	box[0] -= grow_x;
	box[1] -= grow_y;
	box[2] += grow_x;
	box[3] += grow_y;
	return 1;
}

/* Applies the opacity of a group to its filtered pixels' alphas (its items are not faded). */
static void
software_group_fade(
	const struct paint_item *group,
	float *alpha,
	size_t count)
{
	float fade;
	size_t index;

	if (!group->faded)
		return;
	fade = group->fade;
	if (!(fade > 0.0f))
		fade = 0.0f;
	if (fade > 1.0f)
		fade = 1.0f;
	for (index = 0; index < count; index++)
		alpha[index] *= fade;
}

/*
 * Finds how far the filter functions spread a group's pixels past its rectangle, in whole pixels on each side: a
 * blur by three standard deviations, a drop shadow by its offset and its blur's, a url()'s program (when run is
 * nonzero) by what it grows.
 */
static void
software_filter_outset(
	const struct css_filter *filters,
	int filter_count,
	int run,
	int *left,
	int *top,
	int *right,
	int *bottom)
{
	float reach;
	float shift_x;
	float shift_y;
	int far;
	int index;

	*left = 0;
	*top = 0;
	*right = 0;
	*bottom = 0;
	for (index = 0; index < filter_count; index++) {
		if (filters[index].kind == CSS_FILTER_URL && filters[index].program != NULL && run) {
			/* A program's growth is kept within a limit when it is made. */
			*left += (int)ceilf(filters[index].program->grow[0]);
			*top += (int)ceilf(filters[index].program->grow[1]);
			*right += (int)ceilf(filters[index].program->grow[2]);
			*bottom += (int)ceilf(filters[index].program->grow[3]);
		} else if (filters[index].kind == CSS_FILTER_BLUR) {
			reach = ceilf(3.0f * software_sigma(filters[index].amount));
			*left += (int)reach;
			*top += (int)reach;
			*right += (int)reach;
			*bottom += (int)reach;
		} else if (filters[index].kind == CSS_FILTER_DROP_SHADOW) {
			reach = 3.0f * software_sigma(filters[index].blur);
			shift_x = fabsf(filters[index].dx);
			shift_y = fabsf(filters[index].dy);

			/* An offset past the limit (or not a number) is off any screen: it grows nothing. */
			far = 1;
			if (shift_x < SOFTWARE_SHIFT_MAX && shift_y < SOFTWARE_SHIFT_MAX)
				far = 0;
			if (far)
				continue;

			/* The shadow reaches each side by its blur less the offset away from it. */
			if (reach - filters[index].dx > 0.0f)
				*left += (int)ceilf(reach - filters[index].dx);
			if (reach + filters[index].dx > 0.0f)
				*right += (int)ceilf(reach + filters[index].dx);
			if (reach - filters[index].dy > 0.0f)
				*top += (int)ceilf(reach - filters[index].dy);
			if (reach + filters[index].dy > 0.0f)
				*bottom += (int)ceilf(reach + filters[index].dy);
		}
	}
}

/* Takes a blur's length as the standard deviation it is drawn with: none for a negative one or one not a number, at most the largest. */
static float
software_sigma(float length)
{
	/* A length that is not above zero (a negative one, or not a number, which no comparison holds for) blurs nothing. */
	if (!(length > 0.0f))
		return 0.0f;

	/* A longer one looks the same as the largest. */
	if (length > SOFTWARE_BLUR_SIGMA_MAX)
		return SOFTWARE_BLUR_SIGMA_MAX;
	return length;
}

/*
 * Finds the three boxes a blur of a standard deviation is drawn with, each as how far it reaches before and after a
 * pixel, and gives their size (a size below 2 blurs nothing): odd sizes centred, or two even ones off centre each way
 * and one a pixel wider.
 */
static int
software_blur_boxes(
	float sigma,
	int boxes[3][2])
{
	int size;

	size = (int)floorf(sigma * 3.0f * 2.5066283f / 4.0f + 0.5f);
	if (size % 2 != 0) {
		boxes[0][0] = (size - 1) / 2;
		boxes[0][1] = (size - 1) / 2;
		boxes[1][0] = boxes[0][0];
		boxes[1][1] = boxes[0][1];
		boxes[2][0] = boxes[0][0];
		boxes[2][1] = boxes[0][1];
	} else {
		boxes[0][0] = size / 2;
		boxes[0][1] = size / 2 - 1;
		boxes[1][0] = size / 2 - 1;
		boxes[1][1] = size / 2;
		boxes[2][0] = size / 2;
		boxes[2][1] = size / 2;
	}
	return size;
}

/* Computes normalized 1D Gaussian weights of radius ceil(3*sigma) (capped at 3); returns 0 when sigma leaves only the center weight. */
static int
software_blur_gaussian(
	float sigma,
	float weights[7],
	int *radius)
{
	double raw[7];
	double total;
	double ratio;
	int r;
	int k;
	int count;

	/* Non-positive sigma does not blur. */
	*radius = 0;
	if (!(sigma > 0.0f))
		return 0;

	/* Computes the kernel radius capped at 3 pixels. */
	r = (int)ceilf(3.0f * sigma);
	if (r > 3)
		r = 3;
	if (r <= 0)
		return 0;

	/* Evaluates the unnormalized Gaussian samples and their sum. */
	total = 0.0;
	for (k = -r; k <= r; k++) {
		ratio = (double)k / (double)sigma;
		raw[k + r] = exp(-0.5 * ratio * ratio);
		total += raw[k + r];
	}

	/* Normalizes weights into floats. */
	count = 2 * r + 1;
	for (k = 0; k < count; k++)
		weights[k] = (float)(raw[k] / total);

	/* Treats a kernel whose off-center weights all underflowed to zero as a no-op. */
	if (weights[r] >= 1.0f)
		return 0;

	/* Succeeded: kernel has nonzero off-center weights. */
	*radius = r;
	return 1;
}

/* Applies a small separable 1D Gaussian kernel horizontally then vertically, with transparent or mirrored edges. */
static int
software_blur_small(
	float *data,
	int channels,
	int width,
	int height,
	const float *weights,
	int radius,
	int mirror)
{
	float *spare;
	float sum;
	int x;
	int y;
	int c;
	int k;
	int sample;

	/* Allocates an intermediate buffer for the horizontal pass. */
	spare = malloc((size_t)width * (size_t)height * (size_t)channels * sizeof(float));
	if (spare == NULL)
		return ENOMEM;

	/* Horizontal pass from data into spare. */
	for (y = 0; y < height; y++) {
		for (x = 0; x < width; x++) {
			for (c = 0; c < channels; c++) {
				sum = 0.0f;
				for (k = -radius; k <= radius; k++) {
					sample = x + k;
					if (sample < 0 || sample >= width) {
						if (!mirror)
							continue;
						sample = software_mirror(sample, width);
					}
					sum += weights[k + radius] * data[((size_t)y * (size_t)width + (size_t)sample) * (size_t)channels + (size_t)c];
				}
				spare[((size_t)y * (size_t)width + (size_t)x) * (size_t)channels + (size_t)c] = sum;
			}
		}
	}

	/* Vertical pass from spare back into data. */
	for (y = 0; y < height; y++) {
		for (x = 0; x < width; x++) {
			for (c = 0; c < channels; c++) {
				sum = 0.0f;
				for (k = -radius; k <= radius; k++) {
					sample = y + k;
					if (sample < 0 || sample >= height) {
						if (!mirror)
							continue;
						sample = software_mirror(sample, height);
					}
					sum += weights[k + radius] * spare[((size_t)sample * (size_t)width + (size_t)x) * (size_t)channels + (size_t)c];
				}
				data[((size_t)y * (size_t)width + (size_t)x) * (size_t)channels + (size_t)c] = sum;
			}
		}
	}

	/* Releases the intermediate buffer. */
	free(spare);

	/* Succeeded: both separable passes completed. */
	return 0;
}

/*
 * Blurs a rectangle of pixels (channels floats a pixel, row after row) by a Gaussian of a standard deviation, as the
 * filter effects module allows: three box blurs a way, rows then columns, each kept as a running sum, so the time does
 * not grow with the deviation.  Past the edges the pixels are transparent, or (mirror) the ones inside reflected.  The
 * columns are blurred a strip at a time, a row of the strip after another, so the memory is read in order.
 */
static int
software_blur(
	float *data,
	int channels,
	int width,
	int height,
	float sigma,
	int mirror)
{
	float *line;
	float *spare;
	float *ext;
	float *strip;
	float *strip_spare;
	double *sums;
	size_t row_bytes;
	float weights[7];
	int boxes[3][2];
	int size;
	int radius;
	int has_kernel;
	int strip_width;
	int first;
	int count;
	int y;
	int error;

	/* Ignores empty images. */
	if (width <= 0 || height <= 0)
		return 0;

	/* Uses a direct normalized Gaussian kernel when the three-box size is below 2. */
	size = software_blur_boxes(sigma, boxes);
	if (size < 2) {
		has_kernel = software_blur_gaussian(sigma, weights, &radius);
		if (!has_kernel)
			return 0;

		error = software_blur_small(data, channels, width, height, weights, radius, mirror);
		if (error != 0)
			return error;

		/* Succeeded: blurred with the small-sigma Gaussian kernel. */
		return 0;
	}

	/* A row and its spare, a row with the edges around it, a strip of columns and its spare, and the strip's sums. */
	strip_width = width < SOFTWARE_BLUR_STRIP ? width : SOFTWARE_BLUR_STRIP;
	line = malloc((size_t)width * (size_t)channels * sizeof(float));
	spare = malloc((size_t)width * (size_t)channels * sizeof(float));
	ext = malloc(((size_t)width + (size_t)size + 1U) * (size_t)channels * sizeof(float));
	strip = malloc((size_t)strip_width * (size_t)height * (size_t)channels * sizeof(float));
	strip_spare = malloc((size_t)strip_width * (size_t)height * (size_t)channels * sizeof(float));
	sums = malloc((size_t)strip_width * (size_t)channels * sizeof(double));
	if (line == NULL || spare == NULL || ext == NULL || strip == NULL || strip_spare == NULL || sums == NULL) {
		free(line);
		free(spare);
		free(ext);
		free(strip);
		free(strip_spare);
		free(sums);
		return ENOMEM;
	}

	/* Each row. */
	row_bytes = (size_t)width * (size_t)channels * sizeof(float);
	for (y = 0; y < height; y++) {
		memcpy(line, data + (size_t)y * (size_t)width * (size_t)channels, row_bytes);
		software_box_row(line, spare, ext, width, channels, boxes[0][0], boxes[0][1], mirror);
		software_box_row(spare, line, ext, width, channels, boxes[1][0], boxes[1][1], mirror);
		software_box_row(line, spare, ext, width, channels, boxes[2][0], boxes[2][1], mirror);
		memcpy(data + (size_t)y * (size_t)width * (size_t)channels, spare, row_bytes);
	}

	/* Each strip of columns. */
	for (first = 0; first < width; first += strip_width) {
		count = width - first < strip_width ? width - first : strip_width;
		row_bytes = (size_t)count * (size_t)channels * sizeof(float);
		for (y = 0; y < height; y++)
			memcpy(strip + (size_t)y * (size_t)count * (size_t)channels, data + ((size_t)y * (size_t)width + (size_t)first) * (size_t)channels, row_bytes);
		software_box_columns(strip, strip_spare, sums, height, count * channels, boxes[0][0], boxes[0][1], mirror);
		software_box_columns(strip_spare, strip, sums, height, count * channels, boxes[1][0], boxes[1][1], mirror);
		software_box_columns(strip, strip_spare, sums, height, count * channels, boxes[2][0], boxes[2][1], mirror);
		for (y = 0; y < height; y++)
			memcpy(data + ((size_t)y * (size_t)width + (size_t)first) * (size_t)channels, strip_spare + (size_t)y * (size_t)count * (size_t)channels, row_bytes);
	}
	free(line);
	free(spare);
	free(ext);
	free(strip);
	free(strip_spare);
	free(sums);
	return 0;
}

/*
 * Blurs a coverage of 8 bits (each pixel's low byte) as software_blur blurs one channel (transparent past the edges)
 * and gives it as floats from 0 to 1.  The boxes are summed in whole numbers and not divided: the three along a row are
 * divided once and rounded to 8 bits, the three down the columns once at the end.  A box is at most 241 pixels, so
 * three sums of bytes stay below 2^32.
 */
static int
software_blur_cover(
	const uint32_t *pixels,
	float *alpha,
	int width,
	int height,
	float sigma)
{
	uint32_t *data;
	uint32_t *spare;
	uint32_t *ext;
	uint32_t *line;
	uint32_t sum;
	double scale;
	float weights[7];
	int boxes[3][2];
	int size;
	int radius;
	int has_kernel;
	int pass;
	int at;
	int x;
	int y;
	int error;

	/* Ignores empty images. */
	if (width <= 0 || height <= 0)
		return 0;

	/* Uses a direct normalized Gaussian kernel when the three-box size is below 2. */
	size = software_blur_boxes(sigma, boxes);
	if (size < 2) {
		for (at = 0; at < width * height; at++)
			alpha[at] = (float)(pixels[at] & 0xffU) / 255.0f;

		has_kernel = software_blur_gaussian(sigma, weights, &radius);
		if (!has_kernel)
			return 0;

		error = software_blur_small(alpha, 1, width, height, weights, radius, 0);
		if (error != 0)
			return error;

		/* Succeeded: blurred coverage with the small-sigma Gaussian kernel. */
		return 0;
	}
	data = malloc((size_t)width * (size_t)height * sizeof(uint32_t));
	spare = malloc((size_t)width * (size_t)height * sizeof(uint32_t));
	ext = malloc(((size_t)width + (size_t)size + 1U) * sizeof(uint32_t));
	if (data == NULL || spare == NULL || ext == NULL) {
		free(data);
		free(spare);
		free(ext);
		return ENOMEM;
	}
	for (at = 0; at < width * height; at++)
		data[at] = pixels[at] & 0xffU;

	/* Each row: the three boxes' sums, each over the last between zeros, then divided back to a byte. */
	scale = 1.0 / ((double)(boxes[0][0] + boxes[0][1] + 1) * (double)(boxes[1][0] + boxes[1][1] + 1) * (double)(boxes[2][0] + boxes[2][1] + 1));
	for (y = 0; y < height; y++) {
		line = data + (size_t)y * (size_t)width;
		for (pass = 0; pass < 3; pass++) {
			memset(ext, 0, (size_t)boxes[pass][0] * sizeof(uint32_t));
			memcpy(ext + boxes[pass][0], line, (size_t)width * sizeof(uint32_t));
			memset(ext + boxes[pass][0] + width, 0, (size_t)(size + 1 - boxes[pass][0]) * sizeof(uint32_t));
			sum = 0;
			for (at = 0; at < boxes[pass][0] + boxes[pass][1] + 1; at++)
				sum += ext[at];
			for (x = 0; x < width; x++) {
				line[x] = sum;
				sum += ext[x + boxes[pass][0] + boxes[pass][1] + 1] - ext[x];
			}
		}
		for (x = 0; x < width; x++)
			line[x] = (uint32_t)((double)line[x] * scale + 0.5);
	}

	/* Each column the same, a row at a time over the whole width, the sums kept in a row. */
	for (pass = 0; pass < 3; pass++) {
		memset(ext, 0, (size_t)width * sizeof(uint32_t));
		for (at = 0; at <= boxes[pass][1] && at < height; at++) {
			for (x = 0; x < width; x++)
				ext[x] += data[(size_t)at * (size_t)width + (size_t)x];
		}
		for (y = 0; y < height; y++) {
			line = spare + (size_t)y * (size_t)width;
			for (x = 0; x < width; x++)
				line[x] = ext[x];
			if (y + boxes[pass][1] + 1 < height) {
				for (x = 0; x < width; x++)
					ext[x] += data[(size_t)(y + boxes[pass][1] + 1) * (size_t)width + (size_t)x];
			}
			if (y - boxes[pass][0] >= 0) {
				for (x = 0; x < width; x++)
					ext[x] -= data[(size_t)(y - boxes[pass][0]) * (size_t)width + (size_t)x];
			}
		}
		line = data;
		data = spare;
		spare = line;
	}
	for (at = 0; at < width * height; at++) {
		alpha[at] = (float)((double)data[at] * scale / 255.0);
		if (alpha[at] > 1.0f)
			alpha[at] = 1.0f;
	}
	free(data);
	free(spare);
	free(ext);
	return 0;
}

/* Finds the pixel a position past a line's ends mirrors (the edge pixel repeated, then the line backwards). */
static int
software_mirror(
	int at,
	int count)
{
	int period;

	period = 2 * count;
	at %= period;
	if (at < 0)
		at += period;
	return at < count ? at : period - 1 - at;
}

/*
 * One box blur along a row: each pixel the mean of the ones from left before it to right after it.  The row is first
 * copied between its edges (transparent, or mirrored) so that the running sum needs no test.
 */
static void
software_box_row(
	const float *in,
	float *out,
	float *ext,
	int count,
	int channels,
	int left,
	int right,
	int mirror)
{
	double sums[4];
	double scale;
	int size;
	int from;
	int at;
	int c;

	/* The row between its edges: ext[at] is the pixel at at - left, one more past the end for the last move. */
	size = left + right + 1;
	for (at = 0; at < left; at++) {
		/* Before the row: the pixel mirrored in, or transparent. */
		from = -1;
		if (mirror)
			from = software_mirror(at - left, count);
		for (c = 0; c < channels; c++) {
			ext[at * channels + c] = 0.0f;
			if (from >= 0)
				ext[at * channels + c] = in[from * channels + c];
		}
	}
	memcpy(ext + left * channels, in, (size_t)count * (size_t)channels * sizeof(float));
	for (at = left + count; at < count + size; at++) {
		/* After the row: the same. */
		from = -1;
		if (mirror)
			from = software_mirror(at - left, count);
		for (c = 0; c < channels; c++) {
			ext[at * channels + c] = 0.0f;
			if (from >= 0)
				ext[at * channels + c] = in[from * channels + c];
		}
	}

	/* The sums of the first window, then each pixel, the window moved on by one. */
	scale = 1.0 / (double)size;
	if (channels == 1) {
		double sum;

		sum = 0.0;
		for (at = 0; at < size; at++)
			sum += (double)ext[at];
		for (at = 0; at < count; at++) {
			out[at] = (float)(sum * scale);
			sum += (double)ext[at + size] - (double)ext[at];
		}
		return;
	}
	for (c = 0; c < channels; c++) {
		sums[c] = 0.0;
		for (at = 0; at < size; at++)
			sums[c] += (double)ext[at * channels + c];
	}
	for (at = 0; at < count; at++) {
		for (c = 0; c < channels; c++) {
			out[at * channels + c] = (float)(sums[c] * scale);
			sums[c] += (double)ext[(at + size) * channels + c] - (double)ext[at * channels + c];
		}
	}
}

/*
 * One box blur down the columns of a strip (rows of length floats): each row the mean of the rows from left above it to
 * right below it, a running sum for each float.  A row past the ends is transparent, or the one inside it mirrors.
 */
static void
software_box_columns(
	const float *in,
	float *out,
	double *sums,
	int rows,
	int length,
	int left,
	int right,
	int mirror)
{
	const float *add;
	const float *drop;
	double scale;
	int row;
	int at;
	int e;

	/* The sums of the first window. */
	scale = 1.0 / (double)(left + right + 1);
	for (e = 0; e < length; e++)
		sums[e] = 0.0;
	for (at = -left; at <= right; at++) {
		row = at;
		if (mirror)
			row = software_mirror(at, rows);
		if (row < 0 || row >= rows)
			continue;
		for (e = 0; e < length; e++)
			sums[e] += (double)in[(size_t)row * (size_t)length + (size_t)e];
	}

	/* Each row, the window moved on by one. */
	for (at = 0; at < rows; at++) {
		for (e = 0; e < length; e++)
			out[(size_t)at * (size_t)length + (size_t)e] = (float)(sums[e] * scale);

		/* The row that enters the window, if there is one. */
		row = at + right + 1;
		if (mirror)
			row = software_mirror(at + right + 1, rows);
		add = NULL;
		if (row >= 0 && row < rows)
			add = in + (size_t)row * (size_t)length;

		/* The row that leaves it, if there is one. */
		row = at - left;
		if (mirror)
			row = software_mirror(at - left, rows);
		drop = NULL;
		if (row >= 0 && row < rows)
			drop = in + (size_t)row * (size_t)length;
		if (add != NULL) {
			for (e = 0; e < length; e++)
				sums[e] += (double)add[e];
		}
		if (drop != NULL) {
			for (e = 0; e < length; e++)
				sums[e] -= (double)drop[e];
		}
	}
}

/*
 * Lays a drop shadow under a group's pixels: their coverage blurred by the shadow's deviation, moved by its offset
 * (rounded to whole pixels) and filled with its color.  The coverage is blurred in a rectangle wider than the group's by
 * the offset and the blur's reach, so that the shadow moved in from outside it is whole.
 */
static int
software_drop_shadow(
	float *pixels,
	float *alpha,
	int width,
	int height,
	const struct css_filter *filter)
{
	float *shade;
	float color[3];
	float cover;
	float under;
	float total;
	float reach_x;
	float reach_y;
	int inside;
	int pad_x;
	int pad_y;
	int shade_width;
	int shade_height;
	int shift_x;
	int shift_y;
	int from_x;
	int from_y;
	int index;
	int error;
	int c;
	int x;
	int y;

	/* A shadow moved past the rectangle (or by a length that is not a number) shows none of it. */
	reach_x = fabsf(filter->dx);
	reach_y = fabsf(filter->dy);
	inside = 0;
	if (reach_x < (float)width && reach_y < (float)height)
		inside = 1;
	if (!inside)
		return 0;
	shift_x = (int)floorf(filter->dx + 0.5f);
	shift_y = (int)floorf(filter->dy + 0.5f);

	/* The coverage in the middle of a wider rectangle, blurred. */
	pad_x = (int)ceilf(3.0f * software_sigma(filter->blur)) + (shift_x < 0 ? -shift_x : shift_x);
	pad_y = (int)ceilf(3.0f * software_sigma(filter->blur)) + (shift_y < 0 ? -shift_y : shift_y);
	shade_width = width + 2 * pad_x;
	shade_height = height + 2 * pad_y;
	shade = calloc((size_t)shade_width * (size_t)shade_height, sizeof(float));
	if (shade == NULL)
		return ENOMEM;
	for (y = 0; y < height; y++)
		memcpy(shade + (size_t)(y + pad_y) * (size_t)shade_width + (size_t)pad_x, alpha + (size_t)y * (size_t)width, (size_t)width * sizeof(float));
	error = software_blur(shade, 1, shade_width, shade_height, software_sigma(filter->blur), 0);
	if (error != 0) {
		free(shade);
		return error;
	}

	/* Under each pixel, the shadow's color where the moved coverage reaches. */
	color[0] = (float)((filter->color >> 16) & 0xffU) / 255.0f;
	color[1] = (float)((filter->color >> 8) & 0xffU) / 255.0f;
	color[2] = (float)(filter->color & 0xffU) / 255.0f;
	cover = (float)(filter->color >> 24) / 255.0f;
	for (y = 0; y < height; y++) {
		for (x = 0; x < width; x++) {
			index = y * width + x;
			from_x = x - shift_x + pad_x;
			from_y = y - shift_y + pad_y;
			under = shade[(size_t)from_y * (size_t)shade_width + (size_t)from_x] * cover;
			if (under > 1.0f)
				under = 1.0f;
			if (under <= 0.0f)
				continue;
			under *= 1.0f - alpha[index];
			total = alpha[index] + under;
			if (total <= 0.0f)
				continue;
			for (c = 0; c < 3; c++)
				pixels[3 * index + c] = (pixels[3 * index + c] * alpha[index] + color[c] * under) / total;
			alpha[index] = total;
		}
	}
	free(shade);
	return 0;
}

/*
 * Applies a backdrop item's filter functions to the pixels drawn so far inside its rectangle: the filters read the
 * whole rectangle (within the bitmap), and only the part cut to the clip is changed.
 */
static int
software_backdrop(
	struct paint_bitmap *bitmap,
	const struct paint_item *item,
	layout_unit scroll_y,
	const struct paint_clip *clip)
{
	struct paint_clip whole;
	struct vec_rrect shape;
	float *pixels;
	float cover;
	float pixel_cover;
	uint32_t pixel;
	uint32_t alpha_byte;
	int first_x;
	int first_y;
	int width;
	int height;
	int read_x;
	int read_y;
	int read_width;
	int read_height;
	int index;
	int count;
	int error;
	int corner;
	int x;
	int y;

	/* The item's own shape, its edges snapped to pixels as a rectangle's are (a square one when it is not rounded). */
	shape.rect.left = floorf(layout_to_px(item->x) + 0.5f);
	shape.rect.top = floorf(software_units_to_px((int64_t)item->y - (int64_t)scroll_y) + 0.5f);
	shape.rect.right = floorf(software_units_to_px((int64_t)item->x + (int64_t)item->width) + 0.5f);
	shape.rect.bottom = floorf(software_units_to_px((int64_t)item->y - (int64_t)scroll_y + (int64_t)item->height) + 0.5f);
	for (corner = 0; corner < 4; corner++) {
		shape.radii[corner][0] = item->rounded ? layout_to_px(item->radius[corner][0]) : 0.0f;
		shape.radii[corner][1] = item->rounded ? layout_to_px(item->radius[corner][1]) : 0.0f;
	}

	/* The pixels it changes are cut to the clip; the filter reads the whole rectangle (what is drawn outside the clip is behind it too). */
	if (!software_region(bitmap, item, scroll_y, clip, &first_x, &first_y, &width, &height))
		return 0;
	memset(&whole, 0, sizeof(whole));
	whole.right = (float)bitmap->width;
	whole.bottom = (float)bitmap->height;
	if (!software_region(bitmap, item, scroll_y, &whole, &read_x, &read_y, &read_width, &read_height))
		return 0;

	/* The rectangle as floats in 0..1, three channels a pixel. */
	pixels = malloc((size_t)read_width * (size_t)read_height * 3U * sizeof(float));
	if (pixels == NULL)
		return ENOMEM;
	count = read_width * read_height;
	for (index = 0; index < count; index++) {
		pixel = bitmap->pixels[(size_t)(read_y + index / read_width) * (size_t)bitmap->width + (size_t)(read_x + index % read_width)];
		pixels[3 * index] = (float)((pixel >> 16) & 0xffU) / 255.0f;
		pixels[3 * index + 1] = (float)((pixel >> 8) & 0xffU) / 255.0f;
		pixels[3 * index + 2] = (float)(pixel & 0xffU) / 255.0f;
	}
	error = software_filter_colors(pixels, NULL, read_width, read_height, item->filters, item->filter_count, 0, 0.0f, 0.0f);
	if (error != 0) {
		free(pixels);
		return error;
	}

	/* Back into the bitmap, opaque: the filtered pixels over the unfiltered ones by the item's opacity. */
	cover = (float)(item->color >> 24) / 255.0f;
	for (y = 0; y < height; y++) {
		for (x = 0; x < width; x++) {
			float red;
			float green;
			float blue;

			index = (first_y - read_y + y) * read_width + (first_x - read_x + x);
			red = pixels[3 * index];
			green = pixels[3 * index + 1];
			blue = pixels[3 * index + 2];
			if (red < 0.0f)
				red = 0.0f;
			if (green < 0.0f)
				green = 0.0f;
			if (blue < 0.0f)
				blue = 0.0f;
			if (red > 1.0f)
				red = 1.0f;
			if (green > 1.0f)
				green = 1.0f;
			if (blue > 1.0f)
				blue = 1.0f;
			pixel = bitmap->pixels[(size_t)(first_y + y) * (size_t)bitmap->width + (size_t)(first_x + x)];
			pixel_cover = cover;
			if (item->rounded)
				pixel_cover *= vec_rrect_coverage(&shape, (float)(first_x + x), (float)(first_y + y));
			if (clip->round_count > 0)
				pixel_cover *= paint_clip_cover(clip, first_x + x, first_y + y);
			if (pixel_cover < 1.0f) {
				red = red * pixel_cover + (float)((pixel >> 16) & 0xffU) / 255.0f * (1.0f - pixel_cover);
				green = green * pixel_cover + (float)((pixel >> 8) & 0xffU) / 255.0f * (1.0f - pixel_cover);
				blue = blue * pixel_cover + (float)(pixel & 0xffU) / 255.0f * (1.0f - pixel_cover);
			}
			alpha_byte = pixel_cover >= 1.0f ? 255U : (uint32_t)(pixel_cover * 255.0f + 0.5f);
			pixel = (software_alpha(alpha_byte, pixel >> 24) << 24) |
			    ((uint32_t)(red * 255.0f + 0.5f) << 16) |
			    ((uint32_t)(green * 255.0f + 0.5f) << 8) |
			    (uint32_t)(blue * 255.0f + 0.5f);
			bitmap->pixels[(size_t)(first_y + y) * (size_t)bitmap->width + (size_t)(first_x + x)] = pixel;
		}
	}
	free(pixels);

	/* Succeeded: the region is filtered. */
	return 0;
}

/*
 * Gives each pixel's color (three floats, not premultiplied) and alpha of a rectangle of a group drawn over black and
 * over white (the bitmaps have no alpha): the alpha is how far white shows through.
 */
static void
software_group_split(
	const struct paint_bitmap *dark,
	const struct paint_bitmap *light,
	int first_x,
	int first_y,
	int width,
	int height,
	float *pixels,
	float *alpha)
{
	float over;
	uint32_t black;
	uint32_t white;
	uint32_t base;
	uint32_t shift;
	size_t at;
	int index;
	int y;

	for (index = 0; index < width * height; index++) {
		at = (size_t)(first_y + index / width) * (size_t)dark->width + (size_t)(first_x + index % width);
		black = dark->pixels[at];
		white = light->pixels[at];
		over = 0.0f;
		for (shift = 0; shift <= 16U; shift += 8U)
			over += (float)((white >> shift) & 0xffU) - (float)((black >> shift) & 0xffU);
		alpha[index] = 1.0f - over / (3.0f * 255.0f);
		if (alpha[index] < 0.0f)
			alpha[index] = 0.0f;
		for (y = 0; y < 3; y++) {
			base = (black >> (16U - 8U * (uint32_t)y)) & 0xffU;
			pixels[3 * index + y] = alpha[index] > 0.0f ? (float)base / 255.0f / alpha[index] : 0.0f;
			if (pixels[3 * index + y] > 1.0f)
				pixels[3 * index + y] = 1.0f;
		}
	}
}

/*
 * Reports whether a group is only blurred and holds only runs of glyphs in one color (not an image's), and gives the
 * color.  Such a group's color is that one wherever it covers a pixel, so only its coverage needs drawing (once) and
 * blurring.
 */
static int
software_group_single(
	const struct paint_list *list,
	size_t start,
	size_t end,
	uint32_t *color)
{
	const struct paint_item *group;
	const struct paint_item *item;
	size_t index;

	group = wb_vector_at(&list->items, start);
	if (group->transformed || group->filter_count != 1 || group->filters[0].kind != CSS_FILTER_BLUR)
		return 0;
	for (index = start + 1; index < end; index++) {
		item = wb_vector_at(&list->items, index);
		if (item->kind != PAINT_TEXT || item->image != NULL || item->colored)
			return 0;
		if (index == start + 1)
			*color = item->color;
		else if (((item->color ^ *color) & 0x00ffffffU) != 0)
			return 0;
	}
	return end > start + 1;
}

/* Finds the end of the run of mask items that follows a group's PAINT_GROUP (start). */
static size_t
software_mask_end(
	const struct paint_list *list,
	size_t start,
	size_t end)
{
	const struct paint_item *item;
	size_t index;

	for (index = start + 1; index < end; index++) {
		item = wb_vector_at(&list->items, index);
		if (!item->masking)
			break;
	}
	return index;
}

/*
 * Paints the pictures of a group's mask that are painted over it onto the group's colors (a width by a height pixels):
 * where they cover a pixel, its color is theirs by their alpha.  The group's alpha stays as it is.
 */
static int
software_group_front(
	const struct paint_list *fronts,
	struct text_system *text,
	const struct paint_scroll *scroll,
	struct paint_video_state *video,
	int width,
	int height,
	float *colors)
{
	struct paint_bitmap dark;
	struct paint_bitmap light;
	float *pixels;
	float *share;
	size_t count;
	size_t index;
	size_t at;
	int channel;
	int error;

	/* A group with nothing painted over it is left as it is. */
	if (fronts->items.count == 0)
		return 0;

	/* The pictures drawn over black and over white, and the color and alpha that come of it. */
	error = paint_bitmap_create(&dark, width, height);
	if (error != 0)
		return error;
	error = paint_bitmap_create(&light, width, height);
	if (error != 0) {
		paint_bitmap_release(&dark);
		return error;
	}
	count = (size_t)width * (size_t)height;
	pixels = malloc(count * 3U * sizeof(float));
	share = malloc(count * sizeof(float));
	if (pixels == NULL || share == NULL)
		error = ENOMEM;
	if (error == 0) {
		for (index = 0; index < count; index++)
			light.pixels[index] = 0x00ffffffU;
		error = software_items(fronts, text, 0, fronts->items.count, scroll, &dark, video, NULL, NULL);
	}
	if (error == 0)
		error = software_items(fronts, text, 0, fronts->items.count, scroll, &light, video, NULL, NULL);

	/* Each pixel's color: theirs by their alpha, the group's by the rest. */
	if (error == 0) {
		software_group_split(&dark, &light, 0, 0, width, height, pixels, share);
		for (index = 0; index < count; index++) {
			for (channel = 0; channel < 3; channel++) {
				at = 3U * index + (size_t)channel;
				colors[at] = pixels[at] * share[index] + colors[at] * (1.0f - share[index]);
			}
		}
	}

	/* The drawings go. */
	free(pixels);
	free(share);
	paint_bitmap_release(&dark);
	paint_bitmap_release(&light);
	return error;
}

/*
 * Covers a group's alpha (a width by a height pixels) by its mask: the mask's items are drawn in white over black
 * (their alpha is how much shows), and each pixel's alpha is multiplied by how white it is.  A mask of no items shows
 * nothing.  A mask whose items are marked as layers has each layer drawn apart, from the bottom one, and joined onto
 * those under it by its operator; a layer of luminance keeps its colors, and covers by how bright they are.
 */
static int
software_group_mask(
	const struct paint_list *masks,
	struct text_system *text,
	const struct paint_scroll *scroll,
	struct paint_video_state *video,
	int width,
	int height,
	float *alpha)
{
	struct paint_bitmap cover;
	const struct paint_item *item;
	float *joined;
	float layer;
	uint32_t pixel;
	size_t first;
	size_t next;
	int composite;
	int luminance;
	int index;
	int error;

	/* The picture the mask is drawn on. */
	error = paint_bitmap_create(&cover, width, height);
	if (error != 0)
		return error;

	/* Finds the mark of the bottom layer (none: the items are the mask as they are). */
	for (first = 0; first < masks->items.count; first++) {
		item = wb_vector_at(&masks->items, first);
		if (item->mask_layer != 0)
			break;
	}

	/* A mask of no layers marked is drawn whole. */
	if (first == masks->items.count) {
		for (index = 0; index < width * height; index++)
			cover.pixels[index] = 0xff000000U;
		error = software_items(masks, text, 0, masks->items.count, scroll, &cover, video, NULL, NULL);
		if (error == 0) {
			for (index = 0; index < width * height; index++)
				alpha[index] *= (float)((cover.pixels[index] >> 16) & 0xffU) / 255.0f;
		}
		paint_bitmap_release(&cover);
		return error;
	}

	/* How much the layers joined so far show of each pixel: nothing before the bottom one. */
	joined = calloc((size_t)width * (size_t)height, sizeof(*joined));
	if (joined == NULL) {
		paint_bitmap_release(&cover);
		return ENOMEM;
	}

	/* Each layer from its mark: its items, up to the next mark, drawn over black and joined onto those before. */
	error = 0;
	while (first < masks->items.count && error == 0) {
		item = wb_vector_at(&masks->items, first);
		composite = item->mask_layer - 1;
		luminance = item->mask_luminance;
		for (next = first + 1; next < masks->items.count; next++) {
			item = wb_vector_at(&masks->items, next);
			if (item->mask_layer != 0)
				break;
		}
		for (index = 0; index < width * height; index++)
			cover.pixels[index] = 0xff000000U;
		error = software_items(masks, text, first + 1, next, scroll, &cover, video, NULL, NULL);

		/* A layer of alpha is white over black, so any channel is its coverage; one of luminance has colors. */
		for (index = 0; error == 0 && index < width * height; index++) {
			pixel = cover.pixels[index];
			layer = (float)((pixel >> 16) & 0xffU);
			if (luminance)
				layer = 0.2125f * layer + 0.7154f * (float)((pixel >> 8) & 0xffU) + 0.0721f * (float)(pixel & 0xffU);
			joined[index] = software_mask_join(composite, layer / 255.0f, joined[index]);
		}
		first = next;
	}

	/* The group shows what the layers joined show. */
	if (error == 0) {
		for (index = 0; index < width * height; index++)
			alpha[index] *= joined[index];
	}
	free(joined);
	paint_bitmap_release(&cover);
	return error;
}

/*
 * Multiplies cover (width by height pixels, from left, top of the target) by how much a masked group's mask covers each
 * pixel: the group's mask items, the ones up to mask_end, drawn as software_group_colors draws them, moved so that left,
 * top is the origin.
 */
static int
software_mask_cover(
	const struct paint_list *list,
	struct text_system *text,
	size_t start,
	size_t mask_end,
	const struct paint_scroll *scroll,
	const struct paint_video_state *video,
	int left,
	int top,
	int width,
	int height,
	float *cover)
{
	struct paint_video_state inner;
	struct paint_scroll moved;
	struct paint_list masks;
	struct paint_item item;
	layout_unit shift_x;
	size_t index;
	int error;

	/* The mask's items, moved; a picture painted over the group's colors is not part of a mask drawn so. */
	memset(&masks, 0, sizeof(masks));
	wb_vector_init(&masks.items, sizeof(struct paint_item));
	masks.budget = list->budget;
	shift_x = layout_from_px((float)left);
	error = 0;
	for (index = start + 1U; index < mask_end && error == 0; index++) {
		item = *(const struct paint_item *)wb_vector_at(&list->items, index);
		item.x -= shift_x;
		if (item.kind == PAINT_GROUP)
			item.map_x -= shift_x;
		item.masking = 0;
		item.color |= 0x00ffffffU;
		error = wb_vector_push(&masks.items, &item);
	}

	/* Drawn and read as the group's own mask is. */
	moved = *scroll;
	moved.scroll_y += layout_from_px((float)top);
	memset(&inner, 0, sizeof(inner));
	if (video != NULL) {
		inner.picture = video->picture;
		inner.picture_context = video->picture_context;
	}
	if (error == 0)
		error = software_group_mask(&masks, text, &moved, &inner, width, height, cover);
	wb_vector_release(&masks.items);

	/* Succeeded or failed: the error met. */
	return error;
}

/*
 * Joins the coverage of a mask's layer onto that of the layers under it (under), by the layer's operator (enum
 * css_mask_composite).  https://drafts.csswg.org/css-masking-1/#the-mask-composite
 */
static float
software_mask_join(
	int composite,
	float layer,
	float under)
{
	/* The operators but add. */
	switch (composite) {
	case CSS_MASK_SUBTRACT:
		/* The layer where those under it do not show. */
		return layer * (1.0f - under);
	case CSS_MASK_INTERSECT:
		/* Where both show. */
		return layer * under;
	case CSS_MASK_EXCLUDE:
		/* Where one of them shows and the other does not. */
		return layer * (1.0f - under) + under * (1.0f - layer);
	default:
		break;
	}

	/* The layer over those under it (add). */
	return layer + under - layer * under;
}

/*
 * Makes a frame's budget for a list drawn in a window of width by height
 * pixels, and decides, in list order, which url() programs the CPU runs.
 * gpu_draws (or NULL for the CPU renderer) says which groups the GPU draws
 * itself: those are decided when a frame finds them drawn on the CPU
 * (paint_budget_decide).  A group's programs run when, at every scroll
 * position it is seen at, what the programs run so far and they cost there
 * stays within the budget; the scroll itself is not asked, so every one
 * gives the same answers.  Returns 0 or ENOMEM (the budget then runs no
 * program); either way paint_budget_release lets go of it.
 */
int
paint_budget_open(
	struct paint_budget *budget,
	const struct paint_list *list,
	int width,
	int height,
	paint_budget_gpu gpu_draws,
	void *context)
{
	struct software_budget_group *record;
	size_t index;
	int error;

	/* Nothing counted yet; a list with no url() program costs nothing. */
	memset(budget, 0, sizeof(*budget));
	wb_vector_init(&budget->groups, sizeof(struct software_budget_group));
	error = software_budget_collect(budget, list, width, gpu_draws, context);
	if (error == 0 && budget->groups.count != 0U)
		error = software_budget_bands(budget, height);
	if (error == 0 && budget->groups.count != 0U)
		error = software_budget_table(budget);
	if (error != 0) {
		budget->failed = 1;
		return error;
	}

	/* The groups the CPU draws, in list order. */
	for (index = 0U; index < budget->groups.count; index++) {
		record = wb_vector_at(&budget->groups, index);
		if (record->cpu)
			software_budget_admit(budget, record);
	}

	/* Succeeded: the frame's budget. */
	return 0;
}

/*
 * Decides in the list's budget, in list order, the url() programs of the
 * groups from index from up to index to that are not decided yet, which a
 * frame finds drawn on the CPU after all.
 */
void
paint_budget_decide(
	const struct paint_list *list,
	size_t from,
	size_t to)
{
	const struct paint_item *item;
	struct software_budget_group *record;
	size_t index;

	/* A budget that runs no program has nothing to decide. */
	if (list->budget == NULL || list->budget->failed)
		return;
	if (to > list->items.count)
		to = list->items.count;

	/* Each group of the range with a program. */
	for (index = from; index < to; index++) {
		item = wb_vector_at(&list->items, index);
		if (item->kind != PAINT_GROUP)
			continue;
		record = software_budget_find(list->budget, item->filters);
		if (record != NULL)
			software_budget_admit(list->budget, record);
	}
}

/* Reports whether a frame's budget left a group's url() programs out. */
int
paint_budget_refused(
	const struct paint_budget *budget,
	const struct paint_item *group)
{
	const struct software_budget_group *record;
	int programmed;

	if (budget == NULL)
		return 0;

	/* A budget that could not be made runs no program. */
	if (budget->failed) {
		programmed = paint_filters_programmed(group->filters, group->filter_count);
		return programmed;
	}
	record = software_budget_find(budget, group->filters);
	return record != NULL && record->state == SOFTWARE_BUDGET_REFUSED;
}

/* Lets go of what a frame's budget holds; one let go of already, or never made, is let be. */
void
paint_budget_release(
	struct paint_budget *budget)
{
	wb_vector_release(&budget->groups);
	free(budget->table);
	free(budget->loads);
	memset(budget, 0, sizeof(*budget));
}

/*
 * Records in a budget each group of a list with a url() program, in list
 * order, and whether the CPU draws it: every group when there is no GPU, one
 * the GPU cannot draw, and every group inside one the CPU draws.  A group in
 * a turned one is seen where the outermost turned group is.
 */
static int
software_budget_collect(
	struct paint_budget *budget,
	const struct paint_list *list,
	int width,
	paint_budget_gpu gpu_draws,
	void *context)
{
	struct software_budget_group record;
	const struct paint_item *item;
	const struct paint_item *turned;
	size_t index;
	size_t depth;
	size_t cpu_depth;
	size_t turned_depth;
	int programmed;
	int draws;
	int cpu;
	int error;

	/* A list with no url() program records nothing. */
	programmed = 0;
	for (index = 0U; index < list->items.count && !programmed; index++) {
		item = wb_vector_at(&list->items, index);
		if (item->kind == PAINT_GROUP)
			programmed = paint_filters_programmed(item->filters, item->filter_count);
	}
	if (!programmed)
		return 0;

	/* Each group, with the depths of the groups that make what is in them the CPU's or turned (0: none). */
	depth = 0U;
	cpu_depth = 0U;
	turned_depth = 0U;
	turned = NULL;
	for (index = 0U; index < list->items.count; index++) {
		item = wb_vector_at(&list->items, index);
		if (item->kind == PAINT_GROUP_END) {
			if (depth == 0U)
				continue;
			if (cpu_depth == depth)
				cpu_depth = 0U;
			if (turned_depth == depth)
				turned_depth = 0U;
			depth--;
			continue;
		}
		if (item->kind != PAINT_GROUP)
			continue;
		depth++;
		if (item->masking)
			continue;
		draws = paint_group_draws(item);
		if (!draws)
			continue;

		/* The CPU draws it when a group around it is the CPU's, or the GPU does not draw it itself. */
		cpu = cpu_depth != 0U;
		if (!cpu) {
			cpu = gpu_draws == NULL || !gpu_draws(context, item);
			if (cpu)
				cpu_depth = depth;
		}
		if (item->transformed && turned_depth == 0U) {
			turned_depth = depth;
			turned = item;
		}
		programmed = paint_filters_programmed(item->filters, item->filter_count);
		if (!programmed)
			continue;

		/* One with a program is recorded. */
		software_budget_record(&record, item, turned_depth != 0U ? turned : NULL, width);
		record.cpu = cpu;
		error = wb_vector_push(&budget->groups, &record);
		if (error != 0)
			return error;
	}

	return 0;
}

/*
 * Measures a group's rows and columns for the budget, in a window width
 * pixels wide: its rectangle grown by its filters and cut to the box its
 * programs compute on, seen where the outermost turned group around it (or
 * it itself, turned; NULL: none) is mapped to.
 */
static void
software_budget_record(
	struct software_budget_group *record,
	const struct paint_item *group,
	const struct paint_item *turned,
	int width)
{
	int64_t left;
	int64_t top;
	int64_t right;
	int64_t bottom;
	int64_t origin_x;
	int64_t origin_y;
	int64_t columns;
	int box[4];
	int joined[4];
	int grow_left;
	int grow_top;
	int grow_right;
	int grow_bottom;
	int bounded;
	int cut;
	int index;

	memset(record, 0, sizeof(*record));
	record->filters = group->filters;
	record->x = group->x;
	record->y = group->y;
	record->pinned = group->pin != 0U || (turned != NULL && turned->pin != 0U);

	/* What the programs cost a pixel, and the box they compute on, from the group's origin. */
	bounded = 1;
	cut = 0;
	memset(joined, 0, sizeof(joined));
	for (index = 0; index < group->filter_count; index++) {
		if (group->filters[index].program == NULL)
			continue;
		record->weight += svg_filter_program_weight(group->filters[index].program);
		if (!software_program_box(group->filters[index].program, box)) {
			bounded = 0;
			continue;
		}
		if (!cut) {
			memcpy(joined, box, sizeof(joined));
			cut = 1;
			continue;
		}
		if (box[0] < joined[0])
			joined[0] = box[0];
		if (box[1] < joined[1])
			joined[1] = box[1];
		if (box[2] > joined[2])
			joined[2] = box[2];
		if (box[3] > joined[3])
			joined[3] = box[3];
	}
	if (record->weight > SOFTWARE_BUDGET_SIDE_MAX)
		record->weight = SOFTWARE_BUDGET_SIDE_MAX;

	/* The rectangle its filters spread it over, cut to the programs' box. */
	software_filter_outset(group->filters, group->filter_count, 1, &grow_left, &grow_top, &grow_right, &grow_bottom);
	left = (int64_t)group->x - (int64_t)grow_left * LAYOUT_UNIT;
	top = (int64_t)group->y - (int64_t)grow_top * LAYOUT_UNIT;
	right = (int64_t)group->x + (int64_t)group->width + (int64_t)grow_right * LAYOUT_UNIT;
	bottom = (int64_t)group->y + (int64_t)group->height + (int64_t)grow_bottom * LAYOUT_UNIT;
	if (bounded && cut) {
		origin_x = (int64_t)group->x + (int64_t)group->filter_x;
		origin_y = (int64_t)group->y + (int64_t)group->filter_y;
		if (origin_x + (int64_t)joined[0] * LAYOUT_UNIT > left)
			left = origin_x + (int64_t)joined[0] * LAYOUT_UNIT;
		if (origin_y + (int64_t)joined[1] * LAYOUT_UNIT > top)
			top = origin_y + (int64_t)joined[1] * LAYOUT_UNIT;
		if (origin_x + (int64_t)joined[2] * LAYOUT_UNIT < right)
			right = origin_x + (int64_t)joined[2] * LAYOUT_UNIT;
		if (origin_y + (int64_t)joined[3] * LAYOUT_UNIT < bottom)
			bottom = origin_y + (int64_t)joined[3] * LAYOUT_UNIT;
	}

	/* One cut to nothing costs nothing. */
	if (right <= left || bottom <= top)
		return;

	/* No wider than the window and what its filters take from past its sides (a sideways scroll is not asked). */
	columns = (right - left + LAYOUT_UNIT - 1) / LAYOUT_UNIT;
	if (columns > (int64_t)width + grow_left + grow_right)
		columns = (int64_t)width + grow_left + grow_right;
	if (columns > SOFTWARE_BUDGET_SIDE_MAX)
		columns = SOFTWARE_BUDGET_SIDE_MAX;
	record->width = (uint64_t)columns;

	/* The rows: a window reads below itself by how far the filters spread up, and above by how far they spread down. */
	record->before = (int64_t)grow_top * LAYOUT_UNIT;
	record->after = (int64_t)grow_bottom * LAYOUT_UNIT;
	record->tall = bottom - top;
	record->top = top;
	record->bottom = bottom;
	if (turned == group)
		software_budget_turned(record, turned, left, top, right, bottom);
	else if (turned != NULL) {
		software_filter_outset(turned->filters, turned->filter_count, 1, &grow_left, &grow_top, &grow_right, &grow_bottom);
		software_budget_turned(record, turned,
		    (int64_t)turned->x - (int64_t)grow_left * LAYOUT_UNIT, (int64_t)turned->y - (int64_t)grow_top * LAYOUT_UNIT,
		    (int64_t)turned->x + (int64_t)turned->width + (int64_t)grow_right * LAYOUT_UNIT,
		    (int64_t)turned->y + (int64_t)turned->height + (int64_t)grow_bottom * LAYOUT_UNIT);
	}
}

/* Sets the rows a record is seen in to those a turned group's map takes a rectangle of it to. */
static void
software_budget_turned(
	struct software_budget_group *record,
	const struct paint_item *turned,
	int64_t left,
	int64_t top,
	int64_t right,
	int64_t bottom)
{
	double from_x;
	double from_y;
	double to;
	double weight;
	double highest;
	double lowest;
	int divides;
	int corner;

	/* Each corner's row after the map: y' = b x + d y about the map's point. */
	highest = 0.0;
	lowest = 0.0;
	divides = paint_map_divides(turned->map);
	for (corner = 0; corner < 4; corner++) {
		from_x = (double)((corner & 1) != 0 ? right : left) - (double)turned->map_x;
		from_y = (double)((corner & 2) != 0 ? bottom : top) - (double)turned->map_y;
		to = (double)turned->map[1] * from_x + (double)turned->map[3] * from_y;

		/* In perspective, over the corner's w, one behind the viewer held at the nearest depth drawn. */
		if (divides) {
			weight = 1.0 + (double)turned->map[6] * from_x + (double)turned->map[7] * from_y;
			if (weight < (double)LAYOUT_MAP_NEAR)
				weight = (double)LAYOUT_MAP_NEAR;
			to = (to + (double)turned->map[5]) / weight;
		}
		if (corner == 0 || to < highest)
			highest = to;
		if (corner == 0 || to > lowest)
			lowest = to;
	}

	/* Kept within what a page may reach (one that is not a number is at the map's point). */
	if (!(highest > -SOFTWARE_BUDGET_REACH_MAX))
		highest = highest < 0.0 ? -SOFTWARE_BUDGET_REACH_MAX : 0.0;
	if (!(highest < SOFTWARE_BUDGET_REACH_MAX))
		highest = SOFTWARE_BUDGET_REACH_MAX;
	if (!(lowest < SOFTWARE_BUDGET_REACH_MAX))
		lowest = lowest > 0.0 ? SOFTWARE_BUDGET_REACH_MAX : 0.0;
	if (!(lowest > -SOFTWARE_BUDGET_REACH_MAX))
		lowest = -SOFTWARE_BUDGET_REACH_MAX;
	record->top = (int64_t)turned->map_y + (int64_t)floor(highest);
	record->bottom = (int64_t)turned->map_y + (int64_t)ceil(lowest);
}

/*
 * Lays out a budget's bands over the scroll positions of a window height
 * pixels high at which its groups are seen, from the topmost group rather
 * than the page's top, so that groups moved together count the same.
 */
static int
software_budget_bands(
	struct paint_budget *budget,
	int height)
{
	const struct software_budget_group *record;
	int64_t lowest;
	int64_t span;
	size_t index;
	int any;

	/* The rows the groups that move with the page stand in. */
	any = 0;
	lowest = 0;
	for (index = 0U; index < budget->groups.count; index++) {
		record = wb_vector_at(&budget->groups, index);
		if (record->pinned || record->width == 0U || record->bottom <= record->top)
			continue;
		if (!any || record->top < budget->first)
			budget->first = record->top;
		if (!any || record->bottom > lowest)
			lowest = record->bottom;
		any = 1;
	}

	/* The window's bottom edge is within [first, lowest + window) wherever one of them is seen. */
	budget->window = (int64_t)(height > 0 ? height : 1) * LAYOUT_UNIT;
	budget->band = budget->window / SOFTWARE_BUDGET_BAND_DIVISOR;
	if (budget->band < (int64_t)SOFTWARE_BUDGET_BAND_LEAST * LAYOUT_UNIT)
		budget->band = (int64_t)SOFTWARE_BUDGET_BAND_LEAST * LAYOUT_UNIT;
	span = any ? lowest + budget->window - budget->first : 0;
	if (span / budget->band >= SOFTWARE_BUDGET_BANDS_MAX)
		budget->band = span / SOFTWARE_BUDGET_BANDS_MAX + 1;
	budget->bands = (size_t)(span / budget->band) + 1U;

	/* Nothing is admitted in any of them yet. */
	budget->loads = calloc(budget->bands, sizeof(*budget->loads));
	if (budget->loads == NULL)
		return ENOMEM;
	return 0;
}

/* Makes the table that finds a budget's records by their filters: open addressing, twice as many slots as records at least. */
static int
software_budget_table(
	struct paint_budget *budget)
{
	const struct software_budget_group *record;
	size_t size;
	size_t index;
	size_t slot;

	size = 2U;
	while (size < 2U * budget->groups.count)
		size *= 2U;
	budget->table = calloc(size, sizeof(*budget->table));
	if (budget->table == NULL)
		return ENOMEM;
	budget->table_size = size;

	/* Each record at the first free slot from its filters' own, as its number plus one (the first of two alike is found). */
	for (index = 0U; index < budget->groups.count; index++) {
		record = wb_vector_at(&budget->groups, index);
		slot = software_budget_slot(budget, record->filters);
		while (budget->table[slot] != 0U)
			slot = (slot + 1U) & (size - 1U);
		budget->table[slot] = (uint32_t)index + 1U;
	}

	return 0;
}

/* The slot a filter list's record is first looked for in. */
static size_t
software_budget_slot(
	const struct paint_budget *budget,
	const struct css_filter *filters)
{
	uint64_t mixed;

	/* The address's bits spread over the upper half (a multiplication by the golden ratio). */
	mixed = (uint64_t)(uintptr_t)filters * 0x9e3779b97f4a7c15ULL;
	return (size_t)(mixed >> 32) & (budget->table_size - 1U);
}

/* Finds a budget's record of a filter list, or NULL. */
static struct software_budget_group *
software_budget_find(
	const struct paint_budget *budget,
	const struct css_filter *filters)
{
	struct software_budget_group *record;
	size_t slot;

	if (budget->table == NULL)
		return NULL;
	slot = software_budget_slot(budget, filters);
	while (budget->table[slot] != 0U) {
		record = wb_vector_at(&budget->groups, budget->table[slot] - 1U);
		if (record->filters == filters)
			return record;
		slot = (slot + 1U) & (budget->table_size - 1U);
	}
	return NULL;
}

/* What a group costs at the scroll positions of one band: its programs' weight on the pixels of it seen or read there. */
static uint64_t
software_budget_cost(
	const struct paint_budget *budget,
	const struct software_budget_group *record,
	size_t band)
{
	int64_t edge;
	int64_t low;
	int64_t high;
	int64_t seen;
	uint64_t rows;
	uint64_t pixels;

	/* A box that stays with the window is seen whole, or a window of it, at every one. */
	seen = budget->window + budget->band + record->before + record->after;
	if (!record->pinned) {
		/* The window's bottom edge is in [edge, edge + band): the rows from a window above it to past it. */
		edge = budget->first + (int64_t)band * budget->band;
		low = edge - budget->window - record->after;
		if (record->top > low)
			low = record->top;
		high = edge + budget->band + record->before;
		if (record->bottom < high)
			high = record->bottom;
		seen = high - low;
	}
	if (seen > record->tall)
		seen = record->tall;
	if (seen <= 0 || record->width == 0U)
		return 0U;

	/* The pixels, no fewer than the least, weighed. */
	rows = (uint64_t)((seen + LAYOUT_UNIT - 1) / LAYOUT_UNIT);
	if (rows > SOFTWARE_BUDGET_SIDE_MAX)
		rows = SOFTWARE_BUDGET_SIDE_MAX;
	pixels = record->width * rows;
	if (pixels < SOFTWARE_PROGRAM_PIXELS_LEAST)
		pixels = SOFTWARE_PROGRAM_PIXELS_LEAST;
	return pixels * record->weight;
}

/*
 * Decides a group not decided yet: its programs run when every band it is
 * seen in has room for what they cost there, which is then taken.  One left
 * out is counted and goes into the answers.
 */
static void
software_budget_admit(
	struct paint_budget *budget,
	struct software_budget_group *record)
{
	uint64_t cost;
	uint64_t answers;
	int64_t first;
	int64_t last;
	int64_t band;

	/* The first answer stands. */
	if (record->state != SOFTWARE_BUDGET_UNDECIDED)
		return;

	/* The bands whose windows meet it: a box that stays with the window is in all of them. */
	first = 0;
	last = (int64_t)budget->bands - 1;
	if (!record->pinned) {
		first = (record->top - budget->first) / budget->band;
		last = (record->bottom + budget->window - budget->first - 1) / budget->band;
		if (first < 0)
			first = 0;
		if (last > (int64_t)budget->bands - 1)
			last = (int64_t)budget->bands - 1;
	}

	/* Left out when any of them has no room. */
	for (band = first; band <= last; band++) {
		cost = software_budget_cost(budget, record, (size_t)band);
		if (cost <= SOFTWARE_BUDGET_MAX && budget->loads[band] <= SOFTWARE_BUDGET_MAX - cost)
			continue;
		record->state = SOFTWARE_BUDGET_REFUSED;
		budget->refused++;

		/* Where it is goes into the answers (FNV-1a), which are never 0 once something is left out. */
		answers = budget->answers != 0U ? budget->answers : 0xcbf29ce484222325ULL;
		answers = (answers ^ (uint64_t)(uint32_t)record->x) * 0x100000001b3ULL;
		answers = (answers ^ (uint64_t)(uint32_t)record->y) * 0x100000001b3ULL;
		budget->answers = answers != 0U ? answers : 1U;
		return;
	}

	/* Room in all of them: it runs, and takes it. */
	for (band = first; band <= last; band++)
		budget->loads[band] += software_budget_cost(budget, record, (size_t)band);
	record->state = SOFTWARE_BUDGET_RUNS;
}

/*
 * Finds where a group drawn apart goes and what it takes, its url() programs
 * run or left out as the list's budget says.  Returns 0 for a group that
 * reaches nothing.
 */
static int
software_group_place(
	const struct paint_list *list,
	const struct paint_item *group,
	const struct paint_scroll *scroll,
	const struct paint_bitmap *bitmap,
	const struct paint_clip *clip,
	struct software_place *place)
{
	int refused;
	int found;

	refused = paint_budget_refused(list->budget, group);
	found = software_place_at(group, scroll, bitmap, clip, !refused, place);
	return found;
}

/*
 * Places a group drawn apart over a bitmap inside a clip, its url() programs run (run) or not: the result's pixels it
 * reaches and the part drawn apart its filters take pixels from.  Returns 0 for a group that reaches nothing.
 */
static int
software_place_at(
	const struct paint_item *group,
	const struct paint_scroll *scroll,
	const struct paint_bitmap *bitmap,
	const struct paint_clip *clip,
	int run,
	struct software_place *place)
{
	struct paint_item grown;
	layout_unit group_scroll;
	int source_x;
	int source_y;
	int source_right;
	int source_bottom;
	int left;
	int top;
	int right;
	int bottom;
	int turned;
	int found;

	memset(place, 0, sizeof(*place));
	place->run = run;

	/* A group that turns what it holds, unless it is too large to draw apart turned. */
	if (group->transformed) {
		turned = software_place_turned(group, scroll, bitmap, clip, run, place);
		if (turned != 2)
			return turned;
		memset(place, 0, sizeof(*place));
		place->run = run;
	}

	/* The rectangle the filters spread the group's pixels over, and the part of it in the result. */
	grown = *group;
	group_scroll = paint_item_scroll(scroll, group);
	software_filter_outset(group->filters, group->filter_count, run, &left, &top, &right, &bottom);
	grown.x -= layout_from_px((float)left);
	grown.y -= layout_from_px((float)top);
	grown.width += layout_from_px((float)(left + right));
	grown.height += layout_from_px((float)(top + bottom));
	found = software_region_touched(bitmap, &grown, group_scroll, clip, &place->first_x, &place->first_y, &place->width, &place->height);
	if (!found)
		return 0;

	/*
	 * The part drawn apart: the result's as wide again as the filters take pixels from (a side by how far they spread
	 * toward the other, as a drop shadow comes from away from its offset), cut to the rectangle only.  One too large
	 * to draw is the result's.
	 */
	source_x = software_floor_int(layout_to_px(grown.x));
	source_y = software_floor_int(software_units_to_px((int64_t)grown.y - (int64_t)group_scroll));
	source_right = software_ceil_int(software_units_to_px((int64_t)grown.x + (int64_t)grown.width));
	source_bottom = software_ceil_int(software_units_to_px((int64_t)grown.y - (int64_t)group_scroll + (int64_t)grown.height));
	if (source_x < place->first_x - right)
		source_x = place->first_x - right;
	if (source_y < place->first_y - bottom)
		source_y = place->first_y - bottom;
	if (source_right > place->first_x + place->width + left)
		source_right = place->first_x + place->width + left;
	if (source_bottom > place->first_y + place->height + top)
		source_bottom = place->first_y + place->height + top;
	if (source_x > place->first_x || source_y > place->first_y || source_right < place->first_x + place->width ||
	    source_bottom < place->first_y + place->height ||
	    (double)(source_right - source_x) * (double)(source_bottom - source_y) > 4096.0 * 4096.0) {
		source_x = place->first_x;
		source_y = place->first_y;
		source_right = place->first_x + place->width;
		source_bottom = place->first_y + place->height;
	}
	place->source_x = source_x;
	place->source_y = source_y;
	place->source_width = source_right - source_x;
	place->source_height = source_bottom - source_y;
	return 1;
}

/*
 * Places a turned group as software_place_at does: the bounds its map draws it in and the part of its rectangle that
 * maps there.  Returns 0 for one that reaches nothing, 1 for one placed and 2 for one too large to draw turned.
 */
static int
software_place_turned(
	const struct paint_item *group,
	const struct paint_scroll *scroll,
	const struct paint_bitmap *bitmap,
	const struct paint_clip *clip,
	int run,
	struct software_place *place)
{
	layout_unit group_scroll;
	float map[8];
	float inverse[9];
	float cut[4];
	float mapped[4];
	float map_a;
	float map_b;
	float map_c;
	float map_d;
	float origin_x;
	float origin_y;
	float determinant;
	float corner_x[4];
	float corner_y[4];
	float rect_left;
	float rect_top;
	float rect_right;
	float rect_bottom;
	float left;
	float top;
	float right;
	float bottom;
	float mapped_x;
	float mapped_y;
	int bounds_x;
	int bounds_y;
	int bounds_right;
	int bounds_bottom;
	int grow_left;
	int grow_top;
	int grow_right;
	int grow_bottom;
	int divides;
	int found;
	int k;

	/* The map: x' = a x + c y, y' = b x + d y about the origin, in the target's pixels (and a division in perspective). */
	group_scroll = paint_item_scroll(scroll, group);
	paint_map_pixels(group, map);
	divides = paint_map_divides(map);
	map_a = map[0];
	map_b = map[1];
	map_c = map[2];
	map_d = map[3];
	origin_x = layout_to_px(group->map_x);
	origin_y = layout_to_px(group->map_y - group_scroll);
	determinant = map_a * map_d - map_b * map_c;
	if (divides) {
		found = paint_map_inverse(map, inverse);
		if (!found)
			return 0;
	} else if (fabsf(determinant) < 1e-6f) {
		return 0;
	}

	/* The group's rectangle, and the bounds of where it is drawn, cut to the clip and the target. */
	rect_left = layout_to_px(group->x);
	rect_top = software_units_to_px((int64_t)group->y - (int64_t)group_scroll);
	rect_right = software_units_to_px((int64_t)group->x + (int64_t)group->width);
	rect_bottom = software_units_to_px((int64_t)group->y - (int64_t)group_scroll + (int64_t)group->height);

	/* The filters spread the pixels past the rectangle: it grows by how far, before it is mapped. */
	software_filter_outset(group->filters, group->filter_count, run, &grow_left, &grow_top, &grow_right, &grow_bottom);
	rect_left -= (float)grow_left;
	rect_top -= (float)grow_top;
	rect_right += (float)grow_right;
	rect_bottom += (float)grow_bottom;
	corner_x[0] = rect_left;
	corner_y[0] = rect_top;
	corner_x[1] = rect_right;
	corner_y[1] = rect_top;
	corner_x[2] = rect_left;
	corner_y[2] = rect_bottom;
	corner_x[3] = rect_right;
	corner_y[3] = rect_bottom;
	if (divides) {
		/* In perspective, the rectangle is cut to what is before the viewer, and its cut corners bound where it goes. */
		cut[0] = rect_left - origin_x;
		cut[1] = rect_top - origin_y;
		cut[2] = rect_right - origin_x;
		cut[3] = rect_bottom - origin_y;
		found = paint_map_cut(map, cut);
		if (!found)
			return 0;
		paint_map_bounds(map, cut, mapped);
		left = origin_x + mapped[0];
		top = origin_y + mapped[1];
		right = origin_x + mapped[2];
		bottom = origin_y + mapped[3];
		rect_left = origin_x + cut[0];
		rect_top = origin_y + cut[1];
		rect_right = origin_x + cut[2];
		rect_bottom = origin_y + cut[3];
	} else {
		for (k = 0; k < 4; k++) {
			mapped_x = origin_x + map_a * (corner_x[k] - origin_x) + map_c * (corner_y[k] - origin_y);
			mapped_y = origin_y + map_b * (corner_x[k] - origin_x) + map_d * (corner_y[k] - origin_y);
			if (k == 0 || mapped_x < left)
				left = mapped_x;
			if (k == 0 || mapped_x > right)
				right = mapped_x;
			if (k == 0 || mapped_y < top)
				top = mapped_y;
			if (k == 0 || mapped_y > bottom)
				bottom = mapped_y;
		}
	}
	bounds_x = software_floor_int(left);
	bounds_y = software_floor_int(top);
	bounds_right = software_ceil_int(right);
	bounds_bottom = software_ceil_int(bottom);
	if (bounds_x < software_floor_int(clip->left))
		bounds_x = software_floor_int(clip->left);
	if (bounds_y < software_floor_int(clip->top))
		bounds_y = software_floor_int(clip->top);
	if (bounds_right > software_ceil_int(clip->right))
		bounds_right = software_ceil_int(clip->right);
	if (bounds_bottom > software_ceil_int(clip->bottom))
		bounds_bottom = software_ceil_int(clip->bottom);
	if (bounds_x < 0)
		bounds_x = 0;
	if (bounds_y < 0)
		bounds_y = 0;
	if (bounds_right > bitmap->width)
		bounds_right = bitmap->width;
	if (bounds_bottom > bitmap->height)
		bounds_bottom = bitmap->height;
	if (bounds_right <= bounds_x || bounds_bottom <= bounds_y)
		return 0;

	/* The part of the rectangle that maps into the result: the corners put back by the inverse, cut to the rectangle, a pixel wider. */
	if (divides) {
		/* In perspective, the whole cut rectangle: the corners put back do not bound it where the division turns. */
		left = rect_left;
		top = rect_top;
		right = rect_right;
		bottom = rect_bottom;
	} else {
		corner_x[0] = (float)bounds_x;
		corner_y[0] = (float)bounds_y;
		corner_x[1] = (float)bounds_right;
		corner_y[1] = (float)bounds_y;
		corner_x[2] = (float)bounds_x;
		corner_y[2] = (float)bounds_bottom;
		corner_x[3] = (float)bounds_right;
		corner_y[3] = (float)bounds_bottom;
		for (k = 0; k < 4; k++) {
			mapped_x = origin_x + (map_d * (corner_x[k] - origin_x) - map_c * (corner_y[k] - origin_y)) / determinant;
			mapped_y = origin_y + (map_a * (corner_y[k] - origin_y) - map_b * (corner_x[k] - origin_x)) / determinant;
			if (k == 0 || mapped_x < left)
				left = mapped_x;
			if (k == 0 || mapped_x > right)
				right = mapped_x;
			if (k == 0 || mapped_y < top)
				top = mapped_y;
			if (k == 0 || mapped_y > bottom)
				bottom = mapped_y;
		}

		/* The part is as wide again as the filters take pixels from: a side by how far they spread toward the other (a drop shadow comes from away from its offset). */
		left -= (float)grow_right;
		top -= (float)grow_bottom;
		right += (float)grow_left;
		bottom += (float)grow_top;
		if (left < rect_left)
			left = rect_left;
		if (top < rect_top)
			top = rect_top;
		if (right > rect_right)
			right = rect_right;
		if (bottom > rect_bottom)
			bottom = rect_bottom;
	}
	if (right <= left || bottom <= top)
		return 0;
	place->source_x = (int)floorf(left) - 1;
	place->source_y = (int)floorf(top) - 1;
	place->source_width = (int)ceilf(right) + 1 - place->source_x;
	place->source_height = (int)ceilf(bottom) + 1 - place->source_y;
	if (place->source_width <= 0 || place->source_height <= 0)
		return 0;
	if ((double)place->source_width * (double)place->source_height > 4096.0 * 4096.0)
		return 2;
	place->turned = 1;
	place->first_x = bounds_x;
	place->first_y = bounds_y;
	place->width = bounds_right - bounds_x;
	place->height = bounds_bottom - bounds_y;
	return 1;
}

/*
 * Draws the items of a filtered group apart from the page: twice, over black and over white, which gives each pixel's
 * color and coverage (the bitmaps have no alpha).  The filter functions work on that color.  The result is the group's
 * rectangle (cut to the clip) as a color (three floats per pixel) and a coverage for each pixel, which the caller frees;
 * a rectangle of no pixels gives a width of 0.  The filters take what the group holds whole: the part drawn reaches
 * past the clip and the target by as far as they take pixels from, and only their result is cut.
 */
static int
software_group_colors(
	const struct paint_list *list,
	struct text_system *text,
	size_t start,
	size_t end,
	const struct paint_scroll *scroll,
	const struct paint_bitmap *bitmap,
	const struct paint_clip *clip,
	const struct paint_video_state *video,
	int *first_x,
	int *first_y,
	int *width,
	int *height,
	float **colors,
	float **coverage)
{
	const struct paint_item *group;
	const struct software_memo_entry *entry;
	struct software_memo memo;
	struct software_place place;
	struct paint_list shifted;
	struct paint_list masks;
	struct paint_list fronts;
	struct paint_scroll moved;
	struct paint_item item;
	struct paint_video_state inner;
	struct paint_bitmap dark;
	struct paint_bitmap light;
	layout_unit group_scroll;
	layout_unit shift_x;
	float *source_colors;
	float *source_alpha;
	float *pixels;
	float *alpha;
	size_t at;
	size_t mask_end;
	int source_x;
	int source_y;
	int source_width;
	int source_height;
	int count;
	int index;
	int error;
	int found;
	int single;
	uint32_t single_color;
	int x;
	int y;

	*width = 0;
	*height = 0;
	*colors = NULL;
	*coverage = NULL;
	group = wb_vector_at(&list->items, start);

	/* Where the group goes and the part drawn apart, the frame's budget deciding whether its url() programs run. */
	found = software_group_place(list, group, scroll, bitmap, clip, &place);
	if (!found)
		return 0;
	*first_x = place.first_x;
	*first_y = place.first_y;
	*width = place.width;
	*height = place.height;

	/* A group that turns what it holds is drawn by its map (one too large to draw apart is drawn as it is, not turned). */
	if (place.turned) {
		error = software_group_turned(list, text, start, end, scroll, clip, video, &place, colors, coverage);
		return error;
	}
	group_scroll = paint_item_scroll(scroll, group);
	source_x = place.source_x;
	source_y = place.source_y;
	source_width = place.source_width;
	source_height = place.source_height;

	/* Whether only the coverage needs drawing: asked once the group is known to reach the result (it reads every item the group holds). */
	single_color = 0;
	single = software_group_single(list, start, end, &single_color);

	/* What the group holds, moved so that the part's top left is the origin (each item keeps its own scroll). */
	shift_x = layout_from_px((float)source_x);
	memset(&shifted, 0, sizeof(shifted));
	wb_vector_init(&shifted.items, sizeof(struct paint_item));
	memset(&masks, 0, sizeof(masks));
	wb_vector_init(&masks.items, sizeof(struct paint_item));
	memset(&fronts, 0, sizeof(fronts));
	wb_vector_init(&fronts.items, sizeof(struct paint_item));
	shifted.budget = list->budget;
	masks.budget = list->budget;
	fronts.budget = list->budget;
	mask_end = group->masked ? software_mask_end(list, start, end) : start + 1;
	for (index = (int)start + 1; (size_t)index < end; index++) {
		item = *(const struct paint_item *)wb_vector_at(&list->items, (size_t)index);
		item.x -= shift_x;
		if (item.kind == PAINT_GROUP)
			item.map_x -= shift_x;
		if ((size_t)index < mask_end) {
			/* A picture painted over the group's colors is apart from its mask. */
			if (item.masking == 2) {
				item.masking = 0;
				error = wb_vector_push(&fronts.items, &item);
			} else {
				item.masking = 0;
				item.color |= 0x00ffffffU;
				error = wb_vector_push(&masks.items, &item);
			}
			if (error != 0) {
				wb_vector_release(&masks.items);
				wb_vector_release(&fronts.items);
				wb_vector_release(&shifted.items);
				return error;
			}
			continue;
		}

		/* Glyphs in one color are drawn in white (their alpha kept) over black: each pixel is their coverage. */
		if (single)
			item.color |= 0x00ffffffU;
		error = wb_vector_push(&shifted.items, &item);
		if (error != 0) {
			wb_vector_release(&masks.items);
			wb_vector_release(&fronts.items);
			wb_vector_release(&shifted.items);
			return error;
		}
	}
	moved = *scroll;
	moved.scroll_y += layout_from_px((float)source_y);

	/* The group's items over black and over white (glyphs in one color over black only), the whole part drawn. */
	error = paint_bitmap_create(&dark, source_width, source_height);
	if (error != 0) {
		wb_vector_release(&masks.items);
		wb_vector_release(&fronts.items);
		wb_vector_release(&shifted.items);
		return error;
	}
	memset(&light, 0, sizeof(light));
	if (!single)
		error = paint_bitmap_create(&light, source_width, source_height);
	if (error != 0) {
		paint_bitmap_release(&dark);
		wb_vector_release(&masks.items);
		wb_vector_release(&fronts.items);
		wb_vector_release(&shifted.items);
		return error;
	}
	for (index = 0; index < source_width * source_height; index++) {
		dark.pixels[index] = 0x00000000U;
		if (!single)
			light.pixels[index] = 0x00ffffffU;
	}
	memset(&inner, 0, sizeof(inner));
	if (video != NULL) {
		inner.picture = video->picture;
		inner.picture_context = video->picture_context;
	}
	wb_vector_init(&memo.entries, sizeof(struct software_memo_entry));
	memo.ground = 0;
	error = software_items(&shifted, text, 0, shifted.items.count, &moved, &dark, &inner, &memo, NULL);
	memo.ground = 1;
	if (error == 0 && !single)
		error = software_items(&shifted, text, 0, shifted.items.count, &moved, &light, &inner, &memo, NULL);
	for (index = 0; (size_t)index < memo.entries.count; index++) {
		entry = wb_vector_at(&memo.entries, (size_t)index);
		free(entry->colors);
		free(entry->coverage);
	}
	wb_vector_release(&memo.entries);
	wb_vector_release(&shifted.items);

	/* Each pixel's color and alpha, from how far white shows through, filtered over the whole part. */
	count = source_width * source_height;
	source_colors = single ? NULL : malloc((size_t)count * 3U * sizeof(float));
	source_alpha = malloc((size_t)count * sizeof(float));
	count = *width * *height;
	pixels = malloc((size_t)count * 3U * sizeof(float));
	alpha = malloc((size_t)count * sizeof(float));
	if (error == 0 && ((!single && source_colors == NULL) || source_alpha == NULL || pixels == NULL || alpha == NULL))
		error = ENOMEM;
	if (error == 0 && single) {
		/* Glyphs in one color: only the coverage is blurred, the color stays theirs. */
		error = software_blur_cover(dark.pixels, source_alpha, source_width, source_height, software_sigma(group->filters[0].amount));
	} else if (error == 0) {
		software_group_split(&dark, &light, 0, 0, source_width, source_height, source_colors, source_alpha);
		error = software_filter_colors(source_colors, source_alpha, source_width, source_height, group->filters, group->filter_count,
		    place.run, layout_to_px(group->x + group->filter_x) - (float)source_x, layout_to_px(group->y + group->filter_y - group_scroll) - (float)source_y);
		if (error == 0)
			software_group_fade(group, source_alpha, (size_t)source_width * (size_t)source_height);
	}
	if (error == 0 && group->masked && source_colors != NULL)
		error = software_group_front(&fronts, text, &moved, &inner, source_width, source_height, source_colors);
	if (error == 0 && group->masked)
		error = software_group_mask(&masks, text, &moved, &inner, source_width, source_height, source_alpha);
	wb_vector_release(&masks.items);
	wb_vector_release(&fronts.items);
	paint_bitmap_release(&dark);
	if (!single)
		paint_bitmap_release(&light);
	if (error != 0) {
		free(source_colors);
		free(source_alpha);
		free(pixels);
		free(alpha);
		*width = 0;
		*height = 0;
		return error;
	}

	/* The result: the part cut to the result's rectangle, and the clip's fractional edges and rounded corners cut it. */
	for (y = 0; y < *height; y++) {
		for (x = 0; x < *width; x++) {
			index = y * *width + x;
			at = (size_t)(*first_y - source_y + y) * (size_t)source_width + (size_t)(*first_x - source_x + x);
			if (single) {
				pixels[3 * index] = (float)((single_color >> 16) & 0xffU) / 255.0f;
				pixels[3 * index + 1] = (float)((single_color >> 8) & 0xffU) / 255.0f;
				pixels[3 * index + 2] = (float)(single_color & 0xffU) / 255.0f;
			} else {
				pixels[3 * index] = source_colors[3U * at];
				pixels[3 * index + 1] = source_colors[3U * at + 1U];
				pixels[3 * index + 2] = source_colors[3U * at + 2U];
			}
			alpha[index] = source_alpha[at] * software_clip_share(clip, *first_x + x, *first_y + y);
		}
	}
	free(source_colors);
	free(source_alpha);
	*colors = pixels;
	*coverage = alpha;
	return 0;
}

/*
 * Draws a group that turns what it holds (a transform's map, PAINT_GROUP's transformed) apart from the page, as
 * software_group_colors gives a group, at the place software_place_turned found: its rectangle mapped (cut to the clip)
 * as colors and a coverage for each pixel.  What the group holds is drawn unmapped into a bitmap of the part of its
 * rectangle that maps into the result (over black and over white), and each pixel of the result takes the color where
 * the map's inverse puts it there, by the four pixels around that point.
 */
static int
software_group_turned(
	const struct paint_list *list,
	struct text_system *text,
	size_t start,
	size_t end,
	const struct paint_scroll *scroll,
	const struct paint_clip *clip,
	const struct paint_video_state *video,
	const struct software_place *place,
	float **colors,
	float **coverage)
{
	const struct paint_item *group;
	const struct software_memo_entry *entry;
	struct software_memo memo;
	struct paint_list shifted;
	struct paint_list masks;
	struct paint_list fronts;
	struct paint_scroll still;
	struct paint_video_state inner;
	struct paint_bitmap dark;
	struct paint_bitmap light;
	struct paint_item item;
	layout_unit group_scroll;
	layout_unit shift_x;
	layout_unit shift_y;
	float map[8];
	float inverse[9];
	float back_x;
	float back_y;
	float map_a;
	float map_b;
	float map_c;
	float map_d;
	float origin_x;
	float origin_y;
	float determinant;
	float center_x;
	float center_y;
	float u;
	float v;
	float cover;
	float weight;
	float sum;
	float red;
	float green;
	float blue;
	float *source_colors;
	float *source_alpha;
	float *pixels;
	float *alpha;
	size_t mask_end;
	int bounds_x;
	int bounds_y;
	int bounds_right;
	int bounds_bottom;
	int source_x;
	int source_y;
	int source_width;
	int source_height;
	int count;
	int index;
	int error;
	int x;
	int y;
	int i;
	int j;
	int k;
	int divides;
	int seen;

	/* The map: x' = a x + c y, y' = b x + d y about the origin, in the target's pixels (with an inverse, as the place was found). */
	group = wb_vector_at(&list->items, start);
	group_scroll = paint_item_scroll(scroll, group);
	paint_map_pixels(group, map);
	divides = paint_map_divides(map);
	map_a = map[0];
	map_b = map[1];
	map_c = map[2];
	map_d = map[3];
	origin_x = layout_to_px(group->map_x);
	origin_y = layout_to_px(group->map_y - group_scroll);
	determinant = map_a * map_d - map_b * map_c;
	if (divides)
		(void)paint_map_inverse(map, inverse);

	/* Where it is drawn, and the part drawn apart. */
	bounds_x = place->first_x;
	bounds_y = place->first_y;
	bounds_right = place->first_x + place->width;
	bounds_bottom = place->first_y + place->height;
	source_x = place->source_x;
	source_y = place->source_y;
	source_width = place->source_width;
	source_height = place->source_height;

	/* What the group holds, moved so that the part's top left is the origin, apart from the scroll. */
	shift_x = layout_from_px((float)source_x);
	shift_y = layout_from_px((float)source_y) + group_scroll;
	memset(&shifted, 0, sizeof(shifted));
	wb_vector_init(&shifted.items, sizeof(struct paint_item));
	memset(&masks, 0, sizeof(masks));
	wb_vector_init(&masks.items, sizeof(struct paint_item));
	memset(&fronts, 0, sizeof(fronts));
	wb_vector_init(&fronts.items, sizeof(struct paint_item));
	shifted.budget = list->budget;
	masks.budget = list->budget;
	fronts.budget = list->budget;
	mask_end = group->masked ? software_mask_end(list, start, end) : start + 1;
	for (index = (int)start + 1; (size_t)index < end; index++) {
		item = *(const struct paint_item *)wb_vector_at(&list->items, (size_t)index);
		item.x -= shift_x;
		item.y -= shift_y;
		if (item.kind == PAINT_GROUP) {
			item.map_x -= shift_x;
			item.map_y -= shift_y;
		}
		if ((size_t)index < mask_end && item.masking == 2) {
			/* A picture painted over the group's colors is apart from its mask. */
			item.masking = 0;
			error = wb_vector_push(&fronts.items, &item);
		} else if ((size_t)index < mask_end) {
			item.masking = 0;
			item.color |= 0x00ffffffU;
			error = wb_vector_push(&masks.items, &item);
		} else {
			error = wb_vector_push(&shifted.items, &item);
		}
		if (error != 0) {
			wb_vector_release(&masks.items);
			wb_vector_release(&fronts.items);
			wb_vector_release(&shifted.items);
			return error;
		}
	}
	memset(&still, 0, sizeof(still));

	/* Over black and over white. */
	error = paint_bitmap_create(&dark, source_width, source_height);
	if (error != 0) {
		wb_vector_release(&masks.items);
		wb_vector_release(&fronts.items);
		wb_vector_release(&shifted.items);
		return error;
	}
	error = paint_bitmap_create(&light, source_width, source_height);
	if (error != 0) {
		paint_bitmap_release(&dark);
		wb_vector_release(&masks.items);
		wb_vector_release(&fronts.items);
		wb_vector_release(&shifted.items);
		return error;
	}
	for (index = 0; index < source_width * source_height; index++) {
		dark.pixels[index] = 0x00000000U;
		light.pixels[index] = 0x00ffffffU;
	}
	memset(&inner, 0, sizeof(inner));
	if (video != NULL) {
		inner.picture = video->picture;
		inner.picture_context = video->picture_context;
	}
	wb_vector_init(&memo.entries, sizeof(struct software_memo_entry));
	memo.ground = 0;
	error = software_items(&shifted, text, 0, shifted.items.count, &still, &dark, &inner, &memo, NULL);
	memo.ground = 1;
	if (error == 0)
		error = software_items(&shifted, text, 0, shifted.items.count, &still, &light, &inner, &memo, NULL);
	for (index = 0; (size_t)index < memo.entries.count; index++) {
		entry = wb_vector_at(&memo.entries, (size_t)index);
		free(entry->colors);
		free(entry->coverage);
	}
	wb_vector_release(&memo.entries);
	wb_vector_release(&shifted.items);

	/* The colors and alpha of the part, filtered. */
	count = source_width * source_height;
	source_colors = malloc((size_t)count * 3U * sizeof(float));
	source_alpha = malloc((size_t)count * sizeof(float));
	count = (bounds_right - bounds_x) * (bounds_bottom - bounds_y);
	pixels = malloc((size_t)count * 3U * sizeof(float));
	alpha = malloc((size_t)count * sizeof(float));
	if (error == 0 && (source_colors == NULL || source_alpha == NULL || pixels == NULL || alpha == NULL))
		error = ENOMEM;
	if (error != 0) {
		free(source_colors);
		free(source_alpha);
		free(pixels);
		free(alpha);
		paint_bitmap_release(&dark);
		paint_bitmap_release(&light);
		wb_vector_release(&masks.items);
		wb_vector_release(&fronts.items);
		return error;
	}
	software_group_split(&dark, &light, 0, 0, source_width, source_height, source_colors, source_alpha);
	error = software_filter_colors(source_colors, source_alpha, source_width, source_height, group->filters, group->filter_count,
	    place->run, layout_to_px(group->x + group->filter_x) - (float)source_x, layout_to_px(group->y + group->filter_y - group_scroll) - (float)source_y);
	if (error == 0)
		software_group_fade(group, source_alpha, (size_t)source_width * (size_t)source_height);
	if (error == 0 && group->masked)
		error = software_group_front(&fronts, text, &still, &inner, source_width, source_height, source_colors);
	if (error == 0 && group->masked)
		error = software_group_mask(&masks, text, &still, &inner, source_width, source_height, source_alpha);
	wb_vector_release(&masks.items);
	wb_vector_release(&fronts.items);
	paint_bitmap_release(&dark);
	paint_bitmap_release(&light);
	if (error != 0) {
		free(source_colors);
		free(source_alpha);
		free(pixels);
		free(alpha);
		return error;
	}

	/* Each pixel of the result: the part at the point the inverse puts the pixel's center, by the four pixels around it. */
	for (y = 0; y < bounds_bottom - bounds_y; y++) {
		for (x = 0; x < bounds_right - bounds_x; x++) {
			index = y * (bounds_right - bounds_x) + x;
			center_x = (float)(bounds_x + x) + 0.5f;
			center_y = (float)(bounds_y + y) + 0.5f;
			if (divides) {
				seen = software_unmap(map, inverse, center_x - origin_x, center_y - origin_y, &back_x, &back_y);
				u = origin_x + back_x - (float)source_x - 0.5f;
				v = origin_y + back_y - (float)source_y - 0.5f;

				/* A pixel no point before the viewer goes to takes nothing. */
				if (!seen) {
					u = -2.0f;
					v = -2.0f;
				}
			} else {
				u = origin_x + (map_d * (center_x - origin_x) - map_c * (center_y - origin_y)) / determinant - (float)source_x - 0.5f;
				v = origin_y + (map_a * (center_y - origin_y) - map_b * (center_x - origin_x)) / determinant - (float)source_y - 0.5f;
			}
			i = (int)floorf(u);
			j = (int)floorf(v);
			sum = 0.0f;
			red = 0.0f;
			green = 0.0f;
			blue = 0.0f;
			for (k = 0; k < 4; k++) {
				int at_x;
				int at_y;
				size_t at;

				at_x = i + (k & 1);
				at_y = j + (k >> 1);
				if (at_x < 0 || at_y < 0 || at_x >= source_width || at_y >= source_height)
					continue;
				weight = ((k & 1) != 0 ? u - (float)i : 1.0f - (u - (float)i)) * ((k >> 1) != 0 ? v - (float)j : 1.0f - (v - (float)j));
				at = (size_t)at_y * (size_t)source_width + (size_t)at_x;
				cover = source_alpha[at] > 1.0f ? 1.0f : source_alpha[at];
				weight *= cover;
				sum += weight;
				red += weight * source_colors[3U * at];
				green += weight * source_colors[3U * at + 1U];
				blue += weight * source_colors[3U * at + 2U];
			}
			alpha[index] = sum;
			pixels[3 * index] = sum > 0.0f ? red / sum : 0.0f;
			pixels[3 * index + 1] = sum > 0.0f ? green / sum : 0.0f;
			pixels[3 * index + 2] = sum > 0.0f ? blue / sum : 0.0f;
			for (k = 0; k < 3; k++) {
				if (pixels[3 * index + k] > 1.0f)
					pixels[3 * index + k] = 1.0f;
			}

			/* The clip's fractional edges and rounded corners cut it. */
			alpha[index] *= software_clip_share(clip, bounds_x + x, bounds_y + y);
		}
	}
	free(source_colors);
	free(source_alpha);
	*colors = pixels;
	*coverage = alpha;
	return 0;
}

/*
 * Finds the point of a group seen in perspective that a place (both from the map's point) shows; 0 when none before the
 * viewer does.
 */
static int
software_unmap(
	const float *map,
	const float *inverse,
	float x,
	float y,
	float *out_x,
	float *out_y)
{
	float weight;

	/* The homogeneous point the inverse gives: its last number is one over the point's w, positive before the viewer. */
	weight = inverse[6] * x + inverse[7] * y + inverse[8];
	if (!(weight > 0.0f))
		return 0;
	*out_x = (inverse[0] * x + inverse[1] * y + inverse[2]) / weight;
	*out_y = (inverse[3] * x + inverse[4] * y + inverse[5]) / weight;

	/* A point the cut left out is not drawn. */
	if (1.0f + map[6] * *out_x + map[7] * *out_y < LAYOUT_MAP_NEAR)
		return 0;

	/* Succeeded: the point is found. */
	return 1;
}

/*
 * Draws a group that only fades what it holds: its items are drawn over the
 * page as they are, and each pixel of the group's rectangle (cut to the clip)
 * then goes back toward what it was by what the opacity leaves of it.
 *
 * A group that only masks and fades what it holds around a backdrop filter is drawn so too: the filter reads the page
 * under the group, and each pixel goes back by what the opacity and the mask leave of it.
 */
static int
software_faded(
	const struct paint_list *list,
	struct text_system *text,
	size_t start,
	size_t end,
	const struct paint_scroll *scroll,
	struct paint_bitmap *bitmap,
	const struct paint_clip *clip,
	struct paint_video_state *video,
	struct software_memo *memo)
{
	const struct paint_item *group;
	struct paint_clip inside;
	layout_unit group_scroll;
	uint32_t *kept;
	uint32_t *pixel;
	uint32_t before;
	uint32_t after;
	uint32_t mixed;
	uint32_t weight;
	uint32_t shift;
	size_t count;
	size_t at;
	int width;
	int height;
	int left;
	int top;
	int right;
	int bottom;
	int y;
	int error;
	size_t content;
	float *cover;
	float group_fade;

	/* The whole pixels its rectangle touches, inside the clip and the target. */
	group = wb_vector_at(&list->items, start);
	group_scroll = paint_item_scroll(scroll, group);
	inside = *clip;
	inside.left = fmaxf(clip->left, floorf(layout_to_px(group->x)));
	inside.top = fmaxf(clip->top, floorf(layout_to_px(group->y - group_scroll)));
	inside.right = fminf(clip->right, ceilf(layout_to_px(group->x + group->width)));
	inside.bottom = fminf(clip->bottom, ceilf(layout_to_px(group->y + group->height - group_scroll)));
	inside.left = fmaxf(inside.left, 0.0f);
	inside.top = fmaxf(inside.top, 0.0f);
	inside.right = fminf(inside.right, (float)bitmap->width);
	inside.bottom = fminf(inside.bottom, (float)bitmap->height);
	if (inside.right <= inside.left || inside.bottom <= inside.top)
		return 0;
	left = (int)floorf(inside.left);
	top = (int)floorf(inside.top);
	right = (int)ceilf(inside.right);
	bottom = (int)ceilf(inside.bottom);
	width = right - left;
	height = bottom - top;

	/* What is there before. */
	kept = malloc((size_t)width * (size_t)height * sizeof(*kept));
	if (kept == NULL)
		return ENOMEM;
	for (y = 0; y < height; y++) {
		pixel = bitmap->pixels + (size_t)(top + y) * (size_t)bitmap->width + (size_t)left;
		memcpy(kept + (size_t)y * (size_t)width, pixel, (size_t)width * sizeof(*kept));
	}

	/* A masked group's mask is not drawn on the page: how much it covers each pixel is worked out apart. */
	content = start + 1U;
	cover = NULL;
	if (group->masked) {
		content = software_mask_end(list, start, end);
		cover = malloc((size_t)width * (size_t)height * sizeof(*cover));
		if (cover == NULL) {
			free(kept);
			return ENOMEM;
		}
		for (at = 0; at < (size_t)width * (size_t)height; at++)
			cover[at] = 1.0f;
	}

	/* The items, drawn nowhere else. */
	if (inside.pixel_left < left)
		inside.pixel_left = left;
	if (inside.pixel_top < top)
		inside.pixel_top = top;
	if (inside.pixel_right > right)
		inside.pixel_right = right;
	if (inside.pixel_bottom > bottom)
		inside.pixel_bottom = bottom;
	error = software_items(list, text, content, end, scroll, bitmap, video, memo, &inside);
	if (error == 0 && group->masked)
		error = software_mask_cover(list, text, start, content, scroll, video, left, top, width, height, cover);

	/* Each channel of each pixel, between the two by the opacity (in 65536ths) and the mask's cover. */
	weight = (uint32_t)(group->fade * 65536.0f + 0.5f);
	group_fade = group->faded ? group->fade : 1.0f;
	count = (size_t)width * (size_t)height;
	for (at = 0; error == 0 && at < count; at++) {
		pixel = bitmap->pixels + ((size_t)top + at / (size_t)width) * (size_t)bitmap->width + (size_t)left + at % (size_t)width;
		before = kept[at];
		after = *pixel;
		if (before == after)
			continue;
		if (group->masked)
			weight = (uint32_t)(group_fade * cover[at] * 65536.0f + 0.5f);
		mixed = 0;
		for (shift = 0; shift < 32U; shift += 8U)
			mixed |= ((((after >> shift) & 0xffU) * weight + ((before >> shift) & 0xffU) * (65536U - weight) + 32768U) >> 16) << shift;
		*pixel = mixed;
	}
	free(cover);
	free(kept);
	if (error != 0)
		return error;

	/* Succeeded: the group is drawn faded. */
	return 0;
}

/*
 * Draws a filtered group apart from the page and lays the result over the page, inside the group's rectangle (cut to the
 * clip).  With a memo (the group is inside another group's passes) the drawing is kept in it, or taken from it when an
 * earlier pass made it; the memo frees it.
 */
static int
software_group(
	const struct paint_list *list,
	struct text_system *text,
	size_t start,
	size_t end,
	const struct paint_scroll *scroll,
	struct paint_bitmap *bitmap,
	const struct paint_clip *clip,
	const struct paint_video_state *video,
	struct software_memo *memo)
{
	const struct software_memo_entry *known;
	const struct paint_item *group;
	struct software_memo_entry entry;
	float *pixels;
	float *alpha;
	int first_x;
	int first_y;
	int width;
	int height;
	int index;
	int error;

	group = wb_vector_at(&list->items, start);
	known = NULL;

	/* The drawing an earlier pass made. */
	if (memo != NULL) {
		for (index = 0; (size_t)index < memo->entries.count; index++) {
			known = wb_vector_at(&memo->entries, (size_t)index);
			if (known->start == start)
				break;
		}
		if ((size_t)index < memo->entries.count) {
			if (group->blend != 0)
				software_group_mix(bitmap, known->first_x, known->first_y, known->width, known->height, known->colors, known->coverage, group->blend, memo->ground);
			else
				software_group_over(bitmap, known->first_x, known->first_y, known->width, known->height, known->colors, known->coverage);
			return 0;
		}
	}
	error = software_group_colors(list, text, start, end, scroll, bitmap, clip, video, &first_x, &first_y, &width, &height, &pixels, &alpha);
	if (error != 0 || width == 0)
		return error;
	if (group->blend != 0)
		software_group_mix(bitmap, first_x, first_y, width, height, pixels, alpha, group->blend, memo != NULL ? memo->ground : 0);
	else
		software_group_over(bitmap, first_x, first_y, width, height, pixels, alpha);

	/* Kept for the next pass, or freed. */
	if (memo != NULL) {
		entry.start = start;
		entry.first_x = first_x;
		entry.first_y = first_y;
		entry.width = width;
		entry.height = height;
		entry.colors = pixels;
		entry.coverage = alpha;
		if (wb_vector_push(&memo->entries, &entry) == 0)
			return 0;
	}
	free(pixels);
	free(alpha);
	return 0;
}

/* Lays a group's drawing (colors and coverage of a rectangle) over the page. */
static void
software_group_over(
	struct paint_bitmap *bitmap,
	int first_x,
	int first_y,
	int width,
	int height,
	const float *pixels,
	const float *alpha)
{
	float background;
	float over;
	uint32_t base;
	uint32_t alpha_byte;
	uint32_t shift;
	size_t at;
	int index;
	int x;
	int y;

	/* Laid over the page. */
	for (y = 0; y < height; y++) {
		for (x = 0; x < width; x++) {
			index = y * width + x;
			if (alpha[index] <= 0.0f)
				continue;
			at = (size_t)(first_y + y) * (size_t)bitmap->width + (size_t)(first_x + x);
			over = alpha[index] > 1.0f ? 1.0f : alpha[index];
			alpha_byte = over >= 1.0f ? 255U : (uint32_t)(over * 255.0f + 0.5f);
			base = software_alpha(alpha_byte, bitmap->pixels[at] >> 24) << 24;
			for (shift = 0; shift <= 16U; shift += 8U) {
				background = (float)((bitmap->pixels[at] >> shift) & 0xffU);
				background = background * (1.0f - over) + pixels[3 * index + (2U - shift / 8U)] * 255.0f * over;
				base |= (uint32_t)(background + 0.5f) << shift;
			}
			bitmap->pixels[at] = base;
		}
	}
}

/* Gives the luminosity of a color (the compositing spec's Lum). */
static float
software_lum(const float *c)
{
	return 0.3f * c[0] + 0.59f * c[1] + 0.11f * c[2];
}

/* Brings a color inside [0, 1] keeping its luminosity (ClipColor). */
static void
software_clip_color(float *c)
{
	float l;
	float n;
	float x;
	int i;

	l = software_lum(c);
	n = c[0] < c[1] ? c[0] : c[1];
	n = n < c[2] ? n : c[2];
	x = c[0] > c[1] ? c[0] : c[1];
	x = x > c[2] ? x : c[2];
	for (i = 0; i < 3; i++) {
		if (n < 0.0f && l - n > 0.0f)
			c[i] = l + (c[i] - l) * l / (l - n);
		if (x > 1.0f && x - l > 0.0f)
			c[i] = l + (c[i] - l) * (1.0f - l) / (x - l);
	}
}

/* Gives a color the luminosity of another (SetLum). */
static void
software_set_lum(float *c, float l)
{
	float d;
	int i;

	d = l - software_lum(c);
	for (i = 0; i < 3; i++)
		c[i] += d;
	software_clip_color(c);
}

/* Gives the saturation of a color (Sat). */
static float
software_sat(const float *c)
{
	float n;
	float x;

	n = c[0] < c[1] ? c[0] : c[1];
	n = n < c[2] ? n : c[2];
	x = c[0] > c[1] ? c[0] : c[1];
	x = x > c[2] ? x : c[2];
	return x - n;
}

/* Gives a color a saturation, its hue kept (SetSat). */
static void
software_set_sat(float *c, float s)
{
	int order[3];
	int t;

	order[0] = 0;
	order[1] = 1;
	order[2] = 2;

	/* Order the channels from the least to the greatest. */
	if (c[order[0]] > c[order[1]]) {
		t = order[0];
		order[0] = order[1];
		order[1] = t;
	}
	if (c[order[1]] > c[order[2]]) {
		t = order[1];
		order[1] = order[2];
		order[2] = t;
	}
	if (c[order[0]] > c[order[1]]) {
		t = order[0];
		order[0] = order[1];
		order[1] = t;
	}
	if (c[order[2]] > c[order[0]]) {
		c[order[1]] = (c[order[1]] - c[order[0]]) * s / (c[order[2]] - c[order[0]]);
		c[order[2]] = s;
	} else {
		c[order[1]] = 0.0f;
		c[order[2]] = 0.0f;
	}
	c[order[0]] = 0.0f;
}

/* Gives the color-dodge of a backdrop channel by a source channel. */
static float
software_dodge(
	float b,
	float s)
{
	if (b <= 0.0f)
		return 0.0f;
	if (s >= 1.0f)
		return 1.0f;
	return b / (1.0f - s) > 1.0f ? 1.0f : b / (1.0f - s);
}

/* Gives the color-burn of a backdrop channel by a source channel. */
static float
software_burn(
	float b,
	float s)
{
	if (b >= 1.0f)
		return 1.0f;
	if (s <= 0.0f)
		return 0.0f;
	return 1.0f - ((1.0f - b) / s > 1.0f ? 1.0f : (1.0f - b) / s);
}

/* Gives the soft-light of a backdrop channel by a source channel. */
static float
software_soft_light(
	float b,
	float s)
{
	float d;

	if (s <= 0.5f)
		return b - (1.0f - 2.0f * s) * b * (1.0f - b);
	d = b <= 0.25f ? ((16.0f * b - 12.0f) * b + 4.0f) * b : sqrtf(b);
	return b + (2.0f * s - 1.0f) * (d - b);
}

/* Gives one channel of a separable blend of a backdrop and a source (PAINT_BLEND_MULTIPLY to PAINT_BLEND_EXCLUSION). */
static float
software_mix_channel(
	int mode,
	float b,
	float s)
{
	/* The formula of the mode. */
	switch (mode) {
	case PAINT_BLEND_MULTIPLY:
		return b * s;
	case PAINT_BLEND_SCREEN:
		return b + s - b * s;
	case PAINT_BLEND_OVERLAY:
		return b <= 0.5f ? s * 2.0f * b : s + (2.0f * b - 1.0f) - s * (2.0f * b - 1.0f);
	case PAINT_BLEND_DARKEN:
		return b < s ? b : s;
	case PAINT_BLEND_LIGHTEN:
		return b > s ? b : s;
	case PAINT_BLEND_COLOR_DODGE:
		return software_dodge(b, s);
	case PAINT_BLEND_COLOR_BURN:
		return software_burn(b, s);
	case PAINT_BLEND_HARD_LIGHT:
		return s <= 0.5f ? b * 2.0f * s : b + (2.0f * s - 1.0f) - b * (2.0f * s - 1.0f);
	case PAINT_BLEND_SOFT_LIGHT:
		return software_soft_light(b, s);
	case PAINT_BLEND_DIFFERENCE:
		return b > s ? b - s : s - b;
	case PAINT_BLEND_EXCLUSION:
		return b + s - 2.0f * b * s;
	default:
		return s;
	}
}

/* Runs filter functions over a group's pixels (paint/blend.h); a url() is not run. */
int
paint_filter_pixels(
	float *pixels,
	float *alpha,
	int width,
	int height,
	const struct css_filter *filters,
	int filter_count)
{
	return software_filter_colors(pixels, alpha, width, height, filters, filter_count, 0, 0.0f, 0.0f);
}

/* Gives the blend of a source color with a backdrop color by a mode (PAINT_BLEND_MULTIPLY and up). */
void
paint_mix_color(
	int mode,
	const float *b,
	const float *s,
	float *out)
{
	int i;

	/* A separable mode blends each channel by itself. */
	if (mode < PAINT_BLEND_HUE) {
		for (i = 0; i < 3; i++)
			out[i] = software_mix_channel(mode, b[i], s[i]);
		return;
	}

	/* Hue and color take the backdrop's luminosity (hue also its saturation). */
	if (mode == PAINT_BLEND_HUE || mode == PAINT_BLEND_COLOR) {
		for (i = 0; i < 3; i++)
			out[i] = s[i];
		if (mode == PAINT_BLEND_HUE)
			software_set_sat(out, software_sat(b));
		software_set_lum(out, software_lum(b));
		return;
	}

	/* Saturation keeps the backdrop's hue and luminosity; luminosity keeps its color. */
	for (i = 0; i < 3; i++)
		out[i] = b[i];
	if (mode == PAINT_BLEND_SATURATION) {
		software_set_sat(out, software_sat(s));
		software_set_lum(out, software_lum(b));
		return;
	}
	software_set_lum(out, software_lum(s));
}

/*
 * Lays a group's drawing over the page blended by a mode (PAINT_BLEND_*): each pixel of the
 * page is the backdrop, its alpha its coverage, over the ground of the pass where it is not covered (0 black, 1 white).
 */
static void
software_group_mix(
	struct paint_bitmap *bitmap,
	int first_x,
	int first_y,
	int width,
	int height,
	const float *pixels,
	const float *alpha,
	int mode,
	int ground)
{
	float backdrop[3];
	float source[3];
	float mixed[3];
	float result;
	float under;
	float over;
	float out;
	uint32_t base;
	size_t at;
	int index;
	int channel;
	int x;
	int y;

	for (y = 0; y < height; y++) {
		for (x = 0; x < width; x++) {
			index = y * width + x;
			if (alpha[index] <= 0.0f)
				continue;
			at = (size_t)(first_y + y) * (size_t)bitmap->width + (size_t)(first_x + x);
			over = alpha[index] > 1.0f ? 1.0f : alpha[index];
			under = (float)(bitmap->pixels[at] >> 24) / 255.0f;
			for (channel = 0; channel < 3; channel++) {
				backdrop[channel] = (float)((bitmap->pixels[at] >> (16 - 8 * channel)) & 0xffU) / 255.0f;
				if (under > 0.0f)
					backdrop[channel] = (backdrop[channel] - (1.0f - under) * (float)ground) / under;
				backdrop[channel] = backdrop[channel] < 0.0f ? 0.0f : backdrop[channel] > 1.0f ? 1.0f : backdrop[channel];
				source[channel] = pixels[3 * index + channel];
			}
			if (mode >= PAINT_BLEND_MULTIPLY)
				paint_mix_color(mode, backdrop, source, mixed);
			out = mode == PAINT_BLEND_PLUS_LIGHTER ? (over + under > 1.0f ? 1.0f : over + under) : over + under * (1.0f - over);
			base = (uint32_t)(out * 255.0f + 0.5f) << 24;
			for (channel = 0; channel < 3; channel++) {
				if (mode == PAINT_BLEND_PLUS_LIGHTER)
					result = over * source[channel] + under * backdrop[channel];
				else
					result = over * ((1.0f - under) * source[channel] + under * mixed[channel]) + (1.0f - over) * under * backdrop[channel];
				result = result > 1.0f ? 1.0f : result;
				result += (1.0f - out) * (float)ground;
				base |= (uint32_t)(result * 255.0f + 0.5f) << (16 - 8 * channel);
			}
			bitmap->pixels[at] = base;
		}
	}
}

/*
 * Reports whether a group's mark changes what is drawn: whether it turns or fades what it holds, or has a filter the CPU
 * renderer draws (a url without a program is not drawn).  A group that has none is only its items, drawn as they are by
 * every renderer.
 */
int
paint_group_draws(
	const struct paint_item *group)
{
	int works;

	/* Its opacity, or anything else it does. */
	works = software_group_works(group);
	return works || (group->faded && group->fade < 1.0f);
}

/* Fades one item by an opacity: a group that draws, its picture; any other that draws, its color's alpha. */
void
paint_item_fade(
	struct paint_item *item,
	float opacity)
{
	uint32_t alpha;
	int draws;

	/* A group's own opacity, 1 when it has none yet. */
	if (item->kind == PAINT_GROUP) {
		draws = paint_group_draws(item);
		if (!draws)
			return;
		item->fade = item->faded ? item->fade * opacity : opacity;
		item->faded = 1;
		return;
	}

	/* What has a color or an opacity of its own (clips, and a mask's items, keep theirs). */
	if (item->masking || (item->kind != PAINT_RECT && item->kind != PAINT_TEXT && item->kind != PAINT_BACKDROP &&
	    item->kind != PAINT_IMAGE && item->kind != PAINT_VIDEO))
		return;
	alpha = (uint32_t)((float)(item->color >> 24) * opacity + 0.5f);
	if (alpha > 255U)
		alpha = 255U;
	item->color = (item->color & 0x00ffffffU) | (alpha << 24);
}

/* Reports whether an opacity is all a group does to what it holds. */
int
paint_group_only_fades(
	const struct paint_item *group)
{
	int works;

	/* It is faded, and does nothing else. */
	works = software_group_works(group);
	return group->faded && !works;
}

/* Tells whether a group only masks and fades what it holds and holds a backdrop filter. */
int
paint_group_masks_backdrop(
	const struct paint_list *list,
	size_t start,
	size_t end)
{
	const struct paint_item *group;
	const struct paint_item *item;
	size_t index;
	size_t mask_end;
	int filter;
	int draws;

	/* Masked, and nothing else but a fade. */
	group = wb_vector_at(&list->items, start);
	if (!group->masked || group->transformed || group->blend != 0 || group->isolate)
		return 0;
	for (filter = 0; filter < group->filter_count; filter++) {
		if (group->filters[filter].kind != CSS_FILTER_URL || group->filters[filter].program != NULL)
			return 0;
	}

	/* A mask without a picture painted over the group's colors. */
	mask_end = software_mask_end(list, start, end);
	for (index = start + 1U; index < mask_end; index++) {
		item = wb_vector_at(&list->items, index);
		if (item->masking == 2)
			return 0;
	}

	/* A backdrop filter that draws among what it holds. */
	for (index = mask_end; index < end; index++) {
		item = wb_vector_at(&list->items, index);
		if (item->kind != PAINT_BACKDROP)
			continue;
		draws = paint_group_draws(item);
		if (draws)
			return 1;
	}

	/* None. */
	return 0;
}

/* Tells whether a group does something else to what it holds than fading it. */
static int
software_group_works(
	const struct paint_item *group)
{
	int index;

	/* A group that turns what it holds, is masked, blends with what is under it or isolates what it holds is drawn apart. */
	if (group->transformed || group->masked || group->blend != 0 || group->isolate)
		return 1;
	for (index = 0; index < group->filter_count; index++) {
		if (group->filters[index].kind != CSS_FILTER_URL || group->filters[index].program != NULL)
			return 1;
	}
	return 0;
}

/*
 * Finds the end of the group that starts at an index (the last item when it is not closed), for the renderers that
 * draw a group apart.
 */
size_t
paint_group_end(
	const struct paint_list *list,
	size_t start,
	size_t last)
{
	return software_group_end(list, start, last);
}

/*
 * Draws a filtered group apart from the page into a picture of its rectangle (cut to the clip) in the target's pixels:
 * straight alpha, colors 0xAARRGGBB.  A rectangle of no pixels gives a width of 0.  The caller frees the pixels.
 */
int
paint_software_group(
	const struct paint_list *list,
	struct text_system *text,
	size_t start,
	size_t end,
	const struct paint_scroll *scroll,
	int target_width,
	int target_height,
	const struct paint_clip *clip,
	const struct paint_video_state *video,
	struct paint_group_picture *out)
{
	struct paint_bitmap target;
	float *pixels;
	float *alpha;
	float over;
	uint32_t alpha_byte;
	uint32_t color;
	uint32_t channel;
	uint32_t shift;
	int count;
	int index;
	int error;

	memset(out, 0, sizeof(*out));
	memset(&target, 0, sizeof(target));
	target.width = target_width;
	target.height = target_height;
	error = software_group_colors(list, text, start, end, scroll, &target, clip, video, &out->x, &out->y, &out->width, &out->height, &pixels, &alpha);
	if (error != 0 || out->width == 0)
		return error;

	/* Each pixel as straight alpha, a coverage of nothing as nothing. */
	count = out->width * out->height;
	out->pixels = malloc((size_t)count * sizeof(uint32_t));
	if (out->pixels == NULL) {
		free(pixels);
		free(alpha);
		memset(out, 0, sizeof(*out));
		return ENOMEM;
	}
	for (index = 0; index < count; index++) {
		over = alpha[index] > 1.0f ? 1.0f : alpha[index];
		if (over <= 0.0f) {
			out->pixels[index] = 0;
			continue;
		}
		alpha_byte = over >= 1.0f ? 255U : (uint32_t)(over * 255.0f + 0.5f);
		color = alpha_byte << 24;
		for (shift = 0; shift <= 16U; shift += 8U) {
			channel = (uint32_t)(pixels[3 * index + (2U - shift / 8U)] * 255.0f + 0.5f);
			color |= channel << shift;
		}
		out->pixels[index] = color;
	}
	free(pixels);
	free(alpha);
	return 0;
}

/*
 * Draws a group that blends with what is under it, over the page up to it, into an opaque picture of the group's
 * rectangle (cut to the clip) in the target's pixels.  A rectangle of no pixels gives a width of 0.  The caller frees
 * the pixels.
 */
int
paint_software_blended(
	const struct paint_list *list,
	struct text_system *text,
	size_t start,
	size_t end,
	const struct paint_scroll *scroll,
	int target_width,
	int target_height,
	const struct paint_clip *clip,
	const struct paint_video_state *video,
	struct paint_group_picture *out)
{
	const struct paint_item *group;
	struct paint_video_state inner;
	struct paint_bitmap target;
	struct paint_clip region;
	float *pixels;
	float *alpha;
	uint32_t canvas;
	int x;
	int y;
	int error;

	memset(out, 0, sizeof(*out));
	memset(&target, 0, sizeof(target));
	target.width = target_width;
	target.height = target_height;
	group = wb_vector_at(&list->items, start);
	error = software_group_colors(list, text, start, end, scroll, &target, clip, video, &out->x, &out->y, &out->width, &out->height, &pixels, &alpha);
	if (error != 0 || out->width == 0) {
		memset(out, 0, sizeof(*out));
		return error;
	}

	/* What is painted before it, over the canvas, inside the group's rectangle only. */
	error = paint_bitmap_create(&target, target_width, target_height);
	if (error != 0) {
		free(pixels);
		free(alpha);
		memset(out, 0, sizeof(*out));
		return error;
	}
	canvas = paint_canvas_pixel(list->canvas_color);
	for (y = out->y; y < out->y + out->height; y++) {
		for (x = out->x; x < out->x + out->width; x++)
			target.pixels[(size_t)y * (size_t)target_width + (size_t)x] = canvas;
	}
	memset(&region, 0, sizeof(region));
	region.left = (float)out->x;
	region.top = (float)out->y;
	region.right = (float)(out->x + out->width);
	region.bottom = (float)(out->y + out->height);
	region.pixel_left = out->x;
	region.pixel_top = out->y;
	region.pixel_right = out->x + out->width;
	region.pixel_bottom = out->y + out->height;
	memset(&inner, 0, sizeof(inner));
	if (video != NULL) {
		inner.picture = video->picture;
		inner.picture_context = video->picture_context;
	}
	error = software_items(list, text, 0, start, scroll, &target, &inner, NULL, &region);
	if (error == 0) {
		software_group_mix(&target, out->x, out->y, out->width, out->height, pixels, alpha, group->blend, 0);
		out->pixels = malloc((size_t)out->width * (size_t)out->height * sizeof(uint32_t));
		if (out->pixels == NULL)
			error = ENOMEM;
	}
	free(pixels);
	free(alpha);
	if (error != 0) {
		paint_bitmap_release(&target);
		memset(out, 0, sizeof(*out));
		return error;
	}
	for (y = 0; y < out->height; y++) {
		for (x = 0; x < out->width; x++)
			out->pixels[(size_t)y * (size_t)out->width + (size_t)x] =
			    target.pixels[(size_t)(out->y + y) * (size_t)target_width + (size_t)(out->x + x)] | 0xff000000U;
	}
	paint_bitmap_release(&target);
	return 0;
}

/*
 * Draws the page up to a backdrop item inside the item's whole rectangle (within the target), and the item's filter over
 * it, into an opaque picture of the rectangle cut to the clip, in the target's pixels.  A rectangle of no pixels gives a
 * width of 0.  The caller frees the pixels.
 */
int
paint_software_backdrop(
	const struct paint_list *list,
	struct text_system *text,
	size_t at,
	const struct paint_scroll *scroll,
	int target_width,
	int target_height,
	const struct paint_clip *clip,
	const struct paint_video_state *video,
	struct paint_group_picture *out)
{
	const struct paint_item *item;

	item = wb_vector_at(&list->items, at);
	return software_page_picture(list, text, item, at, item, scroll, target_width, target_height, clip, video, out);
}

/*
 * Draws the page up to and with a group (start to end) inside the group's whole rectangle (within the target) into an
 * opaque picture of the rectangle cut to the clip, in the target's pixels.  A rectangle of no pixels gives a width of 0.
 * The caller frees the pixels.
 */
int
paint_software_page(
	const struct paint_list *list,
	struct text_system *text,
	size_t start,
	size_t end,
	const struct paint_scroll *scroll,
	int target_width,
	int target_height,
	const struct paint_clip *clip,
	const struct paint_video_state *video,
	struct paint_group_picture *out)
{
	const struct paint_item *group;

	group = wb_vector_at(&list->items, start);
	return software_page_picture(list, text, group, end + 1U, NULL, scroll, target_width, target_height, clip, video, out);
}

/*
 * Draws the first count items of the page inside the whole rectangle of rect (within the target), and then the backdrop
 * filter of filtered over it (NULL: none), into an opaque picture of the rectangle cut to the clip, in the target's
 * pixels.  A rectangle of no pixels gives a width of 0.  The caller frees the pixels.
 */
static int
software_page_picture(
	const struct paint_list *list,
	struct text_system *text,
	const struct paint_item *rect,
	size_t count,
	const struct paint_item *filtered,
	const struct paint_scroll *scroll,
	int target_width,
	int target_height,
	const struct paint_clip *clip,
	const struct paint_video_state *video,
	struct paint_group_picture *out)
{
	struct paint_video_state inner;
	struct paint_bitmap target;
	struct paint_clip region;
	layout_unit item_scroll;
	uint32_t canvas;
	int read_x;
	int read_y;
	int read_width;
	int read_height;
	int x;
	int y;
	int error;

	/* Its rectangle in the target: the part cut to the clip it changes, and the whole that its filter reads. */
	memset(out, 0, sizeof(*out));
	item_scroll = paint_item_scroll(scroll, rect);
	target.width = target_width;
	target.height = target_height;
	if (!software_region(&target, rect, item_scroll, clip, &out->x, &out->y, &out->width, &out->height))
		return 0;
	memset(&region, 0, sizeof(region));
	region.right = (float)target_width;
	region.bottom = (float)target_height;
	if (!software_region(&target, rect, item_scroll, &region, &read_x, &read_y, &read_width, &read_height)) {
		memset(out, 0, sizeof(*out));
		return 0;
	}

	/* What is painted before it, over the canvas, drawn inside the whole rectangle only (the earlier items' own clips apply). */
	error = paint_bitmap_create(&target, target_width, target_height);
	if (error != 0) {
		memset(out, 0, sizeof(*out));
		return error;
	}
	canvas = paint_canvas_pixel(list->canvas_color);
	for (y = read_y; y < read_y + read_height; y++) {
		for (x = read_x; x < read_x + read_width; x++)
			target.pixels[(size_t)y * (size_t)target_width + (size_t)x] = canvas;
	}
	region.left = (float)read_x;
	region.top = (float)read_y;
	region.right = (float)(read_x + read_width);
	region.bottom = (float)(read_y + read_height);
	region.pixel_left = read_x;
	region.pixel_top = read_y;
	region.pixel_right = read_x + read_width;
	region.pixel_bottom = read_y + read_height;
	memset(&inner, 0, sizeof(inner));
	if (video != NULL) {
		inner.picture = video->picture;
		inner.picture_context = video->picture_context;
	}
	error = software_items(list, text, 0, count, scroll, &target, &inner, NULL, &region);
	if (error == 0 && filtered != NULL)
		error = software_backdrop(&target, filtered, paint_item_scroll(scroll, filtered), clip);
	if (error == 0) {
		out->pixels = malloc((size_t)out->width * (size_t)out->height * sizeof(uint32_t));
		if (out->pixels == NULL)
			error = ENOMEM;
	}
	if (error != 0) {
		paint_bitmap_release(&target);
		memset(out, 0, sizeof(*out));
		return error;
	}

	/* The rectangle's pixels, opaque. */
	for (y = 0; y < out->height; y++) {
		for (x = 0; x < out->width; x++)
			out->pixels[(size_t)y * (size_t)out->width + (size_t)x] =
			    target.pixels[(size_t)(out->y + y) * (size_t)target_width + (size_t)(out->x + x)] | 0xff000000U;
	}
	paint_bitmap_release(&target);
	return 0;
}

/* Fills a rectangle, its edges covering the pixels they cross by area. */
static void
software_rect(
	struct paint_bitmap *bitmap,
	const struct paint_item *item,
	layout_unit scroll_y,
	const struct paint_clip *clip)
{
	float left;
	float top;
	float right;
	float bottom;
	float coverage_x;
	float edge;
	float coverage_y;
	struct vec_rrect shape;
	struct vec_rrect inner;
	float band_top;
	float band_bottom;
	float corner_left;
	float corner_right;
	float plain_from;
	float plain_to;
	int corner;
	int corner_row;
	uint32_t *row;
	int opaque;
	int fast;
	int fast_x;
	int fast_end;
	int inner_x;
	int inner_end;
	int hole_left;
	int hole_right;
	int hole_row;
	int ring_row;
	float ring;
	float straight_top;
	float straight_bottom;
	int first_x;
	int last_x;
	int first_y;
	int last_y;
	int x;
	int y;

	/* A piece of a blurred shadow takes its coverage from the shadow. */
	if (item->shadow != NULL) {
		software_shadow_rect(bitmap, item, scroll_y, clip);
		return;
	}

	/* The rectangle in pixels, scrolled, and cut to the clip. */
	left = floorf(layout_to_px(item->x) + 0.5f);
	top = floorf(software_units_to_px((int64_t)item->y - (int64_t)scroll_y) + 0.5f);
	right = floorf(software_units_to_px((int64_t)item->x + (int64_t)item->width) + 0.5f);
	bottom = floorf(software_units_to_px((int64_t)item->y - (int64_t)scroll_y + (int64_t)item->height) + 0.5f);
	shape.rect.left = left;
	shape.rect.top = top;
	shape.rect.right = right;
	shape.rect.bottom = bottom;
	for (corner = 0; corner < 4; corner++) {
		shape.radii[corner][0] = item->rounded ? layout_to_px(item->radius[corner][0]) : 0.0f;
		shape.radii[corner][1] = item->rounded ? layout_to_px(item->radius[corner][1]) : 0.0f;
	}

	/* A ring's hole: the shape inset by the ring, its radii less it, and the rows between its corners, which the ring only crosses at the sides. */
	ring = paint_ring_pixels(item, shape.rect.right - shape.rect.left, shape.rect.bottom - shape.rect.top);
	inner = shape;
	inner.rect.left += ring;
	inner.rect.top += ring;
	inner.rect.right -= ring;
	inner.rect.bottom -= ring;
	for (corner = 0; corner < 4; corner++) {
		inner.radii[corner][0] = fmaxf(shape.radii[corner][0] - ring, 0.0f);
		inner.radii[corner][1] = fmaxf(shape.radii[corner][1] - ring, 0.0f);
	}
	straight_top = inner.rect.top + fmaxf(inner.radii[0][1], inner.radii[1][1]);
	straight_bottom = inner.rect.bottom - fmaxf(inner.radii[2][1], inner.radii[3][1]);
	hole_left = (int)inner.rect.left;
	hole_right = (int)inner.rect.right;
	if (left < clip->left)
		left = clip->left;
	if (top < clip->top)
		top = clip->top;
	if (right > clip->right)
		right = clip->right;
	if (bottom > clip->bottom)
		bottom = clip->bottom;
	if (right <= left || bottom <= top)
		return;

	/* The pixels it touches, within the bitmap. */
	first_x = software_floor_int(left);
	last_x = software_ceil_int(right);
	first_y = software_floor_int(top);
	last_y = software_ceil_int(bottom);
	if (first_x < 0)
		first_x = 0;
	if (first_y < 0)
		first_y = 0;
	if (last_x > bitmap->width)
		last_x = bitmap->width;
	if (last_y > bitmap->height)
		last_y = bitmap->height;

	/*
	 * An opaque color without the clips' corners gives a pixel wholly
	 * inside the rectangle the color itself (the blend of a whole coverage
	 * of alpha 255 is exactly the color), so those pixels are stored
	 * outright: the columns [fast_x, fast_end) of a row wholly inside.
	 */
	opaque = (item->color >> 24) == 255U && clip->round_count == 0;
	band_top = shape.rect.top;
	band_bottom = shape.rect.bottom;
	corner_left = shape.rect.left;
	corner_right = shape.rect.right;
	if (item->rounded) {
		/* A rounded rectangle's corners reach as far down and in as its larger radii. */
		band_top += shape.radii[0][1] > shape.radii[1][1] ? shape.radii[0][1] : shape.radii[1][1];
		band_bottom -= shape.radii[2][1] > shape.radii[3][1] ? shape.radii[2][1] : shape.radii[3][1];
		corner_left += shape.radii[0][0] > shape.radii[3][0] ? shape.radii[0][0] : shape.radii[3][0];
		corner_right -= shape.radii[1][0] > shape.radii[2][0] ? shape.radii[1][0] : shape.radii[2][0];
	}
	inner_x = (int)ceilf(left);
	inner_end = (int)floorf(right);
	if (inner_x < first_x)
		inner_x = first_x;
	if (inner_end > last_x)
		inner_end = last_x;

	/*
	 * Each pixel takes the color by the share of its square the rectangle
	 * covers (less what its own rounded corners and the clips' corners
	 * leave).  Only a pixel in a row of the corners' bands and in the
	 * columns they reach has a centre in a corner's box, so only those
	 * pixels ask for the rounded rectangle's own coverage.
	 */
	for (y = first_y; y < last_y; y++) {
		coverage_y = software_overlap(top, bottom, y);
		software_clip_plain(clip, y, &plain_from, &plain_to);
		corner_row = item->rounded && !((float)y >= band_top && (float)(y + 1) <= band_bottom);
		fast_x = inner_x;
		fast_end = inner_end;
		if (corner_row) {
			if (fast_x < (int)ceilf(corner_left))
				fast_x = (int)ceilf(corner_left);
			if (fast_end > (int)floorf(corner_right))
				fast_end = (int)floorf(corner_right);
		}
		/* A ring's rows between its hole's corners skip the hole; its other rows take each pixel's share of the ring. */
		hole_row = ring > 0.0f && (float)y >= straight_top && (float)(y + 1) <= straight_bottom;
		ring_row = ring > 0.0f && !hole_row;
		fast = opaque && ring == 0.0f && coverage_y >= 1.0f && fast_x < fast_end;
		for (x = first_x; x < last_x; x++) {
			if (hole_row && x >= hole_left && x < hole_right) {
				x = hole_right - 1;
				continue;
			}
			if (fast && x == fast_x) {
				row = &bitmap->pixels[(size_t)y * (size_t)bitmap->width];
				for (; x < fast_end; x++)
					row[x] = item->color;
				x--;
				continue;
			}
			edge = software_overlap(left, right, x) * coverage_y;
			coverage_x = edge;
			if (ring_row) {
				float own = vec_rrect_ring_coverage(&shape, &inner, (float)x, (float)y);
				if (own < coverage_x)
					coverage_x = own;
			} else if (corner_row && ((float)x < corner_left || (float)(x + 1) > corner_right)) {
				float own = vec_rrect_coverage(&shape, (float)x, (float)y);
				if (own < coverage_x)
					coverage_x = own;
			}
			if (!((float)x + 0.5f >= plain_from && (float)x + 0.5f < plain_to))
				coverage_x *= software_clip_within(clip, x, y, edge);
			software_blend(bitmap, x, y, item->color, coverage_x, 1);
		}
	}
}

/*
 * Fills a piece of a blurred shadow: the pixels of the rectangle (on whole
 * pixels, cut to the clip) take the color by the share of the shadow's shape
 * that a Gaussian centred on the pixel covers.  What depends on the column
 * alone is found once for a run of columns and what depends on the row alone
 * once for the row, so that a pixel costs a product (or, where its window
 * meets a corner, the sum over the rows' samples).
 */
static void
software_shadow_rect(
	struct paint_bitmap *bitmap,
	const struct paint_item *item,
	layout_unit scroll_y,
	const struct paint_clip *clip)
{
	struct software_shadow shadow;
	struct software_shadow_row row;
	struct software_shadow_column columns[SOFTWARE_SHADOW_RUN];
	float sigma;
	float left;
	float top;
	float right;
	float bottom;
	float coverage_x;
	float edge;
	float coverage_y;
	float plain_from;
	float plain_to;
	float share;
	int first_x;
	int last_x;
	int first_y;
	int last_y;
	int run_end;
	int column;
	int inset;
	int x;
	int y;

	/* The rectangle in pixels, scrolled, and cut to the clip. */
	left = floorf(layout_to_px(item->x) + 0.5f);
	top = floorf(software_units_to_px((int64_t)item->y - (int64_t)scroll_y) + 0.5f);
	right = floorf(software_units_to_px((int64_t)item->x + (int64_t)item->width) + 0.5f);
	bottom = floorf(software_units_to_px((int64_t)item->y - (int64_t)scroll_y + (int64_t)item->height) + 0.5f);
	if (left < clip->left)
		left = clip->left;
	if (top < clip->top)
		top = clip->top;
	if (right > clip->right)
		right = clip->right;
	if (bottom > clip->bottom)
		bottom = clip->bottom;
	if (right <= left || bottom <= top)
		return;

	/* The pixels it touches, within the bitmap. */
	first_x = software_floor_int(left);
	last_x = software_ceil_int(right);
	first_y = software_floor_int(top);
	last_y = software_ceil_int(bottom);
	if (first_x < 0)
		first_x = 0;
	if (first_y < 0)
		first_y = 0;
	if (last_x > bitmap->width)
		last_x = bitmap->width;
	if (last_y > bitmap->height)
		last_y = bitmap->height;

	/* The shadow's shape and deviation, and whether it covers what the shape leaves. */
	paint_shadow_shape(item, scroll_y, &shadow.shape);
	sigma = layout_to_px(item->shadow->deviation);
	inset = item->shadow->inset;

	/* An inset shadow without blur covers what the shape leaves of each pixel by area. */
	if (sigma <= 0.0f) {
		for (y = first_y; y < last_y; y++) {
			coverage_y = software_overlap(top, bottom, y);
			software_clip_plain(clip, y, &plain_from, &plain_to);
			for (x = first_x; x < last_x; x++) {
				edge = software_overlap(left, right, x) * coverage_y;
				coverage_x = edge * (1.0f - vec_rrect_coverage(&shadow.shape, (float)x, (float)y));
				if (!((float)x + 0.5f >= plain_from && (float)x + 0.5f < plain_to))
					coverage_x *= software_clip_within(clip, x, y, edge);
				software_blend(bitmap, x, y, item->color, coverage_x, 1);
			}
		}
		return;
	}
	software_shadow_prepare(&shadow, sigma);

	/* Each run of columns, and in it each pixel by the shadow's coverage there, or what it leaves for an inset one (and the clips' corners'). */
	for (x = first_x; x < last_x; x = run_end) {
		run_end = last_x - x > SOFTWARE_SHADOW_RUN ? x + SOFTWARE_SHADOW_RUN : last_x;
		software_shadow_columns(&shadow, x, run_end - x, columns);
		for (y = first_y; y < last_y; y++) {
			coverage_y = software_overlap(top, bottom, y);
			software_shadow_row(&shadow, (float)y, &row);
			if (row.empty && !inset)
				continue;
			software_clip_plain(clip, y, &plain_from, &plain_to);
			for (column = x; column < run_end; column++) {
				edge = software_overlap(left, right, column) * coverage_y;
				if (edge <= 0.0f)
					continue;
				share = row.empty ? 0.0f : software_shadow_cover(&shadow, &row, &columns[column - x], (float)column);
				coverage_x = edge * (inset ? 1.0f - share : share);
				if (!((float)column + 0.5f >= plain_from && (float)column + 0.5f < plain_to))
					coverage_x *= software_clip_within(clip, column, y, edge);
				software_blend(bitmap, column, y, item->color, coverage_x, 1);
			}
		}
	}
}

/* Finds the left and right of a rounded rectangle at a height (each side's corner ellipse in its band). */
static void
software_shadow_span(
	const struct vec_rrect *shape,
	float y,
	float *left,
	float *right)
{
	float d;

	*left = shape->rect.left;
	*right = shape->rect.right;

	/* The left: the top left corner above its centre, else the bottom left one below its. */
	if (shape->radii[0][1] > 0.0f && y < shape->rect.top + shape->radii[0][1]) {
		d = (shape->rect.top + shape->radii[0][1] - y) / shape->radii[0][1];
		*left = shape->rect.left + shape->radii[0][0] * (1.0f - sqrtf(fmaxf(0.0f, 1.0f - d * d)));
	} else if (shape->radii[3][1] > 0.0f && y > shape->rect.bottom - shape->radii[3][1]) {
		d = (y - (shape->rect.bottom - shape->radii[3][1])) / shape->radii[3][1];
		*left = shape->rect.left + shape->radii[3][0] * (1.0f - sqrtf(fmaxf(0.0f, 1.0f - d * d)));
	}

	/* The right, with the top right and bottom right corners. */
	if (shape->radii[1][1] > 0.0f && y < shape->rect.top + shape->radii[1][1]) {
		d = (shape->rect.top + shape->radii[1][1] - y) / shape->radii[1][1];
		*right = shape->rect.right - shape->radii[1][0] * (1.0f - sqrtf(fmaxf(0.0f, 1.0f - d * d)));
	} else if (shape->radii[2][1] > 0.0f && y > shape->rect.bottom - shape->radii[2][1]) {
		d = (y - (shape->rect.bottom - shape->radii[2][1])) / shape->radii[2][1];
		*right = shape->rect.right - shape->radii[2][0] * (1.0f - sqrtf(fmaxf(0.0f, 1.0f - d * d)));
	}
}

/* Evaluates the error function, which is 1 (or -1) to the float's last digit from 4 on, without the exponential. */
static float
software_shadow_erf(
	float x)
{
	if (x >= 4.0f)
		return 1.0f;
	if (x <= -4.0f)
		return -1.0f;
	return vec_erf(x);
}

/* Sets a blurred shadow's scale and the bands of its rectangle where a window of rows or columns meets no corner. */
static void
software_shadow_prepare(
	struct software_shadow *shadow,
	float sigma)
{
	const struct vec_rrect *shape;

	shape = &shadow->shape;
	shadow->k = 0.70710678f / sigma;
	shadow->reach = (float)PAINT_SHADOW_REACH * sigma;
	shadow->band_top = shape->rect.top + fmaxf(shape->radii[0][1], shape->radii[1][1]);
	shadow->band_bottom = shape->rect.bottom - fmaxf(shape->radii[2][1], shape->radii[3][1]);
	shadow->band_left = shape->rect.left + fmaxf(shape->radii[0][0], shape->radii[3][0]);
	shadow->band_right = shape->rect.right - fmaxf(shape->radii[1][0], shape->radii[2][0]);
}

/* Finds what a run of columns' pixels share: whether the window of columns meets no corner, and the x error functions' difference. */
static void
software_shadow_columns(
	const struct software_shadow *shadow,
	int first,
	int count,
	struct software_shadow_column *columns)
{
	const struct vec_rrect *shape;
	float cx;
	int index;

	shape = &shadow->shape;
	for (index = 0; index < count; index++) {
		cx = (float)(first + index) + 0.5f;
		columns[index].plain = fmaxf(shape->rect.left, cx - shadow->reach) >= shadow->band_left &&
		    fminf(shape->rect.right, cx + shadow->reach) <= shadow->band_right;
		columns[index].value = software_shadow_erf((shape->rect.right - cx) * shadow->k) - software_shadow_erf((shape->rect.left - cx) * shadow->k);
	}
}

/*
 * Finds what a pixel row's pixels share: the window of rows the Gaussian reaches inside the rectangle (none: the
 * row is empty), whether it meets no corner, the y error functions' difference, and for a window that meets a
 * corner each sampled row's left and right, and its weight.
 */
static void
software_shadow_row(
	const struct software_shadow *shadow,
	float py,
	struct software_shadow_row *row)
{
	const struct vec_rrect *shape;
	float cy;
	float from;
	float to;
	float y;
	float t;
	int index;

	shape = &shadow->shape;
	cy = py + 0.5f;
	from = fmaxf(shape->rect.top, cy - shadow->reach);
	to = fminf(shape->rect.bottom, cy + shadow->reach);
	row->empty = !(to > from);
	if (row->empty)
		return;
	row->plain = from >= shadow->band_top && to <= shadow->band_bottom;
	row->value = software_shadow_erf((shape->rect.bottom - cy) * shadow->k) - software_shadow_erf((shape->rect.top - cy) * shadow->k);
	row->step = (to - from) / (float)SOFTWARE_SHADOW_ROWS;
	if (row->plain)
		return;

	/* The midpoint rule's rows. */
	for (index = 0; index < SOFTWARE_SHADOW_ROWS; index++) {
		y = from + row->step * ((float)index + 0.5f);
		software_shadow_span(shape, y, &row->left[index], &row->right[index]);
		t = (y - cy) * shadow->k;
		row->weight[index] = vec_exp(-t * t);
	}
}

/*
 * Measures the share of a pixel's centre that a rounded rectangle blurred by
 * a Gaussian covers: the Gaussian's weight inside the rectangle, within
 * PAINT_SHADOW_REACH deviations of the centre.  Where the window meets no
 * corner on one axis the rectangle is a plain one there and the weight is a
 * product of two error functions; otherwise the rows of the window are
 * summed by the midpoint rule, each row's span integrated along x exactly.
 * The shader evaluates the same steps.
 */
static float
software_shadow_cover(
	const struct software_shadow *shadow,
	const struct software_shadow_row *row,
	const struct software_shadow_column *column,
	float px)
{
	float cx;
	float sum;
	float value;
	int index;

	if (row->plain || column->plain) {
		value = 0.25f * column->value * row->value;
	} else {
		cx = px + 0.5f;
		sum = 0.0f;
		for (index = 0; index < SOFTWARE_SHADOW_ROWS; index++)
			sum += (software_shadow_erf((row->right[index] - cx) * shadow->k) - software_shadow_erf((row->left[index] - cx) * shadow->k)) * row->weight[index];
		value = sum * row->step * shadow->k * 0.28209479f;
	}

	/* Within 0 and 1. */
	if (value < 0.0f)
		value = 0.0f;
	if (value > 1.0f)
		value = 1.0f;
	return value;
}

/*
 * Finds where a place (in texels, a texel's centre at its index plus a half)
 * falls along one axis of a rectangle of size texels: the texel to the left
 * of it (or above), the next one, and the nearness to the next by 256ths.
 */
static void
software_texel_axis(
	float place,
	int size,
	struct software_texel_axis *axis)
{
	float near;

	/* The texel before the place, within the rectangle, and the next (the last repeats at the edge). */
	near = place - 0.5f;
	if (near < 0.0f)
		near = 0.0f;
	if (near > (float)(size - 1))
		near = (float)(size - 1);
	axis->first = (int)near;
	axis->weight = (int)((near - (float)axis->first) * 256.0f + 0.5f);
	axis->second = axis->first + 1 < size ? axis->first + 1 : axis->first;
}

/*
 * The color of an image between its texels: the four texels around a place
 * (in rows row0 and row1, at the columns and nearness across and down give)
 * mixed by their nearness (bilinear), their colors weighed by their alphas,
 * as the GPU's sampler mixes the premultiplied texels.  Returns the straight
 * 0xAARRGGBB.
 */
static uint32_t
software_bilinear(
	const uint32_t *row0,
	const uint32_t *row1,
	const struct software_texel_axis *across,
	const struct software_texel_axis *down)
{
	uint32_t texels[4];
	uint32_t weights[4];
	uint32_t alpha;
	uint32_t sum[4];
	uint32_t shift;
	uint32_t share;
	uint32_t pixel_alpha;
	int wx;
	int wy;
	int at;

	/* The texel to the upper left of the place, the next ones, and the nearness by 256ths. */
	wx = across->weight;
	wy = down->weight;
	texels[0] = row0[across->first];
	if (wx == 0 && wy == 0)
		return texels[0];
	texels[1] = row0[across->second];
	texels[2] = row1[across->first];
	texels[3] = row1[across->second];
	weights[0] = (uint32_t)((256 - wx) * (256 - wy));
	weights[1] = (uint32_t)(wx * (256 - wy));
	weights[2] = (uint32_t)((256 - wx) * wy);
	weights[3] = (uint32_t)(wx * wy);

	/* The alpha, and each color weighed by its texel's alpha (sums of up to 255 * 255 * 65536 fit 32 bits only after a shift). */
	alpha = 0U;
	sum[0] = sum[1] = sum[2] = 0U;
	for (at = 0; at < 4; at++) {
		pixel_alpha = texels[at] >> 24;
		share = weights[at] * pixel_alpha >> 8;
		alpha += weights[at] * pixel_alpha;
		sum[0] += ((texels[at] >> 16) & 0xffU) * share;
		sum[1] += ((texels[at] >> 8) & 0xffU) * share;
		sum[2] += (texels[at] & 0xffU) * share;
	}
	if (alpha == 0U)
		return 0U;

	/* Opaque texels (the weights sum to 65536) divide by a fixed 255 * 256, which needs no division. */
	if (alpha == 255U * 65536U)
		return 0xff000000U | (((sum[0] + 32640U) / 65280U) << 16) | (((sum[1] + 32640U) / 65280U) << 8) | ((sum[2] + 32640U) / 65280U);
	shift = alpha >> 8;

	/* So little alpha that it rounds to none: the pixel is transparent (and there is nothing to divide by). */
	if (shift == 0U)
		return 0U;
	sum[3] = (alpha + 32768U) >> 16;
	return (sum[3] << 24) | (((sum[0] + shift / 2U) / shift) << 16) | (((sum[1] + shift / 2U) / shift) << 8) | ((sum[2] + shift / 2U) / shift);
}

/*
 * Draws an image item: each pixel it touches takes the image's color under
 * the pixel's centre (mixed from the texels around it, its texels' alpha scaled by the item's, the opacity it
 * is drawn with), weighed by the share of its square the item's
 * rectangle (cut to the clip) covers, as a rectangle's pixels are.  The
 * GPU's fragment shader maps the pixels the same way, in the same
 * single-precision steps.
 */
static void
software_image(
	struct paint_bitmap *bitmap,
	const struct paint_item *item,
	layout_unit scroll_y,
	const struct paint_clip *clip)
{
	const struct img_bitmap *image;
	const struct img_mip *mip;
	struct img_bitmap shown;
	const struct software_texel_axis *place;
	struct software_texel_axis *columns;
	struct software_texel_axis across;
	struct software_texel_axis down;
	struct img_area_span stack_xspans[256];
	uint32_t stack_area_row[256];
	struct img_area_span *xspans;
	struct img_area_span yspan;
	uint32_t *area_row;
	const uint32_t *sample_pixels;
	const uint32_t *row0;
	const uint32_t *row1;
	size_t sample_stride;
	float origin_x;
	float origin_y;
	float box_width;
	float box_height;
	float scale_x;
	float scale_y;
	float sample_scale_x;
	float sample_scale_y;
	float min_scale;
	float left;
	float top;
	float right;
	float bottom;
	float coverage_x;
	float coverage_y;
	float plain_from;
	float plain_to;
	double area_low_x;
	double area_high_x;
	double area_low_y;
	double area_high_y;
	uint32_t texel;
	uint32_t fade;
	int texel_x;
	int texel_y;
	int texel_width;
	int texel_height;
	int sample_x;
	int sample_y;
	int sample_w;
	int sample_h;
	int first_x;
	int last_x;
	int first_y;
	int last_y;
	int col_count;
	int direct;
	int partial;
	int mip_level;
	int eligible;
	int use_area;
	int error;
	int run_from;
	int run_to;
	int u;
	int v;
	int x;
	int y;

	/* The stand-in of a video has no pixels to draw; a canvas's record or frame is drawn into pixels first (one that cannot be draws nothing). */
	image = item->image;
	if (!img_bitmap_drawn(image))
		return;

	/* A gradient's ramp is not stretched over the item: each pixel finds its own place in it. */
	if (image->ramp.kind != IMG_RAMP_NONE) {
		software_ramp(bitmap, item, scroll_y, clip);
		return;
	}
	if (image->record != NULL || image->drawn != NULL || image->shared != NULL) {
		error = canvas_shown(image, &shown);
		if (error != 0)
			return;
		image = &shown;
	}

	/* No row of a smooth picture is found yet. */
	row0 = NULL;
	row1 = NULL;

	fade = item->color >> 24;

	/* The texels stretched over the item: the whole image, or the rectangle of it the item names. */
	texel_x = 0;
	texel_y = 0;
	texel_width = image->width;
	texel_height = image->height;
	if (paint_item_texels(item)) {
		texel_x = item->texel_x;
		texel_y = item->texel_y;
		texel_width = item->texel_width;
		texel_height = item->texel_height;
	}

	/* The image's place and its texels to a pixel. */
	origin_x = floorf(layout_to_px(item->x) + 0.5f);
	origin_y = floorf(software_units_to_px((int64_t)item->y - (int64_t)scroll_y) + 0.5f);
	right = floorf(software_units_to_px((int64_t)item->x + (int64_t)item->width) + 0.5f);
	bottom = floorf(software_units_to_px((int64_t)item->y - (int64_t)scroll_y + (int64_t)item->height) + 0.5f);
	box_width = right - origin_x;
	box_height = bottom - origin_y;
	scale_x = box_width > 0.0f ? (float)texel_width / box_width : 0.0f;
	scale_y = box_height > 0.0f ? (float)texel_height / box_height : 0.0f;

	/* The rectangle in pixels, scrolled, and cut to the clip. */
	left = origin_x;
	top = origin_y;
	if (left < clip->left)
		left = clip->left;
	if (top < clip->top)
		top = clip->top;
	if (right > clip->right)
		right = clip->right;
	if (bottom > clip->bottom)
		bottom = clip->bottom;
	if (right <= left || bottom <= top)
		return;

	/* The pixels it touches, within the bitmap. */
	first_x = software_floor_int(left);
	last_x = software_ceil_int(right);
	first_y = software_floor_int(top);
	last_y = software_ceil_int(bottom);
	if (first_x < 0)
		first_x = 0;
	if (first_y < 0)
		first_y = 0;
	if (last_x > bitmap->width)
		last_x = bitmap->width;
	if (last_y > bitmap->height)
		last_y = bitmap->height;

	/* Selects a cached mip level or local area averaging when downscaling smoothly. */
	direct = scale_x == 1.0f && scale_y == 1.0f;
	sample_pixels = image->pixels;
	sample_stride = (size_t)image->width;
	sample_x = texel_x;
	sample_y = texel_y;
	sample_w = texel_width;
	sample_h = texel_height;
	sample_scale_x = scale_x;
	sample_scale_y = scale_y;
	use_area = 0;
	if (!direct && !item->nearest && (scale_x >= 2.0f || scale_y >= 2.0f)) {
		partial = 0;
		if (texel_x != 0 || texel_y != 0 || texel_width != image->width || texel_height != image->height)
			partial = 1;
		if (partial != 0) {
			use_area = 1;
		} else {
			min_scale = scale_x < scale_y ? scale_x : scale_y;
			mip_level = img_mip_level((double)min_scale);
			mip = NULL;
			if (mip_level > 0) {
				mip = img_bitmap_mip(image, mip_level);
				if (mip != NULL) {
					sample_pixels = mip->pixels;
					sample_stride = (size_t)mip->width;
					sample_x = 0;
					sample_y = 0;
					sample_w = mip->width;
					sample_h = mip->height;
					sample_scale_x = box_width > 0.0f ? (float)mip->width / box_width : 0.0f;
					sample_scale_y = box_height > 0.0f ? (float)mip->height / box_height : 0.0f;
				} else {
					eligible = img_bitmap_mip_eligible(image);
					if (eligible == 0)
						use_area = 1;
				}
			}
			if ((sample_scale_x >= 2.0f || sample_scale_y >= 2.0f) && (mip_level == 0 || mip != NULL))
				use_area = 1;
		}
	}

	/* A scaled image's columns of texels or precomputed area spans, found once for its rows. */
	col_count = last_x - first_x;
	columns = NULL;
	xspans = NULL;
	area_row = NULL;
	if (!direct && !item->nearest && use_area == 0 && col_count > 0) {
		columns = malloc((size_t)col_count * sizeof(*columns));
		for (x = first_x; columns != NULL && x < last_x; x++)
			software_texel_axis(((float)x + 0.5f - origin_x) * sample_scale_x, sample_w, &columns[x - first_x]);
	}
	if (!direct && !item->nearest && use_area != 0 && col_count > 0) {
		if (col_count <= 256) {
			xspans = stack_xspans;
			area_row = stack_area_row;
		} else {
			xspans = malloc((size_t)col_count * sizeof(*xspans));
			area_row = malloc((size_t)col_count * sizeof(*area_row));
		}
		if (xspans != NULL && area_row != NULL) {
			for (x = first_x; x < last_x; x++) {
				area_low_x = (double)sample_x + ((double)x - (double)origin_x) * (double)sample_scale_x;
				area_high_x = (double)sample_x + ((double)(x + 1) - (double)origin_x) * (double)sample_scale_x;
				img_area_span_init(&xspans[x - first_x], sample_x, sample_x + sample_w, area_low_x, area_high_x);
			}
		} else {
			if (xspans != stack_xspans)
				free(xspans);
			if (area_row != stack_area_row)
				free(area_row);
			xspans = NULL;
			area_row = NULL;
		}
	}

	/* Each pixel: the image under its centre, by the share of its square covered.  An image drawn at its own size (on whole pixels) has a texel's centre under each pixel's, which it takes as it is. */
	for (y = first_y; y < last_y; y++) {
		coverage_y = software_overlap(top, bottom, y);
		software_clip_plain(clip, y, &plain_from, &plain_to);
		v = (int)floorf(((float)y + 0.5f - origin_y) * scale_y - PAINT_NEAREST_TIE);
		if (v < 0)
			v = 0;
		if (v > texel_height - 1)
			v = texel_height - 1;
		v += texel_y;
		if (!direct && !item->nearest && use_area == 0) {
			software_texel_axis(((float)y + 0.5f - origin_y) * sample_scale_y, sample_h, &down);
			row0 = sample_pixels + (size_t)(sample_y + down.first) * sample_stride + (size_t)sample_x;
			row1 = sample_pixels + (size_t)(sample_y + down.second) * sample_stride + (size_t)sample_x;
		} else if (!direct && !item->nearest && use_area != 0 && xspans != NULL && area_row != NULL) {
			area_low_y = (double)sample_y + ((double)y - (double)origin_y) * (double)sample_scale_y;
			area_high_y = (double)sample_y + ((double)(y + 1) - (double)origin_y) * (double)sample_scale_y;
			img_area_span_init(&yspan, sample_y, sample_y + sample_h, area_low_y, area_high_y);
			img_area_row(sample_pixels, sample_stride, xspans, col_count, &yspan, area_row);
		}

		/* A row an image at its own size covers wholly takes the texels in a run where the clip leaves the pixels whole. */
		run_from = last_x;
		run_to = last_x;
		if (direct && !item->tint && coverage_y >= 1.0f) {
			run_from = (int)ceilf(left);
			run_to = (int)floorf(right);
			if (run_from < first_x)
				run_from = first_x;
			if (run_to > last_x)
				run_to = last_x;
			if (plain_from - 0.5f > (float)run_from)
				run_from = (int)ceilf(plain_from - 0.5f);
			if (plain_to - 0.5f < (float)run_to)
				run_to = (int)ceilf(plain_to - 0.5f);
		}
		for (x = first_x; x < last_x; x++) {
			if (x == run_from && run_from < run_to) {
				software_image_run(bitmap, y, run_from, run_to, image->pixels + (size_t)v * (size_t)image->width + (size_t)(texel_x + run_from - (int)origin_x), fade);
				x = run_to - 1;
				continue;
			}
			coverage_x = software_overlap(left, right, x);
			if (direct || item->nearest) {
				u = (int)floorf(((float)x + 0.5f - origin_x) * scale_x - PAINT_NEAREST_TIE);
				if (u < 0)
					u = 0;
				if (u > texel_width - 1)
					u = texel_width - 1;
				u += texel_x;
				texel = image->pixels[(size_t)v * (size_t)image->width + (size_t)u];
			} else if (use_area != 0) {
				if (area_row != NULL) {
					texel = area_row[x - first_x];
				} else {
					area_low_x = (double)sample_x + ((double)x - (double)origin_x) * (double)sample_scale_x;
					area_high_x = (double)sample_x + ((double)(x + 1) - (double)origin_x) * (double)sample_scale_x;
					area_low_y = (double)sample_y + ((double)y - (double)origin_y) * (double)sample_scale_y;
					area_high_y = (double)sample_y + ((double)(y + 1) - (double)origin_y) * (double)sample_scale_y;
					texel = img_sample_area(sample_pixels,
								sample_stride,
								sample_x,
								sample_y,
								sample_x + sample_w,
								sample_y + sample_h,
								area_low_x,
								area_high_x,
								area_low_y,
								area_high_y);
				}
			} else {
				place = columns != NULL ? &columns[x - first_x] : &across;
				if (columns == NULL)
					software_texel_axis(((float)x + 0.5f - origin_x) * sample_scale_x, sample_w, &across);
				texel = software_bilinear(row0, row1, place, &down);
			}
			software_image_pixel(bitmap, item, clip, x, y, texel, coverage_x, coverage_y, plain_from, plain_to);
		}
	}
	free(columns);
	if (xspans != stack_xspans)
		free(xspans);
	if (area_row != stack_area_row)
		free(area_row);
}

/*
 * Lays an image's color for a pixel over the bitmap: its color replaced by the item's for a mask, its alpha scaled by
 * the item's (the opacity it is drawn with), weighed by the share of the pixel's square the item covers (coverage_x by
 * coverage_y) and the rounded clips leave of it (a row's centres from plain_from to plain_to are reached by none).
 */
static void
software_image_pixel(
	struct paint_bitmap *bitmap,
	const struct paint_item *item,
	const struct paint_clip *clip,
	int x,
	int y,
	uint32_t texel,
	float coverage_x,
	float coverage_y,
	float plain_from,
	float plain_to)
{
	float coverage;
	uint32_t fade;

	/* The mask's color and the item's alpha. */
	if (item->tint)
		texel = (item->color & 0x00ffffffU) | (texel & 0xff000000U);
	fade = item->color >> 24;
	if (fade != 255U)
		texel = (texel & 0x00ffffffU) | ((((texel >> 24) * fade + 127U) / 255U) << 24);
	if (!((float)x + 0.5f >= plain_from && (float)x + 0.5f < plain_to))
		coverage_x *= software_clip_within(clip, x, y, coverage_x * coverage_y);

	/* An opaque texel over the whole pixel takes its place, as software_blend would leave it. */
	coverage = coverage_x * coverage_y;
	if (coverage >= 1.0f && texel >> 24 == 255U)
		bitmap->pixels[(size_t)y * (size_t)bitmap->width + (size_t)x] = texel;
	else
		software_blend(bitmap, x, y, texel, coverage, 0);
}

/*
 * Draws a gradient's ramp item: each pixel it touches inside the clip takes the ramp's color at its centre's place,
 * mixed between the two texels around it, covering the pixel as an image item does.  The GPU's gradient shader finds
 * the places in the same single-precision steps.  Only the pixels drawn are colored, whatever the item's size.
 */
static void
software_ramp(
	struct paint_bitmap *bitmap,
	const struct paint_item *item,
	layout_unit scroll_y,
	const struct paint_clip *clip)
{
	const struct img_bitmap *image;
	const uint32_t *texels;
	struct software_texel_axis across;
	struct software_texel_axis down;
	float place[4];
	float origin_x;
	float origin_y;
	float left;
	float top;
	float right;
	float bottom;
	float coverage_x;
	float coverage_y;
	float plain_from;
	float plain_to;
	float position;
	float point_x;
	float point_y;
	float u;
	uint32_t texel;
	int first_x;
	int last_x;
	int first_y;
	int last_y;
	int row;
	int x;
	int y;

	/* The item's whole pixels, as an image's, and what places the ramp on them. */
	image = item->image;
	origin_x = floorf(layout_to_px(item->x) + 0.5f);
	origin_y = floorf(software_units_to_px((int64_t)item->y - (int64_t)scroll_y) + 0.5f);
	right = floorf(software_units_to_px((int64_t)item->x + (int64_t)item->width) + 0.5f);
	bottom = floorf(software_units_to_px((int64_t)item->y - (int64_t)scroll_y + (int64_t)item->height) + 0.5f);
	if (right <= origin_x || bottom <= origin_y)
		return;
	img_ramp_place(&image->ramp, origin_x, origin_y, right - origin_x, bottom - origin_y, place);

	/* Cut to the clip, and the pixels touched within the bitmap. */
	left = origin_x;
	top = origin_y;
	if (left < clip->left)
		left = clip->left;
	if (top < clip->top)
		top = clip->top;
	if (right > clip->right)
		right = clip->right;
	if (bottom > clip->bottom)
		bottom = clip->bottom;
	if (right <= left || bottom <= top)
		return;
	first_x = software_floor_int(left);
	last_x = software_ceil_int(right);
	first_y = software_floor_int(top);
	last_y = software_ceil_int(bottom);
	if (first_x < 0)
		first_x = 0;
	if (first_y < 0)
		first_y = 0;
	if (last_x > bitmap->width)
		last_x = bitmap->width;
	if (last_y > bitmap->height)
		last_y = bitmap->height;

	/* A row of the ramp is read along itself alone. */
	down.first = 0;
	down.second = 0;
	down.weight = 0;
	for (y = first_y; y < last_y; y++) {
		coverage_y = software_overlap(top, bottom, y);
		software_clip_plain(clip, y, &plain_from, &plain_to);
		point_y = ((float)y + 0.5f - place[1]) * place[3];
		for (x = first_x; x < last_x; x++) {
			coverage_x = software_overlap(left, right, x);
			point_x = ((float)x + 0.5f - place[0]) * place[2];
			u = software_ramp_u(&image->ramp, point_x, point_y);

			/* The row the place is in and the texels of it around the place. */
			position = u * (float)image->ramp.rows * (float)(IMG_RAMP_WIDTH - 1);
			row = (int)floorf(position / (float)(IMG_RAMP_WIDTH - 1));
			if (row > image->ramp.rows - 1)
				row = image->ramp.rows - 1;
			software_texel_axis(position - (float)row * (float)(IMG_RAMP_WIDTH - 1) + 0.5f, IMG_RAMP_WIDTH, &across);
			texels = image->pixels + (size_t)row * IMG_RAMP_WIDTH;
			texel = software_bilinear(texels, texels, &across, &down);
			software_image_pixel(bitmap, item, clip, x, y, texel, coverage_x, coverage_y, plain_from, plain_to);
		}
	}
}

/* Where along its ramp (0 to 1) a point of a gradient is read, from the point p of struct img_ramp. */
static float
software_ramp_u(
	const struct img_ramp *ramp,
	float x,
	float y)
{
	float t;
	float u;

	/* Along the line, from the center, or around it (the center itself at the top). */
	t = x + y;
	if (ramp->kind == IMG_RAMP_RADIAL) {
		t = sqrtf(x * x + y * y);
	} else if (ramp->kind == IMG_RAMP_CONIC) {
		t = 0.0f;
		if (x != 0.0f || y != 0.0f)
			t = atan2f(x, -y) * SOFTWARE_TURNS_PER_RADIAN;
		t -= ramp->turn;
		t -= floorf(t);
	}

	/* The place between the first and the last stop, folded over or held within them. */
	u = t * ramp->factor + ramp->bias;
	if (ramp->repeating)
		u -= floorf(u);

	/* A place that is not a number takes the last color. */
	if (isnan(u))
		return 1.0f;
	if (u < 0.0f)
		return 0.0f;
	if (u > 1.0f)
		return 1.0f;

	/* Succeeded: the place. */
	return u;
}

/*
 * Draws a run of whole pixels of a row from a run of texels, one for one,
 * faded by the opacity the image is drawn with: as software_blend draws a
 * pixel wholly covered, an opaque texel taking the pixel's place and a
 * transparent one leaving it.
 */
static void
software_image_run(
	struct paint_bitmap *bitmap,
	int y,
	int from,
	int to,
	const uint32_t *texels,
	uint32_t fade)
{
	uint32_t *pixel;
	uint32_t texel;
	int x;

	/* Each pixel of the run, from the texel under it. */
	pixel = bitmap->pixels + (size_t)y * (size_t)bitmap->width + (size_t)from;
	for (x = from; x < to; x++, pixel++, texels++) {
		texel = *texels;
		if (fade != 255U)
			texel = (texel & 0x00ffffffU) | ((((texel >> 24) * fade + 127U) / 255U) << 24);
		if (texel >> 24 == 255U)
			*pixel = texel;
		else if (texel >> 24 != 0U)
			software_blend(bitmap, x, y, texel, 1.0f, 0);
	}
}

/*
 * Decides whether a video item gets a hole in a drawing, and if so which
 * pixels: the item's rectangle as an image's is (its edges on whole
 * pixels), cut to the clip, and rounded inward to whole pixels, so that
 * what shows through is never more than the layer covers.  A video is
 * given one when the drawing says the layer has a picture, the layer has
 * no hole in this drawing yet and there is room to record it.  Whether the
 * page lets a layer show it (layer_ok) is not asked here: the page asks
 * for a layer, and gives it up, by that; until the pictures come in the
 * CPU's memory again the layer has the only picture of the time (the CPU's
 * is from before the layer).  The hole is recorded in the drawing's
 * state with the share of the video's rectangle it shows.  Reports whether
 * a hole is made (the caller then paints it); otherwise the caller paints
 * the video black.
 */
int
paint_video_hole(
	const struct paint_item *item,
	layout_unit scroll_y,
	const struct paint_clip *clip,
	struct paint_video_state *video,
	int *first_x,
	int *first_y,
	int *last_x,
	int *last_y)
{
	struct paint_video_layer *layer;
	float origin_x;
	float origin_y;
	float far_x;
	float far_y;
	float left;
	float top;
	float right;
	float bottom;
	size_t index;
	int ready;

	/* A drawing that shows no layer, or has no room for its hole. */
	if (video == NULL || video->count >= video->capacity)
		return 0;

	/* The layer has a picture, and no hole of its own yet. */
	ready = 0;
	for (index = 0; index < video->ready_count; index++) {
		if (video->ready[index] == item->layer)
			ready = 1;
	}
	if (!ready)
		return 0;
	for (index = 0; index < video->count; index++) {
		if (video->layers[index].id == item->layer)
			return 0;
	}

	/* The rectangle's edges on whole pixels, as an image's are. */
	origin_x = floorf(layout_to_px(item->x) + 0.5f);
	origin_y = floorf(software_units_to_px((int64_t)item->y - (int64_t)scroll_y) + 0.5f);
	far_x = floorf(software_units_to_px((int64_t)item->x + (int64_t)item->width) + 0.5f);
	far_y = floorf(software_units_to_px((int64_t)item->y - (int64_t)scroll_y + (int64_t)item->height) + 0.5f);
	if (far_x <= origin_x || far_y <= origin_y)
		return 0;

	/* Cut to the clip, then inward to whole pixels. */
	left = origin_x;
	top = origin_y;
	right = far_x;
	bottom = far_y;
	if (left < clip->left)
		left = clip->left;
	if (top < clip->top)
		top = clip->top;
	if (right > clip->right)
		right = clip->right;
	if (bottom > clip->bottom)
		bottom = clip->bottom;
	*first_x = software_ceil_int(left);
	*first_y = software_ceil_int(top);
	*last_x = software_floor_int(right);
	*last_y = software_floor_int(bottom);
	if (*last_x <= *first_x || *last_y <= *first_y)
		return 0;

	/* The hole and the share of the video it shows. */
	layer = &video->layers[video->count++];
	layer->id = item->layer;
	layer->x = *first_x;
	layer->y = *first_y;
	layer->width = *last_x - *first_x;
	layer->height = *last_y - *first_y;
	layer->src_x = (double)((float)*first_x - origin_x) / (double)(far_x - origin_x);
	layer->src_y = (double)((float)*first_y - origin_y) / (double)(far_y - origin_y);
	layer->src_width = (double)layer->width / (double)(far_x - origin_x);
	layer->src_height = (double)layer->height / (double)(far_y - origin_y);
	return 1;
}

/*
 * Tells whether an item (a backdrop filter) reaches into a hole the drawing
 * made for a layer.  The filter has no pixels of the layer to work on, and
 * would cover the layer by what it makes of the hole: it is not drawn, and
 * the layer shows as it is until the page draws the video itself.  The
 * item's edges are taken on whole pixels, as they are drawn and as a hole's
 * are: a filter that only touches the video's edge is drawn.
 */
int
paint_video_hole_meets(
	const struct paint_item *item,
	layout_unit scroll_y,
	const struct paint_video_state *video)
{
	const struct paint_video_layer *hole;
	float left;
	float top;
	float right;
	float bottom;
	size_t index;

	/* A drawing without layers has no hole. */
	if (video == NULL)
		return 0;

	/* The item's edges on whole pixels. */
	left = floorf(layout_to_px(item->x) + 0.5f);
	top = floorf(software_units_to_px((int64_t)item->y - (int64_t)scroll_y) + 0.5f);
	right = floorf(software_units_to_px((int64_t)item->x + (int64_t)item->width) + 0.5f);
	bottom = floorf(software_units_to_px((int64_t)item->y - (int64_t)scroll_y + (int64_t)item->height) + 0.5f);

	/* Its rectangle against each hole's. */
	for (index = 0; index < video->count; index++) {
		hole = &video->layers[index];
		if (left < (float)(hole->x + hole->width) && (float)hole->x < right &&
		    top < (float)(hole->y + hole->height) && (float)hole->y < bottom)
			return 1;
	}
	return 0;
}

/*
 * Tells whether a group (the items after start, up to end) holds a video
 * whose layer has a picture.  The group is then only its items: drawn apart
 * it could not hold the hole.  A group that is turned or moved is drawn
 * apart all the same (its items are not where it shows them).
 */
int
paint_group_shows_layer(
	const struct paint_list *list,
	size_t start,
	size_t end,
	const struct paint_video_state *video)
{
	const struct paint_item *item;
	size_t index;
	size_t layer;

	/* A drawing without layers, or a group with a transform. */
	item = wb_vector_at(&list->items, start);
	if (video == NULL || video->ready_count == 0U || item->transformed)
		return 0;

	/* Each video in it. */
	for (index = start + 1U; index < end; index++) {
		item = wb_vector_at(&list->items, index);
		if (item->kind != PAINT_VIDEO)
			continue;
		for (layer = 0; layer < video->ready_count; layer++) {
			if (video->ready[layer] == item->layer)
				return 1;
		}
	}
	return 0;
}

/*
 * Finds the picture the CPU holds for a video item (the drawing's state
 * gives it): scaled to the whole pixels the item's rectangle covers, but
 * not beyond the size of the video itself (the image stretches it over the
 * rectangle).  NULL when the drawing shows none, or the layer has none.
 */
const struct img_bitmap *
paint_video_picture(
	const struct paint_item *item,
	layout_unit scroll_y,
	struct paint_video_state *video)
{
	float origin_x;
	float origin_y;
	float far_x;
	float far_y;
	int width;
	int height;

	/* A drawing that shows no picture of the CPU's, or an item with no layer. */
	if (video == NULL || video->picture == NULL || item->layer == 0U)
		return NULL;

	/* The rectangle's edges on whole pixels, as an image's are. */
	origin_x = floorf(layout_to_px(item->x) + 0.5f);
	origin_y = floorf(software_units_to_px((int64_t)item->y - (int64_t)scroll_y) + 0.5f);
	far_x = floorf(software_units_to_px((int64_t)item->x + (int64_t)item->width) + 0.5f);
	far_y = floorf(software_units_to_px((int64_t)item->y - (int64_t)scroll_y + (int64_t)item->height) + 0.5f);
	if (far_x <= origin_x || far_y <= origin_y)
		return NULL;
	width = software_floor_int(far_x - origin_x);
	height = software_floor_int(far_y - origin_y);

	/* No larger than the video: more pixels would add nothing. */
	if (item->video_width > 0 && width > item->video_width)
		width = item->video_width;
	if (item->video_height > 0 && height > item->video_height)
		height = item->video_height;
	return video->picture(video->picture_context, item->layer, width, height);
}

/* Scales every channel of a premultiplied pixel, its alpha too, by a share from 0 to 1. */
static uint32_t
software_fade(
	uint32_t pixel,
	float keep)
{
	uint32_t faded;
	int shift;

	if (keep <= 0.0f)
		return 0U;
	faded = 0U;
	for (shift = 0; shift <= 24; shift += 8)
		faded |= (uint32_t)((float)((pixel >> shift) & 0xffU) * keep + 0.5f) << shift;
	return faded;
}

/* Draws a video item: transparent where a layer shows it, the picture the CPU holds where there is one, a black rectangle where none does. */
static void
software_video(
	struct paint_bitmap *bitmap,
	const struct paint_item *item,
	layout_unit scroll_y,
	const struct paint_clip *clip,
	struct paint_video_state *video)
{
	const struct img_bitmap *picture;
	struct paint_item black;
	struct paint_item shown;
	int first_x;
	int first_y;
	int last_x;
	int last_y;
	int x;
	int y;
	uint32_t *pixel;
	float cover;
	float opacity;

	/*
	 * The hole: (0, 0, 0, 0) inside the rounded corners of the clip, the page kept outside them, and faded by the share cut in
	 * between.  A translucent video's hole keeps the page by what the video lets through, so that the layer shows through as
	 * the video would over the page.
	 */
	if (paint_video_hole(item, scroll_y, clip, video, &first_x, &first_y, &last_x, &last_y)) {
		opacity = (float)(item->color >> 24) / 255.0f;
		for (y = first_y; y < last_y && y < bitmap->height; y++) {
			for (x = first_x; x < last_x && x < bitmap->width; x++) {
				pixel = &bitmap->pixels[(size_t)y * (size_t)bitmap->width + (size_t)x];
				cover = clip->round_count > 0 ? opacity * paint_clip_cover(clip, x, y) : opacity;
				*pixel = cover >= 1.0f ? 0U : software_fade(*pixel, 1.0f - cover);
			}
		}
		return;
	}

	/* The picture the CPU holds is drawn as an image over the rectangle. */
	picture = paint_video_picture(item, scroll_y, video);
	if (picture != NULL) {
		shown = *item;
		shown.kind = PAINT_IMAGE;
		shown.image = picture;
		software_image(bitmap, &shown, scroll_y, clip);
		return;
	}

	/* No layer: the video's rectangle in black. */
	black = *item;
	black.kind = PAINT_RECT;
	black.color = item->color & 0xff000000U;
	software_rect(bitmap, &black, scroll_y, clip);
}

/*
 * Tells what a renderer does about a glyph its text system cannot make: 0 to leave it out and draw the rest, said once on
 * standard error, or ENOMEM, which ends the drawing (it may be drawn when there is memory again).
 */
int
paint_glyph_failed(
	const struct paint_item *item,
	uint32_t code_point,
	int error)
{
	static int told;
	int before;

	/* No memory: the drawing fails as a whole. */
	if (error == ENOMEM)
		return error;

	/* Any other failure is of this glyph alone; renderers of several threads may meet one. */
	before = portable_atomic_exchange(&told, 1, PORTABLE_RELAXED);
	if (!before)
		fprintf(stderr, "browser: a glyph cannot be drawn and is left out: 0x%lx of face %d at %u pixels (error %d)\n",
		    (unsigned long)code_point, item->font.face, item->font.pixels, error);
	return 0;
}

/* Draws a run of glyphs, each bitmap placed at its pen position rounded to a pixel. */
static int
software_text(
	struct paint_bitmap *bitmap,
	struct text_system *text,
	const struct paint_item *item,
	layout_unit scroll_y,
	const struct paint_clip *clip)
{
	struct text_glyph glyph;
	const struct img_bitmap *fill;
	float coverage;
	float fill_x;
	float fill_y;
	float period_x;
	float period_y;
	float scale_x;
	float scale_y;
	uint32_t color;
	uint32_t fade;
	int baseline;
	int reach;
	int origin_x;
	int origin_y;
	int box_right;
	int box_bottom;
	int column;
	int row;
	int pixel_x;
	int pixel_y;
	int turned;
	int painted;
	int pixel;
	int u;
	int v;
	int64_t pen;
	layout_unit face_units;
	size_t index;
	int error;

	/* The baseline, on a whole pixel. */
	baseline = software_floor_int(software_units_to_px((int64_t)item->y - (int64_t)scroll_y) + 0.5f);

	/*
	 * A run whose line is far outside the clip draws nothing, and its glyphs are not looked up: no glyph reaches past
	 * twice the font's size from the baseline, nor a stroked one farther by more than the stroke's width (the GPU
	 * renderer skips a run far outside its target the same way).
	 */
	reach = paint_item_glyph_pixels(item) * 2 + (int)((item->font.stroke + 255U) >> 8);
	if (!item->vertical && (baseline + reach <= clip->pixel_top || baseline - reach >= clip->pixel_bottom))
		return 0;

	/* Glyphs that show an image: its tile's place on whole pixels and its texels to a pixel, as an image's are found. */
	fill = item->image;
	fill_x = 0.0f;
	fill_y = 0.0f;
	scale_x = 0.0f;
	scale_y = 0.0f;
	fade = item->color >> 24;
	if (fill != NULL) {
		if (fill->pixels == NULL || fill->width <= 0 || fill->height <= 0)
			return 0;
		fill_x = floorf(software_units_to_px((int64_t)item->x + (int64_t)item->fill_x) + 0.5f);
		fill_y = floorf(software_units_to_px((int64_t)item->y - (int64_t)scroll_y + (int64_t)item->fill_y) + 0.5f);
		period_x = layout_to_px(item->fill_width);
		period_y = layout_to_px(item->fill_height);
		scale_x = period_x > 0.0f ? (float)fill->width / period_x : 0.0f;
		scale_y = period_y > 0.0f ? (float)fill->height / period_y : 0.0f;
	}

	/* Each glyph's box first; the coverage bitmap is drawn only for a glyph that reaches the clip. */
	for (index = 0; index < item->glyph_count; index++) {
		/* A horizontal run's glyph is placed by its pen (on quarters of a pixel when the text system asks). */
		pen = (int64_t)item->x + (int64_t)item->glyphs[index].x;
		if (!item->vertical)
			error = text_glyph_at(text, &item->font, item->glyphs[index].code_point, pen, 0, &glyph, &pixel);
		else
			error = text_glyph(text, &item->font, item->glyphs[index].code_point, 0, &glyph);
		if (error != 0) {
			error = paint_glyph_failed(item, item->glyphs[index].code_point, error);
			if (error != 0)
				return error;
			continue;
		}

		/* A glyph without ink (a space) draws nothing. */
		if (glyph.width <= 0 || glyph.height <= 0)
			continue;

		/* The box's top left, from the pen and the baseline; an upright glyph is centred on the em box's middle, its em box in the middle of its advance. */
		turned = item->vertical == 2 || (item->vertical == 1 && !TEXT_GLYPH_STANDS(item->glyphs[index].code_point));
		if (item->vertical == 1 && !turned) {
			face_units = layout_from_px(text_face_size(text, glyph.face, &item->font));
			origin_x = software_floor_int(software_units_to_px((int64_t)item->x + (int64_t)item->middle - (int64_t)(glyph.advance_units / 2)) + 0.5f) + glyph.left;
			origin_y = software_floor_int(software_units_to_px((int64_t)item->y - (int64_t)scroll_y + (int64_t)item->glyphs[index].x +
			    ((int64_t)glyph.advance_units - (int64_t)face_units) / 2 +
			    (int64_t)text_upright_top(text, &item->font, glyph.face)) + 0.5f) - glyph.top;
		} else if (item->vertical == 2) {
			origin_x = software_floor_int(layout_to_px(item->x) + 0.5f) - glyph.top;
			origin_y = software_floor_int(software_units_to_px((int64_t)item->y - (int64_t)scroll_y - (int64_t)item->glyphs[index].x) + 0.5f) - glyph.left - glyph.width;
		} else if (item->vertical) {
			origin_x = software_floor_int(layout_to_px(item->x) + 0.5f) + glyph.top - glyph.height;
			/* The pen runs down from the run's start, rounded once as a horizontal run's is. */
			origin_y = software_floor_int(software_units_to_px((int64_t)item->y - (int64_t)scroll_y + (int64_t)item->glyphs[index].x) + 0.5f) + glyph.left;
		} else {
			origin_x = pixel + glyph.left;
			origin_y = baseline - glyph.top;
		}

		/* A glyph whose box lies outside the clip draws nothing, and its bitmap is not drawn. */
		if (turned) {
			box_right = origin_x + glyph.height;
			box_bottom = origin_y + glyph.width;
		} else {
			box_right = origin_x + glyph.width;
			box_bottom = origin_y + glyph.height;
		}
		if (box_right <= clip->pixel_left || origin_x >= clip->pixel_right ||
		    box_bottom <= clip->pixel_top || origin_y >= clip->pixel_bottom)
			continue;

		/* The glyph reaches the clip: its coverage bitmap. */
		if (!item->vertical)
			error = text_glyph_at(text, &item->font, item->glyphs[index].code_point, pen, 1, &glyph, &pixel);
		else
			error = text_glyph(text, &item->font, item->glyphs[index].code_point, 1, &glyph);
		if (error != 0) {
			error = paint_glyph_failed(item, item->glyphs[index].code_point, error);
			if (error != 0)
				return error;
			continue;
		}
		if (glyph.bitmap == NULL)
			continue;

		/* Each covered pixel inside the clip (on whole pixels) takes the text color by its coverage. */
		for (row = 0; row < glyph.height; row++) {
			for (column = 0; column < glyph.width; column++) {
				pixel_x = origin_x + column;
				pixel_y = origin_y + row;
				if (turned && item->vertical == 2) {
					pixel_x = origin_x + row;
					pixel_y = origin_y + glyph.width - 1 - column;
				} else if (turned) {
					pixel_x = origin_x + glyph.height - 1 - row;
					pixel_y = origin_y + column;
				}
				if (pixel_x < clip->pixel_left || pixel_x >= clip->pixel_right ||
				    pixel_y < clip->pixel_top || pixel_y >= clip->pixel_bottom)
					continue;
				painted = software_glyph_pixel(item, &glyph, (size_t)row * (size_t)glyph.width + (size_t)column, &coverage, &color);
				if (!painted)
					continue;
				if (clip->round_count > 0)
					coverage *= paint_clip_cover(clip, pixel_x, pixel_y);
				if (coverage <= 0.0f)
					continue;

				/* The texel of the tiles under the pixel's centre (one before the first tile is the first's) faded by the item's alpha, in place of the color. */
				if (fill != NULL) {
					u = (int)floorf(((float)pixel_x + 0.5f - fill_x) * scale_x);
					v = (int)floorf(((float)pixel_y + 0.5f - fill_y) * scale_y);
					u = u < 0 ? 0 : u % fill->width;
					v = v < 0 ? 0 : v % fill->height;
					color = fill->pixels[(size_t)v * (size_t)fill->width + (size_t)u];
					if (fade != 255U)
						color = (color & 0x00ffffffU) | ((((color >> 24) * fade + 127U) / 255U) << 24);
				}
				software_blend(bitmap, pixel_x, pixel_y, color, coverage, 1);
			}
		}
	}

	/* Succeeded: the run is drawn. */
	return 0;
}

/*
 * Gives the color and the coverage that one pixel of a glyph's bitmap (the
 * at-th, rows of the glyph's width) paints with: the item's color by the
 * pixel's coverage, or, for a colour glyph the item draws in its own colours,
 * the pixel's color with the item's alpha.  Reports 0 when the pixel paints
 * nothing.
 */
static int
software_glyph_pixel(
	const struct paint_item *item,
	const struct text_glyph *glyph,
	size_t at,
	float *coverage,
	uint32_t *color)
{
	uint32_t pixel;
	uint32_t share;
	uint32_t alpha;
	uint32_t red;
	uint32_t green;
	uint32_t blue;

	/* A coverage glyph takes the item's color. */
	*color = item->color;
	if (!glyph->colored) {
		*coverage = (float)glyph->bitmap[at] / 255.0f;
		if (*coverage <= 0.0f)
			return 0;

		/* Succeeded: the glyph covers the pixel. */
		return 1;
	}

	/* A colour glyph's pixel; a transparent one paints nothing. */
	pixel = ((const uint32_t *)(const void *)glyph->bitmap)[at];
	share = pixel >> 24;
	if (share == 0U)
		return 0;

	/* As a shadow or a fill, the pixel's alpha is its coverage in the item's color. */
	if (!item->colored) {
		*coverage = (float)share / 255.0f;
		return 1;
	}

	/* In its own colours: the premultiplied channels taken back to straight ones, rounded, at the item's alpha. */
	red = ((((pixel >> 16) & 0xffU) * 255U) + share / 2U) / share;
	green = ((((pixel >> 8) & 0xffU) * 255U) + share / 2U) / share;
	blue = (((pixel & 0xffU) * 255U) + share / 2U) / share;
	if (red > 255U)
		red = 255U;
	if (green > 255U)
		green = 255U;
	if (blue > 255U)
		blue = 255U;
	alpha = (share * (item->color >> 24) + 127U) / 255U;

	/* Succeeded: the pixel paints its own color over the whole pixel. */
	*coverage = 1.0f;
	*color = (alpha << 24) | (red << 16) | (green << 8) | blue;
	return 1;
}

/* Blends a color over one pixel by a coverage, with the color's own alpha. */
static void
software_blend(
	struct paint_bitmap *bitmap,
	int x,
	int y,
	uint32_t color,
	float coverage,
	int nearest)
{
	uint32_t *pixel;
	float alpha;
	float source;
	float target;
	uint32_t alpha_byte;
	uint32_t source_byte;
	uint32_t target_byte;
	uint32_t blended;
	int shift;

	/* A pixel outside the bitmap is not drawn. */
	if (x < 0 || y < 0 || x >= bitmap->width || y >= bitmap->height)
		return;

	/* The share of the color that shows: its alpha times the coverage. */
	alpha = (float)(color >> 24) / 255.0f * coverage;
	if (alpha <= 0.0f)
		return;
	if (alpha > 1.0f)
		alpha = 1.0f;

	/* The pixel's alpha: what the color adds to the alpha under it (255 stays 255, a hole takes the color's own). */
	pixel = &bitmap->pixels[(size_t)y * (size_t)bitmap->width + (size_t)x];
	if (!nearest && coverage >= 1.0f)
		blended = software_alpha(color >> 24, *pixel >> 24) << 24;
	else
		blended = software_alpha((uint32_t)(alpha * 255.0f + 0.5f), *pixel >> 24) << 24;

	/* Mixes each channel, red, green and blue (a premultiplied pixel stays premultiplied). */
	for (shift = 0; shift <= 16; shift += 8) {
		/* Whole image texels follow the integer premultiplied blend used by image compositors. */
		if (!nearest && coverage >= 1.0f) {
			alpha_byte = color >> 24;
			source_byte = (color >> shift) & 0xffU;
			target_byte = (*pixel >> shift) & 0xffU;
			source_byte = source_byte * alpha_byte / 255U;
			target_byte = target_byte * (255U - alpha_byte) / 255U;
			blended |= (source_byte + target_byte) << shift;
			continue;
		}

		/* Shapes and partial image coverage use the renderer's nearest integer coverage. */
		source = (float)((color >> shift) & 0xffU);
		target = (float)((*pixel >> shift) & 0xffU);
		target = source * alpha + target * (1.0f - alpha);
		target += 0.5f;
		blended |= (uint32_t)target << shift;
	}

	/* Stores the mixed pixel. */
	*pixel = blended;
}

/* Gives the alpha a color of an alpha adds over a pixel of another: a + (255 - a) * target / 255, which is 255 over an opaque pixel. */
static uint32_t
software_alpha(
	uint32_t alpha_byte,
	uint32_t target_alpha)
{
	return alpha_byte + (255U - alpha_byte) * target_alpha / 255U;
}

/*
 * Finds the pixels of a row that no rounded corner of a clip reaches: those
 * whose centres are in [*from, *to), for which paint_clip_cover is 1 (it is
 * asked only of the others).  A row outside every corner's box is wholly
 * plain; one with no rounded clip is too.
 */
static void
software_clip_plain(
	const struct paint_clip *clip,
	int y,
	float *from,
	float *to)
{
	const struct paint_clip_round *round;
	float centre;
	float rx;
	float ry;
	int index;
	int corner;

	/* Every centre, until a corner's box holds the row. */
	*from = -HUGE_VALF;
	*to = HUGE_VALF;
	centre = (float)y + 0.5f;
	for (index = 0; index < clip->round_count; index++) {
		round = &clip->round[index];
		for (corner = 0; corner < 4; corner++) {
			rx = round->radius[corner][0];
			ry = round->radius[corner][1];
			if (!(rx > 0.0f) || !(ry > 0.0f))
				continue;

			/* A corner's box holds the centres from its ellipse's centre out past its side, as paint_clip_cover tests them. */
			if (corner == CSS_TOP_LEFT || corner == CSS_TOP_RIGHT ? centre >= round->top + ry : centre < round->bottom - ry)
				continue;
			if (corner == CSS_TOP_LEFT || corner == CSS_BOTTOM_LEFT) {
				if (round->left + rx > *from)
					*from = round->left + rx;
			} else if (round->right - rx < *to) {
				*to = round->right - rx;
			}
		}
	}
}

/*
 * Measures how much of a pixel the rounded corners of the clips around it
 * leave of the share edge that the item's rectangle, cut to the clip,
 * already covers by its overlap.  Where a curve meets the straight edge it
 * runs along (a fractional edge), both measure the same strip of the pixel,
 * so the corners' share counts once: the least of the two, as a factor of
 * edge (1 where the corners leave at least as much as the edge covers).
 */
static float
software_clip_within(
	const struct paint_clip *clip,
	int x,
	int y,
	float edge)
{
	float cover;

	cover = paint_clip_cover(clip, x, y);
	if (edge > 0.0f && cover < edge)
		return cover / edge;
	return edge > 0.0f ? 1.0f : cover;
}

/*
 * Measures how much of a pixel a clip leaves of what was drawn without it (a
 * group's picture): the overlap of its rectangle with the pixel, and the share
 * its rounded corners leave, counted once where a curve runs along an edge.
 */
static float
software_clip_share(
	const struct paint_clip *clip,
	int x,
	int y)
{
	float edge;

	edge = software_overlap(clip->left, clip->right, x) * software_overlap(clip->top, clip->bottom, y);
	if (clip->round_count > 0)
		edge *= software_clip_within(clip, x, y, edge);
	return edge;
}

/* Measures how much of a pixel's span [pixel, pixel + 1) lies in [start, end). */
static float
software_overlap(
	float start,
	float end,
	int pixel)
{
	float low;
	float high;

	/* The overlap's two ends. */
	low = (float)pixel;
	if (start > low)
		low = start;
	high = (float)pixel + 1.0f;
	if (end < high)
		high = end;

	/* No overlap is no coverage. */
	if (high <= low)
		return 0.0f;

	/* Reports the overlap, at most the whole pixel. */
	return high - low;
}
