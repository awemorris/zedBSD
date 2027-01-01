/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks where libtruetype draws the marks of a font that leaves them to its
 * layout tables (design.c): an Oriya mark drawn after a consonant stands over
 * that consonant, both in the pixels and in the outline, and the two agree.  A
 * document's own copy of the font, and a font that has its marks in place, are
 * drawn as they are.  test ORIYA.ttf BENGALI.ttf
 */

#include <truetype/truetype.h>

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

/* The size the pixels are looked at in. */
#define SIZE	100U

/* The most points and contours of a glyph here. */
#define POINTS	512U
#define CONTOURS	32U

/* The marks that are drawn moved back. */
static const uint32_t marks[] = {
	0x0b01U, 0x0b3cU, 0x0b3fU, 0x0b41U, 0x0b42U, 0x0b43U, 0x0b44U, 0x0b4dU, 0x0b56U, 0x0b62U, 0x0b63U
};

static int failures;

#define CHECK(condition, what) \
	do { \
		if (!(condition)) { \
			printf("FAIL line %d, U+%04X: %s\n", __LINE__, (unsigned)(what), #condition); \
			failures++; \
		} \
	} while (0)

/* Reads a whole file, or ends the test. */
static void *
read_file(
	const char *path,
	size_t *size)
{
	FILE *file;
	void *data;
	long end;

	file = fopen(path, "rb");
	if (file == NULL || fseek(file, 0, SEEK_END) != 0)
		exit(1);
	end = ftell(file);
	rewind(file);
	data = malloc((size_t)end);
	if (data == NULL || fread(data, 1, (size_t)end, file) != (size_t)end)
		exit(1);
	fclose(file);
	*size = (size_t)end;
	return data;
}

/* Gives the outline of a character's glyph: its box over its points, and the box it says it has. */
static void
outline_of(
	struct truetype_face *face,
	uint32_t code_point,
	struct truetype_glyph_outline *outline,
	float *left,
	float *right)
{
	static struct truetype_outline_point points[POINTS];
	static unsigned ends[CONTOURS];
	unsigned index;
	int error;

	outline->points = points;
	outline->point_capacity = POINTS;
	outline->contour_ends = ends;
	outline->contour_capacity = CONTOURS;
	error = truetype_glyph_outline(face, truetype_glyph_index(face, code_point), outline);
	CHECK(error == 0 && outline->point_count > 0U, code_point);
	*left = points[0].x;
	*right = points[0].x;
	for (index = 1; index < outline->point_count; index++) {
		*left = fminf(*left, points[index].x);
		*right = fmaxf(*right, points[index].x);
	}
}

int
main(
	int argc,
	char **argv)
{
	struct truetype_glyph_outline outline;
	struct truetype_face *face;
	struct truetype_face *embedded;
	struct truetype_glyph glyph;
	void *data;
	size_t size;
	size_t index;
	unsigned number;
	float left;
	float right;
	float moved;
	float unused;
	int advance;

	if (argc != 3)
		return 1;
	data = read_file(argv[1], &size);
	if (truetype_open(data, size, 0, &face) != 0 || truetype_open_embedded(data, size, &embedded) != 0)
		return 1;
	(void)truetype_set_pixel_size(face, SIZE);

	/* The consonant a mark stands over ends where the mark's origin is, its advance left of it. */
	(void)truetype_glyph_design_advance(face, truetype_glyph_index(face, 0x0b15U), &advance);
	for (index = 0; index < sizeof(marks) / sizeof(marks[0]); index++) {
		/* Its middle is over the consonant, and none of it is over the next character but for a little. */
		outline_of(face, marks[index], &outline, &left, &right);
		CHECK((left + right) / 2.0f < 0.0f, marks[index]);
		CHECK((left + right) / 2.0f > (float)-advance, marks[index]);
		CHECK(right < 150.0f, marks[index]);
		CHECK(outline.advance == 0, marks[index]);
		CHECK(outline.left_side_bearing == outline.x_min, marks[index]);
		CHECK(fabsf((float)outline.x_min - left) <= 1.0f && fabsf((float)outline.x_max - right) <= 1.0f, marks[index]);

		/* The pixels are where the outline is. */
		number = truetype_glyph_index(face, marks[index]);
		CHECK(truetype_glyph_metrics(face, number, &glyph) == 0, marks[index]);
		CHECK(fabsf((float)glyph.left - left * (float)SIZE / 1000.0f) <= 1.0f, marks[index]);

		/* The document's own copy is as published: right of the origin. */
		moved = left;
		outline_of(embedded, marks[index], &outline, &left, &unused);
		CHECK(left >= 0.0f && moved < left, marks[index]);
	}

	/* A consonant and a sign with an advance stay. */
	outline_of(face, 0x0b15U, &outline, &left, &right);
	CHECK(left >= 0.0f, 0x0b15U);
	outline_of(face, 0x0b47U, &outline, &left, &right);
	CHECK(left >= 0.0f, 0x0b47U);
	truetype_close(face);
	truetype_close(embedded);
	free(data);

	/* The Bengali marks, drawn left of their origins, are as their font has them. */
	data = read_file(argv[2], &size);
	if (truetype_open(data, size, 0, &face) != 0 || truetype_open_embedded(data, size, &embedded) != 0)
		return 1;
	outline_of(face, 0x09c1U, &outline, &left, &right);
	outline_of(embedded, 0x09c1U, &outline, &moved, &unused);
	CHECK(left == moved && left < 0.0f, 0x09c1U);
	truetype_close(face);
	truetype_close(embedded);
	free(data);
	return failures != 0;
}
