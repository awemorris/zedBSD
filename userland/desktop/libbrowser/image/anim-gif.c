/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The frames of an animated GIF (image/anim.h): its blocks walked without
 * decoding any pixels, and a still file of one frame for the GIF decoder.
 *
 * The layout is that of the GIF89a specification, with the looping
 * application extension of Netscape.  The bytes come from the network, so
 * every length is compared with the bytes left before it is used.
 */

#include "image/anim.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The bytes of the signature and the logical screen descriptor. */
#define GIF_ANIM_HEADER		13U

/* The bytes of an image descriptor, its introducer included. */
#define GIF_ANIM_DESCRIPTOR	10U

/* The bytes of a whole graphic control extension. */
#define GIF_ANIM_CONTROL	8U

/* The block introducers and the extension labels. */
#define GIF_ANIM_IMAGE		0x2cU
#define GIF_ANIM_EXTENSION	0x21U
#define GIF_ANIM_TRAILER	0x3bU
#define GIF_ANIM_GRAPHIC	0xf9U
#define GIF_ANIM_APPLICATION	0xffU

/* What a graphic control extension says of the next image: its time in milliseconds, its disposal and its transparent index (-1: none). */
struct gif_anim_control {
	int delay;
	int dispose;
	int transparent;
};

static int gif_anim_image(const unsigned char *bytes, size_t length, size_t *position, struct img_anim_frame *frame);
static int gif_anim_extension(const unsigned char *bytes, size_t length, size_t *position, struct gif_anim_control *control, int *loops);
static int gif_anim_graphic(const unsigned char *bytes, size_t length, size_t *position, struct gif_anim_control *control);
static int gif_anim_application(const unsigned char *bytes, size_t length, size_t *position, int *loops);
static int gif_anim_sub_block(const unsigned char *bytes, size_t length, size_t *position, const unsigned char **block, size_t *size);
static int gif_anim_skip(const unsigned char *bytes, size_t length, size_t *position);
static void gif_anim_control_clear(struct gif_anim_control *control);
static size_t gif_anim_color_table(unsigned flags);
static unsigned gif_anim_le16(const unsigned char *bytes);

/*
 * Reads a GIF's whole frames into an empty table, with its canvas and how
 * many times it is played; the walk ends at the trailer, at a block cut short
 * or unknown, at a frame with no size, and at a full table.  Reports 0 (the
 * table may then have no frames) or ENOMEM.
 */
int
img_anim_scan_gif(
	const unsigned char *bytes,
	size_t length,
	struct img_anim_table *table)
{
	struct gif_anim_control control;
	struct img_anim_frame frame;
	size_t position;
	size_t colors;
	unsigned introducer;
	int loops;
	int error;

	/* The signature and the logical screen. */
	if (length < GIF_ANIM_HEADER)
		return 0;
	table->width = (int)gif_anim_le16(bytes + 6);
	table->height = (int)gif_anim_le16(bytes + 8);

	/* Past the global colour table. */
	position = GIF_ANIM_HEADER;
	colors = gif_anim_color_table(bytes[10]);
	if (colors > length - position)
		return 0;
	position += colors;

	/* Each block; the control before an image is that image's. */
	gif_anim_control_clear(&control);
	loops = -1;
	while (position < length) {
		introducer = bytes[position];
		if (introducer == GIF_ANIM_EXTENSION) {
			position++;
			error = gif_anim_extension(bytes, length, &position, &control, &loops);
			if (error != 0)
				break;
		} else if (introducer == GIF_ANIM_IMAGE) {
			error = gif_anim_image(bytes, length, &position, &frame);
			if (error != 0)
				break;
			frame.delay = control.delay;
			frame.dispose = control.dispose;
			frame.transparent = control.transparent;
			frame.blend = 1;
			error = img_anim_table_add(table, &frame);
			if (error == ENOMEM)
				return ENOMEM;
			if (error != 0)
				break;
			gif_anim_control_clear(&control);
		} else {
			break;
		}
	}

	/* An empty logical screen takes the first image's reach, as the still picture does. */
	if (table->count > 0 &&
	    (table->width <= 0 ||
	     table->height <= 0)) {
		table->width = table->frames[0].x + table->frames[0].width;
		table->height = table->frames[0].y + table->frames[0].height;
	}

	/* Once with no looping extension, for ever for a count of 0, else once more than the count. */
	if (loops < 0)
		table->plays = 1;
	else if (loops == 0)
		table->plays = 0;
	else
		table->plays = loops + 1;

	/* Succeeded: the table holds the whole frames. */
	return 0;
}

/*
 * Makes a still GIF file of one frame: the screen is the frame's size, with
 * the file's colour table, the frame's transparent colour and its image at
 * the top left.  The buffer is new (the caller frees it).  Reports 0, ENOMEM,
 * or EINVAL for a frame that does not lie in the bytes.
 */
int
img_anim_still_gif(
	const unsigned char *bytes,
	size_t length,
	const struct img_anim_frame *frame,
	unsigned char **still,
	size_t *still_length)
{
	unsigned char *buffer;
	size_t colors;
	size_t image;
	size_t total;
	size_t position;

	/* The header and the colour table, and the frame's image, within the bytes. */
	if (length < GIF_ANIM_HEADER)
		return EINVAL;
	colors = gif_anim_color_table(bytes[10]);
	if (colors > length - GIF_ANIM_HEADER)
		return EINVAL;
	if (frame->end > length || frame->offset > frame->end)
		return EINVAL;
	image = frame->end - frame->offset;
	if (image < GIF_ANIM_DESCRIPTOR)
		return EINVAL;

	/* The buffer: the header, the table, the control when there is one, the image and the trailer. */
	total = GIF_ANIM_HEADER + colors + image + 1U;
	if (frame->transparent >= 0)
		total += GIF_ANIM_CONTROL;
	buffer = malloc(total);
	if (buffer == NULL)
		return ENOMEM;

	/* The signature, the screen of the frame's size, and the file's flags and colour table. */
	memcpy(buffer, "GIF89a", 6);
	buffer[6] = (unsigned char)(frame->width & 0xff);
	buffer[7] = (unsigned char)((frame->width >> 8) & 0xff);
	buffer[8] = (unsigned char)(frame->height & 0xff);
	buffer[9] = (unsigned char)((frame->height >> 8) & 0xff);
	memcpy(buffer + 10, bytes + 10, GIF_ANIM_HEADER - 10U + colors);
	position = GIF_ANIM_HEADER + colors;

	/* The transparent colour, in a control of its own. */
	if (frame->transparent >= 0) {
		buffer[position] = GIF_ANIM_EXTENSION;
		buffer[position + 1U] = GIF_ANIM_GRAPHIC;
		buffer[position + 2U] = 4U;
		buffer[position + 3U] = 1U;
		buffer[position + 4U] = 0U;
		buffer[position + 5U] = 0U;
		buffer[position + 6U] = (unsigned char)frame->transparent;
		buffer[position + 7U] = 0U;
		position += GIF_ANIM_CONTROL;
	}

	/* The image, moved to the top left: its place is zeroed and the rest copied. */
	buffer[position] = GIF_ANIM_IMAGE;
	memset(buffer + position + 1U, 0, 4);
	memcpy(buffer + position + 5U, bytes + frame->offset + 5U, image - 5U);
	position += image;

	/* The trailer. */
	buffer[position] = GIF_ANIM_TRAILER;

	/* Succeeded: the caller has the still file. */
	*still = buffer;
	*still_length = total;
	return 0;
}

/* Reads an image block at *position: its place, size and extent; moves past it.  EINVAL when it is cut short or has no size. */
static int
gif_anim_image(
	const unsigned char *bytes,
	size_t length,
	size_t *position,
	struct img_anim_frame *frame)
{
	size_t at;
	size_t colors;
	int error;

	/* The descriptor. */
	at = *position;
	if (length - at < GIF_ANIM_DESCRIPTOR)
		return EINVAL;
	memset(frame, 0, sizeof(*frame));
	frame->offset = at;
	frame->x = (int)gif_anim_le16(bytes + at + 1U);
	frame->y = (int)gif_anim_le16(bytes + at + 3U);
	frame->width = (int)gif_anim_le16(bytes + at + 5U);
	frame->height = (int)gif_anim_le16(bytes + at + 7U);
	if (frame->width == 0 || frame->height == 0)
		return EINVAL;

	/* Past the local colour table. */
	colors = gif_anim_color_table(bytes[at + 9U]);
	at += GIF_ANIM_DESCRIPTOR;
	if (colors > length - at)
		return EINVAL;
	at += colors;

	/* Past the smallest code size and the data's blocks. */
	if (at >= length)
		return EINVAL;
	at++;
	error = gif_anim_skip(bytes, length, &at);
	if (error != 0)
		return error;

	/* Succeeded: the whole image is here. */
	frame->end = at;
	*position = at;
	return 0;
}

/* Reads an extension from its label at *position and moves past it; a control and a looping count are taken.  EINVAL when it is cut short. */
static int
gif_anim_extension(
	const unsigned char *bytes,
	size_t length,
	size_t *position,
	struct gif_anim_control *control,
	int *loops)
{
	unsigned label;
	int error;

	/* The label says what the blocks are. */
	if (*position >= length)
		return EINVAL;
	label = bytes[*position];
	(*position)++;

	/* Decide by the label. */
	switch (label) {
	case GIF_ANIM_GRAPHIC:
		error = gif_anim_graphic(bytes, length, position, control);
		break;
	case GIF_ANIM_APPLICATION:
		error = gif_anim_application(bytes, length, position, loops);
		break;
	default:
		error = gif_anim_skip(bytes, length, position);
		break;
	}
	if (error != 0)
		return error;

	/* Succeeded: past the extension. */
	return 0;
}

/* Reads a graphic control extension's blocks into control. */
static int
gif_anim_graphic(
	const unsigned char *bytes,
	size_t length,
	size_t *position,
	struct gif_anim_control *control)
{
	const unsigned char *block;
	size_t size;
	unsigned method;
	int error;

	/* The first block holds the fields; an empty one ends the extension. */
	error = gif_anim_sub_block(bytes, length, position, &block, &size);
	if (error != 0)
		return error;
	if (size == 0)
		return 0;

	/* The flags, the time in hundredths of a second and the transparent index. */
	if (size == 4U) {
		control->delay = (int)gif_anim_le16(block + 1) * 10;
		control->transparent = -1;
		if ((block[0] & 1U) != 0U)
			control->transparent = block[3];

		/* Methods 2 and 3 clear and restore; every other one leaves the frame. */
		method = (block[0] >> 2) & 7U;
		control->dispose = IMG_ANIM_KEEP;
		if (method == 2U)
			control->dispose = IMG_ANIM_CLEAR;
		else if (method == 3U)
			control->dispose = IMG_ANIM_RESTORE;
	}

	/* Past the rest of the blocks. */
	error = gif_anim_skip(bytes, length, position);
	if (error != 0)
		return error;

	/* Succeeded: the control is read. */
	return 0;
}

/* Reads an application extension's blocks, taking the count of the looping one into loops. */
static int
gif_anim_application(
	const unsigned char *bytes,
	size_t length,
	size_t *position,
	int *loops)
{
	const unsigned char *block;
	size_t size;
	int netscape;
	int animexts;
	int error;

	/* The first block names the application; an empty one ends the extension. */
	error = gif_anim_sub_block(bytes, length, position, &block, &size);
	if (error != 0)
		return error;
	if (size == 0)
		return 0;

	/* The two names the looping count goes by. */
	netscape = 1;
	animexts = 1;
	if (size == 11U) {
		netscape = memcmp(block, "NETSCAPE2.0", 11);
		animexts = memcmp(block, "ANIMEXTS1.0", 11);
	}

	/* The looping block: a 1 and the count. */
	if (netscape == 0 || animexts == 0) {
		error = gif_anim_sub_block(bytes, length, position, &block, &size);
		if (error != 0)
			return error;
		if (size == 0)
			return 0;
		if (size >= 3U && block[0] == 1U)
			*loops = (int)gif_anim_le16(block + 1);
	}

	/* Past the rest of the blocks. */
	error = gif_anim_skip(bytes, length, position);
	if (error != 0)
		return error;

	/* Succeeded: the extension is read. */
	return 0;
}

/* Reads the sub-block at *position (a size of 0 ends a chain) and moves past it.  EINVAL when it is cut short. */
static int
gif_anim_sub_block(
	const unsigned char *bytes,
	size_t length,
	size_t *position,
	const unsigned char **block,
	size_t *size)
{
	size_t declared;

	/* The size byte, and that many bytes after it. */
	if (*position >= length)
		return EINVAL;
	declared = bytes[*position];
	if (declared > length - *position - 1U)
		return EINVAL;
	*block = bytes + *position + 1U;
	*size = declared;
	*position += 1U + declared;

	/* Succeeded: the block lies in the bytes. */
	return 0;
}

/* Moves *position past a chain of sub-blocks and its end.  EINVAL when it is cut short. */
static int
gif_anim_skip(
	const unsigned char *bytes,
	size_t length,
	size_t *position)
{
	const unsigned char *block;
	size_t size;
	int error;

	/* Each block up to the empty one. */
	for (;;) {
		error = gif_anim_sub_block(bytes, length, position, &block, &size);
		if (error != 0)
			return error;
		if (size == 0)
			break;
	}

	/* Succeeded: past the chain. */
	return 0;
}

/* Puts a control back to what an image with none has. */
static void
gif_anim_control_clear(
	struct gif_anim_control *control)
{
	/* No time, the frame left in place, no transparent colour. */
	control->delay = 0;
	control->dispose = IMG_ANIM_KEEP;
	control->transparent = -1;
}

/* The bytes of the colour table that a screen's or an image's flags announce. */
static size_t
gif_anim_color_table(
	unsigned flags)
{
	size_t size;

	/* No table. */
	if ((flags & 0x80U) == 0U)
		return 0;

	/* Three bytes for each of 2 to the power of the field plus one colours. */
	size = (size_t)3U << ((flags & 7U) + 1U);
	return size;
}

/* Reads a little-endian 16-bit number. */
static unsigned
gif_anim_le16(
	const unsigned char *bytes)
{
	unsigned value;

	/* The low byte first. */
	value = (unsigned)bytes[0] | ((unsigned)bytes[1] << 8);
	return value;
}
