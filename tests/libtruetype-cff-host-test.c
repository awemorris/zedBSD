/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The driver of tests/libtruetype-cff-host-test.sh: libtruetype's CFF
 * outlines, and the web font files that carry them.  The script builds the
 * fonts and holds every expected value; this prints what the library gives.
 *
 *   t --glyphs FONT           every glyph's result and points
 *   t --contract FONT         the counts and ENOSPC of truetype_glyph_outline()
 *   t --bold FONT             bold glyphs grow and never shrink
 *   t --expect FONT [GLYPH]   what opening (and reading GLYPH) answers
 *   t --many FONT...          open each and read every glyph
 *   t --cut FONT              the CFF table cut at every length
 *   t --fuzz FONT SEEDS       bytes of the font changed, SEEDS times
 *   t --file FILE             text_font_file() then truetype_open()
 */

#include "text/text.h"

#include <truetype/truetype.h>

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most points and contours a run is given when it should hold any glyph. */
#define ROOM		65536U

/* The largest bitmap a glyph is drawn into. */
#define BITMAP_ROOM	(1U << 22)

static struct truetype_outline_point room_points[ROOM];
static unsigned room_ends[ROOM];
static unsigned char room_bitmap[BITMAP_ROOM];

static unsigned char *load(const char *path, size_t *size);
static int read_glyph(struct truetype_face *face, unsigned glyph, struct truetype_glyph_outline *outline);
static unsigned glyph_total(struct truetype_face *face);
static void read_all(const unsigned char *data, size_t size, int draw);
static int run_glyphs(const char *path);
static int run_contract(const char *path);
static int run_bold(const char *path);
static int run_expect(const char *path, const char *glyph);
static int run_cut(const char *path);
static int run_fuzz(const char *path, unsigned seeds);
static int run_file(const char *path);
static uint32_t read_u32(const unsigned char *bytes);

int
main(
	int argc,
	char **argv)
{
	size_t size;
	unsigned char *data;
	int index;
	const char *glyph;

	if (argc >= 3 && strcmp(argv[1], "--glyphs") == 0)
		return run_glyphs(argv[2]);
	if (argc >= 3 && strcmp(argv[1], "--contract") == 0)
		return run_contract(argv[2]);
	if (argc >= 3 && strcmp(argv[1], "--bold") == 0)
		return run_bold(argv[2]);
	if (argc >= 3 && strcmp(argv[1], "--expect") == 0) {
		glyph = NULL;
		if (argc >= 4)
			glyph = argv[3];
		return run_expect(argv[2], glyph);
	}
	if (argc >= 3 && strcmp(argv[1], "--many") == 0) {
		for (index = 2; index < argc; index++) {
			data = load(argv[index], &size);
			read_all(data, size, 1);
			free(data);
		}
		printf("many: %d files PASS\n", argc - 2);
		return 0;
	}
	if (argc >= 3 && strcmp(argv[1], "--cut") == 0)
		return run_cut(argv[2]);
	if (argc >= 4 && strcmp(argv[1], "--fuzz") == 0)
		return run_fuzz(argv[2], (unsigned)strtoul(argv[3], NULL, 10));
	if (argc >= 3 && strcmp(argv[1], "--file") == 0)
		return run_file(argv[2]);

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

/* Reads a glyph into the large arrays. */
static int
read_glyph(
	struct truetype_face *face,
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

/* Counts the glyphs: the advance exists for every glyph below maxp's count, so it is found by reading. */
static unsigned
glyph_total(
	struct truetype_face *face)
{
	struct truetype_glyph_outline outline;
	unsigned glyph;
	int error;
	unsigned refused;

	refused = 0;
	for (glyph = 0; glyph < 70000U; glyph++) {
		error = read_glyph(face, glyph, &outline);
		if (error == EINVAL) {
			refused++;
			if (refused > 8U)
				return glyph + 1U - refused;
		} else {
			refused = 0;
		}
	}
	return glyph - refused;
}

/* Opens a font and reads (and with draw, renders) each of its first glyphs; the answers are not checked. */
static void
read_all(
	const unsigned char *data,
	size_t size,
	int draw)
{
	struct truetype_face *face;
	struct truetype_glyph_outline outline;
	struct truetype_glyph metrics;
	unsigned glyph;
	int error;

	error = truetype_open(data, size, 0, &face);
	if (error != 0)
		return;
	for (glyph = 0; glyph < 64U; glyph++) {
		(void)read_glyph(face, glyph, &outline);
		if (!draw)
			continue;
		(void)truetype_set_pixel_size(face, 24);
		error = truetype_glyph_metrics(face, glyph, &metrics);
		if (error != 0 || (size_t)metrics.width * metrics.height > BITMAP_ROOM || metrics.width == 0)
			continue;
		memset(room_bitmap, 0, (size_t)metrics.width * metrics.height);
		(void)truetype_render_glyph(face, glyph, &metrics, room_bitmap, metrics.width, (size_t)metrics.width * metrics.height);
	}
	truetype_close(face);
}

/* Prints every glyph's result and points. */
static int
run_glyphs(
	const char *path)
{
	struct truetype_face *face;
	struct truetype_glyph_outline outline;
	unsigned char *data;
	size_t size;
	unsigned glyph;
	unsigned point;
	unsigned contour;
	unsigned total;
	int error;

	data = load(path, &size);
	error = truetype_open(data, size, 0, &face);
	printf("open %d\n", error);
	if (error != 0) {
		free(data);
		return 0;
	}
	total = glyph_total(face);
	printf("glyphs %u\n", total);
	for (glyph = 0; glyph < total; glyph++) {
		error = read_glyph(face, glyph, &outline);
		printf("glyph %u %d %u %u %d %d %d %d %d\n", glyph, error, outline.point_count, outline.contour_count,
			outline.x_min, outline.y_min, outline.x_max, outline.y_max, outline.advance);
		if (error != 0)
			continue;
		contour = 0;
		for (point = 0; point < outline.point_count; point++) {
			printf("p %.6f %.6f %u\n", room_points[point].x, room_points[point].y, room_points[point].on_curve);
			if (contour < outline.contour_count && room_ends[contour] == point) {
				printf("end\n");
				contour++;
			}
		}
	}
	truetype_close(face);
	free(data);
	return 0;
}

/* For each glyph: arrays of none, of exactly the counts and one short answer with the same counts and write nothing outside. */
static int
run_contract(
	const char *path)
{
	struct truetype_face *face;
	struct truetype_glyph_outline big;
	struct truetype_glyph_outline small;
	struct truetype_outline_point *points;
	struct truetype_outline_point *copy;
	unsigned *ends;
	unsigned *ends_copy;
	unsigned char *data;
	size_t size;
	unsigned glyph;
	unsigned total;
	unsigned bad;
	unsigned expected;
	int error;
	int got;

	data = load(path, &size);
	error = truetype_open(data, size, 0, &face);
	if (error != 0) {
		printf("contract: open %d FAIL\n", error);
		return 1;
	}
	total = glyph_total(face);
	bad = 0;
	for (glyph = 0; glyph < total; glyph++) {
		error = read_glyph(face, glyph, &big);
		if (error != 0)
			continue;
		copy = malloc(big.point_count * sizeof(*copy) + 1U);
		ends_copy = malloc(big.contour_count * sizeof(*ends_copy) + 1U);
		memcpy(copy, room_points, big.point_count * sizeof(*copy));
		memcpy(ends_copy, room_ends, big.contour_count * sizeof(*ends_copy));

		/* No room at all. */
		memset(&small, 0, sizeof(small));
		got = truetype_glyph_outline(face, glyph, &small);
		expected = 0;
		if (big.point_count > 0 || big.contour_count > 0)
			expected = ENOSPC;
		if (got != (int)expected || small.point_count != big.point_count || small.contour_count != big.contour_count) {
			printf("glyph %u no room: %d %u %u\n", glyph, got, small.point_count, small.contour_count);
			bad++;
		}

		/* Exactly the counts, each array its own block. */
		points = malloc(big.point_count * sizeof(*points) + (big.point_count == 0));
		ends = malloc(big.contour_count * sizeof(*ends) + (big.contour_count == 0));
		memset(&small, 0, sizeof(small));
		small.points = points;
		small.point_capacity = big.point_count;
		small.contour_ends = ends;
		small.contour_capacity = big.contour_count;
		got = truetype_glyph_outline(face, glyph, &small);
		if (got != 0 || small.point_count != big.point_count || small.contour_count != big.contour_count ||
		    memcmp(points, copy, big.point_count * sizeof(*points)) != 0 ||
		    memcmp(ends, ends_copy, big.contour_count * sizeof(*ends)) != 0) {
			printf("glyph %u exact room: %d\n", glyph, got);
			bad++;
		}
		free(points);
		free(ends);

		/* One point short, then one contour short. */
		if (big.point_count > 1U) {
			points = malloc((big.point_count - 1U) * sizeof(*points));
			memset(&small, 0, sizeof(small));
			small.points = points;
			small.point_capacity = big.point_count - 1U;
			small.contour_ends = room_ends;
			small.contour_capacity = ROOM;
			got = truetype_glyph_outline(face, glyph, &small);
			if (got != ENOSPC || small.point_count != big.point_count || small.contour_count != big.contour_count) {
				printf("glyph %u a point short: %d %u\n", glyph, got, small.point_count);
				bad++;
			}
			free(points);
		}
		if (big.contour_count > 1U) {
			ends = malloc((big.contour_count - 1U) * sizeof(*ends));
			memset(&small, 0, sizeof(small));
			small.points = room_points;
			small.point_capacity = ROOM;
			small.contour_ends = ends;
			small.contour_capacity = big.contour_count - 1U;
			got = truetype_glyph_outline(face, glyph, &small);
			if (got != ENOSPC || small.point_count != big.point_count || small.contour_count != big.contour_count) {
				printf("glyph %u a contour short: %d\n", glyph, got);
				bad++;
			}
			free(ends);
		}
		free(copy);
		free(ends_copy);
	}
	printf("contract: %u glyphs, %u bad %s\n", total, bad, bad == 0 ? "PASS" : "FAIL");
	truetype_close(face);
	free(data);
	return bad != 0;
}

/* Bold glyphs are no smaller than regular ones and hold more ink. */
static int
run_bold(
	const char *path)
{
	struct truetype_face *face;
	struct truetype_glyph thin;
	struct truetype_glyph thick;
	unsigned char *data;
	size_t size;
	unsigned long thin_ink;
	unsigned long thick_ink;
	size_t index;
	unsigned glyph;
	unsigned total;
	unsigned drawn;
	unsigned bad;
	int error;

	data = load(path, &size);
	error = truetype_open(data, size, 0, &face);
	if (error != 0) {
		printf("bold: open %d FAIL\n", error);
		return 1;
	}
	total = glyph_total(face);
	(void)truetype_set_pixel_size(face, 96);
	drawn = 0;
	bad = 0;
	for (glyph = 0; glyph < total; glyph++) {
		(void)truetype_set_bold(face, 0);
		error = truetype_glyph_metrics(face, glyph, &thin);
		if (error != 0 || thin.width == 0)
			continue;
		memset(room_bitmap, 0, (size_t)thin.width * thin.height);
		error = truetype_render_glyph(face, glyph, &thin, room_bitmap, thin.width, (size_t)thin.width * thin.height);
		if (error != 0)
			continue;
		thin_ink = 0;
		for (index = 0; index < (size_t)thin.width * thin.height; index++)
			thin_ink += room_bitmap[index];

		(void)truetype_set_bold(face, 1);
		error = truetype_glyph_metrics(face, glyph, &thick);
		if (error != 0 || thick.width == 0) {
			bad++;
			continue;
		}
		memset(room_bitmap, 0, (size_t)thick.width * thick.height);
		error = truetype_render_glyph(face, glyph, &thick, room_bitmap, thick.width, (size_t)thick.width * thick.height);
		thick_ink = 0;
		for (index = 0; index < (size_t)thick.width * thick.height; index++)
			thick_ink += room_bitmap[index];
		drawn++;
		if (error != 0 || thick.width < thin.width || thick.height < thin.height || thick_ink <= thin_ink) {
			printf("glyph %u: %ux%u %lu, bold %ux%u %lu\n", glyph, thin.width, thin.height, thin_ink, thick.width, thick.height, thick_ink);
			bad++;
		}
	}
	printf("bold: %u glyphs drawn, %u bad %s\n", drawn, bad, bad == 0 && drawn > 0 ? "PASS" : "FAIL");
	truetype_close(face);
	free(data);
	return bad != 0 || drawn == 0;
}

/* Prints what opening the font answers, and with a glyph what reading it answers. */
static int
run_expect(
	const char *path,
	const char *glyph)
{
	struct truetype_face *face;
	struct truetype_glyph_outline outline;
	unsigned char *data;
	size_t size;
	int error;

	data = load(path, &size);
	error = truetype_open(data, size, 0, &face);
	if (error != 0) {
		printf("open %d\n", error);
		free(data);
		return 0;
	}
	if (glyph != NULL) {
		error = read_glyph(face, (unsigned)strtoul(glyph, NULL, 10), &outline);
		printf("glyph %d %u %u\n", error, outline.point_count, outline.contour_count);
		if (error != 0) {
			error = truetype_glyph_metrics(face, (unsigned)strtoul(glyph, NULL, 10), &(struct truetype_glyph){0});
			printf("metrics %d\n", error);
		}
	} else {
		printf("opened 0\n");
	}
	truetype_close(face);
	free(data);
	return 0;
}

/* Cuts the CFF table at every length from 0 and reports the lengths at which the font still opened with every glyph read. */
static int
run_cut(
	const char *path)
{
	struct truetype_face *face;
	struct truetype_glyph_outline outline;
	unsigned char *data;
	unsigned char *copy;
	unsigned char *entry;
	size_t size;
	uint32_t length;
	uint32_t offset;
	uint32_t cut;
	unsigned tables;
	unsigned table;
	unsigned glyph;
	unsigned succeeded;
	unsigned codes;
	int error;

	data = load(path, &size);
	tables = ((unsigned)data[4] << 8) | data[5];
	entry = NULL;
	for (table = 0; table < tables; table++) {
		if (memcmp(data + 12 + table * 16, "CFF ", 4) == 0)
			entry = data + 12 + table * 16;
	}
	if (entry == NULL)
		return 2;
	offset = read_u32(entry + 8);
	length = read_u32(entry + 12);
	succeeded = 0;
	codes = 0;
	for (cut = 0; cut < length; cut++) {
		copy = malloc(size);
		memcpy(copy, data, size);
		copy[entry - data + 12] = (unsigned char)(cut >> 24);
		copy[entry - data + 13] = (unsigned char)(cut >> 16);
		copy[entry - data + 14] = (unsigned char)(cut >> 8);
		copy[entry - data + 15] = (unsigned char)cut;
		error = truetype_open(copy, size, 0, &face);
		if (error == 0) {
			for (glyph = 0; glyph < 8U; glyph++) {
				error = read_glyph(face, glyph, &outline);
				if (error != 0)
					break;
			}
			truetype_close(face);
			if (error == 0)
				succeeded++;
		}
		if (error != 0 && error != EINVAL && error != ENOTSUP)
			codes++;
		free(copy);
	}
	(void)offset;
	printf("cut: %u lengths, %u still read, %u other codes\n", length, succeeded, codes);
	free(data);
	return 0;
}

/* Changes 1 to 8 bytes of the font per seed and reads it; only the sanitizers judge. */
static int
run_fuzz(
	const char *path,
	unsigned seeds)
{
	unsigned char *data;
	unsigned char *copy;
	size_t size;
	unsigned seed;
	unsigned change;
	unsigned changes;
	uint64_t state;
	size_t place;
	unsigned tables;
	unsigned table;
	uint32_t cff_offset;
	uint32_t cff_length;

	data = load(path, &size);
	tables = ((unsigned)data[4] << 8) | data[5];
	cff_offset = 0;
	cff_length = 0;
	for (table = 0; table < tables; table++) {
		if (memcmp(data + 12 + table * 16, "CFF ", 4) == 0) {
			cff_offset = read_u32(data + 12 + table * 16 + 8);
			cff_length = read_u32(data + 12 + table * 16 + 12);
		}
	}
	for (seed = 1; seed <= seeds; seed++) {
		copy = malloc(size);
		memcpy(copy, data, size);
		state = (uint64_t)seed * 0x9E3779B97F4A7C15ULL;
		changes = 1U + seed % 8U;
		for (change = 0; change < changes; change++) {
			state ^= state << 13;
			state ^= state >> 7;
			state ^= state << 17;
			/* Most changes fall in the CFF table, where the reader's decisions are. */
			if (change % 4U != 3U && cff_length != 0)
				place = cff_offset + (size_t)((state >> 8) % cff_length);
			else
				place = (size_t)((state >> 8) % size);
			copy[place] = (unsigned char)state;
		}
		read_all(copy, size, seed % 4U == 0);
		free(copy);
	}
	printf("fuzz: %u seeds PASS\n", seeds);
	free(data);
	return 0;
}

/* Unpacks a web font file as the browser does, then opens the face and reads its glyphs. */
static int
run_file(
	const char *path)
{
	struct truetype_face *face;
	struct truetype_glyph_outline outline;
	struct wb_buffer sfnt;
	unsigned char *data;
	size_t size;
	unsigned glyph;
	unsigned points;
	unsigned errors;
	int error;

	data = load(path, &size);
	wb_buffer_init(&sfnt);
	error = text_font_file(data, size, &sfnt);
	printf("font_file %d\n", error);
	if (error != 0) {
		free(data);
		return 0;
	}
	error = truetype_open(sfnt.data, sfnt.length, 0, &face);
	printf("open %d\n", error);
	if (error == 0) {
		points = 0;
		errors = 0;
		for (glyph = 0; glyph < 8U; glyph++) {
			error = read_glyph(face, glyph, &outline);
			if (error == 0)
				points += outline.point_count;
			else if (error != EINVAL)
				errors++;
		}
		printf("points %u errors %u\n", points, errors);
		truetype_close(face);
	}
	wb_buffer_release(&sfnt);
	free(data);
	return 0;
}

/* Reads a big-endian number. */
static uint32_t
read_u32(
	const unsigned char *bytes)
{
	return ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) | ((uint32_t)bytes[2] << 8) | bytes[3];
}
