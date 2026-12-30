/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The maker of the loader's mark.
 *
 * A host program: it draws the layers of userland/desktop/artwork/mark.c over
 * white, in the colours of the system bar, at the sizes of the loader's text
 * screen, and writes them as the C source of the tables of
 * bootloader/common/boot-mark.h.  Each picture is kept as at most 256 colours
 * and one byte a pixel: a colour within some distance of one already taken
 * becomes that one, and the distance is the smallest that fits.  The source it
 * writes is kept in the tree, so an ordinary build does not run it.
 *
 *   cc -O2 -I. -o loader-mark mk/tools/loader-mark.c userland/desktop/artwork/mark.c -lm
 *   ./loader-mark bootloader/common/boot-mark.c
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "userland/desktop/artwork/mark.h"

/* The sizes of the pictures: the mark for text of one and of two times its size. */
#define SMALL_SIZE	76U
#define LARGE_SIZE	152U

/* The most colours one picture holds, and the white it starts with. */
#define COLORS_MAX	256U
#define WHITE		0xffffffU

/* The largest distance two colours of one place may be apart before the tool gives up. */
#define DISTANCE_MAX	6

/* How many values one line of the written tables holds. */
#define COLOR_LINE	8U
#define PLACE_LINE	16U

/* One picture as it is written: its colours and the place of each pixel. */
struct mark_table {
	const char *name;
	unsigned size;
	uint32_t colors[COLORS_MAX];
	unsigned count;
	uint8_t pixels[LARGE_SIZE * LARGE_SIZE];
};

/* The picture being made. */
static struct mark_table table;

static void composite(uint32_t *picture, unsigned size);
static int gather(struct mark_table *made, const uint32_t *picture, int distance);
static int near(uint32_t first, uint32_t second, int distance);
static void write_header(FILE *output);
static void write_table(FILE *output, const struct mark_table *made);

/*
 * Makes the two pictures and writes their tables to the named file.
 */
int
main(
	int argc,
	char **argv)
{
	static const char *const names[2] = { "small", "large" };
	static const unsigned sizes[2] = { SMALL_SIZE, LARGE_SIZE };
	static uint32_t picture[LARGE_SIZE * LARGE_SIZE];
	FILE *output;
	unsigned which;
	int distance;
	int fits;
	int error;

	/* Refuses a command line without the output. */
	if (argc != 2) {
		fprintf(stderr, "usage: loader-mark output.c\n");
		return 2;
	}

	/* Opens the file the tables are written to. */
	output = fopen(argv[1], "w");
	if (output == NULL) {
		fprintf(stderr, "loader-mark: cannot write %s\n", argv[1]);
		return 1;
	}
	write_header(output);

	/* Draws, reduces and writes the pictures in turn. */
	for (which = 0U; which < 2U; which++) {
		table.name = names[which];
		table.size = sizes[which];
		composite(picture, table.size);

		/* The smallest distance at which the colours fit. */
		fits = 0;
		for (distance = 0; distance <= DISTANCE_MAX && !fits; distance++)
			fits = gather(&table, picture, distance);
		if (!fits) {
			fprintf(stderr, "loader-mark: the colours of the %u pixel mark do not fit\n", table.size);
			fclose(output);
			return 1;
		}
		fprintf(stderr, "loader-mark: %u pixels: %u colours at a distance of %d\n", table.size, table.count, distance - 1);
		write_table(output, &table);
	}

	/* The two pictures, in the order of the text's size. */
	fprintf(output, "\n/* The mark for text of one and of two times its size. */\n");
	fprintf(output, "const struct zbl_boot_mark zbl_boot_marks[2] = {\n");
	fprintf(output, "\t{ %uU, small_colors, small_pixels },\n", SMALL_SIZE);
	fprintf(output, "\t{ %uU, large_colors, large_pixels }\n", LARGE_SIZE);
	fprintf(output, "};\n");

	/* Writes out what is buffered, so a full disk is reported. */
	error = fclose(output);
	if (error != 0) {
		fprintf(stderr, "loader-mark: cannot write %s\n", argv[1]);
		return 1;
	}

	/* Succeeded: the tables are written. */
	return 0;
}

/* Draws the seven layers of the mark over white, each pixel 0x00RRGGBB. */
static void
composite(
	uint32_t *picture,
	unsigned size)
{
	static uint8_t coverage[LARGE_SIZE * LARGE_SIZE];
	static double sums[LARGE_SIZE * LARGE_SIZE][3];
	uint32_t colour;
	double alpha;
	unsigned layer;
	unsigned index;
	unsigned part;

	/* Starts with white everywhere. */
	for (index = 0U; index < size * size; index++) {
		for (part = 0U; part < 3U; part++)
			sums[index][part] = 255.0;
	}

	/* Lays each layer, in its colour and opacity, over what is there. */
	for (layer = 0U; layer < KL_MARK_LAYERS; layer++) {
		colour = kl_mark_colour(KL_MARK_LOOK_BAR, layer);
		kl_mark_raster(layer, size, coverage, size);
		for (index = 0U; index < size * size; index++) {
			alpha = coverage[index] / 255.0 * (colour >> 24) / 255.0;
			for (part = 0U; part < 3U; part++)
				sums[index][part] = sums[index][part] * (1.0 - alpha) +
				    ((colour >> (16U - 8U * part)) & 255U) * alpha;
		}
	}

	/* Rounds each component. */
	for (index = 0U; index < size * size; index++) {
		picture[index] = (uint32_t)(sums[index][0] + 0.5) << 16 |
		    (uint32_t)(sums[index][1] + 0.5) << 8 |
		    (uint32_t)(sums[index][2] + 0.5);
	}
}

/*
 * Takes the colours of a picture at a distance, the first being white: each
 * pixel is the first colour taken that is near enough, or a new one.  Returns
 * 0 when they do not fit.
 */
static int
gather(
	struct mark_table *made,
	const uint32_t *picture,
	int distance)
{
	unsigned index;
	unsigned place;

	/* White first, so the blank points are white. */
	made->colors[0] = WHITE;
	made->count = 1U;

	/* The pixels from the top left. */
	for (index = 0U; index < made->size * made->size; index++) {
		for (place = 0U; place < made->count; place++) {
			if (near(made->colors[place], picture[index], distance))
				break;
		}
		if (place == made->count) {
			if (made->count == COLORS_MAX)
				return 0;
			made->colors[place] = picture[index];
			made->count++;
		}
		made->pixels[index] = (uint8_t)place;
	}

	/* Succeeded: every pixel has its place. */
	return 1;
}

/* Reports whether every component of two colours is within the distance. */
static int
near(
	uint32_t first,
	uint32_t second,
	int distance)
{
	unsigned part;
	int difference;

	/* Each of the three components. */
	for (part = 0U; part < 3U; part++) {
		difference = (int)((first >> (8U * part)) & 255U) - (int)((second >> (8U * part)) & 255U);
		if (difference > distance || difference < -distance)
			return 0;
	}

	/* All are near. */
	return 1;
}

/* Writes the comments and includes at the top of the written source. */
static void
write_header(
	FILE *output)
{
	fprintf(output, "/*\n * zedBSD\n * Copyright (C) 2026 Awe Morris\n *\n * SPDX-License-Identifier: Zlib\n */\n\n");
	fprintf(output, "/*\n");
	fprintf(output, " * The mark over white: the layers of userland/desktop/artwork/mark.c in the\n");
	fprintf(output, " * colours of the system bar, at 76 and 152 pixels, each as its colours and\n");
	fprintf(output, " * one byte a pixel.\n");
	fprintf(output, " *\n");
	fprintf(output, " * Made by mk/tools/loader-mark.c; do not edit.  To make it again:\n");
	fprintf(output, " *   cc -O2 -I. -o loader-mark mk/tools/loader-mark.c userland/desktop/artwork/mark.c -lm\n");
	fprintf(output, " *   ./loader-mark bootloader/common/boot-mark.c\n");
	fprintf(output, " */\n\n");
	fprintf(output, "#include \"boot-mark.h\"\n");
}

/* Writes one picture's colours and places. */
static void
write_table(
	FILE *output,
	const struct mark_table *made)
{
	unsigned index;
	unsigned count;

	/* The colours. */
	fprintf(output, "\n/* The colours of the %u pixel mark: %u of them. */\n", made->size, made->count);
	fprintf(output, "static const uint32_t %s_colors[%u] = {\n", made->name, made->count);
	for (index = 0U; index < made->count; index++) {
		if (index % COLOR_LINE == 0U)
			fprintf(output, "\t");
		fprintf(output, "0x%06x,", (unsigned)made->colors[index]);
		if (index % COLOR_LINE == COLOR_LINE - 1U || index == made->count - 1U)
			fprintf(output, "\n");
		else
			fprintf(output, " ");
	}
	fprintf(output, "};\n");

	/* The place of each pixel, a row of the picture after another. */
	count = made->size * made->size;
	fprintf(output, "\n/* The place of each pixel of the %u pixel mark, row by row. */\n", made->size);
	fprintf(output, "static const uint8_t %s_pixels[%u] = {\n", made->name, count);
	for (index = 0U; index < count; index++) {
		if (index % PLACE_LINE == 0U)
			fprintf(output, "\t");
		fprintf(output, "%u,", (unsigned)made->pixels[index]);
		if (index % PLACE_LINE == PLACE_LINE - 1U || index == count - 1U)
			fprintf(output, "\n");
	}
	fprintf(output, "};\n");
}
