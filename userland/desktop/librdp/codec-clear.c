/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * MS-RDPEGFX ClearCodec bitmap codec decoder.
 *
 * One bitmap is a small header followed by up to three layers drawn over each
 * other: runs of one color (residual), bands of pixel columns (V-bars) that
 * are kept and reused, and rectangles coded raw, as NSCodec, or as a palette
 * (RLEX).  Small bitmaps may also be kept whole as glyphs.  Every length and
 * position in the stream is checked before it is used, and the pixels one call
 * writes are limited so that a stream cannot ask for unbounded work.
 */

#include "codec-clear.h"
#include "codec-nsc.h"
#include "rdp.h"

#include <stdlib.h>
#include <string.h>

/* Sizes of the storages and limits of the stream. */
#define CLEAR_BAND_HEIGHT	52U
#define CLEAR_VBARS		32768U
#define CLEAR_SHORT_VBARS	16384U
#define CLEAR_GLYPHS		4000U
#define CLEAR_GLYPH_PIXELS	1024U
#define CLEAR_PALETTE		127U

/* Maximum total pixels of one bitmap (2^26). */
#define CLEAR_MAX_PIXELS	67108864UL

/* Pixels one call may write beyond four times the bitmap. */
#define CLEAR_BUDGET_EXTRA	1048576UL

/* Flags of the bitmap stream header. */
#define CLEAR_FLAG_GLYPH_INDEX	0x01U
#define CLEAR_FLAG_GLYPH_HIT	0x02U
#define CLEAR_FLAG_CACHE_RESET	0x04U

/* Codecs of one subcodec rectangle. */
#define CLEAR_SUBCODEC_RAW	0U
#define CLEAR_SUBCODEC_NSC	1U
#define CLEAR_SUBCODEC_RLEX	2U

/*
 * One reader over a part of the stream; `at` is the next unread byte.
 */
struct clear_reader {
	const uint8_t *data;
	size_t len;
	size_t at;
};

/*
 * One stored column of pixels, a V-bar or a short V-bar.  A column of length
 * 0 has never been stored or is empty.
 */
struct clear_column {
	uint8_t len;
	uint32_t pixels[CLEAR_BAND_HEIGHT];
};

/*
 * One stored glyph: its pixels in row order, without a shape.
 */
struct clear_glyph {
	uint32_t *pixels;
	uint32_t count;
};

/*
 * A rectangle of the destination that the layers draw into.
 */
struct clear_target {
	uint32_t *pixels;
	size_t stride;
	uint32_t width;
	uint32_t height;
};

/*
 * The header of one band, with its bottom row turned into a height.
 */
struct clear_band {
	uint32_t x_start;
	uint32_t x_end;
	uint32_t y_start;
	uint32_t height;
	uint32_t background;
};

/*
 * The state one stream sequence keeps between bitmaps.
 */
struct rdp_clear {
	struct clear_column *vbars;		/* CLEAR_VBARS, allocated by the first band */
	struct clear_column *short_vbars;	/* CLEAR_SHORT_VBARS, allocated with it */
	uint32_t vbar_at;
	uint32_t short_at;
	struct clear_glyph glyphs[CLEAR_GLYPHS];
	uint64_t budget;			/* pixels this call may still write */
};

static int clear_dims_valid(uint32_t width, uint32_t height);
static int clear_read_u8(struct clear_reader *reader, uint32_t *value);
static int clear_read_u16(struct clear_reader *reader, uint32_t *value);
static int clear_read_u32(struct clear_reader *reader, uint32_t *value);
static int clear_read_color(struct clear_reader *reader, uint32_t *color);
static int clear_read_run(struct clear_reader *reader, uint32_t *run);
static int clear_take(struct clear_reader *reader, size_t len, struct clear_reader *part);
static int clear_spend(struct rdp_clear *clear, uint64_t count);
static void clear_fill(const struct clear_target *target, uint32_t at, uint32_t count, uint32_t color);
static int clear_payload(struct rdp_clear *clear, struct clear_reader *reader, const struct clear_target *target);
static int clear_residual(struct rdp_clear *clear, struct clear_reader *reader, const struct clear_target *target);
static int clear_storage(struct rdp_clear *clear);
static int clear_read_band(struct clear_reader *reader, const struct clear_target *target, struct clear_band *band);
static int clear_bands(struct rdp_clear *clear, struct clear_reader *reader, const struct clear_target *target);
static int clear_vbar(struct rdp_clear *clear, struct clear_reader *reader, const struct clear_band *band, uint32_t *column);
static int clear_subcodecs(struct rdp_clear *clear, struct clear_reader *reader, const struct clear_target *target);
static int clear_raw(const struct clear_reader *part, const struct clear_target *rect);
static int clear_rlex(struct clear_reader *reader, const struct clear_target *rect);
static int clear_glyph_store(struct rdp_clear *clear, uint32_t index, const struct clear_target *target);
static int clear_glyph_draw(const struct rdp_clear *clear, uint32_t index, const struct clear_target *target);

/*
 * Allocates a ClearCodec context with empty glyph and V-bar storage.
 *
 * The V-bar storages are allocated by the first bitmap that has a band.  The
 * caller owns the context and releases it with rdp_clear_free().
 */
struct rdp_clear *
rdp_clear_new(
	void)
{
	struct rdp_clear *clear;

	/* Allocates a zeroed context. */
	clear = (struct rdp_clear *)calloc(1U, sizeof(*clear));

	/* Succeeded: the caller owns the context, or NULL when memory ran out. */
	return clear;
}

/*
 * Releases a ClearCodec context and its storages; NULL is allowed.
 */
void
rdp_clear_free(
	struct rdp_clear *clear)
{
	uint32_t i;

	/* Accepts a context that was never made. */
	if (clear == NULL)
		return;

	/* Frees every stored glyph. */
	for (i = 0U; i < CLEAR_GLYPHS; i++)
		free(clear->glyphs[i].pixels);

	/* Frees the V-bar storages and the context. */
	free(clear->vbars);
	free(clear->short_vbars);
	free(clear);
}

/*
 * Decodes one ClearCodec bitmap stream over the given 0xFFRRGGBB pixels.
 *
 * `stride` counts pixels.  Nothing outside width by height is written; pixels
 * no layer covers keep their value.  Returns RDP_OK, RDP_ERR_PROTO for an
 * invalid stream, or RDP_ERR_NOMEM.  After an error the pixels may be partly
 * drawn and the context must not be used for further bitmaps.
 */
int
rdp_clear_decode(
	struct rdp_clear *clear,
	const uint8_t *data,
	size_t len,
	uint32_t width,
	uint32_t height,
	uint32_t *pixels,
	size_t stride)
{
	struct clear_reader reader;
	struct clear_target target;
	uint32_t flags;
	uint32_t sequence;
	uint32_t index;
	uint64_t area;
	int valid;
	int error;

	/* Rejects missing buffers. */
	if (clear == NULL ||
	    data == NULL ||
	    pixels == NULL)
		return RDP_ERR_PROTO;

	/* Validates bitmap width, height, and total pixel cap. */
	valid = clear_dims_valid(width, height);
	if (valid == 0)
		return RDP_ERR_PROTO;

	/* Refuses a destination stride narrower than the bitmap width. */
	if (stride < (size_t)width)
		return RDP_ERR_PROTO;

	/* Describes the destination and the stream. */
	target.pixels = pixels;
	target.stride = stride;
	target.width = width;
	target.height = height;
	reader.data = data;
	reader.len = len;
	reader.at = 0U;

	/* Sets how many pixels this call may write. */
	area = (uint64_t)width * (uint64_t)height;
	clear->budget = area * 4U + CLEAR_BUDGET_EXTRA;

	/* Reads the flags. */
	error = clear_read_u8(&reader, &flags);
	if (error != RDP_OK)
		return error;

	/* Reads the sequence number, which is not checked: the transport keeps the order. */
	error = clear_read_u8(&reader, &sequence);
	if (error != RDP_OK)
		return error;

	/* Refuses flags the format does not define. */
	if ((flags & ~(CLEAR_FLAG_GLYPH_INDEX | CLEAR_FLAG_GLYPH_HIT | CLEAR_FLAG_CACHE_RESET)) != 0U)
		return RDP_ERR_PROTO;

	/* Moves the V-bar write positions back; stored columns and glyphs stay. */
	if ((flags & CLEAR_FLAG_CACHE_RESET) != 0U) {
		clear->vbar_at = 0U;
		clear->short_at = 0U;
	}

	/* Reads the glyph slot, which only small bitmaps may use. */
	index = 0U;
	if ((flags & CLEAR_FLAG_GLYPH_INDEX) != 0U) {
		error = clear_read_u16(&reader, &index);
		if (error != RDP_OK)
			return error;

		/* The slot number is below the storage size and the bitmap is small. */
		if (index >= CLEAR_GLYPHS || area > CLEAR_GLYPH_PIXELS)
			return RDP_ERR_PROTO;
	}

	/* Draws a stored glyph; a hit needs a slot and carries nothing after it. */
	if ((flags & CLEAR_FLAG_GLYPH_HIT) != 0U) {
		if ((flags & CLEAR_FLAG_GLYPH_INDEX) == 0U ||
		    reader.at != reader.len)
			return RDP_ERR_PROTO;

		/* Copies the stored pixels. */
		error = clear_glyph_draw(clear, index, &target);
		if (error != RDP_OK)
			return error;

		/* Succeeded: the glyph was copied. */
		return RDP_OK;
	}

	/* A stream with no payload draws nothing and stores no glyph. */
	if (reader.at == reader.len)
		return RDP_OK;

	/* Draws the layers. */
	error = clear_payload(clear, &reader, &target);
	if (error != RDP_OK)
		return error;

	/* Keeps the finished picture as a glyph when the stream names a slot. */
	if ((flags & CLEAR_FLAG_GLYPH_INDEX) != 0U) {
		error = clear_glyph_store(clear, index, &target);
		if (error != RDP_OK)
			return error;
	}

	/* Succeeded: the bitmap was drawn. */
	return RDP_OK;
}

/* Reports whether width and height satisfy the bitmap geometry limits. */
static int
clear_dims_valid(
	uint32_t width,
	uint32_t height)
{
	uint64_t total;

	/* Rejects zero or oversized widths before multiplying. */
	if (width < RDP_MIN_DIMENSION || width > RDP_MAX_DIMENSION)
		return 0;

	/* Rejects zero or oversized heights before multiplying. */
	if (height < RDP_MIN_DIMENSION || height > RDP_MAX_DIMENSION)
		return 0;

	/* Enforces the 2^26 total pixel cap. */
	total = (uint64_t)width * (uint64_t)height;
	if (total > (uint64_t)CLEAR_MAX_PIXELS)
		return 0;

	/* Succeeded: geometry is within the permitted bounds. */
	return 1;
}

/* Reads one byte, or refuses a stream that ended. */
static int
clear_read_u8(
	struct clear_reader *reader,
	uint32_t *value)
{
	/* Refuses reading past the end. */
	if (reader->len - reader->at < 1U)
		return RDP_ERR_PROTO;

	/* Takes the byte. */
	*value = (uint32_t)reader->data[reader->at];
	reader->at += 1U;

	/* Succeeded: one byte read. */
	return RDP_OK;
}

/* Reads one little-endian 16-bit value. */
static int
clear_read_u16(
	struct clear_reader *reader,
	uint32_t *value)
{
	const uint8_t *src;

	/* Refuses a value cut short. */
	if (reader->len - reader->at < 2U)
		return RDP_ERR_PROTO;

	/* Assembles the two bytes. */
	src = reader->data + reader->at;
	*value = (uint32_t)src[0] | ((uint32_t)src[1] << 8);
	reader->at += 2U;

	/* Succeeded: two bytes read. */
	return RDP_OK;
}

/* Reads one little-endian 32-bit value. */
static int
clear_read_u32(
	struct clear_reader *reader,
	uint32_t *value)
{
	const uint8_t *src;

	/* Refuses a value cut short. */
	if (reader->len - reader->at < 4U)
		return RDP_ERR_PROTO;

	/* Assembles the four bytes. */
	src = reader->data + reader->at;
	*value = (uint32_t)src[0] |
		((uint32_t)src[1] << 8) |
		((uint32_t)src[2] << 16) |
		((uint32_t)src[3] << 24);
	reader->at += 4U;

	/* Succeeded: four bytes read. */
	return RDP_OK;
}

/* Reads a blue, green, red triplet as an opaque 0xFFRRGGBB pixel. */
static int
clear_read_color(
	struct clear_reader *reader,
	uint32_t *color)
{
	const uint8_t *src;

	/* Refuses a triplet cut short. */
	if (reader->len - reader->at < 3U)
		return RDP_ERR_PROTO;

	/* Packs the three channels. */
	src = reader->data + reader->at;
	*color = 0xFF000000U |
		((uint32_t)src[2] << 16) |
		((uint32_t)src[1] << 8) |
		(uint32_t)src[0];
	reader->at += 3U;

	/* Succeeded: one color read. */
	return RDP_OK;
}

/* Reads a run length in its one, three, or seven byte form. */
static int
clear_read_run(
	struct clear_reader *reader,
	uint32_t *run)
{
	uint32_t factor;
	int error;

	/* The one byte form holds lengths below 255. */
	error = clear_read_u8(reader, &factor);
	if (error != RDP_OK)
		return error;

	/* Takes a longer form when the byte is 255. */
	if (factor == 255U) {
		/* The 16-bit form holds lengths below 65535. */
		error = clear_read_u16(reader, &factor);
		if (error != RDP_OK)
			return error;

		/* The 32-bit form holds the rest. */
		if (factor == 65535U) {
			error = clear_read_u32(reader, &factor);
			if (error != RDP_OK)
				return error;
		}
	}

	/* Succeeded: the length of the run, which may be 0. */
	*run = factor;
	return RDP_OK;
}

/* Splits off the next len bytes of a reader as a reader of their own. */
static int
clear_take(
	struct clear_reader *reader,
	size_t len,
	struct clear_reader *part)
{
	/* Refuses a part longer than what is left. */
	if (reader->len - reader->at < len)
		return RDP_ERR_PROTO;

	/* Describes the part and steps the outer reader over it. */
	part->data = reader->data + reader->at;
	part->len = len;
	part->at = 0U;
	reader->at += len;

	/* Succeeded: the part is readable on its own. */
	return RDP_OK;
}

/* Takes pixels from this call's limit before they are written. */
static int
clear_spend(
	struct rdp_clear *clear,
	uint64_t count)
{
	/* Refuses a stream that writes more than the limit. */
	if (count > clear->budget)
		return RDP_ERR_PROTO;

	/* Spends the pixels. */
	clear->budget -= count;

	/* Succeeded: the pixels may be written. */
	return RDP_OK;
}

/* Paints count pixels of one color from position `at` of a rectangle, row by row. */
static void
clear_fill(
	const struct clear_target *target,
	uint32_t at,
	uint32_t count,
	uint32_t color)
{
	uint32_t *row;
	uint32_t x;
	uint32_t y;
	uint32_t length;
	uint32_t i;

	/* Starts inside the row the position falls in. */
	y = at / target->width;
	x = at % target->width;
	while (count != 0U) {
		/* Paints as far as the row or the run reaches. */
		length = target->width - x;
		if (length > count)
			length = count;

		/* Paints this row's part of the run. */
		row = target->pixels + (size_t)y * target->stride;
		for (i = 0U; i < length; i++)
			row[x + i] = color;

		/* Continues at the start of the next row. */
		count -= length;
		x = 0U;
		y++;
	}
}

/* Reads the three layer lengths and draws the layers in order. */
static int
clear_payload(
	struct rdp_clear *clear,
	struct clear_reader *reader,
	const struct clear_target *target)
{
	struct clear_reader residual;
	struct clear_reader bands;
	struct clear_reader subcodecs;
	uint32_t residual_len;
	uint32_t bands_len;
	uint32_t subcodecs_len;
	size_t rest;
	int error;

	/* Reads the byte counts of the three layers. */
	error = clear_read_u32(reader, &residual_len);
	if (error != RDP_OK)
		return error;

	/* Reads the bands' byte count. */
	error = clear_read_u32(reader, &bands_len);
	if (error != RDP_OK)
		return error;

	/* Reads the subcodecs' byte count. */
	error = clear_read_u32(reader, &subcodecs_len);
	if (error != RDP_OK)
		return error;

	/* Refuses lengths that do not fill the rest exactly; subtraction cannot wrap. */
	rest = reader->len - reader->at;
	if (rest < (size_t)residual_len)
		return RDP_ERR_PROTO;

	/* Takes the residual layer's bytes from the rest. */
	rest -= (size_t)residual_len;
	if (rest < (size_t)bands_len)
		return RDP_ERR_PROTO;

	/* Takes the bands' bytes too; what is left must be the subcodecs'. */
	rest -= (size_t)bands_len;
	if (rest != (size_t)subcodecs_len)
		return RDP_ERR_PROTO;

	/* Splits the stream into the three layers. */
	error = clear_take(reader, (size_t)residual_len, &residual);
	if (error != RDP_OK)
		return error;

	/* Splits off the bands layer. */
	error = clear_take(reader, (size_t)bands_len, &bands);
	if (error != RDP_OK)
		return error;

	/* Splits off the subcodec layer. */
	error = clear_take(reader, (size_t)subcodecs_len, &subcodecs);
	if (error != RDP_OK)
		return error;

	/* Draws the first layer; an empty one is absent. */
	if (residual.len != 0U) {
		error = clear_residual(clear, &residual, target);
		if (error != RDP_OK)
			return error;
	}

	/* Draws the bands over it. */
	error = clear_bands(clear, &bands, target);
	if (error != RDP_OK)
		return error;

	/* Draws the subcodec rectangles over both. */
	error = clear_subcodecs(clear, &subcodecs, target);
	if (error != RDP_OK)
		return error;

	/* Succeeded: every layer was drawn. */
	return RDP_OK;
}

/* Draws the residual layer, whose runs cover the bitmap exactly. */
static int
clear_residual(
	struct rdp_clear *clear,
	struct clear_reader *reader,
	const struct clear_target *target)
{
	uint32_t total;
	uint32_t placed;
	uint32_t color;
	uint32_t run;
	int error;

	/* Paints run after run from the top left. */
	total = target->width * target->height;
	placed = 0U;
	while (reader->at < reader->len) {
		/* Reads the color and length of the next run. */
		error = clear_read_color(reader, &color);
		if (error != RDP_OK)
			return error;

		/* Reads the run's length. */
		error = clear_read_run(reader, &run);
		if (error != RDP_OK)
			return error;

		/* Refuses a run that reaches past the bitmap. */
		if (run > total - placed)
			return RDP_ERR_PROTO;

		/* Counts the run against the limit before painting it. */
		error = clear_spend(clear, run);
		if (error != RDP_OK)
			return error;

		/* Paints the run. */
		clear_fill(target, placed, run, color);
		placed += run;
	}

	/* Refuses a layer that leaves pixels uncovered. */
	if (placed != total)
		return RDP_ERR_PROTO;

	/* Succeeded: the whole bitmap was painted. */
	return RDP_OK;
}

/* Allocates the two V-bar storages when the first band arrives. */
static int
clear_storage(
	struct rdp_clear *clear)
{
	/* Allocates the storage of whole columns. */
	if (clear->vbars == NULL) {
		clear->vbars = (struct clear_column *)calloc(CLEAR_VBARS, sizeof(*clear->vbars));
		if (clear->vbars == NULL)
			return RDP_ERR_NOMEM;
	}

	/* Allocates the storage of short columns. */
	if (clear->short_vbars == NULL) {
		clear->short_vbars = (struct clear_column *)calloc(CLEAR_SHORT_VBARS, sizeof(*clear->short_vbars));
		if (clear->short_vbars == NULL)
			return RDP_ERR_NOMEM;
	}

	/* Succeeded: both storages exist. */
	return RDP_OK;
}

/* Reads and checks one band header. */
static int
clear_read_band(
	struct clear_reader *reader,
	const struct clear_target *target,
	struct clear_band *band)
{
	uint32_t y_end;
	int error;

	/* Reads the left and right columns, both included. */
	error = clear_read_u16(reader, &band->x_start);
	if (error != RDP_OK)
		return error;

	/* Reads the right column. */
	error = clear_read_u16(reader, &band->x_end);
	if (error != RDP_OK)
		return error;

	/* Reads the top and bottom rows, both included. */
	error = clear_read_u16(reader, &band->y_start);
	if (error != RDP_OK)
		return error;

	/* Reads the bottom row. */
	error = clear_read_u16(reader, &y_end);
	if (error != RDP_OK)
		return error;

	/* Reads the color of the pixels no short V-bar supplies. */
	error = clear_read_color(reader, &band->background);
	if (error != RDP_OK)
		return error;

	/* Refuses columns out of order or outside the bitmap. */
	if (band->x_start > band->x_end || band->x_end >= target->width)
		return RDP_ERR_PROTO;

	/* Refuses rows out of order or outside the bitmap. */
	if (band->y_start > y_end || y_end >= target->height)
		return RDP_ERR_PROTO;

	/* Refuses a band taller than a V-bar. */
	band->height = y_end - band->y_start + 1U;
	if (band->height > CLEAR_BAND_HEIGHT)
		return RDP_ERR_PROTO;

	/* Succeeded: the band can be drawn. */
	return RDP_OK;
}

/* Draws the bands layer, one V-bar per column of every band. */
static int
clear_bands(
	struct rdp_clear *clear,
	struct clear_reader *reader,
	const struct clear_target *target)
{
	struct clear_band band;
	uint32_t column[CLEAR_BAND_HEIGHT];
	uint32_t *top;
	uint32_t x;
	uint32_t y;
	int error;

	/* Draws band after band until the layer is used up. */
	while (reader->at < reader->len) {
		/* Reads the next band and makes sure the storages exist. */
		error = clear_read_band(reader, target, &band);
		if (error != RDP_OK)
			return error;

		/* Makes the storages the columns are kept in. */
		error = clear_storage(clear);
		if (error != RDP_OK)
			return error;

		/* Builds and draws the columns from left to right. */
		for (x = band.x_start; x <= band.x_end; x++) {
			error = clear_vbar(clear, reader, &band, column);
			if (error != RDP_OK)
				return error;

			/* Counts the column against the limit and paints it. */
			error = clear_spend(clear, band.height);
			if (error != RDP_OK)
				return error;

			/* Paints the column into the bitmap. */
			top = target->pixels + (size_t)band.y_start * target->stride + x;
			for (y = 0U; y < band.height; y++)
				top[(size_t)y * target->stride] = column[y];
		}
	}

	/* Succeeded: every band was drawn. */
	return RDP_OK;
}

/*
 * Reads one V-bar and builds its column of the band's height.
 *
 * A V-bar hit copies a stored column.  A short hit or a short miss places a
 * short column at row yOn over the band's background and stores the composed
 * column; a miss stores its short column too.
 */
static int
clear_vbar(
	struct rdp_clear *clear,
	struct clear_reader *reader,
	const struct clear_band *band,
	uint32_t *column)
{
	const struct clear_column *stored;
	const struct clear_column *short_column;
	struct clear_column fresh;
	struct clear_column *slot;
	uint32_t header;
	uint32_t y_on;
	uint32_t y_off;
	uint32_t y;
	int error;

	/* Reads the header that tells the three kinds apart. */
	error = clear_read_u16(reader, &header);
	if (error != RDP_OK)
		return error;

	/* A hit: the stored column, with the background where it is shorter. */
	if ((header & 0x8000U) != 0U) {
		stored = &clear->vbars[header & 0x7FFFU];
		for (y = 0U; y < band->height; y++) {
			/* Takes the stored pixel where there is one. */
			if (y < stored->len) {
				column[y] = stored->pixels[y];
			} else {
				column[y] = band->background;
			}
		}

		/* Succeeded: a hit stores nothing new. */
		return RDP_OK;
	}

	/* A short hit reuses a stored short column; a short miss brings a new one. */
	if ((header & 0x4000U) != 0U) {
		error = clear_read_u8(reader, &y_on);
		if (error != RDP_OK)
			return error;

		/* The stored short column placed at yOn must fit in the band. */
		short_column = &clear->short_vbars[header & 0x3FFFU];
		if (y_on > band->height || short_column->len > band->height - y_on)
			return RDP_ERR_PROTO;
	} else {
		/* The pixels run from row yOn up to, but not including, row yOff. */
		y_on = header & 0xFFU;
		y_off = (header >> 8) & 0x3FU;
		if (y_on > y_off || y_off > band->height)
			return RDP_ERR_PROTO;

		/* Reads the short column's colors. */
		memset(&fresh, 0, sizeof(fresh));
		fresh.len = (uint8_t)(y_off - y_on);
		for (y = 0U; y < fresh.len; y++) {
			error = clear_read_color(reader, &fresh.pixels[y]);
			if (error != RDP_OK)
				return error;
		}

		/* Stores the short column and moves its write position. */
		slot = &clear->short_vbars[clear->short_at];
		*slot = fresh;
		clear->short_at = (clear->short_at + 1U) % CLEAR_SHORT_VBARS;
		short_column = slot;
	}

	/* Composes the whole column over the background. */
	for (y = 0U; y < band->height; y++)
		column[y] = band->background;

	/* Lays the short column over it from row yOn. */
	for (y = 0U; y < short_column->len; y++)
		column[y_on + y] = short_column->pixels[y];

	/* Stores the composed column and moves its write position. */
	slot = &clear->vbars[clear->vbar_at];
	slot->len = (uint8_t)band->height;
	memcpy(slot->pixels, column, (size_t)band->height * sizeof(column[0]));
	clear->vbar_at = (clear->vbar_at + 1U) % CLEAR_VBARS;

	/* Succeeded: the column is ready to draw. */
	return RDP_OK;
}

/* Draws the subcodec layer, rectangle by rectangle. */
static int
clear_subcodecs(
	struct rdp_clear *clear,
	struct clear_reader *reader,
	const struct clear_target *target)
{
	struct clear_reader part;
	struct clear_target rect;
	uint32_t x;
	uint32_t y;
	uint32_t length;
	uint32_t codec;
	int error;

	/* Draws rectangle after rectangle until the layer is used up. */
	while (reader->at < reader->len) {
		/* Reads the position and size of the rectangle. */
		error = clear_read_u16(reader, &x);
		if (error != RDP_OK)
			return error;

		/* Reads the top edge. */
		error = clear_read_u16(reader, &y);
		if (error != RDP_OK)
			return error;

		/* Reads the width. */
		error = clear_read_u16(reader, &rect.width);
		if (error != RDP_OK)
			return error;

		/* Reads the height. */
		error = clear_read_u16(reader, &rect.height);
		if (error != RDP_OK)
			return error;

		/* Reads the data length and the codec, and takes the data. */
		error = clear_read_u32(reader, &length);
		if (error != RDP_OK)
			return error;

		/* Reads the codec. */
		error = clear_read_u8(reader, &codec);
		if (error != RDP_OK)
			return error;

		/* Splits off the rectangle's data. */
		error = clear_take(reader, (size_t)length, &part);
		if (error != RDP_OK)
			return error;

		/* Refuses an empty rectangle. */
		if (rect.width == 0U || rect.height == 0U)
			return RDP_ERR_PROTO;

		/* Refuses a rectangle past the right edge. */
		if (rect.width > target->width || x > target->width - rect.width)
			return RDP_ERR_PROTO;

		/* Refuses a rectangle past the bottom edge. */
		if (rect.height > target->height || y > target->height - rect.height)
			return RDP_ERR_PROTO;

		/* Every codec fills the whole rectangle, so it counts before decoding. */
		error = clear_spend(clear, (uint64_t)rect.width * (uint64_t)rect.height);
		if (error != RDP_OK)
			return error;

		/* Points the rectangle into the destination. */
		rect.stride = target->stride;
		rect.pixels = target->pixels + (size_t)y * target->stride + x;

		/* Decodes the data into the rectangle. */
		switch (codec) {
		case CLEAR_SUBCODEC_RAW:
			error = clear_raw(&part, &rect);
			break;
		case CLEAR_SUBCODEC_NSC:
			error = rdp_nsc_decode(part.data, part.len, rect.width, rect.height, rect.pixels, rect.stride);
			break;
		case CLEAR_SUBCODEC_RLEX:
			error = clear_rlex(&part, &rect);
			break;
		default:
			error = RDP_ERR_PROTO;
			break;
		}

		/* Refuses an unknown codec and data the codec refused. */
		if (error != RDP_OK)
			return error;
	}

	/* Succeeded: every rectangle was drawn. */
	return RDP_OK;
}

/* Copies raw blue, green, red pixels into a rectangle. */
static int
clear_raw(
	const struct clear_reader *part,
	const struct clear_target *rect)
{
	struct clear_reader reader;
	uint32_t *row;
	uint32_t x;
	uint32_t y;
	int error;

	/* Refuses data other than three bytes a pixel. */
	if ((uint64_t)part->len != (uint64_t)rect->width * (uint64_t)rect->height * 3U)
		return RDP_ERR_PROTO;

	/* Reads the pixels row by row. */
	reader = *part;
	for (y = 0U; y < rect->height; y++) {
		row = rect->pixels + (size_t)y * rect->stride;
		for (x = 0U; x < rect->width; x++) {
			error = clear_read_color(&reader, &row[x]);
			if (error != RDP_OK)
				return error;
		}
	}

	/* Succeeded: the rectangle was filled. */
	return RDP_OK;
}

/*
 * Decodes palette runs into a rectangle.
 *
 * Each segment repeats the first color of a suite for its run length and then
 * walks the suite, one pixel per palette entry, up to its stop entry.
 */
static int
clear_rlex(
	struct clear_reader *reader,
	const struct clear_target *rect)
{
	uint32_t palette[CLEAR_PALETTE];
	uint32_t colors;
	uint32_t bits;
	uint32_t code;
	uint32_t stop;
	uint32_t depth;
	uint32_t start;
	uint32_t run;
	uint32_t total;
	uint32_t placed;
	uint32_t i;
	int error;

	/* Reads the palette size. */
	error = clear_read_u8(reader, &colors);
	if (error != RDP_OK)
		return error;

	/* Refuses an empty or oversized palette. */
	if (colors == 0U || colors > CLEAR_PALETTE)
		return RDP_ERR_PROTO;

	/* Reads the palette colors. */
	for (i = 0U; i < colors; i++) {
		error = clear_read_color(reader, &palette[i]);
		if (error != RDP_OK)
			return error;
	}

	/* Counts the bits that hold the largest palette index; the rest of a code byte is depth. */
	bits = 0U;
	while ((1U << bits) < colors)
		bits++;

	/* Paints segment after segment. */
	total = rect->width * rect->height;
	placed = 0U;
	while (reader->at < reader->len) {
		/* Reads the code byte and the run length of the next segment. */
		error = clear_read_u8(reader, &code);
		if (error != RDP_OK)
			return error;

		/* Reads the run length. */
		error = clear_read_run(reader, &run);
		if (error != RDP_OK)
			return error;

		/* Refuses a suite that starts below the palette or stops beyond it. */
		stop = code & ((1U << bits) - 1U);
		depth = code >> bits;
		if (depth > stop || stop >= colors)
			return RDP_ERR_PROTO;

		/* Finds the suite's first entry. */
		start = stop - depth;

		/* Refuses a run that reaches past the rectangle. */
		if (run > total - placed)
			return RDP_ERR_PROTO;

		/* Refuses a suite that reaches past the rectangle. */
		if (depth + 1U > total - placed - run)
			return RDP_ERR_PROTO;

		/* Paints the run, then the suite one entry at a time. */
		clear_fill(rect, placed, run, palette[start]);
		placed += run;
		for (i = start; i <= stop; i++) {
			clear_fill(rect, placed, 1U, palette[i]);
			placed++;
		}
	}

	/* Refuses data that leaves pixels uncovered. */
	if (placed != total)
		return RDP_ERR_PROTO;

	/* Succeeded: the rectangle was filled. */
	return RDP_OK;
}

/* Keeps the pixels of a finished bitmap in a glyph slot, replacing what it held. */
static int
clear_glyph_store(
	struct rdp_clear *clear,
	uint32_t index,
	const struct clear_target *target)
{
	struct clear_glyph *glyph;
	uint32_t *pixels;
	uint32_t count;
	uint32_t y;

	/* Allocates a block of the new size when the slot holds another one. */
	glyph = &clear->glyphs[index];
	count = target->width * target->height;
	if (glyph->count != count) {
		pixels = (uint32_t *)malloc((size_t)count * sizeof(*pixels));
		if (pixels == NULL)
			return RDP_ERR_NOMEM;

		/* Replaces the slot's pixels. */
		free(glyph->pixels);
		glyph->pixels = pixels;
		glyph->count = count;
	}

	/* Packs the rows, leaving out the destination's padding. */
	for (y = 0U; y < target->height; y++) {
		memcpy(glyph->pixels + (size_t)y * target->width,
		       target->pixels + (size_t)y * target->stride,
		       (size_t)target->width * sizeof(*glyph->pixels));
	}

	/* Succeeded: the glyph is stored. */
	return RDP_OK;
}

/* Copies a stored glyph into the bitmap in row order. */
static int
clear_glyph_draw(
	const struct rdp_clear *clear,
	uint32_t index,
	const struct clear_target *target)
{
	const struct clear_glyph *glyph;
	uint32_t count;
	uint32_t y;

	/* Refuses an empty slot or one with fewer pixels; its shape does not matter. */
	glyph = &clear->glyphs[index];
	count = target->width * target->height;
	if (glyph->pixels == NULL || glyph->count < count)
		return RDP_ERR_PROTO;

	/* Spreads the stored pixels over the rows. */
	for (y = 0U; y < target->height; y++) {
		memcpy(target->pixels + (size_t)y * target->stride,
		       glyph->pixels + (size_t)y * target->width,
		       (size_t)target->width * sizeof(*glyph->pixels));
	}

	/* Succeeded: the glyph was drawn. */
	return RDP_OK;
}
