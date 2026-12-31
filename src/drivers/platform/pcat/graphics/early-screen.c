/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The reader of the PC/AT early console's screen record.
 *
 * It depends on nothing but the C library's integer and size types, so the
 * host test builds it by itself.
 */

#include <stddef.h>
#include <stdint.h>

#include "early-screen.h"

static int early_screen_copy_once(const volatile struct pcat_early_screen *screen, struct pcat_early_screen_copy *scratch, unsigned try_index);

/*
 * Copies the early console's cells into the target's grid and reports its
 * cursor.
 *
 * The record keeps changing while the early console prints, so the cells go
 * through a local copy that is taken only while the record's sequence is the
 * same even value before and after, and the target is written only from a
 * copy that passed every check.
 */
enum pcat_early_screen_result
drv_pcat_early_screen_take(
	const volatile struct pcat_early_screen *screen,
	const struct pcat_early_screen_target *target,
	struct pcat_early_screen_copy *scratch,
	unsigned *cursor_row,
	unsigned *cursor_column)
{
	uint32_t version;
	uint32_t origin_x;
	uint32_t origin_y;
	uint32_t rows;
	uint32_t row;
	uint32_t column;
	uint32_t value;
	uint64_t physical;
	unsigned try_index;
	int copied;

	/* Refuses a missing record, target, scratch or cursor output. */
	if (screen == NULL)
		return PCAT_EARLY_SCREEN_ABSENT;
	if (target == NULL)
		return PCAT_EARLY_SCREEN_ABSENT;
	if (target->cells == NULL)
		return PCAT_EARLY_SCREEN_ABSENT;
	if (scratch == NULL)
		return PCAT_EARLY_SCREEN_ABSENT;
	if (cursor_row == NULL)
		return PCAT_EARLY_SCREEN_ABSENT;
	if (cursor_column == NULL)
		return PCAT_EARLY_SCREEN_ABSENT;

	/* Accepts only the record layout this reader knows. */
	version = screen->version;
	if (version != PCAT_EARLY_SCREEN_VERSION)
		return PCAT_EARLY_SCREEN_ABSENT;

	/*
	 * Checks that the early console drew on the framebuffer the kernel
	 * draws on, from the same corner, in cells of the same size.  These
	 * fields are written once, before any output, so they need no
	 * sequence.
	 */
	origin_x = screen->origin_x;
	origin_y = screen->origin_y;
	if (origin_x != target->origin_x)
		return PCAT_EARLY_SCREEN_OTHER;
	if (origin_y != target->origin_y)
		return PCAT_EARLY_SCREEN_OTHER;

	physical = screen->physical;
	if (physical != target->physical)
		return PCAT_EARLY_SCREEN_OTHER;

	value = screen->width;
	if (value != target->width)
		return PCAT_EARLY_SCREEN_OTHER;

	value = screen->height;
	if (value != target->height)
		return PCAT_EARLY_SCREEN_OTHER;

	value = screen->stride;
	if (value != target->stride)
		return PCAT_EARLY_SCREEN_OTHER;

	value = screen->rgbx;
	if (target->rgbx != 0) {
		if (value != 1U)
			return PCAT_EARLY_SCREEN_OTHER;
	} else {
		if (value != 0U)
			return PCAT_EARLY_SCREEN_OTHER;
	}

	value = screen->cell_width;
	if (value != target->cell_width)
		return PCAT_EARLY_SCREEN_OTHER;

	value = screen->cell_height;
	if (value != target->cell_height)
		return PCAT_EARLY_SCREEN_OTHER;

	/* Refuses another grid, and a row count the record cannot hold. */
	rows = screen->rows;
	if (rows != target->rows)
		return PCAT_EARLY_SCREEN_OTHER;
	if (rows == 0U || rows > PCAT_EARLY_SCREEN_ROWS)
		return PCAT_EARLY_SCREEN_OTHER;
	if (target->columns != PCAT_EARLY_SCREEN_COLUMNS)
		return PCAT_EARLY_SCREEN_OTHER;

	/* Tries for one consistent copy, without waiting between tries. */
	copied = 0;
	for (try_index = 0;
	     try_index < PCAT_EARLY_SCREEN_COPY_TRIES;
	     try_index++) {
		copied = early_screen_copy_once(screen, scratch, try_index);
		if (copied)
			break;
	}

	/* Gives up when the early console was writing in every try. */
	if (!copied)
		return PCAT_EARLY_SCREEN_BUSY;

	/* Judges the copy, not the live record, which may have moved on. */
	if (scratch->drawn != 1U)
		return PCAT_EARLY_SCREEN_NOT_DRAWN;
	if (scratch->cursor_row >= rows)
		return PCAT_EARLY_SCREEN_OTHER;
	if (scratch->cursor_column >= PCAT_EARLY_SCREEN_COLUMNS)
		return PCAT_EARLY_SCREEN_OTHER;

	/* Writes the copied rows of cells into the target's grid. */
	for (row = 0; row < rows; row++) {
		for (column = 0; column < PCAT_EARLY_SCREEN_COLUMNS; column++) {
			target->cells[row * PCAT_EARLY_SCREEN_COLUMNS + column] =
			    scratch->cells[row * PCAT_EARLY_SCREEN_COLUMNS + column];
		}
	}

	/* Reports where the early console's next character goes. */
	*cursor_row = scratch->cursor_row;
	*cursor_column = scratch->cursor_column;

	return PCAT_EARLY_SCREEN_KEPT;
}

/*
 * Reports the word the log uses for a result.
 */
const char *
drv_pcat_early_screen_result_name(
	enum pcat_early_screen_result result)
{
	/* Names each result; an unknown value gets its own word. */
	switch (result) {
	case PCAT_EARLY_SCREEN_KEPT:
		return "kept";
	case PCAT_EARLY_SCREEN_ABSENT:
		return "absent";
	case PCAT_EARLY_SCREEN_NOT_DRAWN:
		return "not drawn";
	case PCAT_EARLY_SCREEN_OTHER:
		return "other";
	case PCAT_EARLY_SCREEN_BUSY:
		return "busy";
	default:
		break;
	}

	return "unknown";
}

/*
 * Tries once to copy the changing part of the record into the scratch.
 *
 * Succeeds when the sequence was even before the copy and the same after it;
 * the copy is then what the early console held at one moment.  The order of
 * the reads is part of the contract: the sequence first, then the cursor and
 * the rows, a fence, and the sequence again.
 */
static int
early_screen_copy_once(
	const volatile struct pcat_early_screen *screen,
	struct pcat_early_screen_copy *scratch,
	unsigned try_index)
{
	uint32_t before;
	uint32_t after;
	unsigned index;

	/* The sequence before the copy; an odd value means a write is going on. */
	before = __atomic_load_n(&screen->sequence, __ATOMIC_ACQUIRE);
	if ((before & 1U) != 0U)
		return 0;

	/* Reads the cursor and the drawn flag. */
	scratch->drawn = screen->drawn;
	scratch->cursor_row = screen->cursor_row;
	scratch->cursor_column = screen->cursor_column;

	/* Reads the first row of cells. */
	for (index = 0; index < PCAT_EARLY_SCREEN_COLUMNS; index++)
		scratch->cells[index] = screen->cells[index];

#ifdef PCAT_EARLY_SCREEN_TEST_HOOK
	/* Lets the host test change the record in the middle of a copy. */
	pcat_early_screen_test_hook(try_index);
#else
	(void)try_index;
#endif

	/* Reads the other rows of cells. */
	for (index = PCAT_EARLY_SCREEN_COLUMNS;
	     index < PCAT_EARLY_SCREEN_CELLS;
	     index++) {
		scratch->cells[index] = screen->cells[index];
	}

	/* The sequence after the copy; the same value means nothing changed. */
	__atomic_thread_fence(__ATOMIC_ACQUIRE);
	after = __atomic_load_n(&screen->sequence, __ATOMIC_RELAXED);
	if (before != after)
		return 0;

	return 1;
}
