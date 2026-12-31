/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of terminal's main and alternate screens: what a program that
 * takes the alternate screen (? 1049, ? 47, ? 1047) finds there, what comes
 * back when it leaves, what goes into the scrollback meanwhile, and what a
 * change of the window's size does to both screens.
 *
 * The expected values are derived from the rules (xterm's two screens),
 * not from a run.
 *
 * Built and run by tests/terminal-altscreen-host-test.sh from the top of
 * the tree.
 */

#include "userland/desktop/terminal/terminal.h"

#include <stdio.h>
#include <string.h>

#define TEST_COLUMNS	20U
#define TEST_ROWS	6U
#define TEST_KEPT	(TERMINAL_MAX_COLUMNS * TERMINAL_MAX_ROWS)

/* What the screen looked like at one moment, to compare with a later one. */
struct test_picture {
	struct terminal_cell cells[TEST_KEPT];
	unsigned columns;
	unsigned rows;
	unsigned cursor_column;
	unsigned cursor_row;
	unsigned saved_column;
	unsigned saved_row;
	int wrap_pending;
	uint32_t foreground;
	uint32_t background;
	int inverse;
	int bold;
};

static unsigned test_checks;
static unsigned test_failures;
static struct terminal_screen test_screen;
static struct test_picture test_before;

static void test_check(const char *what, int passed);
static void test_init(unsigned columns, unsigned rows);
static void test_write(const char *text);
static void test_take(struct test_picture *picture);
static int test_cells_equal(const struct test_picture *picture);
static int test_blank(void);
static int test_row_starts(unsigned row, const char *text);
static void test_restore(void);
static void test_other_modes(int mode);
static void test_twice(void);
static void test_history(void);
static void test_resize_back(void);
static void test_resize_wider(void);

/* Runs every check and reports the summary. */
int
main(
	void)
{
	/* Each rule of the two screens in turn. */
	test_restore();
	test_other_modes(47);
	test_other_modes(1047);
	test_twice();
	test_history();
	test_resize_back();
	test_resize_wider();

	/* The summary the script reads. */
	printf("checks %u, failures %u\n", test_checks, test_failures);
	if (test_failures != 0U) {
		printf("terminal-altscreen-host-test: FAIL\n");
		return 1;
	}

	printf("terminal-altscreen-host-test: PASS\n");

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

/* Keeps what the screen shows and where its cursor is. */
static void
test_take(
	struct test_picture *picture)
{
	memcpy(picture->cells, test_screen.cells, (size_t)test_screen.columns * test_screen.rows * sizeof(picture->cells[0]));
	picture->columns = test_screen.columns;
	picture->rows = test_screen.rows;
	picture->cursor_column = test_screen.cursor_column;
	picture->cursor_row = test_screen.cursor_row;
	picture->saved_column = test_screen.saved_column;
	picture->saved_row = test_screen.saved_row;
	picture->wrap_pending = test_screen.wrap_pending;
	picture->foreground = test_screen.foreground;
	picture->background = test_screen.background;
	picture->inverse = test_screen.inverse;
	picture->bold = test_screen.bold;
}

/* Tells whether the grid has the picture's size and every cell of it. */
static int
test_cells_equal(
	const struct test_picture *picture)
{
	const struct terminal_cell *now;
	const struct terminal_cell *then;
	unsigned index;

	if (picture->columns != test_screen.columns || picture->rows != test_screen.rows)
		return 0;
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

/* Tells whether every cell of the grid is an empty one. */
static int
test_blank(
	void)
{
	const struct terminal_cell *cell;
	unsigned index;

	for (index = 0U; index < test_screen.columns * test_screen.rows; index++) {
		cell = &test_screen.cells[index];
		if (cell->codepoint != ' ' || cell->continuation != 0 || cell->marks != 0U)
			return 0;
	}

	return 1;
}

/* Tells whether a row of the grid starts with an ASCII text. */
static int
test_row_starts(
	unsigned row,
	const char *text)
{
	unsigned column;

	for (column = 0U; text[column] != '\0'; column++) {
		if (terminal_screen_cell(&test_screen, column, row)->codepoint != (uint32_t)(unsigned char)text[column])
			return 0;
	}

	return 1;
}

/* ? 1049 keeps the main screen whole and gives it back. */
static void
test_restore(
	void)
{
	/* Colours, a wide and a combining character, a saved place and a wrap pending in row 2. */
	test_init(TEST_COLUMNS, TEST_ROWS);
	test_write("\x1b[31mred\x1b[0m \xe3\x81\x82 e\xcc\x81\r\nsecond");
	test_write("\x1b[3;5H\x1b" "7");
	test_write("\x1b[1;7;32m\x1b[2;20HZ");
	test_check("the wrap is pending", test_screen.wrap_pending == 1 && test_screen.cursor_column == 19U);
	test_write("\x1b[2;4r\x1b[2;20HZ");
	test_screen.range = 1;
	test_screen.selected = 1;
	test_take(&test_before);

	/* Entering: an empty screen with the cursor and the colours as they were. */
	test_write("\x1b[?1049h");
	test_check("the alternate screen is shown", test_screen.alternate == 1);
	test_check("the alternate screen is empty", test_blank());
	test_check("the cursor comes along", test_screen.cursor_column == 19U && test_screen.cursor_row == 1U);
	test_check("no wrap is pending there", test_screen.wrap_pending == 0);
	test_check("the colours come along", test_screen.foreground == test_before.foreground && test_screen.inverse == 1 && test_screen.bold == 1);
	test_check("the saved place there is the home", test_screen.saved_column == 0U && test_screen.saved_row == 0U);
	test_check("the whole grid scrolls there", test_screen.scroll_top == 0U && test_screen.scroll_bottom == TEST_ROWS - 1U);
	test_check("nothing is selected there", test_screen.range == 0 && test_screen.selected == 0);

	/* The program draws over everything, hides the cursor and sets a region. */
	test_write("\x1b[0m\x1b[1;1Hfull\x1b[2;1Hfull\x1b[3;1Hfull\x1b[6;1Hfull\x1b" "7\x1b[?25l\x1b[2;3r\x1b[44m");
	test_screen.range = 1;
	test_screen.selected = 1;

	/* Leaving: all of it back, the cursor's visibility as the program left it. */
	test_write("\x1b[?1049l");
	test_check("the main screen is shown", test_screen.alternate == 0);
	test_check("the cells come back", test_cells_equal(&test_before));
	test_check("the cursor comes back", test_screen.cursor_column == test_before.cursor_column && test_screen.cursor_row == test_before.cursor_row);
	test_check("the saved place comes back", test_screen.saved_column == 4U && test_screen.saved_row == 2U);
	test_check("the pending wrap comes back", test_screen.wrap_pending == 1);
	test_check("the colours come back",
		   test_screen.foreground == test_before.foreground && test_screen.background == test_before.background &&
		   test_screen.inverse == 1 && test_screen.bold == 1);
	test_check("a hidden cursor stays hidden", test_screen.cursor_visible == 0);
	test_check("the whole grid scrolls again", test_screen.scroll_top == 0U && test_screen.scroll_bottom == TEST_ROWS - 1U);
	test_check("nothing is selected after", test_screen.range == 0 && test_screen.selected == 0);

	/* The wrap happens at the next character. */
	test_write("x");
	test_check("the next character starts the next row", terminal_screen_cell(&test_screen, 0U, 2U)->codepoint == 'x');
}

/* ? 47 and ? 1047 give the cells and the saved place back, not the cursor or the colours. */
static void
test_other_modes(
	int mode)
{
	char enter[32];
	char leave[32];

	snprintf(enter, sizeof(enter), "\x1b[?%dh", mode);
	snprintf(leave, sizeof(leave), "\x1b[?%dl", mode);

	/* A saved place, then the cursor elsewhere with green text. */
	test_init(TEST_COLUMNS, TEST_ROWS);
	test_write("main text\x1b[2;3H\x1b" "7\x1b[4;6H\x1b[32m");
	test_take(&test_before);

	test_write(enter);
	test_check("47: an empty screen", test_screen.alternate == 1 && test_blank());
	test_check("47: the cursor comes along", test_screen.cursor_column == 5U && test_screen.cursor_row == 3U);
	test_check("47: the colours come along", test_screen.foreground == test_before.foreground);

	test_write("\x1b[31mother\x1b[5;2H");
	test_write(leave);
	test_check("47: the cells come back", test_cells_equal(&test_before) && test_screen.alternate == 0);
	test_check("47: the cursor stays where the program left it", test_screen.cursor_column == 1U && test_screen.cursor_row == 4U);
	test_check("47: the colour stays what the program left", test_screen.foreground != test_before.foreground && test_screen.foreground != TERMINAL_FOREGROUND);
	test_check("47: the saved place comes back", test_screen.saved_column == 2U && test_screen.saved_row == 1U);

	/* The pair ESC 7 before and ESC 8 after brings the cursor back to where it began. */
	test_write("\x1b" "8");
	test_check("47: ESC 8 returns to the saved place", test_screen.cursor_column == 2U && test_screen.cursor_row == 1U);
}

/* Asking for the screen already shown does nothing; ESC c starts everything over. */
static void
test_twice(
	void)
{
	/* Leaving the main screen does nothing. */
	test_init(TEST_COLUMNS, TEST_ROWS);
	test_write("main\x1b[?1049l");
	test_check("leaving the main screen does nothing", test_row_starts(0U, "main") && test_screen.cursor_column == 4U);

	/* The second entry keeps what the program drew. */
	test_write("\x1b[?1049h\x1b[1;1Halt\x1b[?1049h");
	test_check("a second entry keeps the screen", test_row_starts(0U, "alt") && test_screen.cursor_column == 3U);

	/* The first leaving brings the main screen back, the second does nothing. */
	test_write("\x1b[?1049l");
	test_check("leaving brings the main screen", test_row_starts(0U, "main") && test_screen.cursor_column == 4U);
	test_write("\x1b[4;4H\x1b[?1049l");
	test_check("a second leaving moves nothing", test_row_starts(0U, "main") && test_screen.cursor_column == 3U && test_screen.cursor_row == 3U);

	/* ESC c on the alternate screen: the main screen, empty, with nothing set aside. */
	test_write("\x1b[?1049h\x1b" "c");
	test_check("ESC c returns to the main screen", test_screen.alternate == 0 && test_blank());
	test_write("\x1b[?1049l");
	test_check("nothing comes back after ESC c", test_blank() && test_screen.cursor_column == 0U && test_screen.cursor_row == 0U);
}

/* The alternate screen puts nothing in the scrollback, and switching shows the live screen. */
static void
test_history(
	void)
{
	unsigned count;
	unsigned long scrolled;
	int index;

	test_init(TEST_COLUMNS, TEST_ROWS);
	for (index = 0; index < 20; index++)
		test_write("main line\r\n");
	count = test_screen.history_count;
	scrolled = test_screen.scrolled;
	test_check("the main screen has a scrollback", count == 15U);

	/* Looking back when the program starts: the live screen. */
	(void)terminal_screen_scroll_view(&test_screen, 3);
	test_screen.view_offset = 5;
	test_write("\x1b[?1049h");
	test_check("entering shows the live screen", test_screen.view == 0U && test_screen.view_offset == 0);

	/* Many lines scroll off the alternate screen. */
	for (index = 0; index < 200; index++)
		test_write("alternate line\r\n");
	test_write("\x1b[3S");
	test_check("the alternate screen keeps nothing", test_screen.history_count == count && test_screen.scrolled == scrolled);

	(void)terminal_screen_scroll_view(&test_screen, 3);
	test_write("\x1b[?1049l");
	test_check("leaving shows the live screen", test_screen.view == 0U && test_screen.view_offset == 0);
}

/* A lower and higher window while the program has the alternate screen keeps the main screen. */
static void
test_resize_back(
	void)
{
	char line[32];
	int index;

	/* Twenty four lines, the cursor after the last. */
	test_init(80U, 24U);
	for (index = 1; index <= 24; index++) {
		snprintf(line, sizeof(line), "line%02d%s", index, index == 24 ? "" : "\r\n");
		test_write(line);
	}

	test_take(&test_before);

	test_write("\x1b[?1049h\x1b[1;1Halternate");
	terminal_screen_resize(&test_screen, 80U, 10U);
	terminal_screen_resize(&test_screen, 80U, 24U);
	test_write("\x1b[?1049l");
	test_check("the same screen comes back", test_cells_equal(&test_before));
	test_check("the cursor comes back", test_screen.cursor_column == 6U && test_screen.cursor_row == 23U);
	test_check("the scrollback is empty again", test_screen.history_count == 0U);

	/* Leaving while the window is lower: the cursor's row shows, the rows above are in the scrollback. */
	test_write("\x1b[?1049h");
	terminal_screen_resize(&test_screen, 80U, 10U);
	test_write("\x1b[?1049l");
	test_check("a lower main screen keeps the cursor's row", test_screen.cursor_row == 9U && test_row_starts(9U, "line24"));
	test_check("the rows above go to the scrollback", test_screen.history_count == 14U && test_row_starts(0U, "line15"));
	test_check("the oldest is kept", terminal_screen_line_cell(&test_screen, 5U, 0UL) != NULL && terminal_screen_line_cell(&test_screen, 5U, 0UL)->codepoint == '1');
}

/* A wider and higher window while the program has the alternate screen shifts no row of either screen. */
static void
test_resize_wider(
	void)
{
	char line[64];
	unsigned row;
	int ok;

	/* Both screens: a word at each row's start and a letter at its last column. */
	test_init(80U, 24U);
	for (row = 0U; row < 24U; row++) {
		snprintf(line, sizeof(line), "\x1b[%u;1Hm%02u\x1b[%u;80HM", row + 1U, row, row + 1U);
		test_write(line);
	}

	test_write("\x1b[?1049h");
	for (row = 0U; row < 24U; row++) {
		snprintf(line, sizeof(line), "\x1b[%u;1Ha%02u\x1b[%u;80HA", row + 1U, row, row + 1U);
		test_write(line);
	}

	terminal_screen_resize(&test_screen, 100U, 30U);
	test_check("the size changed", test_screen.columns == 100U && test_screen.rows == 30U && test_screen.alternate == 1);
	ok = 1;
	for (row = 0U; row < 24U; row++) {
		snprintf(line, sizeof(line), "a%02u", row);
		if (!test_row_starts(row, line) || terminal_screen_cell(&test_screen, 79U, row)->codepoint != 'A')
			ok = 0;
	}

	test_check("the alternate screen's rows stay", ok);
	test_check("the alternate screen's new cells are empty",
		   terminal_screen_cell(&test_screen, 80U, 0U)->codepoint == ' ' && terminal_screen_cell(&test_screen, 0U, 29U)->codepoint == ' ');

	test_write("\x1b[?1049l");
	ok = 1;
	for (row = 0U; row < 24U; row++) {
		snprintf(line, sizeof(line), "m%02u", row);
		if (!test_row_starts(row, line) || terminal_screen_cell(&test_screen, 79U, row)->codepoint != 'M')
			ok = 0;
	}

	test_check("the main screen's rows stay", ok);
	test_check("the main screen's new cells are empty",
		   terminal_screen_cell(&test_screen, 80U, 0U)->codepoint == ' ' && terminal_screen_cell(&test_screen, 0U, 29U)->codepoint == ' ');
}
