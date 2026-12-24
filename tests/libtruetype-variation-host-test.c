/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The driver of tests/libtruetype-variation-host-test.sh: libtruetype's
 * variable fonts.  The script builds the fonts and holds every expected
 * value; this prints what the library gives.
 *
 *   t --glyphs FONT [TAG=VALUE...]   the axes set in order, then every glyph
 *   t --axis FONT TAG                what truetype_find_axis() answers
 *   t --set FONT TAG VALUE           what truetype_set_axis() answers
 *   t --contract FONT [TAG=VALUE...] the counts and ENOSPC of truetype_glyph_outline()
 *   t --cut FONT TAG [TAG=VALUE...]  the last table of the file (TAG) cut at every length
 *   t --fuzz FONT TAG SEEDS [TAG=VALUE...]
 *                                    bytes of the table TAG changed, SEEDS times
 */

#include <truetype/truetype.h>

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most points and contours a run is given when it should hold any glyph. */
#define ROOM		70000U

/* The largest bitmap a glyph is drawn into. */
#define BITMAP_ROOM	(1U << 22)

/* How many glyphs of a font the drivers walk. */
#define GLYPHS_MAX	64U

static struct truetype_outline_point room_points[ROOM];
static unsigned room_ends[ROOM];
static unsigned char room_bitmap[BITMAP_ROOM];

static unsigned char *load(const char *path, size_t *size);
static uint32_t tag_of(const char *text);
static int apply(struct truetype_face *face, int argc, char **argv, int from, int print);
static int read_glyph(const struct truetype_face *face, unsigned glyph, struct truetype_glyph_outline *outline);
static unsigned glyph_total(const struct truetype_face *face);
static void read_all(const unsigned char *data, size_t size, int argc, char **argv, int from);
static int run_glyphs(const char *path, int argc, char **argv);
static int run_contract(const char *path, int argc, char **argv);
static int run_cut(const char *path, const char *table, int argc, char **argv);
static int run_fuzz(const char *path, const char *table, unsigned seeds, int argc, char **argv);
static const unsigned char *find_entry(const unsigned char *data, size_t size, uint32_t tag, uint32_t *offset, uint32_t *length);
static uint32_t read_u32(const unsigned char *bytes);

int
main(
	int argc,
	char **argv)
{
	struct truetype_face *face;
	struct truetype_axis axis;
	unsigned char *data;
	size_t size;
	int error;

	if (argc >= 3 && strcmp(argv[1], "--glyphs") == 0)
		return run_glyphs(argv[2], argc, argv);
	if (argc >= 3 && strcmp(argv[1], "--contract") == 0)
		return run_contract(argv[2], argc, argv);
	if (argc >= 4 && strcmp(argv[1], "--cut") == 0)
		return run_cut(argv[2], argv[3], argc, argv);
	if (argc >= 5 && strcmp(argv[1], "--fuzz") == 0)
		return run_fuzz(argv[2], argv[3], (unsigned)strtoul(argv[4], NULL, 10), argc, argv);

	if (argc >= 4 && strcmp(argv[1], "--axis") == 0) {
		data = load(argv[2], &size);
		error = truetype_open(data, size, 0, &face);
		if (error != 0) {
			printf("open %d\n", error);
			free(data);
			return 0;
		}
		memset(&axis, 0, sizeof(axis));
		error = truetype_find_axis(face, tag_of(argv[3]), &axis);
		printf("axis %d %.4f %.4f %.4f\n", error, axis.minimum, axis.normal, axis.maximum);
		truetype_close(face);
		free(data);
		return 0;
	}

	if (argc >= 5 && strcmp(argv[1], "--set") == 0) {
		data = load(argv[2], &size);
		error = truetype_open(data, size, 0, &face);
		if (error != 0) {
			printf("open %d\n", error);
			free(data);
			return 0;
		}
		error = truetype_set_axis(face, tag_of(argv[3]), (float)strtod(argv[4], NULL));
		printf("set %d\n", error);
		truetype_close(face);
		free(data);
		return 0;
	}

	fprintf(stderr, "usage\n");
	return 2;
}

/* Reads a whole file into a block of exactly its size, so a read past it is caught. */
static unsigned char *
load(
	const char *path,
	size_t *size)
{
	FILE *file;
	unsigned char *data;
	long length;

	file = fopen(path, "rb");
	if (file == NULL) {
		perror(path);
		exit(2);
	}
	fseek(file, 0, SEEK_END);
	length = ftell(file);
	rewind(file);
	data = malloc(length == 0 ? 1 : (size_t)length);
	if (data == NULL || fread(data, 1, (size_t)length, file) != (size_t)length)
		exit(2);
	fclose(file);
	*size = (size_t)length;
	return data;
}

/* A tag from its four letters. */
static uint32_t
tag_of(
	const char *text)
{
	uint32_t tag;
	unsigned index;

	tag = 0;
	for (index = 0; index < 4U && text[index] != '\0' && text[index] != '='; index++)
		tag = (tag << 8) | (unsigned char)text[index];
	return tag;
}

/* Sets each TAG=VALUE argument from the one numbered from, in order. */
static int
apply(
	struct truetype_face *face,
	int argc,
	char **argv,
	int from,
	int print)
{
	const char *equals;
	int index;
	int error;
	int last;

	last = 0;
	for (index = from; index < argc; index++) {
		equals = strchr(argv[index], '=');
		if (equals == NULL)
			continue;
		error = truetype_set_axis(face, tag_of(argv[index]), (float)strtod(equals + 1, NULL));
		if (print)
			printf("set %s %d\n", argv[index], error);
		if (error != 0)
			last = error;
	}
	return last;
}

/* Reads a glyph into the large arrays. */
static int
read_glyph(
	const struct truetype_face *face,
	unsigned glyph,
	struct truetype_glyph_outline *outline)
{
	memset(outline, 0, sizeof(*outline));
	outline->points = room_points;
	outline->point_capacity = ROOM;
	outline->contour_ends = room_ends;
	outline->contour_capacity = ROOM;
	return truetype_glyph_outline(face, glyph, outline);
}

/* Counts the glyphs: advances exist below maxp's count only. */
static unsigned
glyph_total(
	const struct truetype_face *face)
{
	int advance;
	unsigned glyph;
	int error;

	for (glyph = 0; glyph < GLYPHS_MAX; glyph++) {
		error = truetype_glyph_design_advance(face, glyph, &advance);
		if (error != 0)
			return glyph;
	}
	return glyph;
}

/* Prints every glyph's points, advances and pixel box. */
static int
run_glyphs(
	const char *path,
	int argc,
	char **argv)
{
	struct truetype_face *face;
	struct truetype_glyph_outline outline;
	struct truetype_glyph metrics;
	unsigned char *data;
	size_t size;
	unsigned glyph;
	unsigned point;
	unsigned contour;
	unsigned total;
	int advance;
	int error;

	data = load(path, &size);
	error = truetype_open(data, size, 0, &face);
	printf("open %d\n", error);
	if (error != 0) {
		free(data);
		return 0;
	}
	(void)apply(face, argc, argv, 3, 1);
	(void)truetype_set_pixel_size(face, 1000);
	total = glyph_total(face);
	printf("glyphs %u\n", total);
	for (glyph = 0; glyph < total; glyph++) {
		error = read_glyph(face, glyph, &outline);
		advance = -1;
		(void)truetype_glyph_design_advance(face, glyph, &advance);
		printf("glyph %u %d %u %u %d %d %d %d %d\n", glyph, error, outline.point_count, outline.contour_count,
			advance, outline.x_min, outline.y_min, outline.x_max, outline.y_max);
		if (error == 0) {
			contour = 0;
			for (point = 0; point < outline.point_count; point++) {
				printf("p %.6f %.6f %u\n", room_points[point].x, room_points[point].y, room_points[point].on_curve);
				if (contour < outline.contour_count && room_ends[contour] == point) {
					printf("end\n");
					contour++;
				}
			}
		}
		memset(&metrics, 0, sizeof(metrics));
		error = truetype_glyph_metrics(face, glyph, &metrics);
		printf("pixel %u %d %d %u %u %d %d\n", glyph, error, metrics.advance, metrics.width, metrics.height,
			metrics.left, metrics.top);
		if (error == 0 && metrics.width != 0 && (size_t)metrics.width * metrics.height <= BITMAP_ROOM) {
			memset(room_bitmap, 0, (size_t)metrics.width * metrics.height);
			error = truetype_render_glyph(face, glyph, &metrics, room_bitmap, metrics.width, (size_t)metrics.width * metrics.height);
			printf("render %u %d\n", glyph, error);
		}
	}
	truetype_close(face);
	free(data);
	return 0;
}

/* For each glyph: arrays of none and of exactly the counts answer with the same counts and write nothing outside. */
static int
run_contract(
	const char *path,
	int argc,
	char **argv)
{
	struct truetype_face *face;
	struct truetype_glyph_outline big;
	struct truetype_glyph_outline small;
	struct truetype_outline_point *points;
	unsigned *ends;
	unsigned char *data;
	size_t size;
	unsigned glyph;
	unsigned total;
	unsigned bad;
	int error;
	int got;

	data = load(path, &size);
	error = truetype_open(data, size, 0, &face);
	if (error != 0) {
		printf("contract: open %d\n", error);
		free(data);
		return 1;
	}
	(void)apply(face, argc, argv, 3, 0);
	bad = 0;
	total = glyph_total(face);
	for (glyph = 0; glyph < total; glyph++) {
		got = read_glyph(face, glyph, &big);
		if (got != 0 || big.point_count == 0)
			continue;

		/* No room at all. */
		memset(&small, 0, sizeof(small));
		error = truetype_glyph_outline(face, glyph, &small);
		if (error != ENOSPC || small.point_count != big.point_count || small.contour_count != big.contour_count)
			bad++;

		/* Exactly the room needed. */
		points = malloc(big.point_count * sizeof(*points));
		ends = malloc(big.contour_count * sizeof(*ends));
		if (points == NULL || ends == NULL)
			exit(2);
		memset(&small, 0, sizeof(small));
		small.points = points;
		small.point_capacity = big.point_count;
		small.contour_ends = ends;
		small.contour_capacity = big.contour_count;
		error = truetype_glyph_outline(face, glyph, &small);
		if (error != 0 || memcmp(points, room_points, big.point_count * sizeof(*points)) != 0)
			bad++;

		/* One point too few. */
		memset(&small, 0, sizeof(small));
		small.points = points;
		small.point_capacity = big.point_count - 1U;
		small.contour_ends = ends;
		small.contour_capacity = big.contour_count;
		error = truetype_glyph_outline(face, glyph, &small);
		if (error != ENOSPC || small.point_count != big.point_count)
			bad++;
		free(points);
		free(ends);
	}
	truetype_close(face);
	free(data);
	printf("contract: %u glyphs, %u bad\n", total, bad);
	return bad != 0;
}

/* Opens a font, sets its axes and reads each glyph's outline, advance, box and bitmap; answers are not checked. */
static void
read_all(
	const unsigned char *data,
	size_t size,
	int argc,
	char **argv,
	int from)
{
	struct truetype_face *face;
	struct truetype_glyph_outline outline;
	struct truetype_glyph metrics;
	unsigned glyph;
	int advance;
	int error;

	error = truetype_open(data, size, 0, &face);
	if (error != 0)
		return;
	(void)apply(face, argc, argv, from, 0);
	(void)truetype_set_pixel_size(face, 24);
	for (glyph = 0; glyph < 16U; glyph++) {
		(void)read_glyph(face, glyph, &outline);
		(void)truetype_glyph_design_advance(face, glyph, &advance);
		error = truetype_glyph_metrics(face, glyph, &metrics);
		if (error != 0 || (size_t)metrics.width * metrics.height > BITMAP_ROOM || metrics.width == 0)
			continue;
		memset(room_bitmap, 0, (size_t)metrics.width * metrics.height);
		(void)truetype_render_glyph(face, glyph, &metrics, room_bitmap, metrics.width, (size_t)metrics.width * metrics.height);
	}
	truetype_close(face);
}

static uint32_t
read_u32(
	const unsigned char *bytes)
{
	return ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) | ((uint32_t)bytes[2] << 8) | bytes[3];
}

/* Finds the directory entry of a table. */
static const unsigned char *
find_entry(
	const unsigned char *data,
	size_t size,
	uint32_t tag,
	uint32_t *offset,
	uint32_t *length)
{
	unsigned count;
	unsigned index;
	const unsigned char *entry;

	if (size < 12U)
		return NULL;
	count = (unsigned)((data[4] << 8) | data[5]);
	for (index = 0; index < count; index++) {
		entry = data + 12U + index * 16U;
		if (read_u32(entry) != tag)
			continue;
		*offset = read_u32(entry + 8);
		*length = read_u32(entry + 12);
		return entry;
	}
	return NULL;
}

/* The file's last table, cut to every length from none to whole. */
static int
run_cut(
	const char *path,
	const char *table,
	int argc,
	char **argv)
{
	unsigned char *data;
	unsigned char *copy;
	const unsigned char *entry;
	size_t size;
	size_t entry_at;
	uint32_t offset;
	uint32_t length;
	uint32_t cut;
	uint32_t step;

	data = load(path, &size);
	entry = find_entry(data, size, tag_of(table), &offset, &length);
	if (entry == NULL || offset + length != size) {
		printf("cut: %s is not at the end\n", table);
		free(data);
		return 1;
	}
	entry_at = (size_t)(entry - data);
	step = 1U;
	if (length > 4096U)
		step = 7U;
	for (cut = 0; cut <= length; cut += step) {
		copy = malloc(offset + cut == 0 ? 1U : offset + cut);
		if (copy == NULL)
			exit(2);
		memcpy(copy, data, offset + cut);
		copy[entry_at + 12U] = (unsigned char)(cut >> 24);
		copy[entry_at + 13U] = (unsigned char)(cut >> 16);
		copy[entry_at + 14U] = (unsigned char)(cut >> 8);
		copy[entry_at + 15U] = (unsigned char)cut;
		read_all(copy, offset + cut, argc, argv, 4);
		free(copy);
	}
	free(data);
	printf("cut: %s %u lengths PASS\n", table, length / step + 1U);
	return 0;
}

/* Bytes of one table changed at random, many times over. */
static int
run_fuzz(
	const char *path,
	const char *table,
	unsigned seeds,
	int argc,
	char **argv)
{
	unsigned char *data;
	unsigned char *copy;
	size_t size;
	uint32_t offset;
	uint32_t length;
	uint64_t state;
	unsigned seed;
	unsigned change;
	unsigned changes;
	uint32_t at;

	data = load(path, &size);
	if (find_entry(data, size, tag_of(table), &offset, &length) == NULL || length == 0) {
		printf("fuzz: no %s\n", table);
		free(data);
		return 1;
	}
	for (seed = 0; seed < seeds; seed++) {
		state = seed * 0x9e3779b97f4a7c15ULL + 1U;
		copy = malloc(size);
		if (copy == NULL)
			exit(2);
		memcpy(copy, data, size);
		state ^= state << 13;
		state ^= state >> 7;
		state ^= state << 17;
		changes = 1U + (unsigned)(state % 8U);
		for (change = 0; change < changes; change++) {
			state ^= state << 13;
			state ^= state >> 7;
			state ^= state << 17;
			at = offset + (uint32_t)(state % length);
			state ^= state << 13;
			state ^= state >> 7;
			state ^= state << 17;
			if ((state & 3U) == 0) {
				copy[at] = 0xffU;
			} else {
				copy[at] = (unsigned char)(state >> 8);
			}
		}
		read_all(copy, size, argc, argv, 5);
		free(copy);
	}
	free(data);
	printf("fuzz: %s %u seeds PASS\n", table, seeds);
	return 0;
}
