/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the browser's JPEG encoder at the ends of its sizes and qualities,
 * its appending to a buffer that already holds bytes, and its answer when an
 * allocation fails.  Built and run by browser-canvas-jpeg-host-test.sh with
 * base/buffer.c compiled to allocate through test_realloc.
 */

#include "base/base.h"
#include "image/image.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <jpeglib.h>

/* The number of checks that did not hold. */
static int failures;

/* The allocations still allowed, or -1 for no limit. */
static long allocations_left = -1;

void *test_realloc(void *pointer, size_t size);

static void check(int ok, const char *label, long first, long second);
static uint32_t *noise_pixels(int width, int height);
static void check_refused(int width, int height, int quality);
static int frame_is(const struct wb_buffer *file, int width, int height);
static void check_decodes(const struct wb_buffer *file, int width, int height);
static void check_size(int width, int height, int quality, int decodes);
static void check_allocation_failures(void);

/* Stands for realloc in base/buffer.c, failing once the allowed allocations are used up. */
void *
test_realloc(
	void *pointer,
	size_t size)
{
	/* No allocation is left. */
	if (allocations_left == 0)
		return NULL;

	/* One fewer is left. */
	if (allocations_left > 0)
		allocations_left--;

	return realloc(pointer, size);
}

/* Runs every check; the status is 0 when all hold. */
int
main(void)
{
	static const int sides[5] = { 1, 7, 8, 9, 17 };
	struct wb_buffer file;
	int error;
	int i;
	int j;

	/* Sizes and qualities no JPEG holds, the last ones past what an int product holds. */
	check_refused(0, 1, 50);
	check_refused(1, 0, 50);
	check_refused(0, 0, 50);
	check_refused(-1, 1, 50);
	check_refused(1, -1, 50);
	check_refused(65536, 1, 50);
	check_refused(1, 65536, 50);
	check_refused(INT_MAX, INT_MAX, 50);
	check_refused(1, 1, -1);
	check_refused(1, 1, 101);

	/* Every pair of the small sides, halved chroma and full. */
	for (i = 0; i < 5; i++) {
		for (j = 0; j < 5; j++) {
			check_size(sides[i], sides[j], 0, 1);
			check_size(sides[i], sides[j], 50, 1);
			check_size(sides[i], sides[j], 100, 1);
		}
	}

	/* The longest sides a frame header holds; the decoder of the tree stops at 65500. */
	check_size(65500, 1, 100, 1);
	check_size(1, 65500, 50, 1);
	check_size(65500, 9, 50, 1);
	check_size(65535, 1, 100, 0);
	check_size(1, 65535, 50, 0);
	check_size(65535, 17, 100, 0);

	/* A very large picture nobody drew on. */
	wb_buffer_init(&file);
	error = img_jpeg_encode(NULL, 16384, 4096, 50, &file);
	check(error == 0, "large blank encodes", error, 0);
	if (error == 0)
		check_decodes(&file, 16384, 4096);
	wb_buffer_release(&file);

	check_allocation_failures();

	/* The result. */
	if (failures != 0)
		return 1;
	printf("encoder: all checks hold\n");
	return 0;
}

/* Reports a check that did not hold. */
static void
check(
	int ok,
	const char *label,
	long first,
	long second)
{
	/* A check that holds says nothing. */
	if (ok)
		return;

	printf("FAIL %s (%ld, %ld)\n", label, first, second);
	failures++;
}

/* Makes pixels of seeded noise, opaque or not. */
static uint32_t *
noise_pixels(
	int width,
	int height)
{
	uint32_t *pixels;
	uint32_t seed;
	size_t count;
	size_t index;

	/* The memory of the picture. */
	count = (size_t)width * (size_t)height;
	pixels = malloc(count * sizeof(*pixels));
	if (pixels == NULL) {
		printf("FAIL no memory for the test picture\n");
		exit(1);
	}

	/* A linear congruential sequence, its top bits. */
	seed = 12345U;
	for (index = 0; index < count; index++) {
		seed = seed * 1103515245U + 12345U;
		pixels[index] = seed ^ (seed >> 16);
	}

	return pixels;
}

/* A refused size or quality leaves the buffer as it was. */
static void
check_refused(
	int width,
	int height,
	int quality)
{
	struct wb_buffer file;
	int error;

	/* A buffer that already holds two bytes. */
	wb_buffer_init(&file);
	error = wb_buffer_append(&file, "ab", 2U);
	check(error == 0, "prefix", error, 0);

	error = img_jpeg_encode(NULL, width, height, quality, &file);
	check(error == EINVAL, "refused with EINVAL", width, height);
	check(file.length == 2U && memcmp(file.data, "ab", 3U) == 0, "refused leaves the buffer", width, height);

	wb_buffer_release(&file);
}

/* Whether the file starts with SOI, ends with EOI and its frame header holds the size. */
static int
frame_is(
	const struct wb_buffer *file,
	int width,
	int height)
{
	const unsigned char *bytes;
	size_t at;
	int found_width;
	int found_height;

	/* The two ends. */
	bytes = file->data;
	if (file->length < 4U)
		return 0;
	if (bytes[0] != 0xffU || bytes[1] != 0xd8U)
		return 0;
	if (bytes[file->length - 2U] != 0xffU || bytes[file->length - 1U] != 0xd9U)
		return 0;

	/* The segments up to the frame header. */
	at = 2U;
	while (at + 9U < file->length && bytes[at + 1U] != 0xc0U)
		at += 2U + (size_t)bytes[at + 2U] * 256U + (size_t)bytes[at + 3U];
	if (at + 9U >= file->length)
		return 0;
	found_height = bytes[at + 5U] * 256 + bytes[at + 6U];
	found_width = bytes[at + 7U] * 256 + bytes[at + 8U];
	if (found_width != width || found_height != height)
		return 0;

	return 1;
}

/* Decodes the file with the tree's libjpeg (which ends the program on a bad file) and checks its size. */
static void
check_decodes(
	const struct wb_buffer *file,
	int width,
	int height)
{
	struct jpeg_decompress_struct decoder;
	struct jpeg_error_mgr errors;
	JSAMPLE *row;
	JSAMPROW rows[1];

	/* The header. */
	decoder.err = jpeg_std_error(&errors);
	jpeg_create_decompress(&decoder);
	jpeg_mem_src(&decoder, file->data, (unsigned long)file->length);
	jpeg_read_header(&decoder, TRUE);
	jpeg_start_decompress(&decoder);
	check((int)decoder.output_width == width && (int)decoder.output_height == height, "decoded size", width, height);

	/* Every row. */
	row = malloc((size_t)decoder.output_width * (size_t)decoder.output_components);
	if (row == NULL) {
		printf("FAIL no memory for a row\n");
		exit(1);
	}
	rows[0] = row;
	while (decoder.output_scanline < decoder.output_height)
		jpeg_read_scanlines(&decoder, rows, 1);

	/* A file that ran short or held bad codes warns. */
	jpeg_finish_decompress(&decoder);
	check(errors.num_warnings == 0, "decoded without warnings", width, height);
	jpeg_destroy_decompress(&decoder);
	free(row);
}

/* Encodes noise of a size after a prefix and checks the file. */
static void
check_size(
	int width,
	int height,
	int quality,
	int decodes)
{
	struct wb_buffer file;
	struct wb_buffer tail;
	uint32_t *pixels;
	int error;

	/* The noise and a buffer that already holds two bytes. */
	pixels = noise_pixels(width, height);
	wb_buffer_init(&file);
	error = wb_buffer_append(&file, "ab", 2U);
	check(error == 0, "prefix", error, 0);

	error = img_jpeg_encode(pixels, width, height, quality, &file);
	check(error == 0, "encodes", width, height);
	free(pixels);
	if (error == 0) {
		check(memcmp(file.data, "ab", 2U) == 0, "appends", width, height);

		/* The file alone, after the prefix. */
		tail.data = file.data + 2;
		tail.length = file.length - 2U;
		tail.capacity = 0;
		check(frame_is(&tail, width, height), "frame", width, height);
		if (decodes)
			check_decodes(&tail, width, height);
	}

	wb_buffer_release(&file);
}

/* Fails each allocation in turn: ENOMEM, with nothing added to the buffer. */
static void
check_allocation_failures(void)
{
	struct wb_buffer file;
	uint32_t *pixels;
	long allowed;
	int error;

	/* Noise big enough that the buffer grows several times. */
	pixels = noise_pixels(256, 256);
	error = ENOMEM;
	for (allowed = 0; error != 0 && allowed < 100; allowed++) {
		wb_buffer_init(&file);
		error = wb_buffer_append(&file, "ab", 2U);
		check(error == 0, "prefix", error, 0);

		allocations_left = allowed;
		error = img_jpeg_encode(pixels, 256, 256, 100, &file);
		allocations_left = -1;
		if (error != 0) {
			check(error == ENOMEM, "a failed allocation is ENOMEM", error, allowed);
			check(file.length == 2U && memcmp(file.data, "ab", 3U) == 0, "a failure leaves the buffer", (long)file.length, allowed);
		}

		wb_buffer_release(&file);
	}

	check(error == 0, "succeeds once enough is allowed", allowed, 0);
	check(allowed >= 4, "several allocations were failed", allowed, 0);
	free(pixels);
}
