/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Writing PNG with libpng's simplified API.  Accepts 8-bit gray, gray
 * with alpha, RGB, RGBA, BGR and BGRA images, filters each row with the
 * smaller absolute sum of None and Up, compresses with libz's default
 * deflate level, and emits signature, IHDR, IDAT chunks up to 64 KiB
 * each, and IEND.
 */

#include <png/png.h>
#include <zlib/zlib.h>

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The colour types of IHDR. */
#define PNG_TYPE_GRAY		0U
#define PNG_TYPE_RGB		2U
#define PNG_TYPE_GRAY_ALPHA	4U
#define PNG_TYPE_RGBA		6U

/* The largest side written, matching the reader's limit. */
#define PNG_SIDE_MAX		32768U

/* The largest payload of one IDAT chunk (64 KiB). */
#define PNG_IDAT_MAX		65536U

/* The filter types used per scanline. */
#define PNG_FILTER_NONE		0U
#define PNG_FILTER_UP		2U

/*
 * Properties of an 8-bit input format accepted by the writer: the IHDR
 * colour type, the byte count per pixel, and whether red and blue are
 * swapped relative to PNG's byte order.
 */
struct png_write_format {
	unsigned type;
	unsigned channels;
	int swap_rb;
};

static int png_write_fail(png_imagep image, const char *message);
static int png_write_format_info(png_uint_32 format, struct png_write_format *info);
static int png_write_stride(png_uint_32 width, png_uint_32 height, unsigned channels, png_int_32 row_stride, size_t *out_stride);
static unsigned char *png_write_filter(const unsigned char *buffer, png_uint_32 width, png_uint_32 height, unsigned channels, int swap_rb, size_t stride, png_int_32 row_stride, size_t raw_size);
static void png_write_copy_row(unsigned char *dst, const unsigned char *src, png_uint_32 width, unsigned channels, int swap_rb);
static unsigned long png_write_cost_none(const unsigned char *row, size_t row_bytes);
static unsigned long png_write_cost_up(const unsigned char *row, const unsigned char *above, size_t row_bytes);
static int png_write_total_size(size_t compressed_length, size_t *out_total);
static void png_write_word(unsigned char *out, uint32_t value);
static void png_write_chunk(unsigned char *out, const char *type, const unsigned char *body, uint32_t length);
static void png_write_emit(unsigned char *out, png_uint_32 width, png_uint_32 height, unsigned type, const unsigned char *compressed, size_t compressed_length);

/*
 * Writes an 8-bit PNG image into memory.
 *
 * When memory is NULL, *memory_bytes receives the exact byte count needed
 * and 1 is returned.  When *memory_bytes is smaller than needed, it
 * receives the required count and 0 is returned without writing memory.
 */
int
png_image_write_to_memory(
	png_imagep image,
	void *memory,
	png_alloc_size_t *memory_bytes,
	int convert_to_8_bit,
	const void *buffer,
	png_int_32 row_stride,
	const void *colormap)
{
	struct png_write_format format;
	unsigned char *raw;
	unsigned char *compressed;
	size_t abs_stride;
	size_t row_bytes;
	size_t filtered_row;
	size_t raw_size;
	size_t total_size;
	size_t available;
	uLong bound;
	uLongf compressed_length;
	int ok;
	int zres;

	(void)convert_to_8_bit;

	/* Rejects an uninitialized or mismatched image structure. */
	if (image == NULL || image->version != PNG_IMAGE_VERSION)
		return 0;

	/* Clears any prior diagnostic state. */
	image->warning_or_error = 0;
	image->message[0] = '\0';

	/* Requires an output size pointer and pixel buffer. */
	if (memory_bytes == NULL)
		return png_write_fail(image, "no memory_bytes");
	if (buffer == NULL)
		return png_write_fail(image, "no buffer");
	if (colormap != NULL)
		return png_write_fail(image, "colour-mapped formats are not supported");

	/* Enforces the supported dimensions. */
	if (image->width == 0U || image->height == 0U ||
	    image->width > PNG_SIDE_MAX || image->height > PNG_SIDE_MAX)
		return png_write_fail(image, "an image of a size that is not written");

	/* Maps the 8-bit format to its IHDR colour type and channel layout. */
	ok = png_write_format_info(image->format, &format);
	if (ok == 0)
		return png_write_fail(image, "unsupported format");

	/* Computes the unsigned row stride and checks for input offset overflow. */
	ok = png_write_stride(image->width, image->height, format.channels, row_stride, &abs_stride);
	if (ok == 0)
		return png_write_fail(image, "invalid row stride");

	/* Computes the filtered scanline buffer size without overflowing size_t or uLong. */
	row_bytes = (size_t)image->width * (size_t)format.channels;
	filtered_row = row_bytes + 1U;
	if ((size_t)image->height > SIZE_MAX / filtered_row)
		return png_write_fail(image, "image size overflows");
	raw_size = (size_t)image->height * filtered_row;
	if (raw_size > (size_t)(ULONG_MAX / 2U) - 1024U)
		return png_write_fail(image, "image size overflows");

	/* Converts and filters all scanlines into the uncompressed buffer. */
	raw = png_write_filter(buffer,
			       image->width,
			       image->height,
			       format.channels,
			       format.swap_rb,
			       abs_stride,
			       row_stride,
			       raw_size);
	if (raw == NULL)
		return png_write_fail(image, "out of memory");

	/* Allocates the worst-case deflate output buffer and compresses the filtered rows. */
	bound = compressBound((uLong)raw_size);
	compressed = malloc((size_t)bound);
	if (compressed == NULL) {
		free(raw);
		return png_write_fail(image, "out of memory");
	}
	compressed_length = bound;
	zres = compress2(compressed, &compressed_length, raw, (uLong)raw_size, Z_DEFAULT_COMPRESSION);
	free(raw);
	if (zres != Z_OK) {
		free(compressed);
		return png_write_fail(image, "deflate failed");
	}

	/* Computes the exact PNG byte stream length across all chunks. */
	ok = png_write_total_size((size_t)compressed_length, &total_size);
	if (ok == 0) {
		free(compressed);
		return png_write_fail(image, "image size overflows");
	}

	/* Reports the required size when probing or when the buffer is too small. */
	available = (size_t)*memory_bytes;
	*memory_bytes = (png_alloc_size_t)total_size;
	if (memory == NULL) {
		free(compressed);

		/* Succeeded: *memory_bytes holds the required byte count. */
		return 1;
	}
	if (available < total_size) {
		free(compressed);
		return png_write_fail(image, "insufficient memory");
	}

	/* Writes the complete PNG stream into the caller's buffer. */
	png_write_emit(memory,
		       image->width,
		       image->height,
		       format.type,
		       compressed,
		       (size_t)compressed_length);
	free(compressed);

	/* Succeeded: the complete PNG stream was written to memory. */
	return 1;
}

/* Marks an image as failed with a message; returns 0 for the caller to return. */
static int
png_write_fail(
	png_imagep image,
	const char *message)
{
	/* Records the error status and message. */
	image->warning_or_error = PNG_IMAGE_ERROR;
	snprintf(image->message, sizeof(image->message), "%s", message);

	/* Reports failure to the caller. */
	return 0;
}

/* Resolves an accepted 8-bit format into its PNG colour type, channels, and RB swap flag. */
static int
png_write_format_info(
	png_uint_32 format,
	struct png_write_format *info)
{
	/* Dispatches only the six supported 8-bit formats. */
	switch (format) {
	case PNG_FORMAT_GRAY:
		info->type = PNG_TYPE_GRAY;
		info->channels = 1U;
		info->swap_rb = 0;
		return 1;
	case PNG_FORMAT_GA:
		info->type = PNG_TYPE_GRAY_ALPHA;
		info->channels = 2U;
		info->swap_rb = 0;
		return 1;
	case PNG_FORMAT_RGB:
		info->type = PNG_TYPE_RGB;
		info->channels = 3U;
		info->swap_rb = 0;
		return 1;
	case PNG_FORMAT_BGR:
		info->type = PNG_TYPE_RGB;
		info->channels = 3U;
		info->swap_rb = 1;
		return 1;
	case PNG_FORMAT_RGBA:
		info->type = PNG_TYPE_RGBA;
		info->channels = 4U;
		info->swap_rb = 0;
		return 1;
	case PNG_FORMAT_BGRA:
		info->type = PNG_TYPE_RGBA;
		info->channels = 4U;
		info->swap_rb = 1;
		return 1;
	default:
		/* Rejects 16-bit, colour-mapped, and alpha-first formats. */
		return 0;
	}
}

/* Validates row_stride against width and height and returns its unsigned magnitude. */
static int
png_write_stride(
	png_uint_32 width,
	png_uint_32 height,
	unsigned channels,
	png_int_32 row_stride,
	size_t *out_stride)
{
	size_t min_stride;
	size_t abs_stride;
	size_t span;

	/* Computes the tightest row stride in bytes. */
	min_stride = (size_t)width * (size_t)channels;
	if (row_stride == 0) {
		abs_stride = min_stride;
	} else if (row_stride > 0) {
		abs_stride = (size_t)row_stride;
	} else {
		/* Avoids signed negation overflow on INT32_MIN. */
		abs_stride = (size_t)(-(row_stride + 1)) + 1U;
	}

	/* Rejects strides narrower than one packed scanline. */
	if (abs_stride < min_stride)
		return 0;

	/* Checks that the offset of the last scanline does not overflow size_t. */
	if (height > 1U) {
		if (abs_stride > SIZE_MAX / (size_t)(height - 1U))
			return 0;
		span = (size_t)(height - 1U) * abs_stride;
		if (span > SIZE_MAX - min_stride)
			return 0;
	}

	/* Succeeded: returns the validated unsigned row stride. */
	*out_stride = abs_stride;
	return 1;
}

/* Filters all scanlines choosing between None and Up by minimum absolute sum. */
static unsigned char *
png_write_filter(
	const unsigned char *buffer,
	png_uint_32 width,
	png_uint_32 height,
	unsigned channels,
	int swap_rb,
	size_t stride,
	png_int_32 row_stride,
	size_t raw_size)
{
	unsigned char *raw;
	unsigned char *prev_row;
	unsigned char *cur_row;
	unsigned char *swap_tmp;
	unsigned char *dst;
	const unsigned char *src;
	size_t row_bytes;
	size_t index;
	unsigned long none_cost;
	unsigned long up_cost;
	png_uint_32 y;

	/* Allocates the full filtered scanline buffer. */
	row_bytes = (size_t)width * (size_t)channels;
	raw = malloc(raw_size);
	if (raw == NULL)
		return NULL;

	/* Allocates two scanline scratch buffers for current and prior unfiltered bytes. */
	prev_row = malloc(row_bytes);
	if (prev_row == NULL) {
		free(raw);
		return NULL;
	}
	cur_row = malloc(row_bytes);
	if (cur_row == NULL) {
		free(prev_row);
		free(raw);
		return NULL;
	}

	/* Filters each scanline in top-to-bottom PNG order. */
	for (y = 0; y < height; y++) {
		if (row_stride < 0)
			src = buffer + (size_t)(height - 1U - y) * stride;
		else
			src = buffer + (size_t)y * stride;

		/* Converts the source scanline into PNG's RGB(A) byte order. */
		png_write_copy_row(cur_row, src, width, channels, swap_rb);
		dst = raw + (size_t)y * (row_bytes + 1U);

		/* Picks None on the first row or when its cost is at least as good as Up. */
		none_cost = png_write_cost_none(cur_row, row_bytes);
		up_cost = none_cost;
		if (y > 0U)
			up_cost = png_write_cost_up(cur_row, prev_row, row_bytes);

		if (y == 0U || none_cost <= up_cost) {
			dst[0] = PNG_FILTER_NONE;
			memcpy(dst + 1U, cur_row, row_bytes);
		} else {
			dst[0] = PNG_FILTER_UP;
			for (index = 0; index < row_bytes; index++)
				dst[1U + index] = (unsigned char)(cur_row[index] - prev_row[index]);
		}

		/* Keeps the current unfiltered row as the next row's above reference. */
		swap_tmp = prev_row;
		prev_row = cur_row;
		cur_row = swap_tmp;
	}

	/* Frees the temporary scanline buffers. */
	free(prev_row);
	free(cur_row);

	/* Succeeded: returns the filtered scanline buffer. */
	return raw;
}

/* Copies one scanline into PNG channel order, swapping red and blue when needed. */
static void
png_write_copy_row(
	unsigned char *dst,
	const unsigned char *src,
	png_uint_32 width,
	unsigned channels,
	int swap_rb)
{
	png_uint_32 x;
	size_t at;

	/* Copies straight through when no channel swap is required. */
	if (swap_rb == 0) {
		memcpy(dst, src, (size_t)width * (size_t)channels);
		return;
	}

	/* Swaps red and blue for BGR or BGRA input rows. */
	for (x = 0; x < width; x++) {
		at = (size_t)x * (size_t)channels;
		dst[at] = src[at + 2U];
		dst[at + 1U] = src[at + 1U];
		dst[at + 2U] = src[at];
		if (channels == 4U)
			dst[at + 3U] = src[at + 3U];
	}
}

/* Computes the sum of absolute signed byte values for filter None. */
static unsigned long
png_write_cost_none(
	const unsigned char *row,
	size_t row_bytes)
{
	unsigned long sum;
	unsigned value;
	size_t index;

	/* Sums the folded byte magnitudes without signed char implementation dependency. */
	sum = 0;
	for (index = 0; index < row_bytes; index++) {
		value = row[index];
		if (value <= 127U)
			sum += (unsigned long)value;
		else
			sum += (unsigned long)(256U - value);
	}

	/* Returns the heuristic cost for filter None. */
	return sum;
}

/* Computes the sum of absolute signed differences for filter Up. */
static unsigned long
png_write_cost_up(
	const unsigned char *row,
	const unsigned char *above,
	size_t row_bytes)
{
	unsigned long sum;
	unsigned diff;
	size_t index;

	/* Sums the folded residual magnitudes relative to the row above. */
	sum = 0;
	for (index = 0; index < row_bytes; index++) {
		diff = (unsigned)((unsigned char)(row[index] - above[index]));
		if (diff <= 127U)
			sum += (unsigned long)diff;
		else
			sum += (unsigned long)(256U - diff);
	}

	/* Returns the heuristic cost for filter Up. */
	return sum;
}

/* Computes the total byte length of the PNG stream, guarding against overflow. */
static int
png_write_total_size(
	size_t compressed_length,
	size_t *out_total)
{
	size_t fixed_bytes;
	size_t chunk_count;
	size_t overhead;

	/* Signature (8) + IHDR chunk (25) + IEND chunk (12). */
	fixed_bytes = 8U + 25U + 12U;
	chunk_count = 1U;
	if (compressed_length > 0U)
		chunk_count = (compressed_length - 1U) / PNG_IDAT_MAX + 1U;

	/* Guards chunk header/CRC overhead and payload summation against overflow. */
	if (chunk_count > (SIZE_MAX - fixed_bytes) / 12U)
		return 0;
	overhead = fixed_bytes + chunk_count * 12U;
	if (compressed_length > SIZE_MAX - overhead)
		return 0;

	/* Succeeded: returns the exact byte count of the PNG output. */
	*out_total = overhead + compressed_length;
	return 1;
}

/* Writes a 32-bit unsigned integer in big-endian byte order. */
static void
png_write_word(
	unsigned char *out,
	uint32_t value)
{
	/* Stores most significant byte first. */
	out[0] = (unsigned char)((value >> 24) & 0xffU);
	out[1] = (unsigned char)((value >> 16) & 0xffU);
	out[2] = (unsigned char)((value >> 8) & 0xffU);
	out[3] = (unsigned char)(value & 0xffU);
}

/* Writes one PNG chunk with length, type, body, and CRC-32. */
static void
png_write_chunk(
	unsigned char *out,
	const char *type,
	const unsigned char *body,
	uint32_t length)
{
	uint32_t crc;

	/* Writes the big-endian length, 4-byte chunk type, and optional payload. */
	png_write_word(out, length);
	memcpy(out + 4U, type, 4U);
	if (length > 0U)
		memcpy(out + 8U, body, length);

	/* Appends the CRC-32 computed over the chunk type and payload. */
	crc = (uint32_t)crc32(crc32(0L, NULL, 0), out + 4U, length + 4U);
	png_write_word(out + 8U + length, crc);
}

/* Emits the complete PNG signature, IHDR, split IDAT chunks, and IEND. */
static void
png_write_emit(
	unsigned char *out,
	png_uint_32 width,
	png_uint_32 height,
	unsigned type,
	const unsigned char *compressed,
	size_t compressed_length)
{
	static const unsigned char signature[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
	unsigned char ihdr[13];
	size_t at;
	size_t offset;
	uint32_t chunk_len;

	/* Writes the 8-byte PNG signature. */
	memcpy(out, signature, 8U);
	at = 8U;

	/* Builds and writes the 13-byte IHDR chunk. */
	png_write_word(ihdr, width);
	png_write_word(ihdr + 4U, height);
	ihdr[8] = 8U;
	ihdr[9] = (unsigned char)type;
	ihdr[10] = 0U;
	ihdr[11] = 0U;
	ihdr[12] = 0U;
	png_write_chunk(out + at, "IHDR", ihdr, 13U);
	at += 25U;

	/* Splits the compressed stream into IDAT chunks of at most 64 KiB each. */
	if (compressed_length == 0U) {
		png_write_chunk(out + at, "IDAT", NULL, 0U);
		at += 12U;
	} else {
		offset = 0U;
		while (offset < compressed_length) {
			chunk_len = PNG_IDAT_MAX;
			if (compressed_length - offset < (size_t)chunk_len)
				chunk_len = (uint32_t)(compressed_length - offset);
			png_write_chunk(out + at, "IDAT", compressed + offset, chunk_len);
			at += 12U + (size_t)chunk_len;
			offset += (size_t)chunk_len;
		}
	}

	/* Writes the terminating empty IEND chunk. */
	png_write_chunk(out + at, "IEND", NULL, 0U);
}
