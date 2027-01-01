/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of libpng's reading of damaged files: an image cut short at
 * each of its bytes gives the rows before the cut to a caller that asks for a
 * part (PNG_IMAGE_FLAG_PARTIAL) and nothing to another; a wrong CRC of the
 * pixels keeps them all; and no damage, of any colour type, depth and
 * interlacing, is read or written out of bounds (the sanitizers tell).
 *
 * Run from the repository's root by tests/libpng-partial-host-test.sh.  The
 * last line is PASS or FAIL.
 */

#include <png/png.h>
#include <zlib/zlib.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The picture's size, and the bytes of a row. */
#define WIDTH		30U
#define HEIGHT		20U
#define ROW		(WIDTH * 4U)

/* Where the parts of the written file are: the header's body, its CRC and the first chunk after it. */
#define HEADER_BODY	16U
#define HEADER_CRC	29U
#define AFTER_HEADER	33U

/* How many files with one byte changed are read. */
#define CHANGED		4000U

static unsigned char picture[HEIGHT * ROW];
static unsigned failures;

static uint32_t next_random(void);
static void check(int ok, const char *what, size_t at);
static int read_part(const unsigned char *file, size_t size, uint32_t flag, unsigned char *pixels, size_t room, unsigned *warned);
static size_t rows_kept(const unsigned char *pixels);
static void cuts(const unsigned char *file, size_t size);
static void changes(const unsigned char *file, size_t size);
static void headers(const unsigned char *file, size_t size);

/* A fixed sequence of numbers. */
static uint32_t
next_random(void)
{
	static uint32_t state = 2463534242U;

	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state;
}

/* Counts a failed check. */
static void
check(
	int ok,
	const char *what,
	size_t at)
{
	if (ok)
		return;
	failures++;
	if (failures <= 20U)
		printf("FAIL: %s (at %lu)\n", what, (unsigned long)at);
}

/* Reads a copy of a file's first bytes, of just their size, as RGBA into cleared pixels; returns what the reading gave. */
static int
read_part(
	const unsigned char *file,
	size_t size,
	uint32_t flag,
	unsigned char *pixels,
	size_t room,
	unsigned *warned)
{
	png_image image;
	unsigned char *copy;
	int ok;

	/* The bytes alone, so that the sanitizer sees one read past them. */
	*warned = 0U;
	copy = malloc(size + (size == 0U));
	if (copy == NULL)
		exit(2);
	memcpy(copy, file, size);

	/* The image, when its header is good and the pixels have room. */
	memset(&image, 0, sizeof(image));
	image.version = PNG_IMAGE_VERSION;
	memset(pixels, 0, room);
	ok = png_image_begin_read_from_memory(&image, copy, size);
	if (ok && (size_t)image.width * image.height * 4U > room) {
		png_image_free(&image);
		ok = 0;
	}
	if (ok) {
		image.format = PNG_FORMAT_RGBA;
		image.flags |= flag;
		ok = png_image_finish_read(&image, NULL, pixels, 0, NULL);
		*warned = image.warning_or_error;
	}
	free(copy);
	return ok;
}

/* Counts the first rows that are the picture's; the rest must be untouched. */
static size_t
rows_kept(
	const unsigned char *pixels)
{
	static const unsigned char clear[ROW];
	size_t kept;
	size_t row;

	for (kept = 0; kept < HEIGHT; kept++) {
		if (memcmp(pixels + kept * ROW, picture + kept * ROW, ROW) != 0)
			break;
	}
	for (row = kept; row < HEIGHT; row++)
		check(memcmp(pixels + row * ROW, clear, ROW) == 0, "a row past the cut is untouched", row);
	return kept;
}

/* The file cut at each of its bytes. */
static void
cuts(
	const unsigned char *file,
	size_t size)
{
	unsigned char pixels[HEIGHT * ROW];
	size_t length;
	size_t kept;
	size_t before;
	unsigned warned;
	int ok;

	before = 0;
	for (length = 0; length < size; length++) {
		ok = read_part(file, length, 0U, pixels, sizeof(pixels), &warned);
		check(!ok, "a cut file is refused", length);
		ok = read_part(file, length, PNG_IMAGE_FLAG_PARTIAL, pixels, sizeof(pixels), &warned);
		check(ok == (length > AFTER_HEADER + 8U), "a part is given once the pixels began", length);
		if (!ok)
			continue;
		check(warned == PNG_IMAGE_WARNING, "a part is told from the whole", length);
		kept = rows_kept(pixels);
		check(kept >= before, "a later cut keeps no less", length);
		before = kept;
	}
	check(before == HEIGHT, "the last cut keeps every row", before);

	/* The whole file. */
	ok = read_part(file, size, PNG_IMAGE_FLAG_PARTIAL, pixels, sizeof(pixels), &warned);
	check(ok && warned == 0U && rows_kept(pixels) == HEIGHT, "the whole file is whole", size);
	ok = read_part(file, size / 2U, PNG_IMAGE_FLAG_PARTIAL, pixels, sizeof(pixels), &warned);
	kept = rows_kept(pixels);
	check(ok && kept >= HEIGHT / 3U && kept <= HEIGHT / 2U, "a half keeps about half of the rows", kept);
}

/* The file with one byte changed, a wrong CRC of the pixels among them. */
static void
changes(
	const unsigned char *file,
	size_t size)
{
	unsigned char pixels[HEIGHT * ROW];
	unsigned char *changed;
	unsigned count;
	unsigned warned;
	size_t at;
	int ok;

	changed = malloc(size);
	if (changed == NULL)
		exit(2);

	/* The CRC of the last IDAT, which stands before IEND's twelve bytes. */
	memcpy(changed, file, size);
	changed[size - 13U] ^= 1U;
	ok = read_part(changed, size, 0U, pixels, sizeof(pixels), &warned);
	check(!ok, "a wrong CRC is refused", size);
	ok = read_part(changed, size, PNG_IMAGE_FLAG_PARTIAL, pixels, sizeof(pixels), &warned);
	check(ok && warned == PNG_IMAGE_WARNING && rows_kept(pixels) == HEIGHT, "a wrong CRC keeps the pixels", size);

	/* Any byte past the header, which is only read safely. */
	for (count = 0; count < CHANGED; count++) {
		memcpy(changed, file, size);
		at = AFTER_HEADER + next_random() % (size - AFTER_HEADER);
		changed[at] ^= (unsigned char)(1U + next_random() % 255U);
		(void)read_part(changed, size, PNG_IMAGE_FLAG_PARTIAL, pixels, sizeof(pixels), &warned);
	}
	free(changed);
}

/* The same pixels under each header, whose rows they do not fit, whole and cut: only read safely. */
static void
headers(
	const unsigned char *file,
	size_t size)
{
	static const unsigned char types[] = { 0U, 2U, 3U, 4U, 6U };
	static const unsigned char depths[] = { 1U, 2U, 4U, 8U, 16U };
	static unsigned char pixels[64U * 64U * 4U];
	unsigned char *changed;
	uint32_t crc;
	unsigned type;
	unsigned depth;
	unsigned interlace;
	unsigned side;
	unsigned warned;

	changed = malloc(size);
	if (changed == NULL)
		exit(2);
	for (type = 0; type < sizeof(types); type++) {
		for (depth = 0; depth < sizeof(depths); depth++) {
			for (interlace = 0; interlace < 2U; interlace++) {
				for (side = 1U; side <= 64U; side += 7U) {
					memcpy(changed, file, size);
					changed[HEADER_BODY + 3U] = (unsigned char)side;
					changed[HEADER_BODY + 7U] = (unsigned char)(65U - side);
					changed[HEADER_BODY + 8U] = depths[depth];
					changed[HEADER_BODY + 9U] = types[type];
					changed[HEADER_BODY + 12U] = (unsigned char)interlace;
					crc = (uint32_t)crc32(crc32(0L, NULL, 0), changed + HEADER_BODY - 4U, 17U);
					changed[HEADER_CRC] = (unsigned char)(crc >> 24);
					changed[HEADER_CRC + 1U] = (unsigned char)(crc >> 16);
					changed[HEADER_CRC + 2U] = (unsigned char)(crc >> 8);
					changed[HEADER_CRC + 3U] = (unsigned char)crc;
					(void)read_part(changed, size, PNG_IMAGE_FLAG_PARTIAL, pixels, sizeof(pixels), &warned);
					(void)read_part(changed, size / 5U, PNG_IMAGE_FLAG_PARTIAL, pixels, sizeof(pixels), &warned);
				}
			}
		}
	}
	free(changed);
}

int
main(void)
{
	png_image image;
	unsigned char *file;
	png_alloc_size_t size;
	size_t index;
	int ok;

	/* A picture that does not compress, so that its rows are spread over the file. */
	for (index = 0; index < sizeof(picture); index++)
		picture[index] = (unsigned char)(next_random() >> 24);
	memset(&image, 0, sizeof(image));
	image.version = PNG_IMAGE_VERSION;
	image.width = WIDTH;
	image.height = HEIGHT;
	image.format = PNG_FORMAT_RGBA;
	size = 0;
	ok = png_image_write_to_memory(&image, NULL, &size, 0, picture, 0, NULL);
	file = malloc(size);
	if (!ok || file == NULL || !png_image_write_to_memory(&image, file, &size, 0, picture, 0, NULL)) {
		printf("FAIL (the file)\n");
		return 1;
	}

	/* The damages. */
	cuts(file, size);
	changes(file, size);
	headers(file, size);
	free(file);
	if (failures != 0U) {
		printf("FAIL (%u)\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}
