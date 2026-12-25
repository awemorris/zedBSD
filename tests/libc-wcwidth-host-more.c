/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The line typed after a command key of more (more_line_input of
 * userland/base/more/more-search.c), for tests/libc-wcwidth-host-test.c.
 * What more writes is fed to terminal's grid, and the rows are compared with
 * what the screen has to show after a combining mark is erased: on one row,
 * on a row after the first, and after a wide character began a row.  It is
 * built by tests/libc-wcwidth-host-test.sh with the host's headers.
 */

#include "userland/base/more/more.h"
#include "userland/base/common/command.h"
#include "terminal.h"

#include <stdio.h>
#include <string.h>

#define TEST_ROWS 3U

/* A combining mark (U+3099) after a letter (U+304B), and then a backspace. */
#define TEST_TYPED "\xe3\x81\x8b" "\xe3\x82\x99" "\x08" "\n"

/* One line typed on a narrow screen, and the screen it has to leave. */
struct test_line {
	const char *name;
	unsigned columns;
	const char *keys;
	const char *line;
	uint32_t rows[TEST_ROWS][24];
	unsigned cursor_column;
	unsigned cursor_row;
};

unsigned test_more_erase(void);

static const struct test_line lines[] = {
	{ "one row", 20U, TEST_TYPED, "\xe3\x81\x8b",
	  { { '/', 0x304b } }, 3U, 0U },
	{ "wrapped row", 8U, "abcdefghij" TEST_TYPED, "abcdefghij\xe3\x81\x8b",
	  { { '/', 'a', 'b', 'c', 'd', 'e', 'f', 'g' }, { 'h', 'i', 'j', 0x304b } }, 5U, 1U },
	{ "wide character wraps", 8U, "abcdef" TEST_TYPED, "abcdef\xe3\x81\x8b",
	  { { '/', 'a', 'b', 'c', 'd', 'e', 'f' }, { 0x304b } }, 2U, 1U }
};

/* The keys still to be typed, and what more has written. */
static const char *keys_left;
static unsigned char written[512];
static size_t written_length;

static struct more_state state;
static struct terminal_screen screen;

/*
 * Gives the next byte typed.
 */
int
more_key_next(
	struct more_state *more)
{
	(void)more;
	if (*keys_left == '\0')
		return MORE_KEY_NONE;

	/* Succeeded: the byte. */
	return (unsigned char)*keys_left++;
}

/*
 * Keeps what more writes to the screen.
 */
int
command_write_all(
	int descriptor,
	const void *data,
	size_t length)
{
	(void)descriptor;
	if (length > sizeof(written) - written_length)
		return -1;
	memcpy(written + written_length, data, length);
	written_length += length;

	/* Succeeded: all of it. */
	return 0;
}

/*
 * Types each line and tells how many left a wrong line, screen or cursor.
 */
unsigned
test_more_erase(
	void)
{
	const struct test_line *test;
	const struct terminal_cell *cell;
	char text[64];
	size_t index;
	unsigned row;
	unsigned column;
	uint32_t shown;
	unsigned failures;
	int status;
	int wrong;

	failures = 0;
	for (index = 0; index < sizeof(lines) / sizeof(lines[0]); index++) {
		test = &lines[index];

		/* Types the line. */
		memset(&state, 0, sizeof(state));
		state.screen.columns = test->columns;
		keys_left = test->keys;
		written_length = 0;
		status = more_line_input(&state, "/", text, sizeof(text));
		wrong = status != 1 || strcmp(text, test->line) != 0;

		/* Draws what was written, and compares every cell: no mark is left on any. */
		terminal_screen_init(&screen, test->columns, TEST_ROWS);
		terminal_screen_write(&screen, written, written_length);
		for (row = 0; row < TEST_ROWS; row++) {
			for (column = 0; column < test->columns; column++) {
				cell = terminal_screen_cell(&screen, column, row);
				shown = cell->codepoint == ' ' || cell->continuation ? 0 : cell->codepoint;
				if (shown != test->rows[row][column] || cell->marks != 0)
					wrong = 1;
			}
		}
		if (screen.cursor_column != test->cursor_column || screen.cursor_row != test->cursor_row)
			wrong = 1;

		if (wrong) {
			printf("FAIL: more erase of a mark, %s\n", test->name);
			failures++;
		}
	}

	/* Succeeded: the lines that were wrong. */
	return failures;
}
