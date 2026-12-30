/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The line editor (userland/base/libedit/readline.c, whose parts are static)
 * for tests/libc-wcwidth-host-test.c: its width of a character, and what it
 * writes when a line with combining marks changes.  That is fed to terminal's
 * grid, and every cell and the cursor are compared with what the screen has
 * to show.  It is built by tests/libc-wcwidth-host-test.sh with the host's
 * headers.
 */

#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

/* The editor writes to the test, on a terminal of the width the test gives. */
static ssize_t test_write(int descriptor, const void *data, size_t length);
static int test_ioctl(int descriptor, unsigned long request, struct winsize *size);

#define write test_write
#define ioctl test_ioctl
#include "userland/base/libedit/readline.c"
#undef write
#undef ioctl

#include "terminal.h"

#define TEST_ROWS 3U
#define TEST_STEPS 2U

/* KA (U+304B), its voiced mark (U+3099), and Thai KO KAI with the vowel SARA I. */
#define KA "\xe3\x81\x8b"
#define MARK "\xe3\x82\x99"
#define KO "\xe0\xb8\x81"
#define VOWEL "\xe0\xb8\xb4"

/* A line as it is after a change: its cursor and where the change begins. */
struct test_step {
	const char *line;
	size_t point;
	size_t changed;
};

/* The changes made to one line, and the screen they have to leave. */
struct test_redraw {
	const char *name;
	unsigned columns;
	struct test_step steps[TEST_STEPS];
	uint32_t rows[TEST_ROWS][20];
	int marked_column;
	unsigned cursor_column;
	unsigned cursor_row;
};

size_t test_readline_width(const unsigned char *bytes, size_t size, size_t *used);
unsigned test_readline_redraw(void);

static const struct test_redraw redraws[] = {
	{ "backspace takes a mark off", 20U,
	  { { KA MARK, 6U, 0U }, { KA, 3U, 3U } },
	  { { '$', 0x304b } }, -1, 3U, 0U },
	{ "backspace takes a Thai vowel off", 20U,
	  { { "a" KO VOWEL, 7U, 0U }, { "a" KO, 4U, 4U } },
	  { { '$', 'a', 0x0e01 } }, -1, 3U, 0U },
	{ "a letter goes between a letter and its mark", 20U,
	  { { KA MARK, 3U, 0U }, { KA "x" MARK, 4U, 3U } },
	  { { '$', 0x304b, 0, 'x' } }, 3, 4U, 0U },
	{ "a mark typed after the line filled its row", 8U,
	  { { "abcde" KA, 8U, 0U }, { "abcde" KA MARK, 11U, 8U } },
	  { { '$', 'a', 'b', 'c', 'd', 'e', 0x304b } }, 6, 0U, 1U },
	{ "a mark erased after the line filled its row", 8U,
	  { { "abcde" KA MARK, 11U, 0U }, { "abcde" KA, 8U, 8U } },
	  { { '$', 'a', 'b', 'c', 'd', 'e', 0x304b } }, -1, 0U, 1U },
	{ "control K from after the letter", 20U,
	  { { KA MARK "ab", 3U, 0U }, { KA, 3U, 3U } },
	  { { '$', 0x304b } }, -1, 3U, 0U },
	{ "a letter takes the place of a mark", 20U,
	  { { KA MARK, 6U, 0U }, { KA "xyz", 6U, 3U } },
	  { { '$', 0x304b, 0, 'x', 'y', 'z' } }, -1, 6U, 0U }
};

/* A line typed a key at a time, and what the editor writes for all of it. */
static const char typed_line[] = "ls " KA "b";

/* What the editor has written, and the width of the terminal it is told. */
static unsigned char written[1024];
static size_t written_length;
static unsigned terminal_width = 80U;

static struct terminal_screen screen;

/*
 * Tells the columns and the bytes the line editor gives the character at
 * bytes.
 */
size_t
test_readline_width(
	const unsigned char *bytes,
	size_t size,
	size_t *used)
{
	size_t columns;

	/* The editor's own measure. */
	columns = char_width(bytes, size, used);

	/* Succeeded: the columns. */
	return columns;
}

/*
 * Draws each line, changes it, and tells how many left a wrong screen or
 * cursor.
 */
unsigned
test_readline_redraw(
	void)
{
	const struct test_redraw *test;
	const struct test_step *step;
	const struct terminal_cell *cell;
	size_t index;
	size_t at;
	unsigned row;
	unsigned column;
	uint32_t shown;
	unsigned failures;
	int marked;
	int wrong;

	failures = 0;
	for (index = 0; index < sizeof(redraws) / sizeof(redraws[0]); index++) {
		test = &redraws[index];

		/* Writes the prompt, then the line as it is after each change. */
		terminal_width = test->columns;
		written_length = 0;
		completion_prompt = "$";
		write_all("$", 1);
		prompt_drawn();
		for (at = 0; at < TEST_STEPS; at++) {
			step = &test->steps[at];
			update_display(step->line, strlen(step->line), step->point, step->changed);
		}
		write_pending();

		/* Draws what was written, and compares every cell and its marks. */
		terminal_screen_init(&screen, test->columns, TEST_ROWS);
		terminal_screen_write(&screen, written, written_length);
		wrong = 0;
		for (row = 0; row < TEST_ROWS; row++) {
			for (column = 0; column < test->columns; column++) {
				cell = terminal_screen_cell(&screen, column, row);
				shown = cell->codepoint == ' ' || cell->continuation ? 0 : cell->codepoint;
				marked = row == 0 && (int)column == test->marked_column;
				if (shown != test->rows[row][column] || (cell->marks != 0) != marked)
					wrong = 1;
			}
		}
		if (screen.cursor_column != test->cursor_column || screen.cursor_row != test->cursor_row)
			wrong = 1;

		if (wrong) {
			printf("FAIL: line editor redraw, %s\n", test->name);
			failures++;
		}
	}

	/* The other checks measure on the usual width. */
	terminal_width = 80U;

	/* A line typed at its end is written once, with no cursor movement. */
	written_length = 0;
	completion_prompt = "$";
	prompt_drawn();
	for (at = 1; at < sizeof(typed_line); at++) {
		if (!char_incomplete(typed_line, at))
			update_display(typed_line, at, at, at - 1U);
	}
	write_pending();
	if (written_length != strlen(typed_line) || memcmp(written, typed_line, written_length) != 0) {
		printf("FAIL: line editor writes %.*s for a typed %s\n", (int)written_length, (const char *)written, typed_line);
		failures++;
	}

	/* Succeeded: the lines that were wrong. */
	return failures;
}

/* Keeps what the editor writes. */
static ssize_t
test_write(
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
	return (ssize_t)length;
}

/* Answers the editor's question of the terminal's size. */
static int
test_ioctl(
	int descriptor,
	unsigned long request,
	struct winsize *size)
{
	(void)descriptor;
	(void)request;
	size->ws_col = (unsigned short)terminal_width;

	/* Succeeded: the width is told. */
	return 0;
}
