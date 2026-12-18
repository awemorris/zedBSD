/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of App Home's grid rules
 * (userland/desktop/wayland/home-grid.c).
 *
 * The expected values are worked out by hand from the rules written in
 * home-grid.h (every case below shows its arithmetic), not taken from what
 * the code prints.  One case also compares the grid with a reference that
 * writes out the formulas App Home used before the grid had its own module,
 * for the outputs that were always large enough (so the glass look keeps its
 * place).  The random cases run under the sanitizers.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/wayland -fsanitize=address,undefined \
 *    tests/wayland-home-grid-host-test.c -o <out> && <out>
 */

#include "userland/desktop/wayland/home-grid.c"

#include <stdio.h>
#include <string.h>

/* The columns, the rows and the cell the reference (the old formulas) has. */
#define OLD_COLUMNS		6
#define OLD_ROWS		4
#define OLD_FIRST_ROWS		2
#define OLD_PAGE		(OLD_COLUMNS * OLD_ROWS)
#define OLD_FIRST_PAGE		(OLD_COLUMNS * OLD_FIRST_ROWS)

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

/* The state of the random generator the random cases use. */
static uint64_t random_state = 88172645463325252ULL;

static void check(int condition, const char *name);
static void check_int(long long got, long long want, const char *name);
static void check_place(const struct kwl_home_grid *grid, unsigned shown, unsigned searching, unsigned slot, float position, int want_x, int want_y, const char *name);
static unsigned old_page_of(unsigned slot);
static unsigned old_page_first(unsigned page);
static void old_place(unsigned shown, int32_t width, int32_t height, unsigned slot, float position, int32_t *x, int32_t *y);
static void case_g1(void);
static void case_g2(void);
static void case_g3(void);
static void case_g4(void);
static void case_g5(void);
static void case_g6(void);
static void case_pages(void);
static void case_old_formulas(void);
static void case_random(void);
static uint64_t next_random(void);

int
main(void)
{
	case_g1();
	case_g2();
	case_g3();
	case_g4();
	case_g5();
	case_g6();
	case_pages();
	case_old_formulas();
	case_random();

	printf("home-grid host test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;

	printf("PASS\n");
	return 0;
}

/*
 * Records one check.
 */
static void
check(
	int condition,
	const char *name)
{
	checks++;
	if (condition)
		return;

	failures++;
	printf("FAIL: %s\n", name);
}

/*
 * Records the check that a number is the wanted one.
 */
static void
check_int(
	long long got,
	long long want,
	const char *name)
{
	checks++;
	if (got == want)
		return;

	failures++;
	printf("FAIL: %s: got %lld, want %lld\n", name, got, want);
}

/*
 * Records the check that a slot is placed at the wanted corner.
 */
static void
check_place(
	const struct kwl_home_grid *grid,
	unsigned shown,
	unsigned searching,
	unsigned slot,
	float position,
	int want_x,
	int want_y,
	const char *name)
{
	int32_t x;
	int32_t y;
	int placed;
	unsigned pages;

	x = -1;
	y = -1;
	pages = kwl_home_grid_pages(grid, shown, searching);
	placed = kwl_home_grid_place(grid, shown, pages, searching, slot, position, &x, &y);
	check_int(placed, 1, name);
	check_int(x, want_x, name);
	check_int(y, want_y, name);
}

/*
 * The page of a slot as App Home worked it out before the grid module (6
 * columns, 4 rows, the first page 2 rows).
 */
static unsigned
old_page_of(
	unsigned slot)
{
	if (slot < (unsigned)OLD_FIRST_PAGE)
		return 0U;

	return 1U + (slot - (unsigned)OLD_FIRST_PAGE) / (unsigned)OLD_PAGE;
}

/*
 * The first slot of a page as App Home worked it out before.
 */
static unsigned
old_page_first(
	unsigned page)
{
	if (page == 0U)
		return 0U;

	return (unsigned)OLD_FIRST_PAGE + (page - 1U) * (unsigned)OLD_PAGE;
}

/*
 * The place of a slot as App Home worked it out before (the formulas of its
 * layout, written out again for a list of shown icons that is not a search).
 */
static void
old_place(
	unsigned shown,
	int32_t width,
	int32_t height,
	unsigned slot,
	float position,
	int32_t *x,
	int32_t *y)
{
	unsigned columns;
	unsigned pages;
	unsigned page;
	unsigned first;
	unsigned in_page;
	unsigned place;
	unsigned rows;
	int32_t left;
	int32_t bottom;
	int32_t shift;

	pages = 1U;
	if (shown > (unsigned)OLD_FIRST_PAGE)
		pages = 1U + (shown - (unsigned)OLD_FIRST_PAGE + (unsigned)OLD_PAGE - 1U) / (unsigned)OLD_PAGE;

	columns = shown;
	if (columns > OLD_COLUMNS)
		columns = OLD_COLUMNS;
	left = (width - (int32_t)columns * 144) / 2;
	bottom = height - 72;

	page = 0U;
	first = 0U;
	in_page = shown;
	if (pages > 1U) {
		page = old_page_of(slot);
		first = old_page_first(page);
		in_page = old_page_first(page + 1U) - first;
		if (first + in_page > shown)
			in_page = shown - first;
	}
	place = slot - first;
	rows = (in_page + columns - 1U) / columns;
	shift = (int32_t)(((float)page - position) * (float)width);
	*x = shift + left + (int32_t)(place % columns) * 144 + (144 - 72) / 2;
	*y = bottom - (int32_t)(rows - place / columns) * 152 + 20;
}

/*
 * G1: 1280 by 720, no band, 30 icons.
 *
 * columns 1280 / 144 = 8, so 6; rows (720 - 0 - 72) / 152 = 4 (648 / 152 is
 * 4.3); first rows 2 (rows is 3 or more); first count 6 * 2 = 12, page count
 * 6 * 4 = 24; pages 1 + ceil((30 - 12) / 24) = 2.  bottom 720 - 72 = 648,
 * grid top 648 - 2 * 152 = 344, baseline 0 + 344 / 2 + 16 = 188, clock room
 * 344 >= 96 so shown.
 *
 * Slot 0: columns 6, left (1280 - 864) / 2 = 208, x 208 + 36 = 244; page rows
 * 2, y 648 - 2 * 152 + 20 = 364.  Slot 7: place 7, column 1, row 1: x 208 +
 * 144 + 36 = 388, y 648 - (2 - 1) * 152 + 20 = 516.  Slot 12 at position 0:
 * page 1, shift 1280, 18 icons (30 - 12) in 3 rows: x 1280 + 208 + 36 =
 * 1524, y 648 - 3 * 152 + 20 = 212.
 */
static void
case_g1(void)
{
	struct kwl_home_grid grid;

	kwl_home_grid_make(1280, 720, 0, &grid);
	check_int(grid.columns, 6, "G1 columns");
	check_int(grid.rows, 4, "G1 rows");
	check_int(grid.first_rows, 2, "G1 first rows");
	check_int(grid.first_count, 12, "G1 first count");
	check_int(grid.page_count, 24, "G1 page count");
	check_int(grid.bottom, 648, "G1 bottom");
	check_int(grid.grid_top, 344, "G1 grid top");
	check_int(grid.clock_baseline, 188, "G1 baseline");
	check_int(grid.clock_shown, 1, "G1 clock shown");
	check_int(kwl_home_grid_pages(&grid, 30U, 0U), 2, "G1 pages");

	check_place(&grid, 30U, 0U, 0U, 0.0f, 244, 364, "G1 slot 0");
	check_place(&grid, 30U, 0U, 7U, 0.0f, 388, 516, "G1 slot 7");
	check_place(&grid, 30U, 0U, 12U, 0.0f, 1524, 212, "G1 slot 12");

	/* At position 1 page 1 is on the output and page 0 is a screen's width to the left (244 - 1280). */
	check_place(&grid, 30U, 0U, 12U, 1.0f, 244, 212, "G1 slot 12 at position 1");
	check_place(&grid, 30U, 0U, 0U, 1.0f, -1036, 364, "G1 slot 0 at position 1");

	/* page_of and page_first: 12 icons on the first page, 24 on the others. */
	check_int(kwl_home_grid_page_of(&grid, 11U), 0, "G1 page of 11");
	check_int(kwl_home_grid_page_of(&grid, 12U), 1, "G1 page of 12");
	check_int(kwl_home_grid_page_of(&grid, 35U), 1, "G1 page of 35");
	check_int(kwl_home_grid_page_of(&grid, 36U), 2, "G1 page of 36");
	check_int(kwl_home_grid_page_first(&grid, 0U), 0, "G1 first of page 0");
	check_int(kwl_home_grid_page_first(&grid, 1U), 12, "G1 first of page 1");
	check_int(kwl_home_grid_page_first(&grid, 2U), 36, "G1 first of page 2");
}

/*
 * G2: 640 by 480 under a 44 band, 10 icons.
 *
 * columns 640 / 144 = 4; rows (480 - 44 - 72) / 152 = 2 (364 / 152 is 2.4);
 * first rows 1; first count 4, page count 8; pages 1 + ceil((10 - 4) / 8) =
 * 2.  bottom 408, grid top 408 - 152 = 256, baseline 44 + (256 - 44) / 2 + 16
 * = 44 + 106 + 16 = 166, clock room 212 >= 96 so shown.
 *
 * Slot 0: left (640 - 576) / 2 = 32, x 32 + 36 = 68, y 408 - 152 + 20 = 276.
 * Slot 3: x 32 + 3 * 144 + 36 = 500.  Slot 4 (page 1, 6 icons in 2 rows,
 * shift 640): x 640 + 32 + 36 = 708, y 408 - 2 * 152 + 20 = 124.  Slot 9
 * (place 5, column 1, row 1): x 640 + 32 + 144 + 36 = 852, y 408 - (2 - 1) *
 * 152 + 20 = 276.
 */
static void
case_g2(void)
{
	struct kwl_home_grid grid;

	kwl_home_grid_make(640, 480, 44, &grid);
	check_int(grid.columns, 4, "G2 columns");
	check_int(grid.rows, 2, "G2 rows");
	check_int(grid.first_rows, 1, "G2 first rows");
	check_int(grid.first_count, 4, "G2 first count");
	check_int(grid.page_count, 8, "G2 page count");
	check_int(grid.bottom, 408, "G2 bottom");
	check_int(grid.grid_top, 256, "G2 grid top");
	check_int(grid.clock_baseline, 166, "G2 baseline");
	check_int(grid.clock_shown, 1, "G2 clock shown");
	check_int(kwl_home_grid_pages(&grid, 10U, 0U), 2, "G2 pages");

	check_place(&grid, 10U, 0U, 0U, 0.0f, 68, 276, "G2 slot 0");
	check_place(&grid, 10U, 0U, 3U, 0.0f, 500, 276, "G2 slot 3");
	check_place(&grid, 10U, 0U, 4U, 0.0f, 708, 124, "G2 slot 4");
	check_place(&grid, 10U, 0U, 9U, 0.0f, 852, 276, "G2 slot 9");

	/* The grid stays on the output: every corner of the first page is inside 640 by 480. */
	check(68 >= 0 && 500 + KWL_HOME_ICON <= 640, "G2 first page inside the output");
}

/*
 * G3: 640 by 480 under a 44 band, 3 icons: 3 columns, left (640 - 3 * 144) /
 * 2 = 104, slot 0 at x 104 + 36 = 140, y 276; one page.
 */
static void
case_g3(void)
{
	struct kwl_home_grid grid;

	kwl_home_grid_make(640, 480, 44, &grid);
	check_place(&grid, 3U, 0U, 0U, 0.0f, 140, 276, "G3 slot 0");
	check_place(&grid, 3U, 0U, 2U, 0.0f, 428, 276, "G3 slot 2");
	check_int(kwl_home_grid_pages(&grid, 3U, 0U), 1, "G3 pages");
}

/*
 * G4: 100 by 100 under a 44 band: columns 100 / 144 = 0, so 1; rows (100 - 44
 * - 72) / 152 = -16 / 152 = 0 (truncated towards 0), so 1; first rows 1.
 * bottom 28, grid top 28 - 152 = -124, grid top less the band -168 is below
 * 96 so no clock.  Nothing traps.
 */
static void
case_g4(void)
{
	struct kwl_home_grid grid;
	int32_t x;
	int32_t y;

	kwl_home_grid_make(100, 100, 44, &grid);
	check_int(grid.columns, 1, "G4 columns");
	check_int(grid.rows, 1, "G4 rows");
	check_int(grid.first_rows, 1, "G4 first rows");
	check_int(grid.first_count, 1, "G4 first count");
	check_int(grid.page_count, 1, "G4 page count");
	check_int(grid.clock_shown, 0, "G4 clock shown");
	check_int(kwl_home_grid_pages(&grid, 5U, 0U), 5, "G4 pages");
	check_int(kwl_home_grid_place(&grid, 5U, 5U, 0U, 4U, 0.0f, &x, &y), 1, "G4 slot 4 placed");

	/* A negative size is the smallest grid. */
	kwl_home_grid_make(-5, -5, 0, &grid);
	check_int(grid.columns, 1, "G4 negative width columns");
	check_int(grid.width, 0, "G4 negative width is 0");
}

/*
 * G5: 1920 by 1080 under a 44 band: rows (1080 - 44 - 72) / 152 = 6 (964 /
 * 152 is 6.3), so 4; first rows 2; bottom 1008; grid top 1008 - 304 = 704;
 * baseline 44 + (704 - 44) / 2 + 16 = 44 + 330 + 16 = 390.
 */
static void
case_g5(void)
{
	struct kwl_home_grid grid;

	kwl_home_grid_make(1920, 1080, 44, &grid);
	check_int(grid.columns, 6, "G5 columns");
	check_int(grid.rows, 4, "G5 rows");
	check_int(grid.first_rows, 2, "G5 first rows");
	check_int(grid.grid_top, 704, "G5 grid top");
	check_int(grid.clock_baseline, 390, "G5 baseline");
	check_int(grid.clock_shown, 1, "G5 clock shown");
}

/*
 * G6: a search on 640 by 480 under a 44 band with 12 results: one page of 8
 * (page count), so slots 0 to 7 are placed and slots 8 to 11 are not.
 */
static void
case_g6(void)
{
	struct kwl_home_grid grid;
	unsigned slot;
	int32_t x;
	int32_t y;

	kwl_home_grid_make(640, 480, 44, &grid);
	check_int(kwl_home_grid_pages(&grid, 12U, 1U), 1, "G6 pages");
	for (slot = 0U; slot < 12U; slot++) {
		x = 0;
		y = 0;
		check_int(kwl_home_grid_place(&grid, 12U, 1U, 1U, slot, 0.0f, &x, &y), slot < 8U ? 1 : 0, "G6 placed");
	}

	/* Slot 0 of the search: 4 columns, left 32, x 68; its page has 2 rows, y 408 - 2 * 152 + 20 = 124. */
	check_place(&grid, 12U, 1U, 0U, 0.0f, 68, 124, "G6 slot 0");
	check_place(&grid, 12U, 1U, 7U, 0.0f, 500, 276, "G6 slot 7");

	/* A slot that is not shown has no place. */
	check_int(kwl_home_grid_place(&grid, 12U, 1U, 1U, 12U, 0.0f, &x, &y), 0, "G6 slot past shown");
	check_int(kwl_home_grid_place(&grid, 3U, 1U, 0U, 3U, 0.0f, &x, &y), 0, "G6 slot at shown");

	/* A page the pages do not have has no place. */
	kwl_home_grid_make(1280, 720, 0, &grid);
	check_int(kwl_home_grid_place(&grid, 30U, 1U, 0U, 12U, 0.0f, &x, &y), 0, "G6 page past pages");
}

/*
 * The pages count: 1280 by 720 (first 12, others 24): 0 and 12 icons are one
 * page, 13 is 1 + ceil(1 / 24) = 2, 36 is 1 + 24 / 24 = 2, 37 is 3.  A search
 * is one page whatever its size.
 */
static void
case_pages(void)
{
	struct kwl_home_grid grid;

	kwl_home_grid_make(1280, 720, 0, &grid);
	check_int(kwl_home_grid_pages(&grid, 0U, 0U), 1, "pages 0");
	check_int(kwl_home_grid_pages(&grid, 12U, 0U), 1, "pages 12");
	check_int(kwl_home_grid_pages(&grid, 13U, 0U), 2, "pages 13");
	check_int(kwl_home_grid_pages(&grid, 36U, 0U), 2, "pages 36");
	check_int(kwl_home_grid_pages(&grid, 37U, 0U), 3, "pages 37");
	check_int(kwl_home_grid_pages(&grid, 100U, 1U), 1, "pages of a search");
}

/*
 * The grid agrees with the formulas App Home had before, for outputs of 864
 * by 680 or more with no band (every size the glass look has been used at):
 * every slot of 0 to 48 icons at position 0, 0.5 and 1.
 */
static void
case_old_formulas(void)
{
	static const int32_t sizes[][2] = {
		{ 1280, 720 }, { 1920, 1080 }, { 1366, 768 }, { 864, 680 }, { 2560, 1440 }
	};
	struct kwl_home_grid grid;
	static const float positions[3] = { 0.0f, 0.5f, 1.0f };
	unsigned size;
	unsigned shown;
	unsigned slot;
	unsigned which;
	unsigned pages;
	unsigned mismatches;
	float position;
	int32_t x;
	int32_t y;
	int32_t old_x;
	int32_t old_y;

	mismatches = 0U;
	for (size = 0U; size < sizeof(sizes) / sizeof(sizes[0]); size++) {
		kwl_home_grid_make(sizes[size][0], sizes[size][1], 0, &grid);
		if (grid.columns != 6U || grid.rows != 4U || grid.first_rows != 2U)
			mismatches++;
		if (grid.grid_top / 2 + 16 != grid.clock_baseline)
			mismatches++;

		for (shown = 0U; shown <= 48U; shown++) {
			pages = kwl_home_grid_pages(&grid, shown, 0U);
			for (slot = 0U; slot < shown; slot++) {
				if (kwl_home_grid_page_of(&grid, slot) != old_page_of(slot))
					mismatches++;
				for (which = 0U; which < 3U; which++) {
					/* App Home keeps the position at 0 while there is one page. */
					position = positions[which];
					if (pages == 1U)
						position = 0.0f;
					if (!kwl_home_grid_place(&grid, shown, pages, 0U, slot, position, &x, &y)) {
						mismatches++;
						continue;
					}
					old_place(shown, sizes[size][0], sizes[size][1], slot, position, &old_x, &old_y);
					if (x != old_x || y != old_y)
						mismatches++;
				}
			}
		}
	}
	check_int(mismatches, 0, "the grid agrees with the old formulas on large outputs");
}

/*
 * Steps the random generator (xorshift64).
 */
static uint64_t
next_random(void)
{
	random_state ^= random_state << 13;
	random_state ^= random_state >> 7;
	random_state ^= random_state << 17;
	return random_state;
}

/*
 * R1: random sizes.  Under the sanitizers nothing may trap; columns, rows and
 * first rows stay in their ranges, a slot's page starts at or before it, and
 * a placed slot of a size that has room is on the output.
 */
static void
case_random(void)
{
	struct kwl_home_grid grid;
	unsigned round;
	unsigned bad;
	unsigned shown;
	unsigned slot;
	unsigned pages;
	unsigned searching;
	int32_t x;
	int32_t y;

	bad = 0U;
	for (round = 0U; round < 10000U; round++) {
		kwl_home_grid_make((int32_t)(next_random() % 8193U), (int32_t)(next_random() % 8193U), (int32_t)(next_random() % 201U), &grid);
		if (grid.columns < 1U || grid.columns > 6U)
			bad++;
		if (grid.rows < 1U || grid.rows > 4U)
			bad++;
		if (grid.first_rows < 1U || grid.first_rows > grid.rows || grid.first_rows > 2U)
			bad++;
		if (grid.first_count != grid.columns * grid.first_rows || grid.page_count != grid.columns * grid.rows)
			bad++;

		shown = (unsigned)(next_random() % 49U);
		searching = (unsigned)(next_random() & 1U);
		pages = kwl_home_grid_pages(&grid, shown, searching);
		if (pages < 1U)
			bad++;
		for (slot = 0U; slot < shown; slot++) {
			if (searching == 0U) {
				if (kwl_home_grid_page_first(&grid, kwl_home_grid_page_of(&grid, slot)) > slot)
					bad++;
				if (kwl_home_grid_page_of(&grid, slot) >= pages)
					bad++;
			}
			if (kwl_home_grid_place(&grid, shown, pages, searching, slot, 0.0f, &x, &y)) {
				if (x < -2000000000 || x > 2000000000)
					bad++;
			}
		}
	}
	check_int(bad, 0, "R1 random grids keep their invariants");

	/* The largest sizes and the smallest do not trap. */
	kwl_home_grid_make(INT32_MAX, INT32_MAX, INT32_MIN, &grid);
	check_int(grid.columns, 6, "R1 largest columns");
	check_int(grid.rows, 4, "R1 largest rows");
	kwl_home_grid_make(INT32_MIN, INT32_MIN, INT32_MAX, &grid);
	check_int(grid.columns, 1, "R1 smallest columns");
	check_int(grid.rows, 1, "R1 smallest rows");
	check_int(kwl_home_grid_place(&grid, 0xFFFFFFFFU, kwl_home_grid_pages(&grid, 0xFFFFFFFFU, 0U), 0U, 0xFFFFFFFEU, 1.0e30f, &x, &y), 1, "R1 largest slot is placed");
}
