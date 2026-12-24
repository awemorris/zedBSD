/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Draws glyphs wider than their em with libtruetype, up to the widest box it
 * draws and just past it.  The font is made by the script beside this file: its
 * em is 1024 units, and glyphs 1, 2 and 3 are rectangles 1024 units tall and
 * 5120, 2048 and 2049 units wide, so that every expected pixel size is exact.
 */

#include <truetype/truetype.h>

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

/* The font file is small; this is far more than it needs. */
#define FONT_BYTES_MAX	65536U

static int draw(struct truetype_face *face, unsigned pixels, unsigned glyph,
		int expected, unsigned width, unsigned height);

/*
 * Draws one glyph into a bitmap of exactly its box and checks the box and that
 * every pixel is covered; returns 0 when all is as expected.  A width of zero
 * checks neither, only that the glyph draws.
 */
static int
draw(
	struct truetype_face *face,
	unsigned pixels,
	unsigned glyph,
	int expected,
	unsigned width,
	unsigned height)
{
	struct truetype_glyph metrics;
	uint8_t *bitmap;
	size_t index, size;
	int error;

	error = truetype_set_pixel_size(face, pixels);
	if (error != 0) {
		printf("FAIL glyph %u at %u: size error %d\n", glyph, pixels, error);
		return 1;
	}
	error = truetype_glyph_metrics(face, glyph, &metrics);
	if (error != expected) {
		printf("FAIL glyph %u at %u: metrics error %d, expected %d\n", glyph, pixels, error, expected);
		return 1;
	}

	/* A glyph refused for its size is not drawn. */
	if (expected != 0)
		return 0;

	/* The box of a rectangle is its size in pixels. */
	if (width != 0U && (metrics.width != width || metrics.height != height)) {
		printf("FAIL glyph %u at %u: box %ux%u, expected %ux%u\n",
		       glyph, pixels, metrics.width, metrics.height, width, height);
		return 1;
	}
	size = (size_t)metrics.width * metrics.height;
	bitmap = malloc(size);
	if (bitmap == NULL) {
		printf("FAIL out of memory\n");
		return 1;
	}
	error = truetype_render_glyph(face, glyph, &metrics, bitmap, metrics.width, size);
	if (error != 0) {
		printf("FAIL glyph %u at %u: render error %d\n", glyph, pixels, error);
		free(bitmap);
		return 1;
	}

	/* The rectangle fills its whole box. */
	for (index = 0; width != 0U && index < size; index++) {
		if (bitmap[index] != 255U) {
			printf("FAIL glyph %u at %u: pixel %zu is %u\n", glyph, pixels, index, bitmap[index]);
			free(bitmap);
			return 1;
		}
	}
	free(bitmap);
	printf("ok   glyph %u at %u: %ux%u\n", glyph, pixels, metrics.width, metrics.height);
	return 0;
}

int
main(
	int argc,
	char **argv)
{
	static uint8_t data[FONT_BYTES_MAX];
	struct truetype_face *face;
	FILE *file;
	size_t size;
	int error, failed;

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

	/* 5120 units at 400 pixels are 2000 pixels; 2048 units at 1024 pixels are the widest box. */
	failed = draw(face, 400, 1, 0, 2000, 400);
	failed |= draw(face, 1024, 2, 0, 2048, 1024);
	failed |= draw(face, 1024, 3, ENOTSUP, 0, 0);

	/* A bold glyph wider than its em draws too. */
	error = truetype_set_bold(face, 1);
	if (error != 0)
		failed = 1;
	failed |= draw(face, 400, 1, 0, 0, 0);

	truetype_close(face);
	return failed;
}
