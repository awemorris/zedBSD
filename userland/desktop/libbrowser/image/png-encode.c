/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * PNG encoding: a bitmap of straight-alpha pixels as an 8-bit RGBA PNG,
 * every row stored without a filter and the rows deflated together with
 * libz-compat.  (The picture library's writer takes premultiplied pixels
 * and brings symbols of the desktop's library, so the browser has its own.)
 */

#include "base/base.h"
#include "image/image.h"

#include <compat/zlib/zlib.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

static void png_put32(unsigned char *bytes, uint32_t value);
static int png_chunk(struct wb_buffer *out, const char *type, const unsigned char *data, size_t length);

/*
 * Appends the PNG of a picture of width by height pixels (0xAARRGGBB,
 * straight alpha, rows top to bottom) to a buffer; NULL pixels are a
 * transparent picture.  Returns 0, EINVAL for a size no PNG holds, or
 * ENOMEM.
 */
int
img_png_encode(
	const uint32_t *pixels,
	int width,
	int height,
	struct wb_buffer *out)
{
	static const unsigned char signature[8] = { 0x89U, 0x50U, 0x4eU, 0x47U, 0x0dU, 0x0aU, 0x1aU, 0x0aU };
	unsigned char header[13];
	unsigned char *raw;
	unsigned char *packed;
	unsigned char *row;
	size_t row_bytes;
	size_t raw_length;
	uLongf packed_length;
	uint32_t pixel;
	int y;
	int x;
	int error;

	/* A picture with an area, whose rows and bytes the PNG's 32-bit sizes hold. */
	if (width <= 0 || height <= 0 || (size_t)width > 0x1fffffffU / 4U || (size_t)height > 0x7fffffffU)
		return EINVAL;
	row_bytes = 1U + (size_t)width * 4U;
	if ((size_t)height > 0x7fffffffU / row_bytes)
		return EINVAL;
	raw_length = row_bytes * (size_t)height;

	/* The rows, each led by the filter byte 0 (none). */
	raw = malloc(raw_length);
	if (raw == NULL)
		return ENOMEM;
	for (y = 0; y < height; y++) {
		row = raw + (size_t)y * row_bytes;
		*row++ = 0;
		for (x = 0; x < width; x++) {
			pixel = pixels != NULL ? pixels[(size_t)y * (size_t)width + (size_t)x] : 0U;
			*row++ = (unsigned char)((pixel >> 16) & 0xffU);
			*row++ = (unsigned char)((pixel >> 8) & 0xffU);
			*row++ = (unsigned char)(pixel & 0xffU);
			*row++ = (unsigned char)(pixel >> 24);
		}
	}

	/* Deflated together. */
	packed_length = compressBound((uLong)raw_length);
	packed = malloc((size_t)packed_length);
	if (packed == NULL) {
		free(raw);
		return ENOMEM;
	}
	error = compress2(packed, &packed_length, raw, (uLong)raw_length, Z_DEFAULT_COMPRESSION);
	free(raw);
	if (error != Z_OK) {
		free(packed);
		return ENOMEM;
	}

	/* The signature, the header (8 bits of RGBA, no interlace), the data and the end. */
	png_put32(header, (uint32_t)width);
	png_put32(header + 4, (uint32_t)height);
	header[8] = 8;
	header[9] = 6;
	header[10] = 0;
	header[11] = 0;
	header[12] = 0;
	error = wb_buffer_append(out, signature, sizeof(signature));
	if (error == 0)
		error = png_chunk(out, "IHDR", header, sizeof(header));
	if (error == 0)
		error = png_chunk(out, "IDAT", packed, (size_t)packed_length);
	if (error == 0)
		error = png_chunk(out, "IEND", NULL, 0U);
	free(packed);
	return error;
}

/* Writes a number as four bytes, the most significant first. */
static void
png_put32(
	unsigned char *bytes,
	uint32_t value)
{
	bytes[0] = (unsigned char)(value >> 24);
	bytes[1] = (unsigned char)(value >> 16);
	bytes[2] = (unsigned char)(value >> 8);
	bytes[3] = (unsigned char)value;
}

/* Appends a chunk: its length, its type, its data and the CRC of the type and data. */
static int
png_chunk(
	struct wb_buffer *out,
	const char *type,
	const unsigned char *data,
	size_t length)
{
	unsigned char word[4];
	uLong crc;
	int error;

	/* The length, then the type and the data. */
	png_put32(word, (uint32_t)length);
	error = wb_buffer_append(out, word, 4U);
	if (error != 0)
		return error;
	error = wb_buffer_append(out, type, 4U);
	if (error != 0)
		return error;
	if (length != 0U) {
		error = wb_buffer_append(out, data, length);
		if (error != 0)
			return error;
	}

	/* The CRC covers the type and the data. */
	crc = crc32(0UL, (const Bytef *)type, 4U);
	if (length != 0U)
		crc = crc32(crc, data, (uInt)length);
	png_put32(word, (uint32_t)crc);
	return wb_buffer_append(out, word, 4U);
}
