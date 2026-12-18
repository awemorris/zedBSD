/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pure rules of App Home's grid: how many columns and rows a page of
 * icons has room for on an output of a given size, where the first page's
 * clock sits over its rows, which page an icon is on, and where an icon's
 * top-left corner goes while the pages are at rest or turning.  Nothing here
 * touches the compositor's state, so a host test can run every rule.
 *
 * All lengths are in logical units.  No specification exists for these
 * rules; the values below are the ones the glass look has always used, so
 * that on an output of 864 by 680 or more (with nothing over the grid) the
 * grid is what it was.  A smaller output gets fewer columns and rows, so
 * that the grid stays on it.
 *
 * Every function takes untrusted sizes (an output of any size, any number of
 * icons): none reads or writes outside its arguments, none overflows (the
 * arithmetic is done in 64 bits and the results are brought back into 32
 * bits), and each ends.
 */

#ifndef KWL_HOME_GRID_H
#define KWL_HOME_GRID_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A cell's size and the icon's size inside it. */
#define KWL_HOME_CELL_WIDTH	144
#define KWL_HOME_CELL_HEIGHT	152
#define KWL_HOME_ICON		72

/* The grid ends this far above the output's bottom (over the pages' dots). */
#define KWL_HOME_GRID_BOTTOM	72

/* The most columns and rows a page has, and the most rows the first page has under the clock. */
#define KWL_HOME_COLUMNS_MAX	6
#define KWL_HOME_ROWS_MAX	4
#define KWL_HOME_FIRST_ROWS_MAX	2

/* The least room over the first page's rows for its clock and date. */
#define KWL_HOME_CLOCK_ROOM	96

/*
 * The shape of the pages for one output size and one top band.
 */
struct kwl_home_grid {
	/* The columns a page has room for (1 to 6). */
	unsigned columns;

	/* The rows of a page after the first (1 to 4). */
	unsigned rows;

	/* The first page's rows, under the clock (1 to 2, at most rows). */
	unsigned first_rows;

	/* columns * first_rows. */
	unsigned first_count;

	/* columns * rows. */
	unsigned page_count;

	/* The output's size and the band over the grid (the plain look's bar; 0 for the glass look). */
	int32_t width;
	int32_t height;
	int32_t top;

	/* height - KWL_HOME_GRID_BOTTOM: where the last row ends. */
	int32_t bottom;

	/* The first page's top row's top: bottom - first_rows * KWL_HOME_CELL_HEIGHT. */
	int32_t grid_top;

	/* The clock's baseline: top + (grid_top - top) / 2 + 16. */
	int32_t clock_baseline;

	/* 1 when grid_top - top is at least KWL_HOME_CLOCK_ROOM. */
	unsigned clock_shown;
};

/*
 * Makes the grid of an output.
 *
 * grid must not be NULL.  A width below 0 counts as 0.  columns is width /
 * KWL_HOME_CELL_WIDTH, at least 1 and at most KWL_HOME_COLUMNS_MAX.  rows is
 * (height - top - KWL_HOME_GRID_BOTTOM) / KWL_HOME_CELL_HEIGHT (the quotient
 * truncated towards 0 as C does), at least 1 and at most KWL_HOME_ROWS_MAX.
 * first_rows is 2 when rows is 3 or more, else 1.  The rest follow from the
 * comments of the fields.  grid is always fully written.
 */
void kwl_home_grid_make(int32_t width, int32_t height, int32_t top, struct kwl_home_grid *grid);

/*
 * Counts the pages for shown icons.  A search (searching is not 0) has one
 * page; so does a list that fits the first page.  Otherwise it is 1 plus
 * the pages that the icons after the first page fill (a last page may be
 * partly full).
 */
unsigned kwl_home_grid_pages(const struct kwl_home_grid *grid, unsigned shown, unsigned searching);

/*
 * Tells the page an icon's slot is on: 0 for a slot below first_count, else
 * 1 plus (slot - first_count) / page_count.
 */
unsigned kwl_home_grid_page_of(const struct kwl_home_grid *grid, unsigned slot);

/*
 * Tells the slot of a page's first icon: 0 for page 0, else first_count +
 * (page - 1) * page_count.
 */
unsigned kwl_home_grid_page_first(const struct kwl_home_grid *grid, unsigned page);

/*
 * Places an icon's slot (of shown icons, in pages pages) with the pages at
 * position (the page shown; fractional while turning or dragged).  Returns 1
 * with *x and *y the icon's top-left corner, or 0 when the slot has no place:
 * it is not below shown, or a search's result has no room (a search has one
 * page of page_count icons), or it is on a page the pages do not have.  A
 * slot with no place is not drawn and not hit.
 *
 * A page's icons are centred across the output in min(shown, columns)
 * columns and end at bottom, the page's last row at the bottom.  x and y
 * must not be NULL.
 */
int kwl_home_grid_place(const struct kwl_home_grid *grid, unsigned shown, unsigned pages, unsigned searching, unsigned slot, float position, int32_t *x, int32_t *y);

#ifdef __cplusplus
}
#endif

#endif /* KWL_HOME_GRID_H */
