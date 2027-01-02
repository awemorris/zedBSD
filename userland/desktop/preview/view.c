/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The arithmetic of a view (view.h): which values a head may hold, the bytes
 * of its header, and where each level or frame is in the file.  Nothing here
 * reads a file or allocates.
 */

#include "view.h"

#include <errno.h>
#include <stdint.h>
#include <string.h>

/* Where each of the header's values is from its start; the bytes from VIEW_AT_RESERVED on are zero. */
#define VIEW_AT_MAGIC		0U
#define VIEW_AT_VERSION		4U
#define VIEW_AT_FILE_WIDTH	8U
#define VIEW_AT_FILE_HEIGHT	12U
#define VIEW_AT_WIDTH		16U
#define VIEW_AT_HEIGHT		20U
#define VIEW_AT_FRAMES		24U
#define VIEW_AT_RESERVED	28U

/* The bytes of a pixel and of a frame's delay. */
#define VIEW_PIXEL_BYTES	4U
#define VIEW_DELAY_BYTES	4U

/* The first bytes of every view, by which the reader tells the form; never changed. */
static const unsigned char view_magic[4] = { 'K', 'V', 'I', 'W' };

static void view_put32(unsigned char *bytes, uint32_t number);
static uint32_t view_get32(const unsigned char *bytes);

/*
 * Checks that every value of a head is within the limits of a view.
 *
 * Returns 0, or EPROTO.
 */
int
preview_view_check(
	const struct preview_view_head *head)
{
	size_t pixels;
	size_t frames_most;

	/* The file's own width, within the largest side. */
	if (head->file_width < 1 || head->file_width > PREVIEW_VIEW_SIDE_MAX)
		return EPROTO;

	/* The file's own height the same. */
	if (head->file_height < 1 || head->file_height > PREVIEW_VIEW_SIDE_MAX)
		return EPROTO;

	/* The width written: at least a pixel, and never larger than the file's. */
	if (head->width < 1 || head->width > head->file_width)
		return EPROTO;

	/* The height written the same. */
	if (head->height < 1 || head->height > head->file_height)
		return EPROTO;

	/* No more pixels than one picture may have (the sides are bounded, so the product fits). */
	pixels = (size_t)head->width * (size_t)head->height;
	if (pixels > PREVIEW_VIEW_PIXELS_MAX)
		return EPROTO;

	/* An animation's frames are bounded in number and in bytes. */
	if (head->frames != 0U) {
		/* At least two, and no more than the delay table may hold. */
		if (head->frames < 2U || head->frames > PREVIEW_VIEW_FRAMES_MAX)
			return EPROTO;

		/* The most frames of this size, found by dividing so that nothing overflows. */
		frames_most = PREVIEW_VIEW_FRAMES_BYTES_MAX / VIEW_PIXEL_BYTES / pixels;
		if (head->frames > frames_most)
			return EPROTO;
	}

	/* Succeeded: the head can be a view's. */
	return 0;
}

/*
 * Writes a view's header from its head.
 *
 * Returns 0, or EPROTO for a head the check refuses (nothing is written).
 */
int
preview_view_encode(
	const struct preview_view_head *head,
	unsigned char bytes[PREVIEW_VIEW_HEADER])
{
	int error;

	/* Only a head that can be read back is written. */
	error = preview_view_check(head);
	if (error != 0)
		return error;

	/* Zeros first, which leaves the reserved bytes as they must be. */
	memset(bytes, 0, PREVIEW_VIEW_HEADER);

	/* The form and its version. */
	memcpy(bytes + VIEW_AT_MAGIC, view_magic, sizeof(view_magic));
	view_put32(bytes + VIEW_AT_VERSION, PREVIEW_VIEW_VERSION);

	/* The head's values. */
	view_put32(bytes + VIEW_AT_FILE_WIDTH, (uint32_t)head->file_width);
	view_put32(bytes + VIEW_AT_FILE_HEIGHT, (uint32_t)head->file_height);
	view_put32(bytes + VIEW_AT_WIDTH, (uint32_t)head->width);
	view_put32(bytes + VIEW_AT_HEIGHT, (uint32_t)head->height);
	view_put32(bytes + VIEW_AT_FRAMES, (uint32_t)head->frames);

	/* Succeeded: the header is written. */
	return 0;
}

/*
 * Reads a view's header into a head, trusting nothing of it.
 *
 * Returns 0, or EPROTO with the head all zero.
 */
int
preview_view_decode(
	const unsigned char bytes[PREVIEW_VIEW_HEADER],
	struct preview_view_head *head)
{
	struct preview_view_head found;
	uint32_t version;
	uint32_t file_width;
	uint32_t file_height;
	uint32_t width;
	uint32_t height;
	size_t index;
	int differs;
	int error;

	/* The head holds nothing until the whole header has passed. */
	memset(head, 0, sizeof(*head));

	/* The form. */
	differs = memcmp(bytes + VIEW_AT_MAGIC, view_magic, sizeof(view_magic));
	if (differs != 0)
		return EPROTO;

	/* The version of it. */
	version = view_get32(bytes + VIEW_AT_VERSION);
	if (version != PREVIEW_VIEW_VERSION)
		return EPROTO;

	/* The reserved bytes are zero. */
	for (index = VIEW_AT_RESERVED; index < PREVIEW_VIEW_HEADER; index++) {
		if (bytes[index] != 0)
			return EPROTO;
	}

	/* The sides, still unsigned. */
	file_width = view_get32(bytes + VIEW_AT_FILE_WIDTH);
	file_height = view_get32(bytes + VIEW_AT_FILE_HEIGHT);
	width = view_get32(bytes + VIEW_AT_WIDTH);
	height = view_get32(bytes + VIEW_AT_HEIGHT);

	/* A side over the largest is refused before it is turned into an int, which might not hold it. */
	if (file_width > PREVIEW_VIEW_SIDE_MAX ||
	    file_height > PREVIEW_VIEW_SIDE_MAX ||
	    width > PREVIEW_VIEW_SIDE_MAX ||
	    height > PREVIEW_VIEW_SIDE_MAX)
		return EPROTO;

	/* The head as the header gives it. */
	found.file_width = (int)file_width;
	found.file_height = (int)file_height;
	found.width = (int)width;
	found.height = (int)height;
	found.frames = view_get32(bytes + VIEW_AT_FRAMES);

	/* Its values within the limits. */
	error = preview_view_check(&found);
	if (error != 0)
		return error;

	/* Succeeded: the caller has the head. */
	*head = found;
	return 0;
}

/*
 * Counts a view's parts: its frames, or for a still picture its levels.
 */
unsigned
preview_view_parts(
	const struct preview_view_head *head)
{
	unsigned parts;
	int width;
	int height;

	/* An animation's parts are its frames. */
	if (head->frames != 0U)
		return head->frames;

	/* A still picture's: level 0, then halves while a side is over the smallest kept. */
	width = head->width;
	height = head->height;
	parts = 1U;
	while (parts < PREVIEW_VIEW_LEVELS_MAX) {
		/* Small enough on both sides: the last level. */
		if (width <= PREVIEW_VIEW_LEVEL_SMALLEST && height <= PREVIEW_VIEW_LEVEL_SMALLEST)
			break;

		/* The next level, half of this one, rounded up. */
		width = (width + 1) / 2;
		height = (height + 1) / 2;
		parts++;
	}

	/* The levels. */
	return parts;
}

/*
 * Finds where one level or frame of a view is in the file, and its size.
 *
 * Returns 0, or EINVAL for an index past the parts (the part is untouched).
 */
int
preview_view_part(
	const struct preview_view_head *head,
	unsigned index,
	struct preview_view_part *part)
{
	size_t offset;
	unsigned parts;
	unsigned level;
	int width;
	int height;

	/* Only the parts there are. */
	parts = preview_view_parts(head);
	if (index >= parts)
		return EINVAL;

	/* The pixels start after the header and the delays. */
	offset = PREVIEW_VIEW_HEADER + (size_t)head->frames * VIEW_DELAY_BYTES;
	width = head->width;
	height = head->height;

	/* Passes over what comes before: frames of the one size, or levels each half of the one before. */
	if (head->frames != 0U) {
		offset += (size_t)index * (size_t)width * (size_t)height * VIEW_PIXEL_BYTES;
	} else {
		for (level = 0; level < index; level++) {
			offset += (size_t)width * (size_t)height * VIEW_PIXEL_BYTES;
			width = (width + 1) / 2;
			height = (height + 1) / 2;
		}
	}

	/* Succeeded: the part's place and size. */
	part->offset = offset;
	part->width = width;
	part->height = height;
	return 0;
}

/*
 * Works out the length of a view's whole file: where its last part ends.
 */
size_t
preview_view_bytes(
	const struct preview_view_head *head)
{
	struct preview_view_part last;
	unsigned parts;

	/* The last part; there is always at least one, so it is found. */
	parts = preview_view_parts(head);
	(void)preview_view_part(head, parts - 1U, &last);

	/* Its end. */
	return last.offset + (size_t)last.width * (size_t)last.height * VIEW_PIXEL_BYTES;
}

/* Writes a number as four bytes, little endian. */
static void
view_put32(
	unsigned char *bytes,
	uint32_t number)
{
	/* The lowest byte first. */
	bytes[0] = (unsigned char)(number & 0xffU);
	bytes[1] = (unsigned char)((number >> 8) & 0xffU);
	bytes[2] = (unsigned char)((number >> 16) & 0xffU);
	bytes[3] = (unsigned char)((number >> 24) & 0xffU);
}

/* Reads a number from four bytes, little endian. */
static uint32_t
view_get32(
	const unsigned char *bytes)
{
	uint32_t number;

	/* The lowest byte first. */
	number = (uint32_t)bytes[0];
	number |= (uint32_t)bytes[1] << 8;
	number |= (uint32_t)bytes[2] << 16;
	number |= (uint32_t)bytes[3] << 24;

	/* The number read. */
	return number;
}
