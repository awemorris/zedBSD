/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of terminal's rows that go on in the next one and of the laying
 * out again when the window's width changes: the marks on the rows, what a
 * copy joins, where the cursor, the view and the selection go, what a wide
 * character, a combining character and a coloured band do, the screens of a
 * program that takes the whole window, and a shell's line being edited.
 *
 * The expected values are derived from the rules by hand, not from a run.
 * With the argument "time" it only times a resize with a full scrollback.
 *
 * Built and run by tests/terminal-reflow-host-test.sh from the top of the
 * tree.
 */

#include "userland/desktop/terminal/terminal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The blue of SGR 44, the palette's fifth colour. */
#define TEST_BLUE	0x6a93d8U

/* The longest text the joined long lines make in the checks. */
#define TEST_TEXT	(1024U * 1024U)

/* What the screen looked like at one moment, to compare with a later one. */
struct test_picture {
	struct terminal_cell cells[TERMINAL_MAX_COLUMNS * TERMINAL_MAX_ROWS];
	uint8_t wraps[TERMINAL_MAX_ROWS];
	unsigned columns;
	unsigned rows;
	unsigned cursor_column;
	unsigned cursor_row;
	unsigned history_count;
};

static unsigned test_checks;
static unsigned test_failures;
static struct terminal_screen test_screen;
static struct test_picture test_before;
static char test_text_before[TEST_TEXT];
static char test_text_after[TEST_TEXT];

static void test_check(const char *what, int passed);
static void test_init(unsigned columns, unsigned rows);
static void test_write(const char *text);
static void test_resize(unsigned columns, unsigned rows);
static int test_row(unsigned row, const char *text, int wrap);
static int test_line(unsigned long line, const char *text);
static int test_cursor(unsigned column, unsigned row);
static int test_wrap_of(unsigned row);
static unsigned test_encode(uint32_t codepoint, char *bytes);
static void test_long_text(char *text, size_t size);
static void test_take(struct test_picture *picture);
static int test_same(const struct test_picture *picture);
static void test_example(void);
static void test_marks(void);
static void test_marks_edges(void);
static void test_copy(void);
static void test_cursors(void);
static void test_empty_top(void);
static void test_vertical(void);
static void test_wide(void);
static void test_band(void);
static void test_view(void);
static void test_range(void);
static void test_alternate(void);
static void test_shell(void);
static void test_random(void);
static void test_time(void);

/* Runs every check and reports the summary. */
int
main(
	int argc,
	char **argv)
{
	/* The timing alone, built without the sanitizers. */
	(void)argv;
	if (argc > 1) {
		test_time();
	} else {
		/* Each rule in turn. */
		test_example();
		test_marks();
		test_marks_edges();
		test_copy();
		test_cursors();
		test_empty_top();
		test_vertical();
		test_wide();
		test_band();
		test_view();
		test_range();
		test_alternate();
		test_shell();
		test_random();
	}

	/* The summary the script reads. */
	printf("checks %u, failures %u\n", test_checks, test_failures);
	if (test_failures != 0U) {
		printf("terminal-reflow-host-test: FAIL\n");
		return 1;
	}

	printf("terminal-reflow-host-test: PASS\n");

	/* Succeeded: every check passed. */
	return 0;
}

/* Records one check's result and prints a failure line when it fails. */
static void
test_check(
	const char *what,
	int passed)
{
	test_checks++;
	if (passed)
		return;
	test_failures++;
	printf("FAIL: %s\n", what);
}

/* Starts a grid of the given size. */
static void
test_init(
	unsigned columns,
	unsigned rows)
{
	terminal_screen_init(&test_screen, columns, rows);
}

/* Writes a string as the program on the other end would. */
static void
test_write(
	const char *text)
{
	terminal_screen_write(&test_screen, (const unsigned char *)text, strlen(text));
}

/* Gives the window another size. */
static void
test_resize(
	unsigned columns,
	unsigned rows)
{
	terminal_screen_resize(&test_screen, columns, rows);
}

/* Tells whether a row of the screen holds an ASCII text and blanks after it, and carries the mark. */
static int
test_row(
	unsigned row,
	const char *text,
	int wrap)
{
	const struct terminal_cell *cell;
	unsigned column;
	size_t length;
	uint32_t expected;

	length = strlen(text);
	for (column = 0U; column < test_screen.columns; column++) {
		cell = terminal_screen_cell(&test_screen, column, row);
		expected = ' ';
		if (column < length)
			expected = (uint32_t)(unsigned char)text[column];
		if (cell->codepoint != expected || cell->continuation != 0)
			return 0;
	}

	if (test_wrap_of(row) != wrap)
		return 0;

	return 1;
}

/* Tells whether a line, of the scrollback or the screen, starts with an ASCII text. */
static int
test_line(
	unsigned long line,
	const char *text)
{
	const struct terminal_cell *cell;
	unsigned column;

	for (column = 0U; text[column] != '\0'; column++) {
		cell = terminal_screen_line_cell(&test_screen, column, line);
		if (cell == NULL || cell->codepoint != (uint32_t)(unsigned char)text[column])
			return 0;
	}

	return 1;
}

/* Tells whether the cursor is at a column and a row. */
static int
test_cursor(
	unsigned column,
	unsigned row)
{
	if (test_screen.cursor_column != column)
		return 0;
	if (test_screen.cursor_row != row)
		return 0;

	return 1;
}

/* How a row of the screen goes on in the next one. */
static int
test_wrap_of(
	unsigned row)
{
	return terminal_screen_line_wrap(&test_screen, test_screen.scrolled + row);
}

/* Writes a character as UTF-8 and returns how many bytes there are. */
static unsigned
test_encode(
	uint32_t codepoint,
	char *bytes)
{
	if (codepoint < 0x80U) {
		bytes[0] = (char)codepoint;
		return 1U;
	}

	if (codepoint < 0x800U) {
		bytes[0] = (char)(0xc0U | (codepoint >> 6));
		bytes[1] = (char)(0x80U | (codepoint & 0x3fU));
		return 2U;
	}

	bytes[0] = (char)(0xe0U | (codepoint >> 12));
	bytes[1] = (char)(0x80U | ((codepoint >> 6) & 0x3fU));
	bytes[2] = (char)(0x80U | (codepoint & 0x3fU));
	return 3U;
}

/*
 * Writes every line the terminal keeps, the rows that go on joined into one,
 * without the trailing spaces of each long line and without the empty long
 * lines at the end.
 */
static void
test_long_text(
	char *text,
	size_t size)
{
	const struct terminal_cell *cell;
	uint32_t marks[TERMINAL_MARKS_MAX];
	unsigned long line;
	unsigned long oldest;
	unsigned long end;
	size_t length;
	size_t start;
	size_t kept;
	unsigned column;
	unsigned columns;
	unsigned count;
	unsigned index;
	uint32_t codepoint;
	int wrap;

	oldest = test_screen.scrolled - test_screen.history_count;
	end = test_screen.scrolled + test_screen.rows;
	length = 0U;
	start = 0U;
	kept = 0U;
	for (line = oldest; line < end; line++) {
		wrap = terminal_screen_line_wrap(&test_screen, line);
		columns = test_screen.columns;
		if (wrap == TERMINAL_WRAP_SHORT)
			columns--;
		for (column = 0U; column < columns; column++) {
			cell = terminal_screen_line_cell(&test_screen, column, line);
			if (cell == NULL || cell->continuation != 0 || length + 16U >= size)
				continue;
			codepoint = cell->codepoint;
			if (codepoint == 0U)
				codepoint = ' ';
			length += test_encode(codepoint, text + length);
			count = terminal_marks_read(cell->marks, marks);
			for (index = 0U; index < count; index++)
				length += test_encode(marks[index], text + length);
		}

		if (wrap != TERMINAL_WRAP_NONE && line + 1U < end)
			continue;
		while (length > start && text[length - 1U] == ' ')
			length--;
		if (length > start)
			kept = length;
		text[length++] = '\n';
		start = length;
	}

	text[kept] = '\0';
}

/* Keeps what the screen shows, its rows' marks and where the cursor is. */
static void
test_take(
	struct test_picture *picture)
{
	unsigned row;

	memcpy(picture->cells, test_screen.cells, (size_t)test_screen.columns * test_screen.rows * sizeof(picture->cells[0]));
	for (row = 0U; row < test_screen.rows; row++)
		picture->wraps[row] = (uint8_t)test_wrap_of(row);
	picture->columns = test_screen.columns;
	picture->rows = test_screen.rows;
	picture->cursor_column = test_screen.cursor_column;
	picture->cursor_row = test_screen.cursor_row;
	picture->history_count = test_screen.history_count;
}

/* Tells whether the screen shows what the picture holds: cells, marks and cursor. */
static int
test_same(
	const struct test_picture *picture)
{
	const struct terminal_cell *now;
	const struct terminal_cell *then;
	unsigned index;
	unsigned row;

	if (picture->columns != test_screen.columns || picture->rows != test_screen.rows)
		return 0;
	if (picture->cursor_column != test_screen.cursor_column || picture->cursor_row != test_screen.cursor_row)
		return 0;
	if (picture->history_count != test_screen.history_count)
		return 0;
	for (row = 0U; row < picture->rows; row++) {
		if (picture->wraps[row] != (uint8_t)test_wrap_of(row))
			return 0;
	}

	for (index = 0U; index < picture->columns * picture->rows; index++) {
		now = &test_screen.cells[index];
		then = &picture->cells[index];
		if (now->codepoint != then->codepoint ||
		    now->foreground != then->foreground ||
		    now->background != then->background ||
		    now->continuation != then->continuation ||
		    now->marks != then->marks)
			return 0;
	}

	return 1;
}

/* The example of the rules: ten columns, six, and ten again. */
static void
test_example(
	void)
{
	test_init(10U, 6U);
	test_write("abcdefghijklm\r\nxy\r\n");
	test_check("10: the long line's first row goes on", test_row(0U, "abcdefghij", TERMINAL_WRAP_FULL));
	test_check("10: its second row ends", test_row(1U, "klm", TERMINAL_WRAP_NONE));
	test_check("10: the next line", test_row(2U, "xy", TERMINAL_WRAP_NONE));
	test_check("10: the cursor", test_cursor(0U, 3U));

	test_resize(6U, 6U);
	test_check("6: first row", test_row(0U, "abcdef", TERMINAL_WRAP_FULL));
	test_check("6: second row", test_row(1U, "ghijkl", TERMINAL_WRAP_FULL));
	test_check("6: third row", test_row(2U, "m", TERMINAL_WRAP_NONE));
	test_check("6: the next line", test_row(3U, "xy", TERMINAL_WRAP_NONE));
	test_check("6: the empty rows", test_row(4U, "", TERMINAL_WRAP_NONE) && test_row(5U, "", TERMINAL_WRAP_NONE));
	test_check("6: the cursor", test_cursor(0U, 4U));

	test_resize(10U, 6U);
	test_check("10 again: first row", test_row(0U, "abcdefghij", TERMINAL_WRAP_FULL));
	test_check("10 again: second row", test_row(1U, "klm", TERMINAL_WRAP_NONE));
	test_check("10 again: the next line", test_row(2U, "xy", TERMINAL_WRAP_NONE));
	test_check("10 again: the cursor", test_cursor(0U, 3U));
	test_check("10 again: nothing in the scrollback", test_screen.history_count == 0U);
}

/* The marks as a program writes and erases. */
static void
test_marks(
	void)
{
	test_init(10U, 5U);
	test_write("abcdefghijX");
	test_check("a wrap marks the row", test_wrap_of(0U) == TERMINAL_WRAP_FULL && test_wrap_of(1U) == TERMINAL_WRAP_NONE);

	test_init(10U, 5U);
	test_write("abcdefghi\xe3\x81\x82");
	test_check("a wide character that did not fit", test_wrap_of(0U) == TERMINAL_WRAP_SHORT);

	test_init(10U, 5U);
	test_write("abcdefghij\r\nk");
	test_check("a line break at the right edge", test_wrap_of(0U) == TERMINAL_WRAP_NONE);

	test_init(10U, 5U);
	test_write("abcdefghijX\x1b[1;5H\x1b[K");
	test_check("K to the right edge ends the row", test_wrap_of(0U) == TERMINAL_WRAP_NONE);

	test_init(10U, 5U);
	test_write("abcdefghijX\x1b[2;4H\x1b[K");
	test_check("K of part of the next row keeps the mark", test_wrap_of(0U) == TERMINAL_WRAP_FULL);
	test_write("\x1b[2;1H\x1b[K");
	test_check("K of the whole next row ends the row above", test_wrap_of(0U) == TERMINAL_WRAP_NONE);

	test_init(10U, 5U);
	test_write("abcdefghijX\x1b[2;4H\x1b[2K");
	test_check("K 2 of the next row ends the row above", test_wrap_of(0U) == TERMINAL_WRAP_NONE);

	test_init(10U, 5U);
	test_write("abcdefghijX\x1b[2;3H\x1b[J");
	test_check("J from the middle of the next row keeps the mark", test_wrap_of(0U) == TERMINAL_WRAP_FULL);
	test_write("\x1b[2;1H\x1b[J");
	test_check("J from the start of the next row ends the row above", test_wrap_of(0U) == TERMINAL_WRAP_NONE);

	test_init(10U, 5U);
	test_write("abcdefghijX\x1b[1;2H\x1b[3X");
	test_check("X inside the row keeps the mark", test_wrap_of(0U) == TERMINAL_WRAP_FULL);
	test_write("\x1b[1;8H\x1b[3X");
	test_check("X to the right edge ends the row", test_wrap_of(0U) == TERMINAL_WRAP_NONE);

	test_init(10U, 5U);
	test_write("abcdefghijX\x1b[1;2H\x1b[P");
	test_check("P ends the row", test_wrap_of(0U) == TERMINAL_WRAP_NONE);

	test_init(10U, 5U);
	test_write("abcdefghijX\x1b[1;2H\x1b[@");
	test_check("@ pushes the row's end off and ends the row", test_wrap_of(0U) == TERMINAL_WRAP_NONE);

	test_init(10U, 5U);
	test_write("abcdefghijX\x1b[2;1H\x1b[2@");
	test_check("@ on the next row keeps the mark above", test_wrap_of(0U) == TERMINAL_WRAP_FULL);

	test_init(10U, 5U);
	test_write("x\r\nabcdefghijX\x1b[3;1H\x1b[L");
	test_check("L between two rows ends the first", test_wrap_of(1U) == TERMINAL_WRAP_NONE);

	test_init(10U, 5U);
	test_write("x\r\nabcdefghijX\x1b[2;1H\x1b[L");
	test_check("L above moves the mark with its row", test_wrap_of(2U) == TERMINAL_WRAP_FULL && test_wrap_of(1U) == TERMINAL_WRAP_NONE);

	test_init(10U, 5U);
	test_write("x\r\nabcdefghijX\x1b[2;1H\x1b[M");
	test_check("M of the first row leaves no mark", test_wrap_of(0U) == TERMINAL_WRAP_NONE && test_wrap_of(1U) == TERMINAL_WRAP_NONE);

	test_init(10U, 5U);
	test_write("x\r\nabcdefghijX\x1b[3;1H\x1b[M");
	test_check("M of the second row ends the first", test_wrap_of(1U) == TERMINAL_WRAP_NONE);
}

/* The marks at the edges of what moves: the scrolling region, the top and the bottom. */
static void
test_marks_edges(
	void)
{
	test_init(10U, 5U);
	test_write("abcdefghijX\x1b[1;1H\x1bM");
	test_check("ESC M moves the mark down", test_wrap_of(0U) == TERMINAL_WRAP_NONE && test_wrap_of(1U) == TERMINAL_WRAP_FULL);

	test_init(10U, 3U);
	test_write("x\r\nabcdefghijX\x1b[1;1H\x1b[T");
	test_check("T ends the row pushed to the bottom", test_wrap_of(2U) == TERMINAL_WRAP_NONE);

	test_init(10U, 5U);
	test_write("x\r\nabcdefghijX\x1b[1;2r\x1b[S");
	test_check("S in a region ends its last row left", test_wrap_of(0U) == TERMINAL_WRAP_NONE);

	test_init(10U, 3U);
	test_write("0123456789012345678901234567890123456789");
	test_check("the scrollback's line goes on", test_screen.history_count == 1U &&
		   terminal_screen_line_wrap(&test_screen, 0UL) == TERMINAL_WRAP_FULL);
	test_write("\x1b[1;1H\x1b[L");
	test_check("L on the first row ends the scrollback's line", terminal_screen_line_wrap(&test_screen, 0UL) == TERMINAL_WRAP_NONE);

	test_init(10U, 3U);
	test_write("\x1b[3;1Habcdefghijk");
	test_check("a wrap at the bottom is kept by the scroll", test_wrap_of(1U) == TERMINAL_WRAP_FULL && test_wrap_of(2U) == TERMINAL_WRAP_NONE);

	test_init(10U, 4U);
	test_write("\x1b[1;2r\x1b[2;1Habcdefghijk");
	test_check("a wrap at a region's bottom is kept", test_wrap_of(0U) == TERMINAL_WRAP_FULL && test_wrap_of(1U) == TERMINAL_WRAP_NONE);

	test_init(10U, 3U);
	test_write("abcdefghijX\x1b[?1049h");
	test_check("the alternate screen starts with no mark", test_wrap_of(0U) == TERMINAL_WRAP_NONE);
	test_write("\x1b[3;1Habcdefghijk");
	test_check("a wrap on the alternate screen is marked", test_wrap_of(1U) == TERMINAL_WRAP_FULL);
	test_write("\x1b[?1049l");
	test_check("the main screen's mark comes back", test_wrap_of(0U) == TERMINAL_WRAP_FULL);
}

/* What a copy joins. */
static void
test_copy(
	void)
{
	char text[256];
	size_t length;

	test_init(10U, 5U);
	test_write("abcdefg   XYZ\r\nq");
	length = terminal_screen_text(&test_screen, text, sizeof(text) - 1U);
	text[length] = '\0';
	test_check("a wrapped line copies as one, its spaces at the fold kept", strcmp(text, "abcdefg   XYZ\nq") == 0);

	test_init(10U, 5U);
	test_write("abcdefghi\xe3\x81\x82\r\nz");
	length = terminal_screen_text(&test_screen, text, sizeof(text) - 1U);
	text[length] = '\0';
	test_check("the cell a wide character left is not copied", strcmp(text, "abcdefghi\xe3\x81\x82\nz") == 0);

	test_init(10U, 2U);
	test_write("0123456789ABCDEFGHIJ\r\nzz");
	test_screen.range = 1;
	test_screen.range_from[0] = 2UL;
	test_screen.range_from[1] = 0UL;
	test_screen.range_to[0] = 4UL;
	test_screen.range_to[1] = 1UL;
	length = terminal_screen_text(&test_screen, text, sizeof(text) - 1U);
	text[length] = '\0';
	test_check("a range from the scrollback into the screen", strcmp(text, "23456789ABCDE") == 0);
}

/* The cursor stays on its character. */
static void
test_cursors(
	void)
{
	test_init(20U, 5U);
	test_write("$ ");
	test_resize(2U, 5U);
	test_check("a prompt as wide as the screen: the next row", test_cursor(0U, 1U) && test_wrap_of(0U) == TERMINAL_WRAP_FULL);
	test_resize(40U, 5U);
	test_check("a prompt widened: after its space", test_cursor(2U, 0U) && test_row(0U, "$", TERMINAL_WRAP_NONE));

	test_init(20U, 5U);
	test_write("hello world\x1b[1;7H");
	test_resize(4U, 5U);
	test_check("the middle of a text narrowed", test_cursor(2U, 1U) && test_row(1U, "o wo", TERMINAL_WRAP_FULL));
	test_resize(40U, 5U);
	test_check("the middle of a text widened", test_cursor(6U, 0U));

	test_init(10U, 5U);
	test_write("abcdefghij");
	test_resize(5U, 5U);
	test_check("a pending wrap stays at the right edge", test_cursor(4U, 1U) && test_screen.wrap_pending == 1);
	test_write("k");
	test_check("then the next character wraps", terminal_screen_cell(&test_screen, 0U, 2U)->codepoint == 'k' && test_wrap_of(1U) == TERMINAL_WRAP_FULL);

	test_init(10U, 5U);
	test_write("abcdefghij");
	test_resize(20U, 5U);
	test_check("a pending wrap widened: the next cell", test_cursor(10U, 0U) && test_screen.wrap_pending == 0);
	test_resize(10U, 5U);
	test_check("an end at the right edge: the next row's start", test_cursor(0U, 1U) && test_screen.wrap_pending == 0 &&
		   test_wrap_of(0U) == TERMINAL_WRAP_FULL && test_row(1U, "", TERMINAL_WRAP_NONE));
}

/* The cursor on the empty row after a full one, first on the screen: it stays first at any size. */
static void
test_empty_top(
	void)
{
	/* Narrowed to its text, the cursor's line goes on in an empty row, and the full one goes to the scrollback. */
	test_init(8U, 3U);
	test_write("abcd\r\nx\r\ny\x1b[1;5H");
	test_resize(4U, 3U);
	test_check("empty top: before", test_line(0UL, "abcd") && test_row(0U, "", TERMINAL_WRAP_NONE) && test_cursor(0U, 0U));

	/* More rows alone. */
	test_resize(4U, 5U);
	test_check("empty top: taller", test_row(0U, "", TERMINAL_WRAP_NONE) && test_row(1U, "x", TERMINAL_WRAP_NONE) && test_cursor(0U, 0U));

	/* Half the width: the full row is two, both full. */
	test_resize(2U, 5U);
	test_check("empty top: narrower", test_row(0U, "", TERMINAL_WRAP_NONE) && test_row(1U, "x", TERMINAL_WRAP_NONE) && test_cursor(0U, 0U));

	/* Wider: the cursor comes back to the end of the text it follows. */
	test_resize(8U, 5U);
	test_check("empty top: wider", test_row(0U, "abcd", TERMINAL_WRAP_NONE) && test_row(1U, "x", TERMINAL_WRAP_NONE) && test_cursor(4U, 0U));
}

/* What the screen's top and the scrollback do. */
static void
test_vertical(
	void)
{
	/* The cursor on the last row: rows come back from the scrollback. */
	test_init(10U, 4U);
	test_write("A\r\nabcdefghijklmno\r\nB\r\nC");
	test_check("narrow: one line in the scrollback", test_screen.history_count == 1U);
	test_resize(20U, 4U);
	test_check("widened: the scrollback's line comes back", test_screen.history_count == 0U && test_row(0U, "A", TERMINAL_WRAP_NONE) &&
		   test_row(1U, "abcdefghijklmno", TERMINAL_WRAP_NONE) && test_row(3U, "C", TERMINAL_WRAP_NONE) && test_cursor(1U, 3U));

	/* Not enough to fill: the text goes up. */
	test_init(10U, 2U);
	test_write("abcdefghijklmno\r\nC");
	test_resize(20U, 2U);
	test_check("widened past the text: it starts at the top", test_screen.history_count == 0U &&
		   test_row(0U, "abcdefghijklmno", TERMINAL_WRAP_NONE) && test_row(1U, "C", TERMINAL_WRAP_NONE) && test_cursor(1U, 1U));

	/* The cursor in the middle: the screen's first text stays first. */
	test_init(10U, 5U);
	test_write("abcdefghijklmnop\r\nq\r\nr\x1b[3;1H");
	test_resize(8U, 5U);
	test_check("middle narrowed: the top stays", test_row(0U, "abcdefgh", TERMINAL_WRAP_FULL) && test_row(2U, "q", TERMINAL_WRAP_NONE) &&
		   test_cursor(0U, 2U));
	test_resize(20U, 5U);
	test_check("middle widened: the top stays", test_row(0U, "abcdefghijklmnop", TERMINAL_WRAP_NONE) && test_cursor(0U, 1U));

	/* Too narrow for all of it: the cursor's row stays visible. */
	test_init(10U, 3U);
	test_write("0\r\n1\r\nabcdefghijklmnop\x1b[1;1H");
	test_resize(5U, 3U);
	test_check("the cursor's row stays visible", test_screen.history_count == 1U && test_row(0U, "1", TERMINAL_WRAP_NONE) &&
		   test_row(1U, "abcde", TERMINAL_WRAP_FULL) && test_cursor(0U, 0U));

	/* After a clear, the scrollback does not come back to the screen. */
	test_init(10U, 4U);
	test_write("1\r\n2\r\n3\r\n4\r\n5\r\n6\r\n7\x1b[H\x1b[2J");
	test_resize(5U, 4U);
	test_resize(20U, 4U);
	test_check("a cleared screen stays empty", test_row(0U, "", TERMINAL_WRAP_NONE) && test_row(3U, "", TERMINAL_WRAP_NONE) &&
		   test_cursor(0U, 0U) && test_screen.history_count == 3U);

	/* Width and height at once. */
	test_init(10U, 4U);
	test_write("A\r\nabcdefghijklmno\r\nB\r\nC");
	test_resize(20U, 3U);
	test_check("wider and lower", test_screen.history_count == 1U && test_row(0U, "abcdefghijklmno", TERMINAL_WRAP_NONE) &&
		   test_row(2U, "C", TERMINAL_WRAP_NONE) && test_cursor(1U, 2U));
}

/* Wide and combining characters. */
static void
test_wide(
	void)
{
	const struct terminal_cell *cell;

	/* "ab", two wide characters, e with an acute accent, "c": eight cells. */
	test_init(10U, 10U);
	test_write("ab\xe3\x81\x82\xe3\x81\x84" "e\xcc\x81" "c");
	test_take(&test_before);

	test_resize(3U, 10U);
	test_check("3: a wide character moves whole", test_wrap_of(0U) == TERMINAL_WRAP_SHORT && test_wrap_of(1U) == TERMINAL_WRAP_SHORT &&
		   terminal_screen_cell(&test_screen, 0U, 1U)->codepoint == 0x3042U && terminal_screen_cell(&test_screen, 1U, 1U)->continuation == 1);
	cell = terminal_screen_cell(&test_screen, 2U, 2U);
	test_check("3: the combining character goes along", cell->codepoint == 'e' && cell->marks != 0U && test_wrap_of(2U) == TERMINAL_WRAP_FULL);
	test_check("3: the cursor after the last", test_cursor(1U, 3U));

	test_resize(2U, 10U);
	test_check("2: the rows fill exactly", test_wrap_of(0U) == TERMINAL_WRAP_FULL && test_wrap_of(3U) == TERMINAL_WRAP_FULL && test_cursor(0U, 4U));
	test_resize(10U, 10U);
	test_check("10 again: as it was", test_same(&test_before));

	test_resize(1U, 10U);
	test_check("1: a wide character is a space", terminal_screen_cell(&test_screen, 0U, 2U)->codepoint == ' ' &&
		   terminal_screen_cell(&test_screen, 0U, 2U)->continuation == 0 && test_cursor(0U, 6U));
	test_resize(10U, 10U);
	test_check("10 after 1: the spaces stay", terminal_screen_cell(&test_screen, 2U, 0U)->codepoint == ' ' &&
		   terminal_screen_cell(&test_screen, 4U, 0U)->codepoint == 'e' && test_cursor(6U, 0U));

	/* A wide character written on a one column screen does not reach past it. */
	test_init(1U, 3U);
	test_write("\xe3\x81\x82" "a");
	test_check("1 column: written as a space", terminal_screen_cell(&test_screen, 0U, 0U)->codepoint == ' ' &&
		   terminal_screen_cell(&test_screen, 0U, 1U)->codepoint == 'a');
}

/* A coloured band stays a band. */
static void
test_band(
	void)
{
	unsigned column;
	int blue;

	test_init(10U, 5U);
	test_write("\x1b[44mhello\x1b[K\x1b[0m\r\nz");
	test_resize(3U, 5U);
	blue = 1;
	for (column = 0U; column < 3U; column++) {
		if (terminal_screen_cell(&test_screen, column, 0U)->background != TEST_BLUE)
			blue = 0;
		if (terminal_screen_cell(&test_screen, column, 1U)->background != TEST_BLUE)
			blue = 0;
	}

	test_check("3: the band to the right edge", blue && test_row(0U, "hel", TERMINAL_WRAP_FULL) && test_row(1U, "lo", TERMINAL_WRAP_NONE));
	test_check("3: the next line is plain", terminal_screen_cell(&test_screen, 2U, 2U)->background == TERMINAL_BACKGROUND);

	test_resize(20U, 5U);
	blue = 1;
	for (column = 0U; column < 20U; column++) {
		if (terminal_screen_cell(&test_screen, column, 0U)->background != TEST_BLUE)
			blue = 0;
	}

	test_check("20: the band to the right edge", blue && test_row(0U, "hello", TERMINAL_WRAP_NONE));
}

/* A view back in the scrollback keeps its first text. */
static void
test_view(
	void)
{
	char line[32];
	unsigned index;

	/* Fifteen lines of thirteen characters, each two rows of ten. */
	test_init(10U, 4U);
	for (index = 0U; index < 15U; index++) {
		snprintf(line, sizeof(line), "%02u:abcdefghij\r\n", index);
		test_write(line);
	}

	test_check("the scrollback holds 27 rows", test_screen.history_count == 27U);
	(void)terminal_screen_scroll_view(&test_screen, 7);
	test_check("the view shows line 10", test_line(terminal_screen_view_line(&test_screen, 0U), "10:abcdefg"));

	test_resize(20U, 4U);
	test_check("20: the same text on top", test_line(terminal_screen_view_line(&test_screen, 0U), "10:abcdefghij"));
	test_resize(5U, 4U);
	test_check("5: the same text on top", test_line(terminal_screen_view_line(&test_screen, 0U), "10:ab"));

	(void)terminal_screen_scroll_view(&test_screen, -100000);
	test_resize(10U, 4U);
	test_check("the live screen stays live", test_screen.view == 0U);
}

/* A range keeps the same characters. */
static void
test_range(
	void)
{
	char line[80];
	char text[256];
	size_t length;
	unsigned index;
	unsigned long first;

	/* "10:abcdefghij" spans rows 20 and 21: from c to i. */
	test_init(10U, 4U);
	for (index = 0U; index < 15U; index++) {
		snprintf(line, sizeof(line), "%02u:abcdefghij\r\n", index);
		test_write(line);
	}

	test_screen.range = 1;
	test_screen.range_from[0] = 5UL;
	test_screen.range_from[1] = 20UL;
	test_screen.range_to[0] = 1UL;
	test_screen.range_to[1] = 21UL;
	test_resize(20U, 4U);
	length = terminal_screen_text(&test_screen, text, sizeof(text) - 1U);
	text[length] = '\0';
	test_check("20: the range keeps its text", test_screen.range == 1 && strcmp(text, "cdefghi") == 0);
	test_resize(5U, 4U);
	length = terminal_screen_text(&test_screen, text, sizeof(text) - 1U);
	text[length] = '\0';
	test_check("5: the range keeps its text", test_screen.range == 1 && strcmp(text, "cdefghi") == 0);

	/* A range on the oldest line, which a narrow grid cannot keep. */
	test_init(80U, 4U);
	for (index = 0U; index < 500U; index++) {
		snprintf(line, sizeof(line), "%070u\r\n", index);
		test_write(line);
	}

	first = test_screen.scrolled - test_screen.history_count;
	test_screen.range = 1;
	test_screen.range_from[0] = 0UL;
	test_screen.range_from[1] = first;
	test_screen.range_to[0] = 5UL;
	test_screen.range_to[1] = first;
	test_resize(2U, 4U);
	test_check("2: the history is bounded", test_screen.history_count == TERMINAL_HISTORY_ROWS);
	test_check("2: a range on a line dropped goes", test_screen.range == 0);
}

/* The screens of a program that takes the whole window. */
static void
test_alternate(
	void)
{
	char line[256];
	unsigned row;
	int index;
	int ok;

	/* A long line reaching from the scrollback into the main screen, the cursor at the bottom. */
	test_init(80U, 6U);
	for (index = 0; index < 200; index++) {
		line[index] = (char)('a' + index % 26);
	}

	line[200] = '\0';
	test_write(line);
	test_write("\r\n1\r\n2\r\n3\r\n4");
	test_check("a long line from the scrollback", test_screen.history_count == 1U && test_wrap_of(0U) == TERMINAL_WRAP_FULL);
	test_take(&test_before);
	test_long_text(test_text_before, sizeof(test_text_before));

	test_write("\x1b[?1049h");
	for (row = 0U; row < 6U; row++) {
		snprintf(line, sizeof(line), "\x1b[%u;1Hr%u\x1b[%u;61HZ", row + 1U, row, row + 1U);
		test_write(line);
	}

	test_resize(40U, 6U);
	ok = 1;
	for (row = 0U; row < 6U; row++) {
		snprintf(line, sizeof(line), "r%u", row);
		if (!test_row(row, line, TERMINAL_WRAP_NONE))
			ok = 0;
	}

	test_check("40: the program's rows are cut, not laid out again", ok);
	test_resize(80U, 6U);
	test_check("80 again: the program's rows stay", test_row(1U, "r1", TERMINAL_WRAP_NONE));
	test_write("\x1b[?1049l");
	test_check("the main screen comes back as it was", test_same(&test_before));

	test_write("\x1b[?1049h");
	test_resize(40U, 6U);
	test_write("\x1b[?1049l");
	test_long_text(test_text_after, sizeof(test_text_after));
	test_check("leaving after a change shows it laid out again", test_screen.columns == 40U && strcmp(test_text_before, test_text_after) == 0);
	test_check("the long line's last rows are on top", test_screen.history_count == 3U && test_wrap_of(0U) == TERMINAL_WRAP_FULL &&
		   test_wrap_of(1U) == TERMINAL_WRAP_NONE && test_cursor(1U, 5U));
}

/* A shell's line being edited is left to the shell. */
static void
test_shell(
	void)
{
	static const char prompt[] = "user@host:~/dir$ echo ";
	char typed[256];
	char narrow[256];
	char wide[256];
	unsigned count;

	/* "user@host:~/dir$ echo " and 45 x, after three lines of output. */
	memset(typed, 0, sizeof(typed));
	strcpy(typed, prompt);
	for (count = 0U; count < 45U; count++)
		strcat(typed, "x");

	/* What bash writes on 80 to 40: it takes the line to have one row, and writes it all again. */
	strcpy(narrow, "\r\x1b[K\r");
	strcat(narrow, prompt);
	for (count = 0U; count < 19U; count++)
		strcat(narrow, "x");
	strcat(narrow, "\r");
	for (count = 0U; count < 27U; count++)
		strcat(narrow, "x");

	/* And on 40 to 80: up one row from the second, then all again. */
	strcpy(wide, "\r\x1b[K\r\x1b[A\x1b[K\r");
	strcat(wide, typed);

	test_init(80U, 24U);
	test_write("out1\r\nout2\r\nout3\r\n\x1b[?2004h");
	test_write(typed);
	test_resize(40U, 24U);
	test_check("the line being edited is cut, not laid out again", test_row(4U, "", TERMINAL_WRAP_NONE) && test_cursor(39U, 3U));
	test_write(narrow);
	test_check("bash on 40: the output stays", test_row(0U, "out1", TERMINAL_WRAP_NONE) && test_row(1U, "out2", TERMINAL_WRAP_NONE) &&
		   test_row(2U, "out3", TERMINAL_WRAP_NONE));
	test_check("bash on 40: one prompt, two rows", test_row(3U, "user@host:~/dir$ echo xxxxxxxxxxxxxxxxxx", TERMINAL_WRAP_FULL) &&
		   test_row(4U, "xxxxxxxxxxxxxxxxxxxxxxxxxxx", TERMINAL_WRAP_NONE) && test_row(5U, "", TERMINAL_WRAP_NONE));

	test_resize(80U, 24U);
	test_write(wide);
	test_check("bash on 80: the output stays", test_row(0U, "out1", TERMINAL_WRAP_NONE) && test_row(2U, "out3", TERMINAL_WRAP_NONE));
	test_check("bash on 80: one prompt, one row", test_row(3U, typed, TERMINAL_WRAP_NONE) && test_row(4U, "", TERMINAL_WRAP_NONE));

	/* Several changes before the shell writes. */
	test_init(80U, 24U);
	test_write("out1\r\nout2\r\nout3\r\n\x1b[?2004h");
	test_write(typed);
	test_resize(70U, 24U);
	test_resize(60U, 24U);
	test_resize(40U, 24U);
	test_write(narrow);
	test_check("after several changes: the same", test_row(2U, "out3", TERMINAL_WRAP_NONE) &&
		   test_row(3U, "user@host:~/dir$ echo xxxxxxxxxxxxxxxxxx", TERMINAL_WRAP_FULL) &&
		   test_row(4U, "xxxxxxxxxxxxxxxxxxxxxxxxxxx", TERMINAL_WRAP_NONE) && test_row(5U, "", TERMINAL_WRAP_NONE));
}

/* Random texts laid out again and again: no character is lost while the history holds them. */
static void
test_random(
	void)
{
	static const char *const pieces[] = {
		"a", "b", "c", " ", " ", "x", "y", "\xe3\x81\x82", "\xe3\x81\x84", "e\xcc\x81",
		"\x1b[41m", "\x1b[32m", "\x1b[0m", "\x1b[44m"
	};
	unsigned round;
	unsigned lines;
	unsigned line;
	unsigned length;
	unsigned index;
	unsigned step;
	unsigned columns;
	unsigned rows;
	unsigned bad;

	srand(20260214U);
	bad = 0U;
	for (round = 0U; round < 200U; round++) {
		columns = 2U + (unsigned)rand() % 239U;
		rows = 1U + (unsigned)rand() % 100U;
		test_init(columns, rows);
		lines = 1U + (unsigned)rand() % 30U;
		for (line = 0U; line < lines; line++) {
			length = (unsigned)rand() % 100U;
			for (index = 0U; index < length; index++)
				test_write(pieces[(unsigned)rand() % (sizeof(pieces) / sizeof(pieces[0]))]);
			if (line + 1U < lines)
				test_write("\r\n");
		}

		test_long_text(test_text_before, sizeof(test_text_before));
		for (step = 0U; step < 10U; step++) {
			test_resize(2U + (unsigned)rand() % 239U, 1U + (unsigned)rand() % 100U);
			test_long_text(test_text_after, sizeof(test_text_after));
			if (strcmp(test_text_before, test_text_after) != 0)
				bad++;
		}

		test_resize(columns, rows);
		test_long_text(test_text_after, sizeof(test_text_after));
		if (strcmp(test_text_before, test_text_after) != 0)
			bad++;
	}

	test_check("random: the text is never lost", bad == 0U);
}

/* Times a resize with the scrollback full. */
static void
test_time(
	void)
{
	static const unsigned widths[] = { 100U, 60U, 240U, 80U };
	struct timespec start;
	struct timespec end;
	char line[100];
	double milliseconds;
	double longest;
	unsigned index;
	unsigned column;
	unsigned length;

	test_init(80U, 24U);
	for (index = 0U; index < 3100U; index++) {
		length = 70U + index % 10U;
		for (column = 0U; column < length; column++)
			line[column] = (char)('a' + (index + column) % 26U);
		line[length] = '\0';
		test_write(line);
		test_write("\r\n");
	}

	longest = 0.0;
	for (index = 0U; index < sizeof(widths) / sizeof(widths[0]); index++) {
		clock_gettime(CLOCK_MONOTONIC, &start);
		test_resize(widths[index], 24U);
		clock_gettime(CLOCK_MONOTONIC, &end);
		milliseconds = (double)(end.tv_sec - start.tv_sec) * 1000.0 + (double)(end.tv_nsec - start.tv_nsec) / 1000000.0;
		printf("resize to %u columns: %.2f ms, %u lines kept\n", widths[index], milliseconds, test_screen.history_count);
		if (milliseconds > longest)
			longest = milliseconds;
	}

	printf("longest resize: %.2f ms\n", longest);
	test_check("a resize with a full scrollback takes 20 ms at most", longest <= 20.0);
}
