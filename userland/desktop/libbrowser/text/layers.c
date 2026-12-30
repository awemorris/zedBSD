/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The colour layers of a face: a glyph drawn as a stack of other glyphs, each
 * filled with a colour, which an icon font and an outline emoji font use.
 * The COLR table (version 0) lists a glyph's layers, and the CPAL table the
 * colours of its palettes (and, in version 1, which of them are for a light or
 * a dark background).  A layer of the palette entry 0xFFFF, or of an entry the
 * palette does not have, takes the text's colour.
 *
 * The tables come from a file that cannot be trusted, so every offset and
 * count is checked against the lengths of the tables before anything is read
 * through it: a face with a table that does not hold together has no layers
 * and is drawn as its own outlines.
 */

#include "text/text.h"

#include <string.h>

/* The bytes of the headers and of the records of the two tables. */
#define LAYERS_COLR_HEADER	14U
#define LAYERS_CPAL_HEADER	12U
#define LAYERS_BASE_RECORD	6U
#define LAYERS_LAYER_RECORD	4U
#define LAYERS_PALETTE_RECORD	2U
#define LAYERS_COLOR_RECORD	4U
#define LAYERS_TYPE_RECORD	4U

/* The type flags of a palette meant for a light background and for a dark one. */
#define LAYERS_TYPE_LIGHT	1U
#define LAYERS_TYPE_DARK	2U

/* The most layers a glyph is drawn from (a glyph with more is drawn as its outline). */
#define LAYERS_MAX		256U

static unsigned layers_u16(const unsigned char *bytes);
static size_t layers_u32(const unsigned char *bytes);
static int layers_fit(size_t offset, size_t count, size_t size, size_t length);

/*
 * Reads a font file's layer tables; a file without them, or with broken
 * ones, has no layers.
 */
void
text_layers_read(
	const struct wb_buffer *data,
	struct text_layers *layers)
{
	const unsigned char *colr;
	const unsigned char *cpal;
	size_t colr_length;
	size_t cpal_length;
	size_t base_offset;
	size_t layer_offset;
	size_t color_offset;
	size_t types_offset;
	size_t base_count;
	size_t record_count;
	size_t entry_count;
	size_t palette_count;
	size_t color_count;
	size_t first;
	size_t index;
	unsigned entry;
	int fits;

	/* A face has none until both tables are read and hold together. */
	memset(layers, 0, sizeof(*layers));
	colr = text_font_table(data, "COLR", LAYERS_COLR_HEADER, &colr_length);
	cpal = text_font_table(data, "CPAL", LAYERS_CPAL_HEADER, &cpal_length);
	if (colr == NULL || cpal == NULL)
		return;

	/* The counts and offsets of the two headers, which a later version of either table holds too. */
	base_count = layers_u16(colr + 2);
	base_offset = layers_u32(colr + 4);
	layer_offset = layers_u32(colr + 8);
	record_count = layers_u16(colr + 12);
	entry_count = layers_u16(cpal + 2);
	palette_count = layers_u16(cpal + 4);
	color_count = layers_u16(cpal + 6);
	color_offset = layers_u32(cpal + 8);
	if (base_count == 0U || palette_count == 0U || entry_count == 0U)
		return;

	/* Every list lies inside its table. */
	fits = layers_fit(base_offset, base_count, LAYERS_BASE_RECORD, colr_length);
	if (!fits)
		return;
	fits = layers_fit(layer_offset, record_count, LAYERS_LAYER_RECORD, colr_length);
	if (!fits)
		return;
	fits = layers_fit(LAYERS_CPAL_HEADER, palette_count, LAYERS_PALETTE_RECORD, cpal_length);
	if (!fits)
		return;
	fits = layers_fit(color_offset, color_count, LAYERS_COLOR_RECORD, cpal_length);
	if (!fits)
		return;

	/* Every palette's colours lie inside the colour records. */
	for (index = 0; index < palette_count; index++) {
		first = layers_u16(cpal + LAYERS_CPAL_HEADER + index * LAYERS_PALETTE_RECORD);
		if (first + entry_count > color_count)
			return;
	}

	/* The palettes' type flags, which a version 1 table has after the colour indices (none when their list does not fit). */
	types_offset = 0U;
	fits = layers_fit(LAYERS_CPAL_HEADER + palette_count * LAYERS_PALETTE_RECORD, 1U, LAYERS_TYPE_RECORD, cpal_length);
	if (fits && layers_u16(cpal) >= 1U)
		types_offset = layers_u32(cpal + LAYERS_CPAL_HEADER + palette_count * LAYERS_PALETTE_RECORD);
	if (types_offset != 0U) {
		fits = layers_fit(types_offset, palette_count, LAYERS_TYPE_RECORD, cpal_length);
		if (fits)
			layers->types = (size_t)(cpal - data->data) + types_offset;
	}

	/* Records where the lists are in the file. */
	layers->bases = (size_t)(colr - data->data) + base_offset;
	layers->records = (size_t)(colr - data->data) + layer_offset;
	layers->palettes = (size_t)(cpal - data->data) + LAYERS_CPAL_HEADER;
	layers->colors = (size_t)(cpal - data->data) + color_offset;
	layers->base_count = (unsigned)base_count;
	layers->record_count = (unsigned)record_count;
	layers->entry_count = (unsigned)entry_count;
	layers->palette_count = (unsigned)palette_count;
	layers->color_count = (unsigned)color_count;

	/* Whether any layer takes the text's colour, so that only such a face's glyphs are cached for each colour. */
	for (index = 0; index < record_count; index++) {
		entry = layers_u16(data->data + layers->records + index * LAYERS_LAYER_RECORD + 2U);
		if (entry >= entry_count)
			layers->inks = 1;
	}
}

/*
 * Finds the layers of a glyph: how many there are (0: it is not made of
 * layers) and the number of the first.
 */
unsigned
text_layers_of(
	const struct wb_buffer *data,
	const struct text_layers *layers,
	unsigned glyph,
	unsigned *first)
{
	const unsigned char *record;
	unsigned low;
	unsigned high;
	unsigned middle;
	unsigned found;
	unsigned start;
	unsigned count;

	/* Searches the base records, which are sorted by glyph (a list out of order only finds less). */
	low = 0U;
	high = layers->base_count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		record = data->data + layers->bases + (size_t)middle * LAYERS_BASE_RECORD;
		found = layers_u16(record);
		if (found < glyph) {
			low = middle + 1U;
		} else if (found > glyph) {
			high = middle;
		} else {
			/* The glyph's layers, when the layer list holds them all and they are few enough to draw. */
			start = layers_u16(record + 2);
			count = layers_u16(record + 4);
			if (count == 0U || count > LAYERS_MAX || start + count > layers->record_count)
				return 0U;
			*first = start;

			/* Succeeded: the glyph is drawn from its layers. */
			return count;
		}
	}

	/* The glyph has none. */
	return 0U;
}

/*
 * The face's own palette index a chosen palette names: its index when the face
 * has it, or the first palette meant for the chosen background; else 0.
 */
unsigned
text_layers_palette(
	const struct wb_buffer *data,
	const struct text_layers *layers,
	const struct text_palette *palette)
{
	unsigned wanted;
	unsigned index;
	size_t flags;

	/* A palette by its index, when the face has that many. */
	if (palette->kind == TEXT_PALETTE_INDEX)
		return palette->index < layers->palette_count ? (unsigned)palette->index : 0U;
	if (palette->kind != TEXT_PALETTE_LIGHT && palette->kind != TEXT_PALETTE_DARK)
		return 0U;

	/* The first palette whose type says it is for that background. */
	wanted = palette->kind == TEXT_PALETTE_LIGHT ? LAYERS_TYPE_LIGHT : LAYERS_TYPE_DARK;
	for (index = 0U; index < layers->palette_count && layers->types != 0U; index++) {
		flags = layers_u32(data->data + layers->types + (size_t)index * LAYERS_TYPE_RECORD);
		if ((flags & wanted) != 0U)
			return index;
	}

	/* None says so. */
	return 0U;
}

/*
 * Reads one layer: its glyph and its colour as a straight 0xAARRGGBB, of the
 * face's palette at index with the chosen palette's colours changed; ink when
 * the layer takes the text's colour or the palette has no such entry.
 */
uint32_t
text_layer_color(
	const struct wb_buffer *data,
	const struct text_layers *layers,
	unsigned record,
	uint32_t ink,
	unsigned index,
	const struct text_palette *palette,
	unsigned *glyph)
{
	const unsigned char *layer;
	const unsigned char *color;
	size_t first;
	unsigned entry;
	size_t changed;
	uint32_t word;

	/* The layer's glyph and the palette entry it is filled with. */
	layer = data->data + layers->records + (size_t)record * LAYERS_LAYER_RECORD;
	*glyph = layers_u16(layer);
	entry = layers_u16(layer + 2);
	if (entry >= layers->entry_count)
		return ink;

	/* A colour the chosen palette changes. */
	for (changed = 0; changed < palette->count; changed++) {
		if (palette->colors[changed].entry == entry)
			return palette->colors[changed].color;
	}

	/* The entry of the palette, whose colour records hold blue, green, red and alpha. */
	first = layers_u16(data->data + layers->palettes + (size_t)index * LAYERS_PALETTE_RECORD);
	color = data->data + layers->colors + (first + entry) * LAYERS_COLOR_RECORD;
	word = (uint32_t)color[3] << 24;
	word |= (uint32_t)color[2] << 16;
	word |= (uint32_t)color[1] << 8;
	word |= (uint32_t)color[0];

	/* Succeeded: the layer's colour. */
	return word;
}

/* Reads a big-endian 16-bit value. */
static unsigned
layers_u16(
	const unsigned char *bytes)
{
	/* Succeeded: the value. */
	return ((unsigned)bytes[0] << 8) | (unsigned)bytes[1];
}

/* Reads a big-endian 32-bit value. */
static size_t
layers_u32(
	const unsigned char *bytes)
{
	/* Succeeded: the value. */
	return ((size_t)bytes[0] << 24) | ((size_t)bytes[1] << 16) | ((size_t)bytes[2] << 8) | (size_t)bytes[3];
}

/* Tells whether count records of size bytes from offset lie inside a table of length bytes. */
static int
layers_fit(
	size_t offset,
	size_t count,
	size_t size,
	size_t length)
{
	/* Compares by taking from the length, so that no sum can wrap. */
	if (offset > length)
		return 0;
	if (count * size > length - offset)
		return 0;

	/* The records fit. */
	return 1;
}
