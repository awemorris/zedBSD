/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Every pixel of a picture, for a program that shows it (view.h): one PNG or
 * JPEG decoded into premultiplied pixels, a JPEG turned as its EXIF
 * orientation says, halved while it is over the limits or a side is longer
 * than asked, and written to a descriptor as a view's header, the picture and
 * its levels of halves.  A GIF is given to view-gif.c.  keiland-preview runs
 * it in its sandbox for --view.  The pixels are the ones Image Viewer makes of
 * the same file; only a very large JPEG is decoded scaled down instead of
 * halved after the decoding.
 */

#include "view-make.h"

#include "userland/desktop/picture/picture.h"

#include <png/png.h>
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The most pixels of a PNG decoded: it cannot be decoded scaled down, so it is decoded whole and then halved. */
#define VIEW_PNG_PIXELS		(128UL * 1024UL * 1024UL)

/* The bytes of a PNG up to the end of the size its first chunk (IHDR) names, and where that chunk's name and sizes are. */
#define VIEW_PNG_SIZE_END	24U
#define VIEW_PNG_AT_NAME	12U
#define VIEW_PNG_AT_WIDTH	16U
#define VIEW_PNG_AT_HEIGHT	20U

/* The bytes of a pixel. */
#define VIEW_PIXEL_BYTES	4U

static int view_png(const unsigned char *data, size_t size, struct preview_image *picture, struct preview_view_head *head);
static int view_png_side_over(const unsigned char *data, size_t size);
static uint32_t view_png_word(const unsigned char *bytes);
static int view_jpeg(const unsigned char *data, size_t size, struct preview_image *picture, struct preview_view_head *head);

/*
 * Writes the view of a PNG, a JPEG or a GIF to a descriptor, its longest side
 * at most the one asked.  Returns the exit status (PREVIEW_*).
 */
int
preview_view_make(
	const unsigned char *data,
	size_t size,
	const struct preview_request *request,
	int output)
{
	struct preview_view_head head;
	struct preview_image picture;
	int kind;
	int result;

	/* Nothing decoded yet; a still picture has no frames. */
	memset(&head, 0, sizeof(head));
	memset(&picture, 0, sizeof(picture));

	/* The kind told by the first bytes. */
	kind = preview_kind(data, size);

	/* A GIF's frames are composed and written by view-gif.c. */
	if (kind == PREVIEW_KIND_GIF) {
		result = preview_view_gif(data, size, request, output);
		if (result != PREVIEW_OK)
			return result;
		return PREVIEW_OK;
	}

	/* The decoder of a still picture's kind. */
	switch (kind) {
	case PREVIEW_KIND_PNG:
		result = view_png(data, size, &picture, &head);
		break;
	case PREVIEW_KIND_JPEG:
		result = view_jpeg(data, size, &picture, &head);
		break;
	default:
		result = PREVIEW_UNKNOWN;
		break;
	}

	/* A picture not decoded has nothing to write. */
	if (result != PREVIEW_OK)
		return result;

	/* Made smaller where the limits or the side asked say so. */
	result = view_fit(&picture, request->side);
	if (result != PREVIEW_OK) {
		preview_image_release(&picture);
		return result;
	}

	/* Writes the view of the size reached; the levels replace the picture on the way. */
	head.width = picture.width;
	head.height = picture.height;
	result = view_write_still(&picture, &head, output);
	preview_image_release(&picture);
	if (result != PREVIEW_OK)
		return result;

	/* Succeeded: the view is written. */
	return PREVIEW_OK;
}

/*
 * Halves a picture while it has more pixels than a view may, or a side longer
 * than side (0: any).  Returns PREVIEW_OK or PREVIEW_NO_MEMORY.
 */
int
view_fit(
	struct preview_image *picture,
	int side)
{
	struct preview_image half;
	size_t count;
	int too_large;
	int error;

	/* Halves it until it fits; a single pixel fits every limit, so this ends. */
	for (;;) {
		/* Too many pixels in all, or a side longer than asked. */
		count = (size_t)picture->width * (size_t)picture->height;
		too_large = 0;
		if (count > PREVIEW_VIEW_PIXELS_MAX)
			too_large = 1;
		else if (side > 0 && picture->width > side)
			too_large = 1;
		else if (side > 0 && picture->height > side)
			too_large = 1;
		if (!too_large)
			break;

		/* The half replaces the picture. */
		error = preview_halve(picture, &half);
		if (error != 0)
			return PREVIEW_NO_MEMORY;
		preview_image_release(picture);
		*picture = half;
	}

	/* Succeeded: the picture fits. */
	return PREVIEW_OK;
}

/*
 * Writes a still picture's view: the header, then each level, made from the
 * one before, which it replaces in picture.  Returns PREVIEW_OK or the exit
 * status.
 */
int
view_write_still(
	struct preview_image *picture,
	const struct preview_view_head *head,
	int output)
{
	unsigned char bytes[PREVIEW_VIEW_HEADER];
	struct preview_image half;
	unsigned parts;
	unsigned index;
	size_t length;
	int error;

	/* The header; the limits applied before this keep the head one a reader takes. */
	error = preview_view_encode(head, bytes);
	if (error != 0)
		return PREVIEW_DAMAGED;
	error = preview_write_all(output, bytes, sizeof(bytes));
	if (error != 0)
		return PREVIEW_NO_OUTPUT;

	/* Writes each level in its order, holding only it and the next. */
	parts = preview_view_parts(head);
	for (index = 0; index < parts; index++) {
		/* The level's pixels. */
		length = (size_t)picture->width * (size_t)picture->height * VIEW_PIXEL_BYTES;
		error = preview_write_all(output, picture->pixels, length);
		if (error != 0)
			return PREVIEW_NO_OUTPUT;

		/* The last level has no half to make. */
		if (index + 1U == parts)
			break;

		/* The next level, the half of this one. */
		error = preview_halve(picture, &half);
		if (error != 0)
			return PREVIEW_NO_MEMORY;
		preview_image_release(picture);
		*picture = half;
	}

	/* Succeeded: every level is written. */
	return PREVIEW_OK;
}

/* Decodes a PNG into premultiplied pixels and gives the file's size in the head; PREVIEW_OK, or the exit status with no picture. */
static int
view_png(
	const unsigned char *data,
	size_t size,
	struct preview_image *picture,
	struct preview_view_head *head)
{
	png_image png;
	const char *interlaced;
	unsigned char *bytes;
	uint32_t *pixels;
	unsigned red;
	unsigned green;
	unsigned blue;
	unsigned alpha;
	size_t count;
	size_t index;
	int over;
	int ok;

	/* A side over the largest is told apart first: libpng refuses it as it does a damaged file. */
	over = view_png_side_over(data, size);
	if (over)
		return PREVIEW_TOO_LARGE;

	/* Reads the header: the size, and a form libpng reads. */
	memset(&png, 0, sizeof(png));
	png.version = PNG_IMAGE_VERSION;
	ok = png_image_begin_read_from_memory(&png, data, size);
	if (!ok) {
		/* A way of interlacing libpng does not have is refused by name. */
		interlaced = strstr(png.message, "nterlace");
		if (interlaced != NULL)
			return PREVIEW_UNSUPPORTED;

		/* Any other refusal is a damaged file. */
		return PREVIEW_DAMAGED;
	}

	/* No more pixels than the program decodes (libpng bounds the sides, so the product fits). */
	count = (size_t)png.width * (size_t)png.height;
	if (count > VIEW_PNG_PIXELS) {
		png_image_free(&png);
		return PREVIEW_TOO_LARGE;
	}

	/* Makes one buffer for the bytes read and then the pixels made of them. */
	pixels = malloc(count * VIEW_PIXEL_BYTES);
	if (pixels == NULL) {
		png_image_free(&png);
		return PREVIEW_NO_MEMORY;
	}

	/* Reads the pixels as 8-bit RGBA. */
	png.format = PNG_FORMAT_RGBA;
	bytes = (unsigned char *)pixels;
	ok = png_image_finish_read(&png, NULL, bytes, 0, NULL);
	if (!ok) {
		png_image_free(&png);
		free(pixels);
		return PREVIEW_DAMAGED;
	}

	/* Premultiplies each pixel where it is: its four bytes are taken before its word is written over them. */
	for (index = 0; index < count; index++) {
		red = bytes[index * VIEW_PIXEL_BYTES];
		green = bytes[index * VIEW_PIXEL_BYTES + 1U];
		blue = bytes[index * VIEW_PIXEL_BYTES + 2U];
		alpha = bytes[index * VIEW_PIXEL_BYTES + 3U];
		pixels[index] = kl_picture_premultiply(red, green, blue, alpha);
	}

	/* The picture takes the buffer. */
	picture->pixels = pixels;
	picture->width = (int)png.width;
	picture->height = (int)png.height;

	/* The file's own size is the one decoded. */
	head->file_width = picture->width;
	head->file_height = picture->height;

	/* Succeeded: the picture as the file has it. */
	return PREVIEW_OK;
}

/* Tells whether the size a PNG's first chunk names has a side over the largest of a view (0 when there is no such chunk to read). */
static int
view_png_side_over(
	const unsigned char *data,
	size_t size)
{
	uint32_t width;
	uint32_t height;
	int differs;

	/* IHDR, the first chunk, comes after the signature and its own length. */
	if (size < VIEW_PNG_SIZE_END)
		return 0;
	differs = memcmp(data + VIEW_PNG_AT_NAME, "IHDR", 4U);
	if (differs != 0)
		return 0;

	/* Either side over the largest. */
	width = view_png_word(data + VIEW_PNG_AT_WIDTH);
	height = view_png_word(data + VIEW_PNG_AT_HEIGHT);
	if (width > (uint32_t)PREVIEW_VIEW_SIDE_MAX || height > (uint32_t)PREVIEW_VIEW_SIDE_MAX)
		return 1;

	/* Neither side is over. */
	return 0;
}

/* Reads a PNG's number of four bytes, big endian. */
static uint32_t
view_png_word(
	const unsigned char *bytes)
{
	uint32_t number;

	/* The highest byte first. */
	number = (uint32_t)bytes[0] << 24;
	number |= (uint32_t)bytes[1] << 16;
	number |= (uint32_t)bytes[2] << 8;
	number |= (uint32_t)bytes[3];

	/* The number read. */
	return number;
}

/* Decodes a JPEG, turned upright, and gives the file's size (turned the same way) in the head; PREVIEW_OK, or the exit status with no picture. */
static int
view_jpeg(
	const unsigned char *data,
	size_t size,
	struct preview_image *picture,
	struct preview_view_head *head)
{
	/* The boxes libjpeg's scaled decoding is asked to fill, in turn: 0 is the whole picture. */
	static const unsigned boxes[] = { 0U, 8192U, 4096U, 2048U, 1024U };
	struct kl_picture decoded;
	size_t index;
	int orientation;
	int error;

	/* Decodes it whole, then scaled down further while the pixels are still too many. */
	orientation = 1;
	error = E2BIG;
	for (index = 0; index < sizeof(boxes) / sizeof(boxes[0]); index++) {
		error = kl_picture_jpeg_reduced(NULL, data, size, boxes[index], 0, PREVIEW_VIEW_SIDE_MAX, PREVIEW_VIEW_PIXELS_MAX, &decoded, &orientation);
		if (error != E2BIG)
			break;
	}

	/* A picture that could not be decoded at any scale. */
	if (error == E2BIG)
		return PREVIEW_TOO_LARGE;
	if (error == ENOMEM)
		return PREVIEW_NO_MEMORY;
	if (error != 0)
		return PREVIEW_DAMAGED;

	/* The file's own size must be one a view can hold, even when the scaled picture fits. */
	if (decoded.file_width > PREVIEW_VIEW_SIDE_MAX || decoded.file_height > PREVIEW_VIEW_SIDE_MAX) {
		free(decoded.pixels);
		return PREVIEW_TOO_LARGE;
	}

	/* Turned upright. */
	error = kl_picture_orient(&decoded, orientation);
	if (error != 0) {
		free(decoded.pixels);
		return PREVIEW_NO_MEMORY;
	}

	/* The picture takes the pixels. */
	picture->pixels = decoded.pixels;
	picture->width = decoded.width;
	picture->height = decoded.height;

	/* The file's size, its sides swapped by the orientations that turn it a quarter (5 to 8). */
	head->file_width = decoded.file_width;
	head->file_height = decoded.file_height;
	if (orientation >= 5) {
		head->file_width = decoded.file_height;
		head->file_height = decoded.file_width;
	}

	/* Succeeded: the picture upright. */
	return PREVIEW_OK;
}
