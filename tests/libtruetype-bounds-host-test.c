/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reads damaged or unusual glyph data with libtruetype: a simple glyph of no
 * contours, and a colour bitmap index too short for its own list.  The fonts
 * are made by the script beside this file, and each is read from memory of
 * exactly its size, so that a read past the end is caught.
 */

#include <truetype/truetype.h>

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int empty_glyph(struct truetype_face *face);
static int short_color_index(struct truetype_face *face);

/*
 * A glyph whose header says it has no contours draws nothing: an empty box, in
 * pixels and in design units.
 */
static int
empty_glyph(
	struct truetype_face *face)
{
	struct truetype_glyph metrics;
	struct truetype_glyph_outline outline;
	struct truetype_outline_point points[16];
	unsigned ends[4];
	int error;

	error = truetype_glyph_metrics(face, 1, &metrics);
	if (error != 0 || metrics.width != 0U || metrics.height != 0U) {
		printf("FAIL no contours: metrics error %d, box %ux%u\n", error, metrics.width, metrics.height);
		return 1;
	}
	memset(&outline, 0, sizeof(outline));
	outline.points = points;
	outline.point_capacity = 16;
	outline.contour_ends = ends;
	outline.contour_capacity = 4;
	error = truetype_glyph_outline(face, 1, &outline);
	if (error != 0 || outline.point_count != 0U) {
		printf("FAIL no contours: outline error %d, %u points\n", error, outline.point_count);
		return 1;
	}
	printf("ok   a glyph of no contours is empty\n");
	return 0;
}

/*
 * An index of format 4 whose list does not fit in the table is refused.
 */
static int
short_color_index(
	struct truetype_face *face)
{
	struct truetype_color_glyph glyph;
	int error;

	error = truetype_color_glyph(face, 1, &glyph);
	if (error != EINVAL) {
		printf("FAIL short colour index: error %d, expected EINVAL\n", error);
		return 1;
	}
	printf("ok   a colour index too short for its list is refused\n");
	return 0;
}

int
main(
	int argc,
	char **argv)
{
	struct truetype_face *face;
	uint8_t *data;
	FILE *file;
	long size;
	size_t got;
	int error, failed;

	if (argc != 3)
		return 2;
	file = fopen(argv[2], "rb");
	if (file == NULL)
		return 2;
	error = fseek(file, 0, SEEK_END);
	if (error != 0)
		return 2;
	size = ftell(file);
	if (size <= 0)
		return 2;
	rewind(file);
	data = malloc((size_t)size);
	if (data == NULL)
		return 2;
	got = fread(data, 1, (size_t)size, file);
	fclose(file);
	if (got != (size_t)size)
		return 2;
	error = truetype_open(data, (size_t)size, 0, &face);
	if (error != 0) {
		printf("FAIL open error %d\n", error);
		return 1;
	}
	if (strcmp(argv[1], "contours") == 0) {
		failed = empty_glyph(face);
	} else {
		failed = short_color_index(face);
	}
	truetype_close(face);
	free(data);
	return failed;
}
