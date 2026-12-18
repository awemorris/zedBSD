/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pure rules of App Home's grid (see home-grid.h).
 */

#include "home-grid.h"

#include <stddef.h>

static int32_t grid_to_int32(int64_t value);
static unsigned grid_clamp(int64_t value, int64_t least, int64_t most);

/*
 * Makes the grid of an output.
 *
 * See the header for the rules.
 */
void
kwl_home_grid_make(
	int32_t width,
	int32_t height,
	int32_t top,
	struct kwl_home_grid *grid)
{
	int64_t wide;
	int64_t room;
	int64_t bottom;
	int64_t grid_top;
	int64_t space;

	/* A width below 0 is no width. */
	wide = width;
	if (wide < 0)
		wide = 0;

	/* The columns that fit across, at least one and at most the most. */
	grid->columns = grid_clamp(wide / KWL_HOME_CELL_WIDTH, 1, KWL_HOME_COLUMNS_MAX);

	/* The rows that fit between the band and the bottom margin, truncated towards 0. */
	room = (int64_t)height - (int64_t)top - KWL_HOME_GRID_BOTTOM;
	grid->rows = grid_clamp(room / KWL_HOME_CELL_HEIGHT, 1, KWL_HOME_ROWS_MAX);

	/* The first page gives its top to the clock: two rows when a page has three or more, else one. */
	grid->first_rows = 1U;
	if (grid->rows >= 3U)
		grid->first_rows = KWL_HOME_FIRST_ROWS_MAX;

	/* How many icons the first page and the others hold. */
	grid->first_count = grid->columns * grid->first_rows;
	grid->page_count = grid->columns * grid->rows;

	/* The sizes the grid was made for. */
	grid->width = (int32_t)wide;
	grid->height = height;
	grid->top = top;

	/* The rows end at the bottom margin, and the first page's rows start the room for the clock. */
	bottom = (int64_t)height - KWL_HOME_GRID_BOTTOM;
	grid_top = bottom - (int64_t)grid->first_rows * KWL_HOME_CELL_HEIGHT;
	grid->bottom = grid_to_int32(bottom);
	grid->grid_top = grid_to_int32(grid_top);

	/* The clock sits in the middle of the room over the first page's rows, when the room is enough. */
	space = grid_top - (int64_t)top;
	grid->clock_baseline = grid_to_int32((int64_t)top + space / 2 + 16);
	grid->clock_shown = 0U;
	if (space >= KWL_HOME_CLOCK_ROOM)
		grid->clock_shown = 1U;
}

/*
 * Counts the pages for shown icons.
 *
 * See the header for the rule.
 */
unsigned
kwl_home_grid_pages(
	const struct kwl_home_grid *grid,
	unsigned shown,
	unsigned searching)
{
	uint64_t more;

	/* A search has one page, and so has a list that fits the first. */
	if (searching != 0U || shown <= grid->first_count)
		return 1U;

	/* The first page and as many more as the rest fills, the last partly. */
	more = (uint64_t)(shown - grid->first_count);
	return 1U + (unsigned)((more + grid->page_count - 1U) / grid->page_count);
}

/*
 * Tells the page an icon's slot is on.
 *
 * See the header for the rule.
 */
unsigned
kwl_home_grid_page_of(
	const struct kwl_home_grid *grid,
	unsigned slot)
{
	/* The first page's icons. */
	if (slot < grid->first_count)
		return 0U;

	/* One of the later pages. */
	return 1U + (slot - grid->first_count) / grid->page_count;
}

/*
 * Tells the slot of a page's first icon.
 *
 * See the header for the rule.
 */
unsigned
kwl_home_grid_page_first(
	const struct kwl_home_grid *grid,
	unsigned page)
{
	/* The first page starts with the first icon. */
	if (page == 0U)
		return 0U;

	/* After the first page and the full pages before it. */
	return (unsigned)((uint64_t)grid->first_count + (uint64_t)(page - 1U) * grid->page_count);
}

/*
 * Places an icon's slot.
 *
 * See the header for the rules.
 */
int
kwl_home_grid_place(
	const struct kwl_home_grid *grid,
	unsigned shown,
	unsigned pages,
	unsigned searching,
	unsigned slot,
	float position,
	int32_t *x,
	int32_t *y)
{
	uint64_t first;
	uint64_t room;
	uint64_t in_page;
	uint64_t place;
	uint64_t columns;
	uint64_t rows;
	unsigned page;
	int64_t left;
	int64_t shift;
	float moved;

	/* A slot that is not shown has no place. */
	if (slot >= shown)
		return 0;

	/* Its page, and how many icons the page can hold. */
	page = 0U;
	first = 0U;
	room = grid->page_count;
	if (searching == 0U) {
		page = kwl_home_grid_page_of(grid, slot);
		first = kwl_home_grid_page_first(grid, page);
		if (page == 0U)
			room = grid->first_count;
	}

	/* A page the pages do not have, or a search's result with no room, has no place. */
	if (page >= pages)
		return 0;
	in_page = (uint64_t)shown - first;
	if (in_page > room)
		in_page = room;
	if ((uint64_t)slot - first >= in_page)
		return 0;
	place = (uint64_t)slot - first;

	/* The columns the icons are centred in: all of them, or fewer when there are fewer icons. */
	columns = grid->columns;
	if ((uint64_t)shown < columns)
		columns = shown;
	left = ((int64_t)grid->width - (int64_t)columns * KWL_HOME_CELL_WIDTH) / 2;

	/* The page's rows, the last of them at the bottom. */
	rows = (in_page + columns - 1U) / columns;

	/* The page's shift: a screen's width from the next, moving with the position. */
	moved = ((float)page - position) * (float)grid->width;
	if (moved != moved)
		moved = 0.0f;
	if (moved > 2.0e9f)
		moved = 2.0e9f;
	if (moved < -2.0e9f)
		moved = -2.0e9f;
	shift = (int64_t)moved;

	/* The icon's top-left corner, centred in its cell. */
	*x = grid_to_int32(shift + left + (int64_t)(place % columns) * KWL_HOME_CELL_WIDTH + (KWL_HOME_CELL_WIDTH - KWL_HOME_ICON) / 2);
	*y = grid_to_int32((int64_t)grid->bottom - (int64_t)(rows - place / columns) * KWL_HOME_CELL_HEIGHT + 20);
	return 1;
}

/*
 * Brings a 64-bit value into 32 bits, cutting it at the ends.
 */
static int32_t
grid_to_int32(
	int64_t value)
{
	/* Cuts a value too large. */
	if (value > (int64_t)INT32_MAX)
		return INT32_MAX;

	/* Cuts a value too small. */
	if (value < (int64_t)INT32_MIN)
		return INT32_MIN;

	return (int32_t)value;
}

/*
 * Keeps a value between two ends.
 */
static unsigned
grid_clamp(
	int64_t value,
	int64_t least,
	int64_t most)
{
	/* Below the least. */
	if (value < least)
		return (unsigned)least;

	/* Above the most. */
	if (value > most)
		return (unsigned)most;

	return (unsigned)value;
}
