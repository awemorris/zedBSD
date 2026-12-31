/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks what the text console erases for the sequences that end in J and K.
 *
 * The functions of the terminal driver are included as they are built (the
 * script beside this file cuts them out).  The screen is a small grid of
 * characters, filled before each case, with the cursor in its middle.  The
 * expected screens are worked out by hand from ECMA-48 (ED and EL).
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "kern/text-display.h"
#include "kern/tty/tty-csi.h"

#define TTY_VT_COUNT		4U
#define CONSOLE_BLANK_MAX	256U
#define ROWS			3U
#define COLUMNS			5U

static struct tty_csi_parser console_escape[TTY_VT_COUNT];
static struct tty_csi_attribute console_attribute[TTY_VT_COUNT];
static unsigned console_attribute_marked[TTY_VT_COUNT];

/* The screen, its rows one after another, and the cursor. */
static char grid[ROWS * COLUMNS + 1U];
static unsigned cursor_row;
static unsigned cursor_column;

/* Reports the size of the grid. */
void
kern_text_get_size(
	unsigned *columns,
	unsigned *rows)
{
	*columns = COLUMNS;
	*rows = ROWS;
}

/* Reports the cursor. */
void
kern_text_get_cursor(
	unsigned *row,
	unsigned *column,
	int *shown)
{
	*row = cursor_row;
	*column = cursor_column;
	*shown = 1;
}

/* Moves the cursor. */
int
kern_text_set_cursor(
	unsigned row,
	unsigned column)
{
	cursor_row = row;
	cursor_column = column;
	return 1;
}

/* Puts text on one row; the cursor ends after it, as a board may leave it. */
void
kern_text_write(
	unsigned row,
	unsigned column,
	uint8_t attribute,
	const char *utf8)
{
	(void)attribute;
	while (*utf8 != '\0' && row < ROWS && column < COLUMNS) {
		grid[row * COLUMNS + column] = *utf8;
		column++;
		utf8++;
	}
	cursor_row = row;
	cursor_column = column;
}

#include EXTRACTED

/* Sends one sequence to a full screen and tells whether the screen and the cursor are as expected. */
static int
erases(
	const char *sequence,
	const char *expected,
	unsigned row,
	unsigned column)
{
	enum tty_csi_result result;

	memcpy(grid, "abcdefghijklmno", sizeof(grid));
	cursor_row = 1;
	cursor_column = 2;
	tty_csi_reset(&console_escape[0]);
	result = TTY_CSI_PENDING;
	while (*sequence != '\0') {
		result = tty_csi_feed(&console_escape[0], (unsigned char)*sequence);
		sequence++;
	}

	/* The last byte ends the sequence. */
	if (result != TTY_CSI_COMMAND)
		return 0;
	tty_console_csi(0U);
	if (cursor_row != row || cursor_column != column)
		return 0;
	return strcmp(grid, expected) == 0;
}

int
main(
	void)
{
	static const struct {
		const char *sequence;
		const char *expected;
		unsigned row;
		unsigned column;
	} cases[] = {
		{ "\033[J", "abcdefg        ", 1, 2 },
		{ "\033[0J", "abcdefg        ", 1, 2 },
		{ "\033[2J", "               ", 0, 0 },
		{ "\033[2K", "abcde     klmno", 1, 2 },
	};
	size_t index;
	int passed;

	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		passed = erases(cases[index].sequence, cases[index].expected, cases[index].row, cases[index].column);
		if (!passed) {
			printf("tty-console-erase-host-test: FAIL (case %u: \"%s\")\n", (unsigned)index, grid);
			return 1;
		}
	}

	printf("tty-console-erase-host-test: ok\n");
	return 0;
}
