/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the reader of the PC/AT early console's screen record.
 *
 * It links the real early-screen.c, built with PCAT_EARLY_SCREEN_TEST_HOOK,
 * and gives it a record of its own.  The hook runs in the middle of every
 * try of a copy, so a case can change the record while it is being read.
 * One case per process:
 *
 *   pcat-early-screen-host-test E1 .. E14
 *
 * The expected values come from the header's contract, not from the output
 * of the reader: the pattern of the cells is a fixed formula, and what lands
 * in the target is the same formula in the grid's rows of 80 columns.
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "drivers/platform/pcat/graphics/early-screen.h"

#define SENTINEL	0x1234U

/* The target's grid is 80 columns; the array holds more rows than any grid. */
#define TARGET_COLUMNS	80U
#define TARGET_ROWS	40U

#define FB_PHYSICAL	0xc0000000ULL
#define FB_WIDTH	1920U
#define FB_HEIGHT	1080U
#define FB_STRIDE	1920U
#define FB_ORIGIN_X	480U
#define FB_ORIGIN_Y	166U
#define FB_CELL_WIDTH	12U
#define FB_CELL_HEIGHT	22U

/* The rows of the console's grid on a large screen and on a 640x480 one. */
#define ROWS_GALLANT	34U
#define ROWS_VGA	30U

static struct pcat_early_screen record;
static struct pcat_early_screen_copy scratch;
static uint16_t target_cells[TARGET_COLUMNS * TARGET_ROWS];
static struct pcat_early_screen_target target;
static unsigned cursor_row_out;
static unsigned cursor_column_out;
static unsigned grid_rows = ROWS_GALLANT;
static int failures;
static const char *case_name;

/* What the hook does, chosen by the case. */
enum hook_mode {
	HOOK_NONE,
	HOOK_ADVANCE_ALWAYS,
	HOOK_ADVANCE_FIRST,
	HOOK_MOVE_FIRST
};
static enum hook_mode hook_mode;

#define CHECK(cond, ...) \
	do { \
		if (!(cond)) { \
			printf("FAIL %s: ", case_name); \
			printf(__VA_ARGS__); \
			printf("\n"); \
			failures++; \
		} \
	} while (0)

/* The cell the record holds at one place in a valid record. */
static uint16_t
pattern(unsigned row, unsigned column)
{
	return (uint16_t)((row * 80U + column) & 0x7f7fU);
}

/* Fills the record with a valid one of grid_rows rows: sequence 2, drawn, cursor (15,0). */
static void
valid_record(void)
{
	unsigned row;
	unsigned column;

	memset(&record, 0, sizeof(record));
	record.version = PCAT_EARLY_SCREEN_VERSION;
	record.sequence = 2U;
	record.drawn = 1U;
	record.cursor_row = 15U;
	record.cursor_column = 0U;
	record.physical = FB_PHYSICAL;
	record.width = FB_WIDTH;
	record.height = FB_HEIGHT;
	record.stride = FB_STRIDE;
	record.rgbx = 0U;
	record.origin_x = FB_ORIGIN_X;
	record.origin_y = FB_ORIGIN_Y;
	record.rows = grid_rows;
	record.cell_width = FB_CELL_WIDTH;
	record.cell_height = FB_CELL_HEIGHT;
	for (row = 0; row < PCAT_EARLY_SCREEN_ROWS; row++) {
		for (column = 0; column < PCAT_EARLY_SCREEN_COLUMNS; column++)
			record.cells[row * 80U + column] = pattern(row, column);
	}
}

/* Fills the target with the sentinel and describes the kernel's side. */
static void
valid_target(void)
{
	unsigned index;

	for (index = 0; index < TARGET_COLUMNS * TARGET_ROWS; index++)
		target_cells[index] = SENTINEL;
	memset(&target, 0, sizeof(target));
	target.physical = FB_PHYSICAL;
	target.width = FB_WIDTH;
	target.height = FB_HEIGHT;
	target.stride = FB_STRIDE;
	target.rgbx = 0;
	target.origin_x = FB_ORIGIN_X;
	target.origin_y = FB_ORIGIN_Y;
	target.cell_width = FB_CELL_WIDTH;
	target.cell_height = FB_CELL_HEIGHT;
	target.columns = TARGET_COLUMNS;
	target.rows = grid_rows;
	target.cells = target_cells;
	cursor_row_out = 7777U;
	cursor_column_out = 8888U;
}

/* Counts the target cells that are not the sentinel. */
static unsigned
target_changed(void)
{
	unsigned index;
	unsigned count;

	count = 0;
	for (index = 0; index < TARGET_COLUMNS * TARGET_ROWS; index++) {
		if (target_cells[index] != SENTINEL)
			count++;
	}
	return count;
}

/* Calls the reader with the case's record and target. */
static enum pcat_early_screen_result
take(void)
{
	return drv_pcat_early_screen_take(&record, &target, &scratch,
	    &cursor_row_out, &cursor_column_out);
}

/* The target and the cursor outputs are as they were before a failed take. */
static void
check_untouched(void)
{
	CHECK(target_changed() == 0U, "the target was written (%u cells)", target_changed());
	CHECK(cursor_row_out == 7777U, "cursor row written: %u", cursor_row_out);
	CHECK(cursor_column_out == 8888U, "cursor column written: %u", cursor_column_out);
}

/* Called by the reader in the middle of every try. */
void
pcat_early_screen_test_hook(unsigned try_index)
{
	unsigned column;

	if (hook_mode == HOOK_ADVANCE_ALWAYS) {
		record.sequence += 2U;
	} else if (hook_mode == HOOK_ADVANCE_FIRST) {
		if (try_index == 0U)
			record.sequence += 2U;
	} else if (hook_mode == HOOK_MOVE_FIRST) {
		if (try_index == 0U) {
			record.cursor_row = 16U;
			record.cursor_column = 0U;
			for (column = 0; column < PCAT_EARLY_SCREEN_COLUMNS; column++)
				record.cells[16U * 80U + column] = (uint16_t)(0x4000U + column);
			record.sequence += 2U;
		}
	}
}

/* The target holds the grid's rows of the record's cells and the sentinel elsewhere. */
static void
check_top_left_copied(void)
{
	unsigned row;
	unsigned column;
	unsigned bad;
	uint16_t want;

	bad = 0;
	for (row = 0; row < TARGET_ROWS; row++) {
		for (column = 0; column < TARGET_COLUMNS; column++) {
			if (row < grid_rows)
				want = pattern(row, column);
			else
				want = SENTINEL;
			if (target_cells[row * TARGET_COLUMNS + column] != want)
				bad++;
		}
	}
	CHECK(bad == 0U, "%u cells differ from the expected layout", bad);
}

/* E1: a valid record of 34 and of 30 rows is copied; the rows past it stay. */
static void
e1(void)
{
	static const unsigned sizes[2] = { ROWS_GALLANT, ROWS_VGA };
	enum pcat_early_screen_result result;
	unsigned which;

	for (which = 0; which < 2U; which++) {
		grid_rows = sizes[which];
		valid_record();
		valid_target();
		result = take();
		CHECK(result == PCAT_EARLY_SCREEN_KEPT, "%u rows: result %d", grid_rows, (int)result);
		CHECK(cursor_row_out == 15U, "%u rows: cursor row %u", grid_rows, cursor_row_out);
		CHECK(cursor_column_out == 0U, "%u rows: cursor column %u", grid_rows, cursor_column_out);
		check_top_left_copied();
	}
}

/* E2: no record at all. */
static void
e2(void)
{
	enum pcat_early_screen_result result;

	valid_record();
	valid_target();
	result = drv_pcat_early_screen_take(NULL, &target, &scratch,
	    &cursor_row_out, &cursor_column_out);
	CHECK(result == PCAT_EARLY_SCREEN_ABSENT, "result %d", (int)result);
	check_untouched();
}

/* E3: another version, or none yet. */
static void
e3(void)
{
	enum pcat_early_screen_result result;

	valid_record();
	valid_target();
	record.version = 0U;
	result = take();
	CHECK(result == PCAT_EARLY_SCREEN_ABSENT, "version 0: result %d", (int)result);
	check_untouched();

	valid_record();
	record.version = 1U;
	result = take();
	CHECK(result == PCAT_EARLY_SCREEN_ABSENT, "version 1: result %d", (int)result);
	check_untouched();

	valid_record();
	record.version = 3U;
	result = take();
	CHECK(result == PCAT_EARLY_SCREEN_ABSENT, "version 3: result %d", (int)result);
	check_untouched();
}

/* E4: the console did not draw its cells. */
static void
e4(void)
{
	enum pcat_early_screen_result result;

	valid_record();
	valid_target();
	record.drawn = 0U;
	result = take();
	CHECK(result == PCAT_EARLY_SCREEN_NOT_DRAWN, "result %d", (int)result);
	check_untouched();
}

/* E5: the early console drew on another framebuffer, from another corner or in another grid. */
static void
e5(void)
{
	enum pcat_early_screen_result result;
	unsigned which;

	/* One field differs at a time. */
	for (which = 0; which < 10U; which++) {
		valid_record();
		valid_target();
		if (which == 0U)
			record.physical += 0x1000U;
		else if (which == 1U)
			record.width += 8U;
		else if (which == 2U)
			record.height += 16U;
		else if (which == 3U)
			record.stride += 8U;
		else if (which == 4U)
			record.rgbx = 1U;
		else if (which == 5U)
			record.origin_x += 8U;
		else if (which == 6U)
			record.origin_y += 16U;
		else if (which == 7U)
			record.rows = ROWS_VGA;
		else if (which == 8U)
			target.columns = 79U;
		else
			target.columns = 81U;
		result = take();
		CHECK(result == PCAT_EARLY_SCREEN_OTHER, "field %u: result %d", which, (int)result);
		check_untouched();
	}
}

/* E6a: a cursor row past the last row of the record. */
static void
e6a(void)
{
	static const unsigned sizes[2] = { ROWS_GALLANT, ROWS_VGA };
	enum pcat_early_screen_result result;
	unsigned which;

	for (which = 0; which < 2U; which++) {
		grid_rows = sizes[which];
		valid_record();
		valid_target();
		record.cursor_row = grid_rows;
		result = take();
		CHECK(result == PCAT_EARLY_SCREEN_OTHER, "%u rows: result %d", grid_rows, (int)result);
		check_untouched();
	}
}

/* E6b: a cursor column past the last column. */
static void
e6b(void)
{
	enum pcat_early_screen_result result;

	valid_record();
	valid_target();
	record.cursor_column = 80U;
	result = take();
	CHECK(result == PCAT_EARLY_SCREEN_OTHER, "result %d", (int)result);
	check_untouched();
}

/* E7: a record of no rows or of more rows than the record holds. */
static void
e7(void)
{
	static const unsigned sizes[2] = { 0U, 35U };
	enum pcat_early_screen_result result;
	unsigned which;

	/* The target agrees, so that the range alone refuses it. */
	for (which = 0; which < 2U; which++) {
		valid_record();
		valid_target();
		record.rows = sizes[which];
		target.rows = sizes[which];
		record.cursor_row = 0U;
		result = take();
		CHECK(result == PCAT_EARLY_SCREEN_OTHER, "%u rows: result %d", sizes[which], (int)result);
		check_untouched();
	}
}

/* E8: a write is in progress (sequence odd). */
static void
e8(void)
{
	enum pcat_early_screen_result result;

	valid_record();
	valid_target();
	record.sequence = 3U;
	result = take();
	CHECK(result == PCAT_EARLY_SCREEN_BUSY, "result %d", (int)result);
	check_untouched();
}

/* E9: the record changes in the middle of every try. */
static void
e9(void)
{
	enum pcat_early_screen_result result;

	valid_record();
	valid_target();
	hook_mode = HOOK_ADVANCE_ALWAYS;
	result = take();
	CHECK(result == PCAT_EARLY_SCREEN_BUSY, "result %d", (int)result);
	check_untouched();
}

/* E10: the record changes in the middle of the first try only. */
static void
e10(void)
{
	enum pcat_early_screen_result result;

	valid_record();
	valid_target();
	hook_mode = HOOK_ADVANCE_FIRST;
	result = take();
	CHECK(result == PCAT_EARLY_SCREEN_KEPT, "result %d", (int)result);
	CHECK(cursor_row_out == 15U, "cursor row %u", cursor_row_out);
	check_top_left_copied();
}

/* E11: the words the log uses. */
static void
e11(void)
{
	CHECK(strcmp(drv_pcat_early_screen_result_name(PCAT_EARLY_SCREEN_KEPT), "kept") == 0, "kept");
	CHECK(strcmp(drv_pcat_early_screen_result_name(PCAT_EARLY_SCREEN_ABSENT), "absent") == 0, "absent");
	CHECK(strcmp(drv_pcat_early_screen_result_name(PCAT_EARLY_SCREEN_NOT_DRAWN), "not drawn") == 0, "not drawn");
	CHECK(strcmp(drv_pcat_early_screen_result_name(PCAT_EARLY_SCREEN_OTHER), "other") == 0, "other");
	CHECK(strcmp(drv_pcat_early_screen_result_name(PCAT_EARLY_SCREEN_BUSY), "busy") == 0, "busy");
	CHECK(strcmp(drv_pcat_early_screen_result_name((enum pcat_early_screen_result)99), "unknown") == 0, "99");
	CHECK(strcmp(drv_pcat_early_screen_result_name((enum pcat_early_screen_result)-1), "unknown") == 0, "-1");
}

/* E12: the cursor and a row change in the middle of the first try; the copy that is kept is the second. */
static void
e12(void)
{
	enum pcat_early_screen_result result;
	unsigned column;

	valid_record();
	valid_target();
	hook_mode = HOOK_MOVE_FIRST;
	result = take();
	CHECK(result == PCAT_EARLY_SCREEN_KEPT, "result %d", (int)result);
	CHECK(cursor_row_out == 16U, "cursor row %u", cursor_row_out);
	CHECK(cursor_column_out == 0U, "cursor column %u", cursor_column_out);

	/* Row 16 is the new value, in every column. */
	for (column = 0; column < PCAT_EARLY_SCREEN_COLUMNS; column++) {
		CHECK(target_cells[16U * TARGET_COLUMNS + column] == (uint16_t)(0x4000U + column),
		    "row 16 column %u is 0x%04x", column, target_cells[16U * TARGET_COLUMNS + column]);
	}
}

/* E13: the kernel draws cells of another size than the early console. */
static void
e13(void)
{
	enum pcat_early_screen_result result;

	valid_record();
	valid_target();
	target.cell_width = 8U;
	result = take();
	CHECK(result == PCAT_EARLY_SCREEN_OTHER, "width: result %d", (int)result);
	check_untouched();

	valid_record();
	valid_target();
	target.cell_height = 16U;
	result = take();
	CHECK(result == PCAT_EARLY_SCREEN_OTHER, "height: result %d", (int)result);
	check_untouched();
}

/* E14: a missing argument is refused, and nothing is dereferenced. */
static void
e14(void)
{
	enum pcat_early_screen_result result;
	struct pcat_early_screen_target no_cells;

	valid_record();
	valid_target();
	result = drv_pcat_early_screen_take(&record, NULL, &scratch,
	    &cursor_row_out, &cursor_column_out);
	CHECK(result == PCAT_EARLY_SCREEN_ABSENT, "target NULL: result %d", (int)result);

	no_cells = target;
	no_cells.cells = NULL;
	result = drv_pcat_early_screen_take(&record, &no_cells, &scratch,
	    &cursor_row_out, &cursor_column_out);
	CHECK(result == PCAT_EARLY_SCREEN_ABSENT, "cells NULL: result %d", (int)result);

	result = drv_pcat_early_screen_take(&record, &target, NULL,
	    &cursor_row_out, &cursor_column_out);
	CHECK(result == PCAT_EARLY_SCREEN_ABSENT, "scratch NULL: result %d", (int)result);

	result = drv_pcat_early_screen_take(&record, &target, &scratch,
	    NULL, &cursor_column_out);
	CHECK(result == PCAT_EARLY_SCREEN_ABSENT, "cursor row NULL: result %d", (int)result);

	result = drv_pcat_early_screen_take(&record, &target, &scratch,
	    &cursor_row_out, NULL);
	CHECK(result == PCAT_EARLY_SCREEN_ABSENT, "cursor column NULL: result %d", (int)result);
	check_untouched();
}

int
main(int argc, char **argv)
{
	if (argc < 2) {
		printf("usage: %s E1..E14\n", argv[0]);
		return 2;
	}
	case_name = argv[1];
	if (strcmp(case_name, "E1") == 0)
		e1();
	else if (strcmp(case_name, "E2") == 0)
		e2();
	else if (strcmp(case_name, "E3") == 0)
		e3();
	else if (strcmp(case_name, "E4") == 0)
		e4();
	else if (strcmp(case_name, "E5") == 0)
		e5();
	else if (strcmp(case_name, "E6a") == 0)
		e6a();
	else if (strcmp(case_name, "E6b") == 0)
		e6b();
	else if (strcmp(case_name, "E7") == 0)
		e7();
	else if (strcmp(case_name, "E8") == 0)
		e8();
	else if (strcmp(case_name, "E9") == 0)
		e9();
	else if (strcmp(case_name, "E10") == 0)
		e10();
	else if (strcmp(case_name, "E11") == 0)
		e11();
	else if (strcmp(case_name, "E12") == 0)
		e12();
	else if (strcmp(case_name, "E13") == 0)
		e13();
	else if (strcmp(case_name, "E14") == 0)
		e14();
	else {
		printf("unknown case %s\n", case_name);
		return 2;
	}
	if (failures != 0)
		return 1;
	printf("PASS %s\n", case_name);
	fflush(stdout);
	return 0;
}
