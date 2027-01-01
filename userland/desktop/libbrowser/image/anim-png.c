/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The frames of an animated PNG (image/anim.h): its chunks walked without
 * decoding any pixels, and a still PNG file of one frame for the PNG decoder.
 *
 * The layout is that of the PNG specification with its animation chunks,
 * acTL, fcTL and fdAT.  A frame whose fcTL comes before the IDAT chunks has
 * them as its data, and any other frame has the fdAT chunks after its fcTL.
 * The bytes come from the network, so every length is compared with the bytes
 * left before it is used.
 */

#include "image/anim.h"

#include <zlib/zlib.h>

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The bytes of the signature. */
#define PNG_ANIM_SIGNATURE	8U

/* The bytes of a chunk around its data: its length, its name and its CRC. */
#define PNG_ANIM_AROUND		12U

/* The bytes of the data of IHDR, acTL and fcTL, and of the sequence number that leads an fdAT's. */
#define PNG_ANIM_HEADER_DATA	13U
#define PNG_ANIM_ANIMATION_DATA	8U
#define PNG_ANIM_CONTROL_DATA	26U
#define PNG_ANIM_NUMBER_DATA	4U

/* The bytes of a whole IHDR chunk. */
#define PNG_ANIM_HEADER_CHUNK	(PNG_ANIM_AROUND + PNG_ANIM_HEADER_DATA)

/* The most a still file is larger than the file its frame is taken from. */
#define PNG_ANIM_STILL_EXTRA	64U

/* The largest four-byte number the specification allows. */
#define PNG_ANIM_NUMBER_MAX	0x7fffffffU

/* The denominator of a frame's delay when the file gives 0. */
#define PNG_ANIM_DELAY_DENOMINATOR	100U

/* The disposal and blending operations of fcTL. */
#define PNG_ANIM_DISPOSE_NONE		0U
#define PNG_ANIM_DISPOSE_BACKGROUND	1U
#define PNG_ANIM_DISPOSE_PREVIOUS	2U
#define PNG_ANIM_BLEND_OVER		1U

/* The chunks told apart; every other one is PNG_ANIM_OTHER. */
enum png_anim_kind {
	PNG_ANIM_OTHER,
	PNG_ANIM_IHDR,
	PNG_ANIM_ACTL,
	PNG_ANIM_FCTL,
	PNG_ANIM_IDAT,
	PNG_ANIM_FDAT,
	PNG_ANIM_IEND
};

/* One whole chunk of the file: where it starts, its kind, its four-byte name and its data, followed by the CRC. */
struct png_anim_chunk {
	size_t start;
	enum png_anim_kind kind;
	const unsigned char *name;
	const unsigned char *data;
	size_t size;
};

/*
 * What the walk of a file has read so far.  frames is acTL's count (0 before
 * it), number the sequence number the next fcTL or fdAT must have, pixels set
 * once an IDAT has come.  While open is set, frame is being read: its data are
 * the IDAT chunks when from_idat is set, and has_data tells one has come.
 */
struct png_anim_walk {
	struct img_anim_frame frame;
	uint32_t frames;
	uint32_t number;
	int pixels;
	int open;
	int from_idat;
	int has_data;
};

static int png_next_chunk(const unsigned char *bytes, size_t length, size_t *position, struct png_anim_chunk *chunk);
static enum png_anim_kind png_anim_kind_of(const unsigned char *name);
static int png_anim_checked(const struct png_anim_chunk *chunk);
static int png_anim_animation(struct png_anim_walk *walk, struct img_anim_table *table, const struct png_anim_chunk *chunk);
static int png_anim_control(struct png_anim_walk *walk, const struct img_anim_table *table, const struct png_anim_chunk *chunk);
static int png_anim_idat(struct png_anim_walk *walk, const struct png_anim_chunk *chunk);
static int png_anim_fdat(struct png_anim_walk *walk, const struct png_anim_chunk *chunk);
static void png_anim_take(struct png_anim_walk *walk, const struct png_anim_chunk *chunk);
static int png_anim_finish(struct png_anim_walk *walk, struct img_anim_table *table);
static size_t png_anim_header_chunks(const unsigned char *bytes, size_t length, unsigned char *out);
static size_t png_anim_data_chunks(const unsigned char *bytes, const struct img_anim_frame *frame, unsigned char *out);
static void png_anim_put_chunk(unsigned char *out, const char *name, const unsigned char *data, size_t size);
static uint32_t png_anim_get32(const unsigned char *bytes);
static uint32_t png_anim_get16(const unsigned char *bytes);
static void png_anim_put32(unsigned char *bytes, uint32_t value);

/*
 * Reads an animated PNG's whole frames into an empty table, with its canvas
 * and how many times it is played.  A frame is whole when its data is there
 * and the next fcTL or IEND follows.  The walk ends at IEND, at a chunk cut
 * short, at anything the animation does not allow, at as many frames as acTL
 * says and at a full table.  Reports 0 (the table may then have no frames, as
 * for a PNG with no acTL before its IDAT) or ENOMEM.
 */
int
img_anim_scan_png(
	const unsigned char *bytes,
	size_t length,
	struct img_anim_table *table)
{
	struct png_anim_walk walk;
	struct png_anim_chunk chunk;
	size_t position;
	uint32_t width;
	uint32_t height;
	int error;

	/* The header chunk comes first, after the signature. */
	if (length < PNG_ANIM_SIGNATURE)
		return 0;
	position = PNG_ANIM_SIGNATURE;
	error = png_next_chunk(bytes, length, &position, &chunk);
	if (error != 0)
		return 0;
	if (chunk.kind != PNG_ANIM_IHDR || chunk.size != PNG_ANIM_HEADER_DATA)
		return 0;

	/* The canvas is the picture's size. */
	width = png_anim_get32(chunk.data);
	height = png_anim_get32(chunk.data + 4);
	if (width == 0U || width > PNG_ANIM_NUMBER_MAX)
		return 0;
	if (height == 0U || height > PNG_ANIM_NUMBER_MAX)
		return 0;

	/* The table's canvas. */
	table->width = (int)width;
	table->height = (int)height;

	/* Each chunk after it, until one ends the animation. */
	memset(&walk, 0, sizeof(walk));
	for (;;) {
		error = png_next_chunk(bytes, length, &position, &chunk);
		if (error != 0)
			break;

		/* Each chunk of the animation has its reader; the others are passed over. */
		error = 0;
		switch (chunk.kind) {
		case PNG_ANIM_ACTL:
			error = png_anim_animation(&walk, table, &chunk);
			break;
		case PNG_ANIM_FCTL:
			/* The frame before is whole now that the next one begins. */
			error = png_anim_finish(&walk, table);
			if (error == 0)
				error = png_anim_control(&walk, table, &chunk);
			break;
		case PNG_ANIM_IDAT:
			error = png_anim_idat(&walk, &chunk);
			break;
		case PNG_ANIM_FDAT:
			error = png_anim_fdat(&walk, &chunk);
			break;
		case PNG_ANIM_IEND:
			/* The last frame is whole now that the file ends. */
			error = png_anim_finish(&walk, table);
			break;
		default:
			break;
		}

		/* Memory running out is reported; anything else that ends the animation leaves the frames before it. */
		if (error == ENOMEM)
			return ENOMEM;
		if (error != 0 || chunk.kind == PNG_ANIM_IEND)
			break;
	}

	/* Succeeded: the table holds the whole frames. */
	return 0;
}

/*
 * Makes a still PNG file of one frame: the file's header chunk with the
 * frame's size, the file's other chunks before its picture data but for the
 * animation's (the palette, the transparency and the colour chunks), the
 * frame's data as IDAT chunks, and IEND.  *still is the caller's to free.
 * Reports 0, ENOMEM, or EINVAL for a frame that is not of this file.
 */
int
img_anim_still_png(
	const unsigned char *bytes,
	size_t length,
	const struct img_anim_frame *frame,
	unsigned char **still,
	size_t *still_length)
{
	unsigned char header[PNG_ANIM_HEADER_DATA];
	struct png_anim_chunk chunk;
	unsigned char *out;
	size_t position;
	size_t total;
	size_t at;
	size_t size;
	int error;

	/* Nothing is given unless the file is made. */
	*still = NULL;
	*still_length = 0;

	/* The frame lies past the header chunk and within the file. */
	if (length < PNG_ANIM_SIGNATURE + PNG_ANIM_HEADER_CHUNK)
		return EINVAL;
	if (frame->offset < PNG_ANIM_SIGNATURE + PNG_ANIM_HEADER_CHUNK)
		return EINVAL;
	if (frame->offset >= frame->end || frame->end > length)
		return EINVAL;

	/* The file's header chunk, which the still one keeps but for the size. */
	position = PNG_ANIM_SIGNATURE;
	error = png_next_chunk(bytes, length, &position, &chunk);
	if (error != 0)
		return EINVAL;
	if (chunk.kind != PNG_ANIM_IHDR || chunk.size != PNG_ANIM_HEADER_DATA)
		return EINVAL;
	memcpy(header, chunk.data, PNG_ANIM_HEADER_DATA);
	png_anim_put32(header, (uint32_t)frame->width);
	png_anim_put32(header + 4, (uint32_t)frame->height);

	/* The size of it all: the signature, IHDR, the chunks kept, the frame's data and IEND. */
	total = PNG_ANIM_SIGNATURE + PNG_ANIM_HEADER_CHUNK + PNG_ANIM_AROUND;
	total += png_anim_header_chunks(bytes, length, NULL);
	total += png_anim_data_chunks(bytes, frame, NULL);

	/* The chunks kept and the data are separate parts of the file, so the still one cannot be much larger. */
	if (total > length + PNG_ANIM_STILL_EXTRA)
		return EINVAL;

	/* Room for the still file. */
	out = malloc(total);
	if (out == NULL)
		return ENOMEM;

	/* The signature and the header chunk. */
	memcpy(out, bytes, PNG_ANIM_SIGNATURE);
	at = PNG_ANIM_SIGNATURE;
	png_anim_put_chunk(out + at, "IHDR", header, PNG_ANIM_HEADER_DATA);
	at += PNG_ANIM_HEADER_CHUNK;

	/* The chunks the frame's pixels are read by. */
	size = png_anim_header_chunks(bytes, length, out + at);
	at += size;

	/* The frame's data, then the end. */
	size = png_anim_data_chunks(bytes, frame, out + at);
	at += size;
	png_anim_put_chunk(out + at, "IEND", NULL, 0U);

	/* Succeeded: the caller has the still file. */
	*still = out;
	*still_length = total;
	return 0;
}

/* Reads the chunk at *position and moves past it; reports 0, or EINVAL when the file ends before the chunk does. */
static int
png_next_chunk(
	const unsigned char *bytes,
	size_t length,
	size_t *position,
	struct png_anim_chunk *chunk)
{
	size_t left;
	size_t size;

	/* Room for the length, the name and the CRC. */
	left = length - *position;
	if (left < PNG_ANIM_AROUND)
		return EINVAL;

	/* Room for the data as well. */
	size = png_anim_get32(bytes + *position);
	if (size > left - PNG_ANIM_AROUND)
		return EINVAL;

	/* The chunk's parts. */
	chunk->start = *position;
	chunk->name = bytes + *position + 4U;
	chunk->data = bytes + *position + 8U;
	chunk->size = size;
	chunk->kind = png_anim_kind_of(chunk->name);
	*position += size + PNG_ANIM_AROUND;

	/* Succeeded: the chunk is whole. */
	return 0;
}

/* Tells which chunk a four-byte name is. */
static enum png_anim_kind
png_anim_kind_of(
	const unsigned char *name)
{
	static const struct {
		char name[5];
		enum png_anim_kind kind;
	} kinds[] = {
		{ "IHDR", PNG_ANIM_IHDR },
		{ "acTL", PNG_ANIM_ACTL },
		{ "fcTL", PNG_ANIM_FCTL },
		{ "IDAT", PNG_ANIM_IDAT },
		{ "fdAT", PNG_ANIM_FDAT },
		{ "IEND", PNG_ANIM_IEND }
	};
	size_t index;
	int differs;

	/* Looks the name up. */
	for (index = 0; index < sizeof(kinds) / sizeof(kinds[0]); index++) {
		differs = memcmp(name, kinds[index].name, 4U);
		if (differs == 0)
			return kinds[index].kind;
	}

	/* A chunk the walk does not read. */
	return PNG_ANIM_OTHER;
}

/* Tells whether a chunk's CRC is that of its name and data (for the small chunks of the animation). */
static int
png_anim_checked(
	const struct png_anim_chunk *chunk)
{
	uLong crc;
	uint32_t stored;

	/* The name and the data lie together. */
	crc = crc32(0UL, (const Bytef *)chunk->name, (uInt)(chunk->size + 4U));
	stored = png_anim_get32(chunk->data + chunk->size);
	if ((uint32_t)crc != stored)
		return 0;

	/* The chunk is as it was written. */
	return 1;
}

/* Reads acTL, the count of the frames and of the playings; reports 0, or EINVAL for one that cannot be. */
static int
png_anim_animation(
	struct png_anim_walk *walk,
	struct img_anim_table *table,
	const struct png_anim_chunk *chunk)
{
	uint32_t frames;
	uint32_t plays;
	int checked;

	/* Only the first counts. */
	if (walk->frames != 0U)
		return 0;

	/* Of its size and undamaged. */
	if (chunk->size != PNG_ANIM_ANIMATION_DATA)
		return EINVAL;
	checked = png_anim_checked(chunk);
	if (!checked)
		return EINVAL;

	/* At least one frame; 0 playings is for ever. */
	frames = png_anim_get32(chunk->data);
	plays = png_anim_get32(chunk->data + 4);
	if (frames == 0U || frames > PNG_ANIM_NUMBER_MAX)
		return EINVAL;
	if (plays > PNG_ANIM_NUMBER_MAX)
		return EINVAL;

	/* Both kept. */
	walk->frames = frames;
	table->plays = (int)plays;

	/* Succeeded: the file is an animation. */
	return 0;
}

/* Reads an fcTL, which begins a frame; reports 0, or EINVAL for one the animation does not allow. */
static int
png_anim_control(
	struct png_anim_walk *walk,
	const struct img_anim_table *table,
	const struct png_anim_chunk *chunk)
{
	struct img_anim_frame *frame;
	uint32_t number;
	uint32_t width;
	uint32_t height;
	uint32_t x;
	uint32_t y;
	uint32_t numerator;
	uint32_t denominator;
	int dispose;
	int checked;

	/* After acTL, of its size and undamaged. */
	if (walk->frames == 0U)
		return EINVAL;
	if (chunk->size != PNG_ANIM_CONTROL_DATA)
		return EINVAL;
	checked = png_anim_checked(chunk);
	if (!checked)
		return EINVAL;

	/* The next of the sequence that fcTL and fdAT share. */
	number = png_anim_get32(chunk->data);
	if (number != walk->number)
		return EINVAL;

	/* The number after it comes next. */
	walk->number++;

	/* A rectangle with pixels, all of it on the canvas. */
	width = png_anim_get32(chunk->data + 4);
	height = png_anim_get32(chunk->data + 8);
	x = png_anim_get32(chunk->data + 12);
	y = png_anim_get32(chunk->data + 16);
	if (width == 0U || height == 0U)
		return EINVAL;
	if (x > (uint32_t)table->width || width > (uint32_t)table->width - x)
		return EINVAL;
	if (y > (uint32_t)table->height || height > (uint32_t)table->height - y)
		return EINVAL;

	/* A frame whose data is the picture's own IDAT is the whole picture. */
	if (walk->pixels == 0) {
		if (x != 0U || y != 0U)
			return EINVAL;
		if (width != (uint32_t)table->width || height != (uint32_t)table->height)
			return EINVAL;
	}

	/* What becomes of the rectangle after the frame. */
	switch (chunk->data[24]) {
	case PNG_ANIM_DISPOSE_NONE:
		dispose = IMG_ANIM_KEEP;
		break;
	case PNG_ANIM_DISPOSE_BACKGROUND:
		dispose = IMG_ANIM_CLEAR;
		break;
	case PNG_ANIM_DISPOSE_PREVIOUS:
		dispose = IMG_ANIM_RESTORE;
		break;
	default:
		return EINVAL;
	}

	/* Whether it replaces the rectangle or is blended over it. */
	if (chunk->data[25] > PNG_ANIM_BLEND_OVER)
		return EINVAL;

	/* The delay is a fraction of a second. */
	numerator = png_anim_get16(chunk->data + 20);
	denominator = png_anim_get16(chunk->data + 22);
	if (denominator == 0U)
		denominator = PNG_ANIM_DELAY_DENOMINATOR;

	/* The frame, whose data is to come. */
	frame = &walk->frame;
	memset(frame, 0, sizeof(*frame));
	frame->x = (int)x;
	frame->y = (int)y;
	frame->width = (int)width;
	frame->height = (int)height;
	frame->delay = (int)(numerator * 1000U / denominator);
	frame->dispose = dispose;
	frame->blend = (int)chunk->data[25];
	frame->transparent = -1;

	/* Before the first IDAT it is the IDAT chunks' frame. */
	walk->from_idat = 0;
	if (walk->pixels == 0)
		walk->from_idat = 1;
	walk->has_data = 0;
	walk->open = 1;

	/* Succeeded: a frame has begun. */
	return 0;
}

/* Reads an IDAT, the data of the first frame or of the still picture only; reports 0 or EINVAL. */
static int
png_anim_idat(
	struct png_anim_walk *walk,
	const struct png_anim_chunk *chunk)
{
	/* A PNG whose picture begins with no acTL before it is not an animation. */
	if (walk->frames == 0U)
		return EINVAL;

	/* The picture's data has begun: a frame that starts later is made of fdAT chunks. */
	walk->pixels = 1;

	/* With no fcTL before it, the picture is no frame of the animation. */
	if (!walk->open)
		return 0;

	/* A frame of fdAT chunks has no IDAT. */
	if (!walk->from_idat)
		return EINVAL;

	/* The chunk is part of the frame. */
	png_anim_take(walk, chunk);

	/* Succeeded: the frame has the data. */
	return 0;
}

/* Reads an fdAT, the data of a frame after the IDAT chunks; reports 0 or EINVAL. */
static int
png_anim_fdat(
	struct png_anim_walk *walk,
	const struct png_anim_chunk *chunk)
{
	uint32_t number;

	/* Only inside a frame that is not the IDAT chunks'. */
	if (!walk->open || walk->from_idat)
		return EINVAL;

	/* Led by the next of the sequence. */
	if (chunk->size < PNG_ANIM_NUMBER_DATA)
		return EINVAL;
	number = png_anim_get32(chunk->data);
	if (number != walk->number)
		return EINVAL;

	/* The chunk is part of the frame. */
	walk->number++;
	png_anim_take(walk, chunk);

	/* Succeeded: the frame has the data. */
	return 0;
}

/* Widens the open frame's data to hold a data chunk. */
static void
png_anim_take(
	struct png_anim_walk *walk,
	const struct png_anim_chunk *chunk)
{
	/* The first data chunk is where the frame's data starts. */
	if (!walk->has_data)
		walk->frame.offset = chunk->start;

	/* The last one is where it ends. */
	walk->frame.end = chunk->start + chunk->size + PNG_ANIM_AROUND;
	walk->has_data = 1;
}

/*
 * Adds the open frame to the table, if there is one.  Reports 0 to go on,
 * EINVAL for a frame with no data, ENOSPC once the table has as many frames as
 * acTL says or as it takes, or ENOMEM.
 */
static int
png_anim_finish(
	struct png_anim_walk *walk,
	struct img_anim_table *table)
{
	int error;

	/* Nothing begun. */
	if (!walk->open)
		return 0;
	walk->open = 0;

	/* A frame with no data cannot be shown. */
	if (!walk->has_data)
		return EINVAL;

	/* The frame after the others. */
	error = img_anim_table_add(table, &walk->frame);
	if (error != 0)
		return error;

	/* No more frames than acTL says. */
	if ((uint32_t)table->count >= walk->frames)
		return ENOSPC;

	/* Succeeded: the table has the frame. */
	return 0;
}

/*
 * Copies the chunks between IHDR and the first IDAT, but for acTL and fcTL, to
 * out (NULL only counts them); gives their bytes.
 */
static size_t
png_anim_header_chunks(
	const unsigned char *bytes,
	size_t length,
	unsigned char *out)
{
	struct png_anim_chunk chunk;
	size_t position;
	size_t total;
	size_t size;
	int error;

	/* Each chunk after the header chunk. */
	position = PNG_ANIM_SIGNATURE + PNG_ANIM_HEADER_CHUNK;
	total = 0;
	for (;;) {
		error = png_next_chunk(bytes, length, &position, &chunk);
		if (error != 0 || chunk.kind == PNG_ANIM_IDAT)
			break;

		/* The animation's chunks are left out. */
		if (chunk.kind == PNG_ANIM_ACTL || chunk.kind == PNG_ANIM_FCTL)
			continue;

		/* Every other one whole. */
		size = chunk.size + PNG_ANIM_AROUND;
		if (out != NULL)
			memcpy(out + total, bytes + chunk.start, size);

		/* Its bytes count. */
		total += size;
	}

	/* The bytes of the chunks kept. */
	return total;
}

/*
 * Writes a frame's data chunks to out as IDAT chunks (NULL only counts them);
 * gives their bytes.  An IDAT is copied as it is, and an fdAT becomes an IDAT
 * without its sequence number.
 */
static size_t
png_anim_data_chunks(
	const unsigned char *bytes,
	const struct img_anim_frame *frame,
	unsigned char *out)
{
	struct png_anim_chunk chunk;
	size_t position;
	size_t total;
	size_t size;
	int error;

	/* Each chunk of the frame's range; others between them are passed over. */
	position = frame->offset;
	total = 0;
	for (;;) {
		error = png_next_chunk(bytes, frame->end, &position, &chunk);
		if (error != 0)
			break;

		/* The data of the frame, as IDAT. */
		if (chunk.kind == PNG_ANIM_IDAT) {
			size = chunk.size + PNG_ANIM_AROUND;
			if (out != NULL)
				memcpy(out + total, bytes + chunk.start, size);

			/* Its bytes count. */
			total += size;
		} else if (chunk.kind == PNG_ANIM_FDAT && chunk.size >= PNG_ANIM_NUMBER_DATA) {
			size = chunk.size - PNG_ANIM_NUMBER_DATA;
			if (out != NULL)
				png_anim_put_chunk(out + total, "IDAT", chunk.data + PNG_ANIM_NUMBER_DATA, size);

			/* Its bytes count. */
			total += size + PNG_ANIM_AROUND;
		}
	}

	/* The bytes of the IDAT chunks. */
	return total;
}

/* Writes a chunk: its length, its name, its data and the CRC of the name and data. */
static void
png_anim_put_chunk(
	unsigned char *out,
	const char *name,
	const unsigned char *data,
	size_t size)
{
	uLong crc;

	/* The length, the name and the data. */
	png_anim_put32(out, (uint32_t)size);
	memcpy(out + 4, name, 4U);
	if (size != 0U)
		memcpy(out + 8, data, size);

	/* The CRC covers the name and the data. */
	crc = crc32(0UL, (const Bytef *)(out + 4), (uInt)(size + 4U));
	png_anim_put32(out + 8 + size, (uint32_t)crc);
}

/* Reads a four-byte number, the most significant byte first. */
static uint32_t
png_anim_get32(
	const unsigned char *bytes)
{
	/* Big-endian, as all of PNG is. */
	return ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) | ((uint32_t)bytes[2] << 8) | (uint32_t)bytes[3];
}

/* Reads a two-byte number, the most significant byte first. */
static uint32_t
png_anim_get16(
	const unsigned char *bytes)
{
	/* Big-endian. */
	return ((uint32_t)bytes[0] << 8) | (uint32_t)bytes[1];
}

/* Writes a number as four bytes, the most significant first. */
static void
png_anim_put32(
	unsigned char *bytes,
	uint32_t value)
{
	/* Big-endian. */
	bytes[0] = (unsigned char)(value >> 24);
	bytes[1] = (unsigned char)(value >> 16);
	bytes[2] = (unsigned char)(value >> 8);
	bytes[3] = (unsigned char)value;
}
