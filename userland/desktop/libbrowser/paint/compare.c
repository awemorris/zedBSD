/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Compares two display lists field by field (paint/paint.h), for the checks
 * that a scene made again in part draws what painting the whole page draws,
 * and for telling at run time whether a new scene has to be drawn at all
 * (paint_scene_alike).
 * What an item points at (its glyphs, its picture, its filters, its shadow)
 * is compared by its content, as two lists never share it.  A field added
 * to struct paint_item is added here too: one left out keeps the old picture
 * in the window when only that field changes.
 */

#include "paint/paint.h"
#include "svg/svg-filter-program.h"

#include <string.h>

static const char *compare_font(const struct paint_item *first, const struct paint_item *second);
static const char *compare_glyphs(const struct paint_item *first, const struct paint_item *second);
static const char *compare_image(const struct img_bitmap *first, const struct img_bitmap *second, int live);
static const char *compare_filters(const struct paint_item *first, const struct paint_item *second);
static const char *compare_shadow(const struct paint_shadow *first, const struct paint_shadow *second);
static const char *compare_group(const struct paint_item *first, const struct paint_item *second, int same_tree);
static const char *compare_pin(const struct layout_pin *first, const struct layout_pin *second);

/*
 * Names the first field two items differ in, or NULL when they draw the
 * same.  same_tree tells that both were painted of one layout tree, so that
 * the boxes they name are compared too.
 */
const char *
paint_items_differ(
	const struct paint_item *first,
	const struct paint_item *second,
	int same_tree)
{
	const char *name;
	int corner;

	/* What the items are and where they stand. */
	if (first->kind != second->kind)
		return "kind";
	else if (first->vertical != second->vertical)
		return "vertical";
	else if (first->x != second->x)
		return "x";
	else if (first->y != second->y)
		return "y";
	else if (first->width != second->width)
		return "width";
	else if (first->height != second->height)
		return "height";
	else if (first->color != second->color)
		return "color";
	else if (first->pin != second->pin)
		return "pin";
	else if (first->edge != second->edge)
		return "edge";

	/* The font and the glyphs of a run of text. */
	name = compare_font(first, second);
	if (name != NULL)
		return name;
	name = compare_glyphs(first, second);
	if (name != NULL)
		return name;

	/* The part of the picture stretched over the item, and how it is drawn. */
	if (first->texel_x != second->texel_x)
		return "texel_x";
	else if (first->texel_y != second->texel_y)
		return "texel_y";
	else if (first->texel_width != second->texel_width)
		return "texel_width";
	else if (first->texel_height != second->texel_height)
		return "texel_height";
	else if (first->tint != second->tint)
		return "tint";
	else if (first->nearest != second->nearest)
		return "nearest";
	else if (first->colored != second->colored)
		return "colored";
	else if (first->masking != second->masking)
		return "masking";
	else if (first->mask_layer != second->mask_layer)
		return "mask_layer";
	else if (first->mask_luminance != second->mask_luminance)
		return "mask_luminance";
	else if (first->masked != second->masked)
		return "masked";
	else if (first->filter_x != second->filter_x)
		return "filter_x";
	else if (first->filter_y != second->filter_y)
		return "filter_y";
	else if (first->faded != second->faded)
		return "faded";
	else if (first->fade != second->fade)
		return "fade";
	else if (first->live != second->live)
		return "live";

	/* The tile of an image that fills a run of text. */
	if (first->fill_x != second->fill_x)
		return "fill_x";
	else if (first->fill_y != second->fill_y)
		return "fill_y";
	else if (first->fill_width != second->fill_width)
		return "fill_width";
	else if (first->fill_height != second->fill_height)
		return "fill_height";

	/* The picture itself. */
	name = compare_image(first->image, second->image, first->live);
	if (name != NULL)
		return name;

	/* The rounded corners. */
	if (first->rounded != second->rounded)
		return "rounded";
	if (first->ring != second->ring)
		return "ring";
	for (corner = 0; corner < 4; corner++) {
		if (first->radius[corner][0] != second->radius[corner][0])
			return "radius";
		if (first->radius[corner][1] != second->radius[corner][1])
			return "radius";
	}

	/* A frame's number, and a video's layer and size. */
	if (first->frame != second->frame)
		return "frame";
	else if (first->layer != second->layer)
		return "layer";
	else if (first->layer_ok != second->layer_ok)
		return "layer_ok";
	else if (first->video_width != second->video_width)
		return "video_width";
	else if (first->video_height != second->video_height)
		return "video_height";

	/* The clip, the group and its map. */
	name = compare_group(first, second, same_tree);
	if (name != NULL)
		return name;

	/* The filters of a backdrop or a group. */
	name = compare_filters(first, second);
	if (name != NULL)
		return name;

	/* Where a shadow's rectangle stands from the item, and the shadow. */
	if (first->shadow_x != second->shadow_x)
		return "shadow_x";
	else if (first->shadow_y != second->shadow_y)
		return "shadow_y";
	name = compare_shadow(first->shadow, second->shadow);
	if (name != NULL)
		return name;

	/* Succeeded: the two draw the same. */
	return NULL;
}

/*
 * Names the first thing two lists differ in apart from their items, or NULL:
 * the document's size, the canvas and the pins.
 */
const char *
paint_heads_differ(
	const struct paint_list *first,
	const struct paint_list *second)
{
	const char *name;
	uint32_t index;

	/* The size of the document, the color under it, and how the pins may move it. */
	if (first->width != second->width)
		return "width";
	else if (first->height != second->height)
		return "height";
	else if (first->canvas_color != second->canvas_color)
		return "canvas_color";
	else if (first->canvas_own != second->canvas_own)
		return "canvas_own";
	else if (first->canvas_base != second->canvas_base)
		return "canvas_base";
	else if (first->pin_flags != second->pin_flags)
		return "pin_flags";
	else if (first->pin_count != second->pin_count)
		return "pin_count";
	else if (first->roll != second->roll)
		return "roll";
	else if (first->roll_flags != second->roll_flags)
		return "roll_flags";

	/* Each pin. */
	for (index = 0; index < first->pin_count; index++) {
		name = compare_pin(&first->pins[index], &second->pins[index]);
		if (name != NULL)
			return name;
	}

	/* Succeeded: the two heads are the same. */
	return NULL;
}

/* Tells whether an item draws nothing and opens nothing: a rectangle or a picture of no size (a run of a list painted again is filled up with them). */
int
paint_item_empty(
	const struct paint_item *item)
{
	/* A clip, a group, text and the rest open or draw something whatever their size. */
	if (item->kind != PAINT_RECT && item->kind != PAINT_IMAGE)
		return 0;

	/* One with a width or a height may draw. */
	if (item->width != 0)
		return 0;
	if (item->height != 0)
		return 0;

	/* Succeeded: it draws nothing. */
	return 1;
}

/* Names what the fonts of two items differ in, and where their upright glyphs stand. */
static const char *
compare_font(
	const struct paint_item *first,
	const struct paint_item *second)
{
	/* Each part of the font. */
	if (first->font.face != second->font.face)
		return "font.face";
	else if (first->font.composite != second->font.composite)
		return "font.composite";
	else if (first->font.size != second->font.size)
		return "font.size";
	else if (first->font.pixels != second->font.pixels)
		return "font.pixels";
	else if (first->font.bold != second->font.bold)
		return "font.bold";
	else if (first->font.slant != second->font.slant)
		return "font.slant";
	else if (first->font.ink != second->font.ink)
		return "font.ink";
	else if (first->font.palette != second->font.palette)
		return "font.palette";
	else if (first->font.font_adjust_metric != second->font.font_adjust_metric || first->font.font_adjust != second->font.font_adjust)
		return "font.adjust";
	else if (first->font.japanese != second->font.japanese)
		return "font.japanese";
	else if (first->font.stroke != second->font.stroke)
		return "font.stroke";
	else if (first->font.default_face != second->font.default_face)
		return "font.default_face";
	else if (first->middle != second->middle)
		return "middle";

	/* Succeeded: the same font. */
	return NULL;
}

/* Names what the glyphs of two items differ in. */
static const char *
compare_glyphs(
	const struct paint_item *first,
	const struct paint_item *second)
{
	size_t index;

	/* As many of them. */
	if (first->glyph_count != second->glyph_count)
		return "glyph_count";

	/* Each one's character and place. */
	for (index = 0; index < first->glyph_count; index++) {
		if (first->glyphs[index].code_point != second->glyphs[index].code_point)
			return "glyph.code_point";
		if (first->glyphs[index].x != second->glyphs[index].x)
			return "glyph.x";
	}

	/* Succeeded: the same glyphs. */
	return NULL;
}

/* Names what two pictures differ in: a live one by its record's picture, any other by its pixels. */
static const char *
compare_image(
	const struct img_bitmap *first,
	const struct img_bitmap *second,
	int live)
{
	size_t bytes;
	int differs;

	/* None, or one record. */
	if (first == second)
		return NULL;
	if (first == NULL || second == NULL)
		return "image";

	/* The shape of the picture, its video layer and whether it still waits. */
	if (first->width != second->width)
		return "image.width";
	else if (first->height != second->height)
		return "image.height";
	else if (first->layer != second->layer)
		return "image.layer";
	else if (first->waiting != second->waiting)
		return "image.waiting";

	/* A gradient's ramp is read by its geometry, which its texels do not tell: only the serial names both. */
	if (first->ramp.kind != IMG_RAMP_NONE || second->ramp.kind != IMG_RAMP_NONE) {
		if (first->serial != second->serial)
			return "image.serial";
		return NULL;
	}

	/* A live picture drawn again keeps its lineage and takes another serial: both are to be the same. */
	if (live) {
		if (first->lineage != second->lineage)
			return "image.lineage";
		if (first->serial != second->serial)
			return "image.serial";
		return NULL;
	}

	/* A canvas's record, its frame or a shared image stands for a picture, which only the serial tells apart. */
	if (first->record != NULL || first->drawn != NULL || first->shared != NULL || second->record != NULL || second->drawn != NULL || second->shared != NULL) {
		if (first->serial != second->serial)
			return "image.serial";
		return NULL;
	}

	/* Both with pixels, or both without. */
	if (first->pixels == NULL && second->pixels != NULL)
		return "image.pixels";
	if (first->pixels != NULL && second->pixels == NULL)
		return "image.pixels";

	/* The same pixels, or the same picture, need not be read. */
	if (first->pixels == second->pixels)
		return NULL;
	if (first->serial != 0 && first->serial == second->serial)
		return NULL;

	/* The pixels, one by one. */
	bytes = (size_t)first->width * (size_t)first->height * sizeof(uint32_t);
	differs = memcmp(first->pixels, second->pixels, bytes);
	if (differs != 0)
		return "image.pixels";

	/* Succeeded: the same picture. */
	return NULL;
}

/* Names what the filters of two items differ in. */
static const char *
compare_filters(
	const struct paint_item *first,
	const struct paint_item *second)
{
	const struct css_filter *one;
	const struct css_filter *other;
	int index;

	/* As many of them. */
	if (first->filter_count != second->filter_count)
		return "filter_count";

	/* Each one's function and values. */
	for (index = 0; index < first->filter_count; index++) {
		one = &first->filters[index];
		other = &second->filters[index];
		if (one->kind != other->kind)
			return "filters.kind";
		else if (one->amount != other->amount)
			return "filters.amount";
		else if (one->dx != other->dx)
			return "filters.dx";
		else if (one->dy != other->dy)
			return "filters.dy";
		else if (one->blur != other->blur)
			return "filters.blur";
		else if (one->color != other->color)
			return "filters.color";
		else if (one->url != other->url)
			return "filters.url";
		else if ((one->program == NULL) != (other->program == NULL))
			return "filters.program";
		else if (one->program != NULL &&
		    (one->program->bytes != other->program->bytes || memcmp(one->program, other->program, one->program->bytes) != 0))
			return "filters.program";
	}

	/* Succeeded: the same filters. */
	return NULL;
}

/* Names what two shadows differ in. */
static const char *
compare_shadow(
	const struct paint_shadow *first,
	const struct paint_shadow *second)
{
	int corner;

	/* None, or one shadow. */
	if (first == second)
		return NULL;
	if (first == NULL || second == NULL)
		return "shadow";

	/* Its size and blur. */
	if (first->width != second->width)
		return "shadow.width";
	else if (first->height != second->height)
		return "shadow.height";
	else if (first->deviation != second->deviation)
		return "shadow.deviation";
	else if (first->inset != second->inset)
		return "shadow.inset";

	/* Its corners. */
	for (corner = 0; corner < 4; corner++) {
		if (first->radius[corner][0] != second->radius[corner][0])
			return "shadow.radius";
		if (first->radius[corner][1] != second->radius[corner][1])
			return "shadow.radius";
	}

	/* Succeeded: the same shadow. */
	return NULL;
}

/* Names what the clip or group of two items differs in. */
static const char *
compare_group(
	const struct paint_item *first,
	const struct paint_item *second,
	int same_tree)
{
	int index;

	/* The clip's open axes, the group's blend, whether it is turned and how it takes a larger size. */
	if (first->open != second->open)
		return "open";
	else if (first->blend != second->blend)
		return "blend";
	else if (first->isolate != second->isolate)
		return "isolate";
	else if (first->transformed != second->transformed)
		return "transformed";
	else if (first->magnify != second->magnify)
		return "magnify";

	/* The map of a turned group. */
	for (index = 0; index < 8; index++) {
		if (first->map[index] != second->map[index])
			return "map";
	}

	/* The point it turns about. */
	if (first->map_x != second->map_x)
		return "map_x";
	else if (first->map_y != second->map_y)
		return "map_y";

	/* Whether a box turns it, and of one tree which. */
	if (first->turned_by == NULL && second->turned_by != NULL)
		return "turned_by";
	if (first->turned_by != NULL && second->turned_by == NULL)
		return "turned_by";
	if (same_tree && first->turned_by != second->turned_by)
		return "turned_by";

	/* Succeeded: the same clip or group. */
	return NULL;
}

/* Names what two pins differ in, apart from how far each had moved its box (the items are compared where they are drawn). */
static const char *
compare_pin(
	const struct layout_pin *first,
	const struct layout_pin *second)
{
	/* The kind, the insets and the range the box moves in. */
	if (first->kind != second->kind)
		return "pin.kind";
	else if (first->has_lead != second->has_lead)
		return "pin.has_lead";
	else if (first->has_trail != second->has_trail)
		return "pin.has_trail";
	else if (first->lead != second->lead)
		return "pin.lead";
	else if (first->trail != second->trail)
		return "pin.trail";
	else if (first->low != second->low)
		return "pin.low";
	else if (first->high != second->high)
		return "pin.high";
	else if (first->outer != second->outer)
		return "pin.outer";
	else if (first->rolled != second->rolled)
		return "pin.rolled";
	else if (first->port_block != second->port_block)
		return "pin.port_block";

	/* Succeeded: the same pin. */
	return NULL;
}
