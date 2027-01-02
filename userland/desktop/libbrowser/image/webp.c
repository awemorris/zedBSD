/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * WebP through libwebp: a still image (lossy, lossless, with or
 * without alpha) decoded straight into the bitmap's pixels.  libwebp decodes
 * still images only, so a frame of an animated file has its chunks put
 * together into a still file of their own.  Of such a file img_decode_webp
 * shows only the first frame, placed on a transparent canvas; the movement is
 * laid by image/anim.c, for which this file reads the table of the frames and
 * makes the still file of one.  The background colour of the animation is not
 * used.
 *
 * The container layout is that of the WebP container specification
 * (RFC 9649 section 2).  The bytes come from the network, so every length is
 * checked against the bytes left before it is used.
 */

#include "image/anim.h"
#include "image/image.h"

#include <webp/decode.h>

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The bytes of the RIFF header: "RIFF", File Size and "WEBP". */
#define WEBP_RIFF_HEADER	12U

/* The bytes of a chunk's header: its name and its payload size. */
#define WEBP_CHUNK_HEADER	8U

/* The bytes of a whole VP8X chunk: its header and its 10 bytes of payload. */
#define WEBP_VP8X_CHUNK		18U

/* The VP8X flag that says the image has alpha. */
#define WEBP_VP8X_ALPHA		0x10U

/* The bytes of an ANMF chunk's fields, which come before the frame's own chunks. */
#define WEBP_ANMF_FIELDS	16U

/* Where in an ANMF chunk's fields the frame's time and its flags are. */
#define WEBP_ANMF_DELAY		12U
#define WEBP_ANMF_FLAGS		15U

/* The ANMF flags that say the frame's rectangle is cleared after it, and that the frame replaces what is under it. */
#define WEBP_ANMF_DISPOSE	0x01U
#define WEBP_ANMF_REPLACE	0x02U

/* The bytes of an ANIM chunk's fields, and where in them the loop count is. */
#define WEBP_ANIM_FIELDS	6U
#define WEBP_ANIM_LOOPS		4U

/*
 * A frame of an animation, found in the caller's bytes: where it sits
 * on the canvas, and its chunks (header and payload; the pad byte is not
 * counted).  alpha is NULL when the frame has no ALPH chunk.  It owns nothing.
 */
struct webp_frame {
	uint32_t x;
	uint32_t y;
	uint32_t width;
	uint32_t height;
	const unsigned char *alpha;
	size_t alpha_size;
	const unsigned char *image;
	size_t image_size;
};

static int webp_decode_animation(const unsigned char *bytes, size_t length, int canvas_width, int canvas_height, struct img_bitmap *bitmap);
static int webp_find_frame(const unsigned char *bytes, size_t length, uint32_t canvas_width, uint32_t canvas_height, struct webp_frame *frame);
static int webp_riff_end(const unsigned char *bytes, size_t length, size_t *end);
static void webp_table_frame(const struct webp_frame *frame, const unsigned char *payload, struct img_anim_frame *entry);
static int webp_parse_frame(const unsigned char *payload, size_t size, uint32_t canvas_width, uint32_t canvas_height, struct webp_frame *frame);
static int webp_next_chunk(const unsigned char *bytes, size_t end, size_t *position, const unsigned char **chunk, size_t *payload_size);
static int webp_is_chunk(const unsigned char *chunk, const char *name);
static int webp_build_still(const struct webp_frame *frame, size_t length, unsigned char **still, size_t *still_size);
static uint32_t webp_read_le24(const unsigned char *bytes);
static uint32_t webp_read_le32(const unsigned char *bytes);
static void webp_write_le24(unsigned char *bytes, uint32_t value);
static void webp_write_le32(unsigned char *bytes, uint32_t value);
static int webp_little_endian(void);

/*
 * Reads a WebP file's size from its headers alone (no pixels are decoded);
 * EINVAL when libwebp cannot tell it (a header cut short or damaged).
 */
int
img_probe_webp(
	const unsigned char *bytes,
	size_t length,
	int *width,
	int *height)
{
	int known;
	int wide;
	int high;

	/* The size from the headers. */
	known = WebPGetInfo(bytes, length, &wide, &high);
	if (!known)
		return EINVAL;

	/* A size with pixels. */
	if (wide <= 0 || high <= 0)
		return EINVAL;

	/* Succeeded: the size. */
	*width = wide;
	*height = high;
	return 0;
}

/*
 * Decodes a WebP file into a bitmap (of an animation, its first frame); EINVAL
 * when the file is damaged, libwebp refuses it or the bitmap refuses its size,
 * ENOMEM when memory for a frame is short.
 */
int
img_decode_webp(
	const unsigned char *bytes,
	size_t length,
	struct img_bitmap *bitmap)
{
	WebPBitstreamFeatures features;
	VP8StatusCode found;
	unsigned char *pixels;
	unsigned char *decoded;
	size_t size;
	int width;
	int height;
	int known;
	int little_endian;
	int status;

	/* An animation is shown by its first frame; any other file goes on as a still image. */
	memset(bitmap, 0, sizeof(*bitmap));
	found = WebPGetFeatures(bytes, length, &features);
	if (found == VP8_STATUS_OK && features.has_animation != 0) {
		status = webp_decode_animation(bytes, length, features.width, features.height, bitmap);
		return status;
	}

	/* The size from the headers. */
	known = WebPGetInfo(bytes, length, &width, &height);
	if (!known)
		return EINVAL;

	/* A bitmap of that size (which refuses an empty or too large one). */
	status = img_bitmap_create(bitmap, width, height);
	if (status != 0)
		return EINVAL;

	/*
	 * The pixels straight into the bitmap: each is 0xAARRGGBB in the
	 * machine's order, which is BGRA in memory on a little-endian machine
	 * and ARGB on a big-endian one; alpha is straight in both.
	 */
	pixels = (unsigned char *)bitmap->pixels;
	size = (size_t)width * (size_t)height * 4U;
	little_endian = webp_little_endian();
	if (little_endian)
		decoded = WebPDecodeBGRAInto(bytes, length, pixels, size, width * 4);
	else
		decoded = WebPDecodeARGBInto(bytes, length, pixels, size, width * 4);
	if (decoded == NULL) {
		img_bitmap_release(bitmap);
		return EINVAL;
	}

	/* Succeeded: the bitmap holds the image. */
	return 0;
}

/*
 * Reads an animated WebP's frames into an empty table, with its canvas and
 * how many times it is played (the ANIM chunk's count, 0 for ever; once with
 * no ANIM chunk).  A frame's offset up to end is its ANMF chunk's payload.
 * The walk ends at the end of the file, at a chunk cut short, at a frame that
 * cannot be read and at a full table.  Reports 0 (the table may then have no
 * frames, as for a still image or a file shorter than it says) or ENOMEM.
 */
int
img_anim_scan_webp(
	const unsigned char *bytes,
	size_t length,
	struct img_anim_table *table)
{
	WebPBitstreamFeatures features;
	VP8StatusCode found;
	struct webp_frame frame;
	struct img_anim_frame entry;
	const unsigned char *chunk;
	const unsigned char *payload;
	size_t payload_size;
	size_t position;
	size_t end;
	int is_loops;
	int is_frame;
	int error;

	/* Only a file that says it moves has frames. */
	found = WebPGetFeatures(bytes, length, &features);
	if (found != VP8_STATUS_OK || features.has_animation == 0)
		return 0;

	/* The whole file has to be there. */
	error = webp_riff_end(bytes, length, &end);
	if (error != 0)
		return 0;

	/* The canvas, and one playing unless an ANIM chunk says otherwise. */
	table->width = features.width;
	table->height = features.height;
	table->plays = 1;

	/* Each chunk after the RIFF header, until one cannot be read. */
	position = WEBP_RIFF_HEADER;
	for (;;) {
		error = webp_next_chunk(bytes, end, &position, &chunk, &payload_size);
		if (error != 0)
			break;
		payload = chunk + WEBP_CHUNK_HEADER;

		/* The ANIM chunk's loop count; one too short to hold it says nothing. */
		is_loops = webp_is_chunk(chunk, "ANIM");
		if (is_loops && payload_size >= WEBP_ANIM_FIELDS) {
			table->plays = (int)((uint32_t)payload[WEBP_ANIM_LOOPS] | ((uint32_t)payload[WEBP_ANIM_LOOPS + 1U] << 8));
			continue;
		}

		/* Each ANMF chunk is a frame; the others are passed over. */
		is_frame = webp_is_chunk(chunk, "ANMF");
		if (!is_frame)
			continue;

		/* A damaged frame ends the animation before it. */
		error = webp_parse_frame(payload, payload_size, (uint32_t)features.width, (uint32_t)features.height, &frame);
		if (error != 0)
			break;

		/* The frame after the others. */
		webp_table_frame(&frame, payload, &entry);
		entry.offset = (size_t)(payload - bytes);
		entry.end = entry.offset + payload_size;
		error = img_anim_table_add(table, &entry);
		if (error == ENOMEM)
			return ENOMEM;
		if (error != 0)
			break;
	}

	/* Succeeded: the table holds the frames read. */
	return 0;
}

/*
 * Makes a still WebP file of one frame of the table.  *still is the caller's
 * to free.  Reports 0, ENOMEM, or EINVAL for a frame that is not of this
 * file.
 */
int
img_anim_still_webp(
	const unsigned char *bytes,
	size_t length,
	const struct img_anim_frame *frame,
	unsigned char **still,
	size_t *still_length)
{
	struct webp_frame piece;
	uint32_t right;
	uint32_t bottom;
	int error;

	/* Nothing is given unless the file is made. */
	*still = NULL;
	*still_length = 0;

	/* The frame's payload lies within the file. */
	if (frame->end > length || frame->offset > frame->end)
		return EINVAL;

	/* The frame's chunks, found again; the frame's own reach is canvas enough for them. */
	right = (uint32_t)(frame->x + frame->width);
	bottom = (uint32_t)(frame->y + frame->height);
	error = webp_parse_frame(bytes + frame->offset, frame->end - frame->offset, right, bottom, &piece);
	if (error != 0)
		return error;

	/* The chunks as a still file of their own. */
	error = webp_build_still(&piece, length, still, still_length);
	if (error != 0)
		return error;

	/* Succeeded: the caller has the still file. */
	return 0;
}

/*
 * Draws an animation's first frame on a transparent canvas of the size the
 * file's VP8X chunk gives.
 */
static int
webp_decode_animation(
	const unsigned char *bytes,
	size_t length,
	int canvas_width,
	int canvas_height,
	struct img_bitmap *bitmap)
{
	struct webp_frame frame;
	struct img_bitmap piece;
	unsigned char *still;
	size_t still_size;
	size_t row;
	uint32_t *target;
	int status;

	/* The first frame, checked to lie on the canvas. */
	status = webp_find_frame(bytes, length, (uint32_t)canvas_width, (uint32_t)canvas_height, &frame);
	if (status != 0)
		return status;

	/* The frame's chunks as a still file of their own. */
	status = webp_build_still(&frame, length, &still, &still_size);
	if (status != 0)
		return status;

	/* The still file decoded as any still image is; it has no animation flag. */
	status = img_decode_webp(still, still_size, &piece);
	free(still);
	if (status != 0)
		return status;

	/* The bitstream must be the size the frame says, so that it lies on the canvas. */
	if (piece.width != (int)frame.width || piece.height != (int)frame.height) {
		img_bitmap_release(&piece);
		return EINVAL;
	}

	/* The transparent canvas. */
	status = img_bitmap_create(bitmap, canvas_width, canvas_height);
	if (status != 0) {
		img_bitmap_release(&piece);
		return status;
	}

	/* The frame's rows at their place; nothing to blend with on a clear canvas. */
	for (row = 0; row < (size_t)frame.height; row++) {
		target = bitmap->pixels + ((size_t)frame.y + row) * (size_t)canvas_width + (size_t)frame.x;
		memcpy(target, piece.pixels + row * (size_t)frame.width, (size_t)frame.width * sizeof(uint32_t));
	}
	img_bitmap_release(&piece);

	/* Succeeded: the bitmap holds the first frame. */
	return 0;
}

/*
 * Walks the chunks of an animated file to its first ANMF chunk and reads the
 * frame there.
 */
static int
webp_find_frame(
	const unsigned char *bytes,
	size_t length,
	uint32_t canvas_width,
	uint32_t canvas_height,
	struct webp_frame *frame)
{
	const unsigned char *chunk;
	size_t payload_size;
	size_t position;
	size_t end;
	int is_frame;
	int error;

	/* The whole file has to be there. */
	error = webp_riff_end(bytes, length, &end);
	if (error != 0)
		return error;

	/* Each chunk after the RIFF header, until the first frame's. */
	position = WEBP_RIFF_HEADER;
	for (;;) {
		/* A file with no frame ends here: nothing is left to read. */
		error = webp_next_chunk(bytes, end, &position, &chunk, &payload_size);
		if (error != 0)
			return error;

		/* The first ANMF chunk holds the first frame. */
		is_frame = webp_is_chunk(chunk, "ANMF");
		if (is_frame)
			break;
	}

	/* The frame read from the chunk's payload. */
	error = webp_parse_frame(chunk + WEBP_CHUNK_HEADER, payload_size, canvas_width, canvas_height, frame);
	if (error != 0)
		return error;

	/* Succeeded: the first frame is found. */
	return 0;
}

/*
 * Finds where a file ends: it is File Size plus 8 bytes long, and bytes after
 * that are not part of it; a file cut short of that is EINVAL, as a still one
 * is.
 */
static int
webp_riff_end(
	const unsigned char *bytes,
	size_t length,
	size_t *end)
{
	uint32_t riff_size;

	/* The RIFF header has to be there. */
	if (length < WEBP_RIFF_HEADER)
		return EINVAL;

	/* File Size covers at least "WEBP" and no more than the bytes there are. */
	riff_size = webp_read_le32(bytes + 4);
	if (riff_size < 4U || riff_size > length - 8U)
		return EINVAL;

	/* Succeeded: where the file ends. */
	*end = (size_t)riff_size + 8U;
	return 0;
}

/* The table's record of a frame, from its place and its ANMF fields; where its data is, the caller fills in. */
static void
webp_table_frame(
	const struct webp_frame *frame,
	const unsigned char *payload,
	struct img_anim_frame *entry)
{
	unsigned flags;

	/* The rectangle and the time; a WebP has no transparent index. */
	memset(entry, 0, sizeof(*entry));
	entry->x = (int)frame->x;
	entry->y = (int)frame->y;
	entry->width = (int)frame->width;
	entry->height = (int)frame->height;
	entry->delay = (int)webp_read_le24(payload + WEBP_ANMF_DELAY);
	entry->transparent = -1;

	/* What becomes of the rectangle after the frame. */
	flags = payload[WEBP_ANMF_FLAGS];
	entry->dispose = IMG_ANIM_KEEP;
	if ((flags & WEBP_ANMF_DISPOSE) != 0U)
		entry->dispose = IMG_ANIM_CLEAR;

	/* Whether the frame is blended over the canvas or replaces it. */
	entry->blend = 1;
	if ((flags & WEBP_ANMF_REPLACE) != 0U)
		entry->blend = 0;
}

/*
 * Reads an ANMF chunk's payload: the frame's place and size, then its chunks,
 * an ALPH chunk at most once, then the image's VP8 or VP8L chunk.  Any other
 * chunk before the image's is skipped, and whatever comes after the image's is
 * not read.
 */
static int
webp_parse_frame(
	const unsigned char *payload,
	size_t size,
	uint32_t canvas_width,
	uint32_t canvas_height,
	struct webp_frame *frame)
{
	const unsigned char *chunk;
	size_t payload_size;
	size_t position;
	int is_alpha;
	int is_lossy;
	int is_lossless;
	int error;

	/* The fields come before the frame's chunks. */
	if (size < WEBP_ANMF_FIELDS)
		return EINVAL;

	/* The place is stored halved, the size minus one. */
	memset(frame, 0, sizeof(*frame));
	frame->x = webp_read_le24(payload) * 2U;
	frame->y = webp_read_le24(payload + 3) * 2U;
	frame->width = webp_read_le24(payload + 6) + 1U;
	frame->height = webp_read_le24(payload + 9) + 1U;

	/* The frame lies wholly on the canvas, compared without adding. */
	if (frame->width > canvas_width || frame->x > canvas_width - frame->width)
		return EINVAL;
	if (frame->height > canvas_height || frame->y > canvas_height - frame->height)
		return EINVAL;

	/* The frame's chunks, up to the image's. */
	position = WEBP_ANMF_FIELDS;
	for (;;) {
		/* A frame with no image chunk runs out here. */
		error = webp_next_chunk(payload, size, &position, &chunk, &payload_size);
		if (error != 0)
			return error;

		/* The alpha of a lossy image, at most once. */
		is_alpha = webp_is_chunk(chunk, "ALPH");
		if (is_alpha) {
			if (frame->alpha != NULL)
				return EINVAL;
			frame->alpha = chunk;
			frame->alpha_size = WEBP_CHUNK_HEADER + payload_size;
			continue;
		}

		/* The image's own chunk ends the walk. */
		is_lossy = webp_is_chunk(chunk, "VP8 ");
		is_lossless = webp_is_chunk(chunk, "VP8L");
		if (is_lossy || is_lossless)
			break;
	}

	/* A lossless image has its own alpha, so an ALPH chunk before it is a damaged file. */
	if (is_lossless && frame->alpha != NULL)
		return EINVAL;

	/* Succeeded: the image's chunk is found. */
	frame->image = chunk;
	frame->image_size = WEBP_CHUNK_HEADER + payload_size;
	return 0;
}

/*
 * Reads the chunk at *position of bytes that end at end: its start and its
 * payload size, and moves past it and its pad byte.  A chunk that is not wholly
 * before the end is EINVAL.  The pad byte of the last chunk may be missing.
 */
static int
webp_next_chunk(
	const unsigned char *bytes,
	size_t end,
	size_t *position,
	const unsigned char **chunk,
	size_t *payload_size)
{
	size_t left;
	uint32_t declared;

	/* A header has to be there. */
	left = end - *position;
	if (left < WEBP_CHUNK_HEADER)
		return EINVAL;

	/* The payload has to fit in what is left, compared without adding. */
	declared = webp_read_le32(bytes + *position + 4);
	if (declared > left - WEBP_CHUNK_HEADER)
		return EINVAL;
	*chunk = bytes + *position;
	*payload_size = (size_t)declared;

	/* Past the chunk, and past the pad byte of an odd size when it is there. */
	*position += WEBP_CHUNK_HEADER + (size_t)declared;
	if ((declared & 1U) != 0U && *position < end)
		*position += 1U;

	/* Succeeded: the chunk lies within the bytes. */
	return 0;
}

/* Tells whether a chunk has a name. */
static int
webp_is_chunk(
	const unsigned char *chunk,
	const char *name)
{
	int differs;

	/* The four characters of the name. */
	differs = memcmp(chunk, name, 4);
	if (differs != 0)
		return 0;
	return 1;
}

/*
 * Builds a still WebP file from a frame's chunks: RIFF, a VP8X chunk when
 * there is alpha, the ALPH chunk and the image's chunk.  The buffer is new
 * (the caller frees it) and no larger than the whole file it came from plus
 * the headers added here.
 */
static int
webp_build_still(
	const struct webp_frame *frame,
	size_t length,
	unsigned char **still,
	size_t *still_size)
{
	unsigned char *buffer;
	size_t total;
	size_t position;

	/* The image's chunk and its pad byte, and the VP8X and ALPH chunks when there is alpha. */
	total = WEBP_RIFF_HEADER + frame->image_size + (frame->image_size & 1U);
	if (frame->alpha != NULL)
		total += WEBP_VP8X_CHUNK + frame->alpha_size + (frame->alpha_size & 1U);

	/* The chunks came out of the file, so this holds; it is checked before the allocation all the same. */
	if (total > length + WEBP_VP8X_CHUNK)
		return EINVAL;

	/* The buffer, cleared so that the pad bytes are zero. */
	buffer = calloc(total, 1);
	if (buffer == NULL)
		return ENOMEM;

	/* The RIFF header. */
	memcpy(buffer, "RIFF", 4);
	webp_write_le32(buffer + 4, (uint32_t)(total - 8U));
	memcpy(buffer + 8, "WEBP", 4);
	position = WEBP_RIFF_HEADER;

	/* A VP8X chunk saying there is alpha, and the alpha itself. */
	if (frame->alpha != NULL) {
		memcpy(buffer + position, "VP8X", 4);
		webp_write_le32(buffer + position + 4, WEBP_VP8X_CHUNK - WEBP_CHUNK_HEADER);
		buffer[position + WEBP_CHUNK_HEADER] = WEBP_VP8X_ALPHA;
		webp_write_le24(buffer + position + WEBP_CHUNK_HEADER + 4, frame->width - 1U);
		webp_write_le24(buffer + position + WEBP_CHUNK_HEADER + 7, frame->height - 1U);
		position += WEBP_VP8X_CHUNK;

		memcpy(buffer + position, frame->alpha, frame->alpha_size);
		position += frame->alpha_size + (frame->alpha_size & 1U);
	}

	/* The image's chunk. */
	memcpy(buffer + position, frame->image, frame->image_size);

	/* Succeeded: the caller has the still file. */
	*still = buffer;
	*still_size = total;
	return 0;
}

/* Reads a little-endian 24-bit number. */
static uint32_t
webp_read_le24(
	const unsigned char *bytes)
{
	uint32_t value;

	/* The low byte first. */
	value = (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16);
	return value;
}

/* Reads a little-endian 32-bit number. */
static uint32_t
webp_read_le32(
	const unsigned char *bytes)
{
	uint32_t value;

	/* The low byte first. */
	value = (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
	return value;
}

/* Writes a little-endian 24-bit number. */
static void
webp_write_le24(
	unsigned char *bytes,
	uint32_t value)
{
	/* The low byte first. */
	bytes[0] = (unsigned char)(value & 0xffU);
	bytes[1] = (unsigned char)((value >> 8) & 0xffU);
	bytes[2] = (unsigned char)((value >> 16) & 0xffU);
}

/* Writes a little-endian 32-bit number. */
static void
webp_write_le32(
	unsigned char *bytes,
	uint32_t value)
{
	/* The low 24 bits, then the high byte. */
	webp_write_le24(bytes, value);
	bytes[3] = (unsigned char)((value >> 24) & 0xffU);
}

/* Tells whether the machine stores the low byte of a word first. */
static int
webp_little_endian(void)
{
	uint32_t word;
	unsigned char first;

	/* The first byte of a word whose low byte is 1. */
	word = 1U;
	memcpy(&first, &word, 1);
	if (first == 1U)
		return 1;

	/* Big-endian: the high byte first. */
	return 0;
}
