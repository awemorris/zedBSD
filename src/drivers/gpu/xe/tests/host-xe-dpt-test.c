/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the display page table of a Tile4 frame (pte.c, unchanged):
 * on a display engine of version 14 and later the table is read with a
 * row of the next power of two of tiles (at least 8) from the stride the
 * plane is given, however many tiles the frame's row has.  A 2880-wide
 * frame has 90 tiles in a row, read 128 entries apart.  Packed 90 apart
 * the display shows each row of tiles shifted by 38 more tiles than the
 * one above, which is the shear seen on the X9 panel.  A model of the
 * display reads the table the way the hardware does (entry t * pot + i
 * for the tile i of row of tiles t) and the test checks that every tile
 * the plane shows is the frame's own page.
 *
 * Build and run from the top of the tree (tests/xe-dpt-host-test.sh
 * builds it and tests/xe-dpt-host-test-mutations.sh runs the mutations):
 *
 *   cc -std=gnu99 -O1 -g -Wall -Wextra -Werror \
 *       -fsanitize=address,undefined -fno-sanitize-recover=all \
 *       -I include -I src/drivers/gpu/xe \
 *       src/drivers/gpu/xe/tests/host-xe-dpt-test.c \
 *       src/drivers/gpu/xe/pte.c -o build/tmp/host-xe-dpt-test
 *   build/tmp/host-xe-dpt-test
 */

#include "memory.h"

#include <uapi/errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* A page of a Tile4 image is a tile: 128 bytes by 32 rows. */
#define TEST_TILE_ROW_BYTES	128U
#define TEST_TILE_ROWS		32U
#define TEST_BASE		0x40000000ULL
#define TEST_SENTINEL		0xddddddddddddddddULL
#define TEST_GUARD		16U

static int failures;

static void
check(
	int ok,
	const char *what)
{
	/* One line per failed check. */
	if (!ok) {
		fprintf(stderr, "FAIL: %s\n", what);
		failures++;
	}
}

/* The row the display reads the table with, as the hardware computes it from the stride register in tiles. */
static uint32_t
model_pitch(
	uint32_t stride)
{
	uint32_t tiles;
	uint32_t pitch;

	tiles = stride / TEST_TILE_ROW_BYTES;
	pitch = 8U;
	while (pitch < tiles)
		pitch <<= 1;

	return pitch;
}

/* The page number an entry maps, or ~0 for an unused entry. */
static uint64_t
entry_page(
	uint64_t entry)
{
	/* Padding is zero: no page present. */
	if ((entry & 1U) == 0U)
		return ~0ULL;

	return ((entry & XE_GGTT_ADDRESS_MASK) - TEST_BASE) / XE_PAGE_BYTES;
}

/*
 * Builds the table of a frame and checks it: the size, the guard words
 * after it untouched, and the display's read of every tile of every row
 * of tiles; the row pitch is expected_pitch.
 */
static void
check_frame(
	uint32_t width,
	uint32_t height,
	uint32_t stride,
	uint32_t expected_pitch,
	const char *name)
{
	uint64_t bytes;
	uint64_t *table;
	uint64_t entries;
	uint32_t width_tiles;
	uint32_t src;
	uint32_t rows;
	uint32_t t;
	uint32_t i;
	uint64_t index;
	uint64_t page;
	int bad;
	char what[160];

	width_tiles = (uint32_t)(((uint64_t)width * 4U + TEST_TILE_ROW_BYTES - 1U) / TEST_TILE_ROW_BYTES);
	src = stride / TEST_TILE_ROW_BYTES;
	rows = (height + TEST_TILE_ROWS - 1U) / TEST_TILE_ROWS;

	/* The row is the next power of two of tiles, as the display rounds the stride. */
	snprintf(what, sizeof(what), "%s: the row is %u entries", name, expected_pitch);
	check(drv_xe_dpt_tile4_pitch(width, stride) == expected_pitch, what);
	check(model_pitch(stride) == expected_pitch, "the model rounds the same");

	/* The table has the row of entries for each row of tiles, in whole pages. */
	bytes = drv_xe_dpt_tile4_bytes(width, stride, height);
	snprintf(what, sizeof(what), "%s: the table is %u x %u entries in whole pages", name, expected_pitch, rows);
	check(bytes == (((uint64_t)expected_pitch * rows * 8U + XE_PAGE_BYTES - 1U) / XE_PAGE_BYTES) * XE_PAGE_BYTES, what);
	if (bytes == 0U)
		return;

	/* The fill, into a table of that size with a guard after it, all of it first set to something that is no entry. */
	entries = bytes / 8U;
	table = malloc((entries + TEST_GUARD) * 8U);
	if (table == NULL) {
		check(0, "memory");
		return;
	}
	for (index = 0U; index < entries + TEST_GUARD; index++)
		table[index] = TEST_SENTINEL;
	check(drv_xe_dpt_tile4_fill(table, TEST_BASE, width, stride, height, 0U) == 0, "the fill succeeds");

	/* Nothing past the table is written. */
	bad = 0;
	for (index = entries; index < entries + TEST_GUARD; index++) {
		if (table[index] != TEST_SENTINEL)
			bad = 1;
	}
	snprintf(what, sizeof(what), "%s: the guard past the table is untouched", name);
	check(!bad, what);

	/* The display's read: tile i of row of tiles t is entry t * pitch + i, and must be the frame's page t * src + i. */
	bad = 0;
	for (t = 0U; t < rows; t++) {
		for (i = 0U; i < width_tiles; i++) {
			page = entry_page(table[(uint64_t)t * model_pitch(stride) + i]);
			if (page != (uint64_t)t * src + i)
				bad++;
		}
	}
	snprintf(what, sizeof(what), "%s: every tile the plane shows is the frame's own page (%d wrong)", name, bad);
	check(bad == 0, what);

	/* The padding past the width is unused: zero. */
	bad = 0;
	for (t = 0U; t < rows; t++) {
		for (i = width_tiles; i < expected_pitch; i++) {
			if (table[(uint64_t)t * expected_pitch + i] != 0U)
				bad++;
		}
	}
	snprintf(what, sizeof(what), "%s: the padding entries are zero (%d wrong)", name, bad);
	check(bad == 0, what);
	free(table);
}

int
main(void)
{
	uint64_t entry;
	uint64_t *table;

	/* The X9 panel: 90 tiles in a row read 128 apart, 57 rows of tiles. */
	check_frame(2880U, 1800U, 11520U, 128U, "2880x1800");
	check(drv_xe_dpt_tile4_bytes(2880U, 11520U, 1800U) == 128U * 57U * 8U + (XE_PAGE_BYTES - (128U * 57U * 8U) % XE_PAGE_BYTES), "2880x1800: 128 x 57 entries");

	/* A width of a power of two of tiles reads the packed way: the same as the pages in order. */
	check_frame(1024U, 768U, 4096U, 32U, "1024x768");
	table = malloc(drv_xe_dpt_tile4_bytes(1024U, 4096U, 768U));
	if (table != NULL) {
		uint32_t index;

		check(drv_xe_dpt_tile4_fill(table, TEST_BASE, 1024U, 4096U, 768U, 0U) == 0, "1024 fill");
		for (index = 0U; index < 32U * 24U; index++) {
			if (entry_page(table[index]) != index) {
				check(0, "1024x768: the entries are the pages in order");
				break;
			}
		}
		free(table);
	}

	/* The other outputs' widths. */
	check_frame(1920U, 1080U, 7680U, 64U, "1920x1080");
	check_frame(3840U, 2160U, 15360U, 128U, "3840x2160");
	check_frame(2560U, 1440U, 10240U, 128U, "2560x1440");
	check_frame(2560U, 1600U, 10240U, 128U, "2560x1600");

	/* A narrow frame has the least row of 8. */
	check_frame(100U, 70U, 512U, 8U, "100x70");

	/* A frame whose width has a partial tile: 2881 pixels need 91 tiles. */
	check_frame(2881U, 64U, 11648U, 128U, "2881x64");

	/* A frame narrower than its stride: 88 tiles shown of 90 in a row, whose last two entries are padding. */
	check_frame(2800U, 1000U, 11520U, 128U, "2800x1000 in a 2880 stride");

	/* A frame taller than the plane's rows of tiles: the height rounds up to whole tiles. */
	check_frame(2880U, 1799U, 11520U, 128U, "2880x1799");

	/* A stride of more tiles than the table's row has cannot be read with the plane's stride: refused. */
	check(drv_xe_dpt_tile4_pitch(1024U, 8192U) == 0U, "a stride of 64 tiles for 32 is refused");
	check(drv_xe_dpt_tile4_bytes(1024U, 8192U, 768U) == 0U, "no table for it");
	entry = 0U;
	check(drv_xe_dpt_tile4_fill(&entry, TEST_BASE, 1024U, 8192U, 768U, 0U) == EINVAL, "no fill for it");

	/* A stride that is not whole tiles, or shorter than the width, or a frame with no width, is refused. */
	check(drv_xe_dpt_tile4_pitch(1024U, 4100U) == 0U, "a stride off a tile is refused");
	check(drv_xe_dpt_tile4_pitch(1024U, 2048U) == 0U, "a stride shorter than the width is refused");
	check(drv_xe_dpt_tile4_pitch(0U, 4096U) == 0U, "no width is refused");

	/* Succeeded when every check held. */
	if (failures != 0) {
		fprintf(stderr, "%d checks failed\n", failures);
		return 1;
	}
	return 0;
}
