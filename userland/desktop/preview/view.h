/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A view: one picture's pixels, written into a file by one process and read
 * by another.  The reader does not trust the writer: it checks every number
 * of the header and works out every place in the file itself.
 *
 * The header's numbers and the delays are 32 bit, little endian:
 *
 *   0   "KVIW"
 *   4   the version
 *   8   file_width     the file's own size, upright
 *   12  file_height
 *   16  width          the size written
 *   20  height
 *   24  frames         0 for a still picture
 *   28  zero, up to 63
 *
 * From 64 are the delays, one for each of the frames, and then from
 * 64 + 4 * frames the pixels: premultiplied 0xAARRGGBB words of 32 bit in
 * the machine's order, no padding in a row or between the parts.  The parts
 * are the frames, all of width by height, or for a still picture its levels:
 * level 0 of width by height, each next one half of the one before (rounded
 * up), until neither side is over PREVIEW_VIEW_LEVEL_SMALLEST.  The levels
 * are not listed in the file; both sides work them out from the size.
 */

#ifndef KEILAND_PREVIEW_VIEW_H
#define KEILAND_PREVIEW_VIEW_H

#include <stddef.h>

/* The header's size, and the version of this form. */
#define PREVIEW_VIEW_HEADER		64U
#define PREVIEW_VIEW_VERSION		1U

/* The largest side of a file's picture, and the most pixels of the one written. */
#define PREVIEW_VIEW_SIDE_MAX		32768
#define PREVIEW_VIEW_PIXELS_MAX		(64UL * 1024UL * 1024UL)

/* The levels of halves: the last one's longer side is at most SMALLEST. */
#define PREVIEW_VIEW_LEVELS_MAX		16U
#define PREVIEW_VIEW_LEVEL_SMALLEST	256

/* The frames of an animated picture: their most, their bytes in all, and the delays (ms). */
#define PREVIEW_VIEW_FRAMES_MAX		16384U
#define PREVIEW_VIEW_FRAMES_BYTES_MAX	(256UL * 1024UL * 1024UL)
#define PREVIEW_VIEW_DELAY_MIN		20U
#define PREVIEW_VIEW_DELAY_MAX		655350U

/* No view is larger than this: the limit of what the program may write. */
#define PREVIEW_VIEW_FILE_MAX		(352UL * 1024UL * 1024UL)

/* What a view holds: the file's own size (upright), the size written, and the frames (0: a still picture and its levels). */
struct preview_view_head {
	int file_width;
	int file_height;
	int width;
	int height;
	unsigned frames;
};

/* One level's or frame's place in the file, from its start, and its size in pixels. */
struct preview_view_part {
	size_t offset;
	int width;
	int height;
};

/* Reports 0 for a head within the limits, EPROTO otherwise. */
int preview_view_check(const struct preview_view_head *head);

/* Writes the header of a head that passes the check (0), or reports EPROTO. */
int preview_view_encode(const struct preview_view_head *head, unsigned char bytes[PREVIEW_VIEW_HEADER]);

/* Reads a header into a head (0), or reports EPROTO and leaves the head all zero. */
int preview_view_decode(const unsigned char bytes[PREVIEW_VIEW_HEADER], struct preview_view_head *head);

/* The number of parts (frames or levels) of a head that passes the check. */
unsigned preview_view_parts(const struct preview_view_head *head);

/* Finds one part of a head that passes the check (0), or reports EINVAL for an index past the parts. */
int preview_view_part(const struct preview_view_head *head, unsigned index, struct preview_view_part *part);

/* The length of the whole file of a head that passes the check. */
size_t preview_view_bytes(const struct preview_view_head *head);

#endif
