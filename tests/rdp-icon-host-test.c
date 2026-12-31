/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the Remote Desktop's picture on App Home: found by the name
 * apps.conf gives it and by the program's application ID, a screen on its
 * stand with an arrow cut out, unlike the System Monitor's.  The tiles of
 * both at 24, 48 and 96 pixels are written to the PPM file named by the
 * argument, to be looked at.
 */

#include "userland/desktop/wayland/icons.h"

#include <stdio.h>
#include <string.h>

/* The side the arrow and the screen are looked at, in pixels, and the grid of the pictures. */
#define PICTURE_SIDE	96U
#define GRID_SIDE	24.0f

/* The sizes of the written tiles, the gap between them and the colour behind. */
#define SHEET_WIDTH	224U
#define SHEET_HEIGHT	232U
#define SHEET_GAP	12U
#define SHEET_GROUND	0x202830U

/* One place of the grid and whether the picture covers it. */
struct place {
	const char *name;
	float x;
	float y;
	int covered;
};

/* The places of the grid looked at. */
static const struct place places[] = {
	{ "the screen", 5.0f, 6.0f, 1 },
	{ "the screen under the arrow", 17.0f, 13.0f, 1 },
	{ "the stand", 12.0f, 18.0f, 1 },
	{ "outside", 1.0f, 1.0f, 0 },
	{ "the arrow's shaft", 11.6f, 10.3f, 0 },
	{ "the arrow's head, its upper side", 12.0f, 7.2f, 0 },
	{ "the arrow's head, its right side", 14.8f, 9.6f, 0 }
};

/* The number of checks that failed. */
static unsigned failures;

static void check(int good, const char *what);
static void test_names(void);
static void test_picture(void);
static int write_sheet(const char *path);

/*
 * Runs the checks, writes the sheet and reports the result.
 */
int
main(
	int argc,
	char **argv)
{
	int written;

	/* The sheet's file is named by the caller. */
	if (argc != 2) {
		printf("usage: rdp-icon-host-test sheet.ppm\n");
		return 2;
	}

	/* The names, the picture and the tiles to look at. */
	test_names();
	test_picture();
	written = write_sheet(argv[1]);
	check(written == 0, "the sheet is written");

	/* The last line tells the result. */
	if (failures != 0U) {
		printf("rdp-icon: FAIL (%u)\n", failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("rdp-icon: PASS\n");
	return 0;
}

/* Counts and names one failed check. */
static void
check(
	int good,
	const char *what)
{
	if (good)
		return;

	/* A failed one is counted and named. */
	failures++;
	printf("FAIL: %s\n", what);
}

/* The picture is found by both of its names and is its own. */
static void
test_names(
	void)
{
	int named;
	int shown;
	int monitor;

	/* Each name leads to a picture. */
	named = kwl_icon_named("remote");
	shown = kwl_icon_for_app_id("rdp");
	monitor = kwl_icon_named("monitor");
	check(named == (int)GLASS_ICON_APP_REMOTE, "apps.conf's name \"remote\"");
	check(shown == named, "the application ID \"rdp\"");
	check(monitor >= 0 && monitor != named, "not the System Monitor's picture");
}

/* The screen and the stand are covered, the arrow is cut out of them, and it differs from the System Monitor. */
static void
test_picture(
	void)
{
	static uint8_t remote[PICTURE_SIDE * PICTURE_SIDE];
	static uint8_t monitor[PICTURE_SIDE * PICTURE_SIDE];
	const struct place *place;
	unsigned column;
	unsigned row;
	uint8_t covered;
	size_t index;
	int differs;

	/* Both pictures at the size looked at. */
	kwl_icon_raster(GLASS_ICON_APP_REMOTE, PICTURE_SIDE, remote, PICTURE_SIDE);
	kwl_icon_raster(GLASS_ICON_APP_MONITOR, PICTURE_SIDE, monitor, PICTURE_SIDE);

	/* Each place of the grid, wholly covered or wholly empty. */
	for (index = 0U; index < sizeof(places) / sizeof(places[0]); index++) {
		place = &places[index];
		column = (unsigned)(place->x * (float)PICTURE_SIDE / GRID_SIDE);
		row = (unsigned)(place->y * (float)PICTURE_SIDE / GRID_SIDE);
		covered = remote[row * PICTURE_SIDE + column];
		if (place->covered) {
			check(covered == 255U, place->name);
		} else {
			check(covered == 0U, place->name);
		}
	}

	/* The two must differ somewhere. */
	differs = memcmp(remote, monitor, sizeof(remote));
	check(differs != 0, "differs from the System Monitor's picture");
}

/* Writes the tiles of Remote Desktop (above) and System Monitor at three sizes over a dark ground. */
static int
write_sheet(
	const char *path)
{
	static const unsigned sides[] = { 24U, 48U, 96U };
	static const unsigned icons[] = { GLASS_ICON_APP_REMOTE, GLASS_ICON_APP_MONITOR };
	static uint32_t sheet[SHEET_WIDTH * SHEET_HEIGHT];
	static uint32_t tile[PICTURE_SIDE * PICTURE_SIDE];
	unsigned char bytes[3];
	uint32_t pixel;
	uint32_t alpha;
	uint32_t colour;
	uint32_t ground;
	FILE *file;
	unsigned left;
	unsigned top;
	unsigned row;
	unsigned column;
	size_t index;
	size_t size;
	size_t icon;
	int shift;
	int closed;

	/* The ground everywhere first. */
	for (index = 0U; index < SHEET_WIDTH * SHEET_HEIGHT; index++)
		sheet[index] = SHEET_GROUND;

	/* Each tile, blended over the ground by its alpha. */
	for (icon = 0U; icon < 2U; icon++) {
		left = SHEET_GAP;
		top = SHEET_GAP + (unsigned)icon * (PICTURE_SIDE + SHEET_GAP);
		for (size = 0U; size < 3U; size++) {
			kwl_icon_tile(icons[icon], sides[size], tile, sides[size]);
			for (row = 0U; row < sides[size]; row++) {
				for (column = 0U; column < sides[size]; column++) {
					pixel = tile[row * sides[size] + column];
					alpha = pixel >> 24;
					colour = 0U;
					for (shift = 0; shift <= 16; shift += 8) {
						ground = (SHEET_GROUND >> shift) & 0xffU;
						ground = (ground * (255U - alpha) + ((pixel >> shift) & 0xffU) * alpha) / 255U;
						colour |= ground << shift;
					}

					/* The blended pixel at its place. */
					sheet[(top + row) * SHEET_WIDTH + left + column] = colour;
				}
			}

			/* The next size stands to the right. */
			left += sides[size] + SHEET_GAP;
		}
	}

	/* The sheet as a binary PPM. */
	file = fopen(path, "wb");
	if (file == NULL)
		return -1;

	/* The header of the PPM. */
	fprintf(file, "P6\n%u %u\n255\n", SHEET_WIDTH, SHEET_HEIGHT);
	for (index = 0U; index < SHEET_WIDTH * SHEET_HEIGHT; index++) {
		bytes[0] = (unsigned char)(sheet[index] >> 16);
		bytes[1] = (unsigned char)(sheet[index] >> 8);
		bytes[2] = (unsigned char)sheet[index];
		(void)fwrite(bytes, 1U, sizeof(bytes), file);
	}

	/* A write that did not reach the disk shows at the close. */
	closed = fclose(file);
	if (closed != 0)
		return -1;

	/* Succeeded: the sheet is written. */
	return 0;
}
