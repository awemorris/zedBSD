/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The key of a group's picture (layer-key.h): FNV-1a over the words that
 * describe what the group draws.
 */

#include "paint/layer-key.h"
#include "paint/layer-filter.h"
#include "svg/svg-filter-program.h"

#include <string.h>

/*
 * The 64-bit FNV-1a start value and prime, the ones the renderer's hash of a
 * group's pixels uses.
 */
#define KEY_START	0xcbf29ce484222325ULL
#define KEY_PRIME	0x100000001b3ULL

static uint64_t key_word(uint64_t hash, uint32_t word);
static uint64_t key_float(uint64_t hash, float value);
static uint64_t key_filters(uint64_t hash, const struct css_filter *filters, int count);
static uint64_t key_program(uint64_t hash, const struct svg_filter_program *program);
static uint64_t key_program_place(uint64_t hash, const struct paint_item *group, const struct layer_key_input *input);
static uint64_t key_fade(uint64_t hash, const struct paint_item *group);
static uint64_t key_radius(uint64_t hash, const struct paint_item *item);
static uint64_t key_item(uint64_t hash, const struct paint_item *item, const struct layer_key_input *input, int *text);

/*
 * Makes the key of the group that starts at start (the group item itself)
 * and ends at end (the index of its end item, or past the last item of a
 * group that is not closed).  The items between are hashed in order; the
 * group's own filters, which the kept picture has applied (not the color
 * functions it ends with, unless the group is turned), and the
 * picture's scale and size close the key.  text is set to 1 when an item
 * between draws a glyph (the picture depends on the text system's faces),
 * and to 0 otherwise.
 */
uint64_t
layer_key(
	const struct paint_list *list,
	size_t start,
	size_t end,
	const struct layer_key_input *input,
	int *text)
{
	const struct paint_item *group;
	const struct paint_item *item;
	uint64_t hash;
	size_t index;
	size_t depth;
	float tall;
	int count;
	int away;

	/* The key starts empty, and no text is seen yet. */
	hash = KEY_START;
	*text = 0;
	depth = 0;
	tall = (float)input->height / input->scale;

	/*
	 * The items the group holds, in drawing order, but those that draw only above or below the GPU's picture (not those of a
	 * group inside, which may turn them into it, nor of the CPU's, whose filters read past it).
	 */
	for (index = start + 1U;
	     index < end && index < list->items.count;
	     index++) {
		item = wb_vector_at(&list->items, index);
		if (depth == 0 && !input->baked_fade) {
			away = layer_item_away(item, input->scroll_y, tall);
			if (away)
				continue;
		}
		if (item->kind == PAINT_GROUP)
			depth++;
		else if (item->kind == PAINT_GROUP_END && depth > 0)
			depth--;
		hash = key_item(hash, item, input, text);
	}

	/* The group's own filters, which the picture has applied to what is drawn. */
	group = wb_vector_at(&list->items, start);
	count = group->filter_count;
	if (!input->turned)
		count = layer_filter_lead(group->filters, count);
	hash = key_filters(hash, group->filters, count);
	hash = key_program_place(hash, group, input);
	if (input->baked_fade)
		hash = key_fade(hash, group);

	/* How the picture is drawn: its scale and size. */
	hash = key_float(hash, input->scale);
	hash = key_word(hash, input->width);
	hash = key_word(hash, input->height);

	/* Succeeded: the key of the group's picture. */
	return hash;
}

/*
 * Tells whether an item draws only above or below a picture tall pixels high,
 * whose top is top in the item's coordinates.  Only a rectangle, an image and a
 * line of text are told; anything else is said to reach it.
 */
int
layer_item_away(
	const struct paint_item *item,
	layout_unit top,
	float tall)
{
	float above;
	float below;
	float reach;

	/* A rectangle or an image, with a pixel for its rounding. */
	above = layout_to_px(item->y - top);
	if (item->kind == PAINT_RECT || item->kind == PAINT_IMAGE) {
		below = above + layout_to_px(item->height);
		return below < -1.0f || above > tall + 1.0f;
	}

	/* A line of text: twice its size above its baseline and once below, and an outline's half. */
	if (item->kind != PAINT_TEXT || item->vertical)
		return 0;
	reach = item->font.size;
	if (item->reach > reach)
		reach = item->reach;
	reach += (float)item->font.stroke / 512.0f + 1.0f;
	return above + reach < 0.0f || above - 2.0f * reach > tall;
}

/* Mixes one 32-bit word into a hash, a byte at a time. */
static uint64_t
key_word(
	uint64_t hash,
	uint32_t word)
{
	int shift;

	/* Each of the word's four bytes, lowest first. */
	for (shift = 0; shift < 32; shift += 8) {
		hash ^= (uint64_t)((word >> shift) & 0xffU);
		hash *= KEY_PRIME;
	}

	/* Succeeded: the hash with the word in it. */
	return hash;
}

/* Mixes a float's bits into a hash; plus and minus zero are one value. */
static uint64_t
key_float(
	uint64_t hash,
	float value)
{
	uint32_t bits;

	/* The two zeros draw alike, so they hash alike. */
	if (value == 0.0f)
		value = 0.0f;

	/* The bits are what changes the drawing. */
	memcpy(&bits, &value, sizeof(bits));
	hash = key_word(hash, bits);

	/* Succeeded: the hash with the float in it. */
	return hash;
}

/*
 * Mixes a filter list into a hash: each function's kind and numbers.  A
 * url() without a program is not drawn, so only that it is there counts.
 */
static uint64_t
key_filters(
	uint64_t hash,
	const struct css_filter *filters,
	int count)
{
	const struct css_filter *filter;
	int index;

	/* The number of functions, so that a shorter list never hashes as a prefix of a longer one. */
	hash = key_word(hash, (uint32_t)count);

	/* Each function in the order the style lists them. */
	for (index = 0; index < count; index++) {
		filter = &filters[index];
		hash = key_word(hash, (uint32_t)filter->kind);
		if (filter->kind == CSS_FILTER_URL) {
			if (filter->program != NULL)
				hash = key_program(hash, filter->program);
			continue;
		}
		hash = key_float(hash, filter->amount);
		hash = key_float(hash, filter->dx);
		hash = key_float(hash, filter->dy);
		hash = key_float(hash, filter->blur);
		hash = key_word(hash, filter->color);
	}

	/* Succeeded: the hash with the filters in it. */
	return hash;
}

/* Mixes a filter's program into a hash, by the hash of its bytes. */
static uint64_t
key_program(
	uint64_t hash,
	const struct svg_filter_program *program)
{
	hash = key_word(hash, (uint32_t)program->hash);
	hash = key_word(hash, (uint32_t)(program->hash >> 32));

	/* Succeeded: the hash with the program in it. */
	return hash;
}

/*
 * Mixes where the programs of a group's filters measure from, from the
 * picture's top left (so that two boxes whose pictures hold the same items, or
 * none, are told apart) into a hash.
 */
static uint64_t
key_program_place(
	uint64_t hash,
	const struct paint_item *group,
	const struct layer_key_input *input)
{
	uint32_t origin_x;
	uint32_t origin_y;
	int programmed;
	int refused;

	programmed = paint_filters_programmed(group->filters, group->filter_count);
	if (!programmed)
		return hash;

	/* Whether the frame's budget left the programs out. */
	refused = paint_budget_refused(input->budget, group);
	hash = key_word(hash, (uint32_t)refused);

	/* The origin from the picture's, in the layout's units (unsigned words, as the items' places). */
	origin_x = (uint32_t)input->origin_x * (uint32_t)LAYOUT_UNIT;
	origin_y = (uint32_t)input->origin_y * (uint32_t)LAYOUT_UNIT;
	hash = key_word(hash, (uint32_t)group->x + (uint32_t)group->filter_x - origin_x);
	hash = key_word(hash, (uint32_t)group->y + (uint32_t)group->filter_y - (uint32_t)input->scroll_y - origin_y);

	/* Succeeded: the hash with the place in it. */
	return hash;
}

/* Mixes the opacity a group's picture is drawn with into a hash. */
static uint64_t
key_fade(
	uint64_t hash,
	const struct paint_item *group)
{
	/* A group that is not faded is told from one of any opacity. */
	hash = key_word(hash, (uint32_t)group->faded);
	if (group->faded)
		hash = key_float(hash, group->fade);

	/* Succeeded: the hash with the opacity in it. */
	return hash;
}

/* Mixes the rounded corners of a clip or a backdrop into a hash. */
static uint64_t
key_radius(
	uint64_t hash,
	const struct paint_item *item)
{
	int corner;

	/* Whether it has rounded corners at all. */
	hash = key_word(hash, (uint32_t)item->rounded);
	if (!item->rounded)
		return hash;

	/* A ring's width, and the horizontal and vertical radius of each corner. */
	hash = key_word(hash, (uint32_t)item->ring);
	for (corner = 0; corner < 4; corner++) {
		hash = key_word(hash, (uint32_t)item->radius[corner][0]);
		hash = key_word(hash, (uint32_t)item->radius[corner][1]);
	}

	/* Succeeded: the hash with the corners in it. */
	return hash;
}

/*
 * Mixes one item into a hash: its kind, its rectangle relative to the
 * picture's origin (the scroll taken off, the fraction kept) and what its
 * kind draws with.
 */
static uint64_t
key_item(
	uint64_t hash,
	const struct paint_item *item,
	const struct layer_key_input *input,
	int *text)
{
	const struct img_bitmap *image;
	uint64_t serial;
	uint32_t origin_x;
	uint32_t origin_y;
	uint32_t scroll_y;
	size_t glyph;
	int pixels;
	int corner;

	/* The picture's origin in the layout's units, which every position is taken from (as unsigned words, whose differences wrap instead of overflowing). */
	origin_x = (uint32_t)input->origin_x * (uint32_t)LAYOUT_UNIT;
	origin_y = (uint32_t)input->origin_y * (uint32_t)LAYOUT_UNIT;
	scroll_y = (uint32_t)input->scroll_y;

	/* What the item is, and what a mark of a mask's layer says of it. */
	hash = key_word(hash, (uint32_t)item->kind | (uint32_t)item->masking << 8 | (uint32_t)item->mask_layer << 16 |
	    (uint32_t)item->mask_luminance << 24);

	/* The ends of a clip and of a group have no place of their own: their kind is all (a place read from them would change with the picture's origin). */
	if (item->kind == PAINT_UNCLIP || item->kind == PAINT_GROUP_END)
		return hash;

	/* Where the item is in the picture. */
	hash = key_word(hash, (uint32_t)item->x - origin_x);
	hash = key_word(hash, (uint32_t)item->y - scroll_y - origin_y);
	hash = key_word(hash, (uint32_t)item->width);
	hash = key_word(hash, (uint32_t)item->height);
	hash = key_word(hash, item->color);

	/* A run of glyphs: its font, and each glyph's code point and place. */
	if (item->kind == PAINT_TEXT) {
		hash = key_word(hash, (uint32_t)item->vertical);
		hash = key_word(hash, (uint32_t)item->middle);
		hash = key_word(hash, (uint32_t)item->font.face);
		hash = key_word(hash, (uint32_t)item->font.default_face);
		hash = key_word(hash, (uint32_t)item->font.composite);
		hash = key_float(hash, item->font.size);
		hash = key_word(hash, (uint32_t)item->font.pixels);
		hash = key_word(hash, (uint32_t)item->font.bold);
		hash = key_word(hash, (uint32_t)item->font.slant);
		hash = key_word(hash, item->font.ink);
		hash = key_word(hash, (uint32_t)item->font.palette);
		hash = key_word(hash, (uint32_t)item->font.font_adjust_metric);
		hash = key_float(hash, item->font.font_adjust);
		hash = key_word(hash, (uint32_t)item->font.japanese);
		hash = key_word(hash, item->font.stroke);
		hash = key_word(hash, (uint32_t)item->colored);
		hash = key_word(hash, (uint32_t)item->glyph_count);
		for (glyph = 0; glyph < item->glyph_count; glyph++) {
			hash = key_word(hash, item->glyphs[glyph].code_point);
			hash = key_word(hash, (uint32_t)item->glyphs[glyph].x);
		}
		if (item->glyph_count != 0)
			*text = 1;

		/* Glyphs that show an image: which picture, whether its pixels are there, and its tile. */
		image = item->image;
		if (image != NULL) {
			hash = key_word(hash, (uint32_t)image->serial);
			hash = key_word(hash, (uint32_t)(image->serial >> 32));
			hash = key_word(hash, (uint32_t)image->width);
			hash = key_word(hash, (uint32_t)image->height);
			hash = key_word(hash, img_bitmap_drawn(image) ? 1U : 0U);
			hash = key_word(hash, (uint32_t)item->fill_x);
			hash = key_word(hash, (uint32_t)item->fill_y);
			hash = key_word(hash, (uint32_t)item->fill_width);
			hash = key_word(hash, (uint32_t)item->fill_height);
		}
		return hash;
	}

	/* An image: which picture, its size, and whether its pixels are there (a decode that came later changes the picture). */
	if (item->kind == PAINT_IMAGE) {
		image = item->image;
		if (image == NULL) {
			hash = key_word(hash, 0U);
			return hash;
		}
		pixels = 0;
		if (img_bitmap_drawn(image))
			pixels = 1;
		hash = key_word(hash, (uint32_t)image->serial);
		hash = key_word(hash, (uint32_t)(image->serial >> 32));
		hash = key_word(hash, (uint32_t)image->width);
		hash = key_word(hash, (uint32_t)image->height);
		hash = key_word(hash, (uint32_t)pixels);
		hash = key_word(hash, image->layer);
		hash = key_word(hash, (uint32_t)item->tint);
		hash = key_word(hash, (uint32_t)item->nearest);
		hash = key_word(hash, (uint32_t)item->texel_x);
		hash = key_word(hash, (uint32_t)item->texel_y);
		hash = key_word(hash, (uint32_t)item->texel_width);
		hash = key_word(hash, (uint32_t)item->texel_height);
		return hash;
	}

	/* A video: its layer and size, and the picture the CPU holds for it in this frame, which changes the picture every frame. */
	if (item->kind == PAINT_VIDEO) {
		serial = 0;
		if (input->video_serial != NULL)
			serial = input->video_serial(input->context, item);
		hash = key_word(hash, item->layer);
		hash = key_word(hash, (uint32_t)item->layer_ok);
		hash = key_word(hash, (uint32_t)item->video_width);
		hash = key_word(hash, (uint32_t)item->video_height);
		hash = key_word(hash, (uint32_t)serial);
		hash = key_word(hash, (uint32_t)(serial >> 32));
		return hash;
	}

	/* A clip: its rounded corners and the axes it leaves open. */
	if (item->kind == PAINT_CLIP) {
		hash = key_radius(hash, item);
		hash = key_word(hash, item->open);
		return hash;
	}

	/* A nested group: its filters, and the map that turns what it holds (about a point inside the picture). */
	if (item->kind == PAINT_GROUP) {
		hash = key_filters(hash, item->filters, item->filter_count);
		hash = key_program_place(hash, item, input);
		hash = key_fade(hash, item);
		hash = key_word(hash, (uint32_t)item->transformed);
		hash = key_word(hash, (uint32_t)item->masked);
		hash = key_word(hash, (uint32_t)item->blend | (uint32_t)item->isolate << 8);
		hash = key_float(hash, item->map[0]);
		hash = key_float(hash, item->map[1]);
		hash = key_float(hash, item->map[2]);
		hash = key_float(hash, item->map[3]);
		hash = key_float(hash, item->map[4]);
		hash = key_float(hash, item->map[5]);
		hash = key_float(hash, item->map[6]);
		hash = key_float(hash, item->map[7]);
		hash = key_word(hash, (uint32_t)item->map_x - origin_x);
		hash = key_word(hash, (uint32_t)item->map_y - scroll_y - origin_y);
		return hash;
	}

	/* A backdrop filter: its filters and rounded corners. */
	if (item->kind == PAINT_BACKDROP) {
		hash = key_filters(hash, item->filters, item->filter_count);
		hash = key_radius(hash, item);
		return hash;
	}

	/* A frame of another document: which one. */
	if (item->kind == PAINT_FRAME) {
		hash = key_word(hash, (uint32_t)item->frame);
		hash = key_word(hash, (uint32_t)(item->frame >> 32));
		return hash;
	}

	/* A rectangle: its place, color and rounded corners, and the blurred shadow it shows a piece of. */
	hash = key_radius(hash, item);
	if (item->shadow != NULL) {
		hash = key_word(hash, 1U);
		hash = key_word(hash, (uint32_t)item->shadow_x);
		hash = key_word(hash, (uint32_t)item->shadow_y);
		hash = key_word(hash, (uint32_t)item->shadow->width);
		hash = key_word(hash, (uint32_t)item->shadow->height);
		for (corner = 0; corner < 4; corner++) {
			hash = key_word(hash, (uint32_t)item->shadow->radius[corner][0]);
			hash = key_word(hash, (uint32_t)item->shadow->radius[corner][1]);
		}
		hash = key_word(hash, (uint32_t)item->shadow->deviation);
		hash = key_word(hash, (uint32_t)item->shadow->inset);
	} else {
		hash = key_word(hash, 0U);
	}
	return hash;
}

/*
 * The key of the filtered picture of a backdrop: the filters, the rectangle
 * of the target they read (grab: x, y, width, height), the canvas color and
 * the atlas generation, to which layer_key_mix adds what is drawn there.
 */
uint64_t
layer_key_backdrop(
	const struct css_filter *filters,
	int count,
	const int grab[4],
	uint32_t canvas,
	uint64_t generation)
{
	uint64_t hash;
	int index;

	/* A word that no group's key starts with, then what the backdrop is made of. */
	hash = key_word(KEY_START, 0x42444b59U);
	hash = key_filters(hash, filters, count);
	for (index = 0; index < 4; index++)
		hash = key_word(hash, (uint32_t)grab[index]);
	hash = key_word(hash, canvas);
	hash = key_word(hash, (uint32_t)generation);
	hash = key_word(hash, (uint32_t)(generation >> 32));

	/* Succeeded: the key. */
	return hash;
}

/* Mixes size bytes at data into a hash, a byte at a time. */
uint64_t
layer_key_mix(
	uint64_t hash,
	const void *data,
	size_t size)
{
	const unsigned char *bytes;
	size_t index;

	/* Each byte is xored into the low bits of the hash, then the hash is spread by the prime. */
	bytes = data;
	for (index = 0; index < size; index++) {
		hash ^= (uint64_t)bytes[index];
		hash *= KEY_PRIME;
	}

	/* Succeeded: the hash with the bytes in it. */
	return hash;
}

/* Mixes size bytes at data into a hash, a 32-bit word at a time (size is a multiple of 4; a quarter of the steps of layer_key_mix). */
uint64_t
layer_key_mix_words(
	uint64_t hash,
	const void *data,
	size_t size)
{
	const unsigned char *bytes;
	uint32_t word;
	size_t index;

	/* Each word is copied out (the data need not be aligned), xored into the hash and spread by the prime. */
	bytes = data;
	for (index = 0; index + 4U <= size; index += 4U) {
		memcpy(&word, bytes + index, sizeof(word));
		hash ^= (uint64_t)word;
		hash *= KEY_PRIME;
	}

	/* Succeeded: the hash with the words in it. */
	return hash;
}
