/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Draws pairs of bold glyphs that fill the same places with contours that turn
 * in different ways, and checks that they look the same.  The font is made by
 * the script beside this file: glyphs 1 and 2 are the first pair, 3 and 4 the
 * second, and so on.
 */

#include <truetype/truetype.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The font file is small; this is far more than it needs. */
#define FONT_BYTES_MAX	65536U

/* The widest and the tallest glyph a test draws, in pixels. */
#define GLYPH_SIDE_MAX	256U

/* How many pairs of glyphs the font has. */
#define PAIR_COUNT	4U

static int draw(struct truetype_face *face, unsigned glyph, struct truetype_glyph *metrics, uint8_t *bitmap, unsigned long *ink);
static int compare(struct truetype_face *face, unsigned pixels, unsigned glyph);

int
main(
	int argc,
	char **argv)
{
	static const unsigned sizes[] = { 16U, 48U, 200U };
	static uint8_t data[FONT_BYTES_MAX];
	struct truetype_face *face;
	FILE *file;
	size_t size;
	unsigned step;
	unsigned pair;
	int error;
	int failed;

	/* Reads the font. */
	if (argc != 2)
		return 2;
	file = fopen(argv[1], "rb");
	if (file == NULL)
		return 2;
	size = fread(data, 1, sizeof(data), file);
	fclose(file);
	error = truetype_open(data, size, 0, &face);
	if (error != 0) {
		printf("FAIL open error %d\n", error);
		return 1;
	}

	/* Compares each pair at each size. */
	failed = 0;
	for (step = 0; step < sizeof(sizes) / sizeof(sizes[0]); step++) {
		for (pair = 0; pair < PAIR_COUNT; pair++)
			failed |= compare(face, sizes[step], pair * 2U + 1U);
	}

	/* Reports 0 when every pair looked the same. */
	truetype_close(face);
	return failed;
}

/* Compares a bold glyph with the next one, and its ink with that of the regular glyph; returns 0 when all is as expected. */
static int
compare(
	struct truetype_face *face,
	unsigned pixels,
	unsigned glyph)
{
	static uint8_t bitmaps[2][GLYPH_SIDE_MAX * GLYPH_SIDE_MAX];
	struct truetype_glyph metrics[2];
	unsigned long ink[2];
	unsigned long regular;
	size_t index;
	int difference;
	int same;
	int error;

	/* The ink of the regular glyph. */
	error = truetype_set_pixel_size(face, pixels);
	if (error == 0)
		error = truetype_set_bold(face, 0);
	if (error == 0)
		error = draw(face, glyph, &metrics[0], bitmaps[0], &regular);

	/* The two bold glyphs. */
	if (error == 0)
		error = truetype_set_bold(face, 1);
	if (error == 0)
		error = draw(face, glyph, &metrics[0], bitmaps[0], &ink[0]);
	if (error == 0)
		error = draw(face, glyph + 1U, &metrics[1], bitmaps[1], &ink[1]);
	if (error != 0) {
		printf("FAIL glyph %u at %u: error %d\n", glyph, pixels, error);
		return 1;
	}

	/* They have one box, and no pixel differs by more than a rounding. */
	same = 0;
	if (metrics[0].width == metrics[1].width && metrics[0].height == metrics[1].height &&
	    metrics[0].left == metrics[1].left && metrics[0].top == metrics[1].top)
		same = 1;
	for (index = 0; same && index < (size_t)metrics[0].width * metrics[0].height; index++) {
		difference = (int)bitmaps[0][index] - (int)bitmaps[1][index];
		if (difference < -1 || difference > 1)
			same = 0;
	}

	/* The bold glyph has more ink than the regular one. */
	if (!same || ink[0] <= regular) {
		printf("FAIL glyph %u at %u: ink %lu, bold %lu and %lu\n", glyph, pixels, regular, ink[0], ink[1]);
		return 1;
	}

	/* Succeeded: the pair looks the same. */
	printf("ok   glyph %u at %u: ink %lu, bold %lu and %lu\n", glyph, pixels, regular, ink[0], ink[1]);
	return 0;
}

/* Draws a glyph and adds up its ink, in whole pixels; returns 0 or an error. */
static int
draw(
	struct truetype_face *face,
	unsigned glyph,
	struct truetype_glyph *metrics,
	uint8_t *bitmap,
	unsigned long *ink)
{
	size_t index;
	int error;

	/* Draws it into the bytes of its box. */
	error = truetype_glyph_metrics(face, glyph, metrics);
	if (error != 0)
		return error;
	memset(bitmap, 0, GLYPH_SIDE_MAX * GLYPH_SIDE_MAX);
	error = truetype_render_glyph(face, glyph, metrics, bitmap, metrics->width, GLYPH_SIDE_MAX * GLYPH_SIDE_MAX);
	if (error != 0)
		return error;

	/* Adds up the coverage of its pixels. */
	*ink = 0;
	for (index = 0; index < (size_t)metrics->width * metrics->height; index++)
		*ink += bitmap[index];
	*ink /= 255U;

	/* Succeeded: the glyph is drawn. */
	return 0;
}
