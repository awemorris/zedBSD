/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The line editor (userland/base/libedit/readline.c) on a terminal whose
 * width changes while a line is typed: what it writes goes straight to the
 * terminal's grid (screen.c, which lays long lines out again when the width
 * changes), and its keys come from a script that also changes the width and
 * looks at the screen.  Run by tests/libedit-resize-host-test.sh.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/types.h>
#include <unistd.h>

/* The editor reads the script, writes to the grid and asks the grid's width. */
static ssize_t test_read(int descriptor, void *data, size_t length);
static ssize_t test_write(int descriptor, const void *data, size_t length);
static int test_ioctl(int descriptor, unsigned long request, struct winsize *size);

#define read test_read
#define write test_write
#define ioctl test_ioctl
#include "userland/base/libedit/readline.c"
#undef read
#undef write
#undef ioctl

#include "terminal.h"

#define SCREEN_ROWS	24U
#define MAX_ITEMS	1024U
#define LINE_BYTES	512U

/* The prompt, and the lines of output above it. */
#define PROMPT		"$ "
#define OUTPUT		"one\r\ntwo\r\nthree\r\n"
#define OUTPUT_TEXT	"one\ntwo\nthree\n"
#define OUTPUT_ROWS	3U

/* A wide character (U+3042) in UTF-8. */
#define WIDE		"\xe3\x81\x82"

/* What the script gives next: a byte, a new width, or a look at the screen. */
enum item_kind {
	ITEM_BYTE,
	ITEM_WIDTH,
	ITEM_SCREEN
};

/* One item: the byte, the width, or the line and cursor the screen must show. */
struct item {
	enum item_kind kind;
	unsigned char byte;
	unsigned width;
	char line[LINE_BYTES];
	size_t point;
	int source_line;
};

static struct item items[MAX_ITEMS];
static unsigned item_count;
static unsigned item_next;

static struct terminal_screen screen;
static unsigned width;

/* The writes since the editor last asked for a key, and the most of them the line's keys took. */
static unsigned writes;
static unsigned writes_most;

static int checks;
static int failures;

#define CHECK(cond) do { \
	checks++; \
	if (!(cond)) { \
		failures++; \
		fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #cond); \
	} \
} while (0)

/* Tells the display cells of the UTF-8 character at text, and its bytes. */
static unsigned
cells_of(
	const char *text,
	size_t *used)
{
	unsigned char lead;

	lead = (unsigned char)text[0];
	*used = 1U;
	if (lead < 0x80U)
		return 1U;

	/* The script's only other characters are wide Japanese ones. */
	*used = 3U;
	return 2U;
}

/* Puts a row and a column after some text, as the editor counts them. */
static void
lay_out(
	const char *text,
	size_t size,
	unsigned *row,
	unsigned *column)
{
	size_t at;
	size_t used;
	unsigned cells;

	at = 0U;
	while (at < size) {
		cells = cells_of(text + at, &used);
		at += used;
		if (*column + cells > width) {
			(*row)++;
			*column = 0U;
		}
		*column += cells;
	}
}

/* Looks at the screen: the output, the prompt and the line, and the cursor at point. */
static void
look(
	const struct item *item)
{
	static char shown[8192];
	static char expected[1024];
	size_t length;
	size_t used;
	unsigned row;
	unsigned column;
	int wrong;

	(void)snprintf(expected, sizeof(expected), "%s%s%s", OUTPUT_TEXT, PROMPT, item->line);
	length = terminal_screen_text(&screen, shown, sizeof(shown) - 1U);
	shown[length] = '\0';

	/*
	 * The cursor after the prompt and the line up to point: at the next row's
	 * start when the row is exactly full, or too full for the character there.
	 */
	row = OUTPUT_ROWS;
	column = 0U;
	lay_out(PROMPT, strlen(PROMPT), &row, &column);
	lay_out(item->line, item->point, &row, &column);
	if (column >= width) {
		row++;
		column = 0U;
	}
	if (item->line[item->point] != '\0' && column + cells_of(item->line + item->point, &used) > width) {
		row++;
		column = 0U;
	}

	wrong = 0;
	if (strcmp(shown, expected) != 0)
		wrong = 1;
	if (screen.cursor_row != row || screen.cursor_column != column)
		wrong = 1;
	checks++;
	if (wrong) {
		failures++;
		fprintf(stderr, "FAIL look of line %d (width %u): screen [%s] cursor %u,%u; want [%s] cursor %u,%u\n",
		    item->source_line, width, shown, screen.cursor_row, screen.cursor_column, expected, row, column);
	}
}

/* Gives the editor the script's next byte, after the width changes and looks before it. */
static ssize_t
test_read(
	int descriptor,
	void *data,
	size_t length)
{
	const struct item *item;

	(void)descriptor;
	(void)length;

	/* What a key changed is on its way when the next is asked for. */
	if (writes > writes_most)
		writes_most = writes;
	writes = 0U;
	while (item_next < item_count) {
		item = &items[item_next];
		item_next++;
		if (item->kind == ITEM_BYTE) {
			*(unsigned char *)data = item->byte;
			return 1;
		}

		if (item->kind == ITEM_WIDTH) {
			width = item->width;
			terminal_screen_resize(&screen, width, SCREEN_ROWS);
		} else {
			look(item);
		}
	}

	/* Succeeded: the script's end is the input's end. */
	return 0;
}

/* Writes to the grid as a terminal's line discipline does: a new line returns the carriage too. */
static ssize_t
test_write(
	int descriptor,
	const void *data,
	size_t length)
{
	const unsigned char *bytes;
	size_t at;

	(void)descriptor;
	writes++;
	bytes = data;
	for (at = 0U; at < length; at++) {
		if (bytes[at] == '\n')
			terminal_screen_write(&screen, (const unsigned char *)"\r", 1U);
		terminal_screen_write(&screen, bytes + at, 1U);
	}

	/* Succeeded: all of it. */
	return (ssize_t)length;
}

/* Tells the editor the grid's width. */
static int
test_ioctl(
	int descriptor,
	unsigned long request,
	struct winsize *size)
{
	(void)descriptor;
	(void)request;
	memset(size, 0, sizeof(*size));
	size->ws_col = (unsigned short)width;
	size->ws_row = SCREEN_ROWS;

	/* Succeeded: told. */
	return 0;
}

/* ---- The script ---- */

static struct item *
add(
	enum item_kind kind)
{
	struct item *item;

	if (item_count >= MAX_ITEMS) {
		fprintf(stderr, "too many items\n");
		exit(2);
	}
	item = &items[item_count];
	item_count++;
	memset(item, 0, sizeof(*item));
	item->kind = kind;
	return item;
}

/* The bytes of keys. */
static void
keys(
	const char *bytes)
{
	size_t at;

	for (at = 0U; bytes[at] != '\0'; at++)
		add(ITEM_BYTE)->byte = (unsigned char)bytes[at];
}

/* A key pressed several times. */
static void
repeat(
	const char *bytes,
	unsigned count)
{
	unsigned time;

	for (time = 0U; time < count; time++)
		keys(bytes);
}

static void
resize(
	unsigned columns)
{
	add(ITEM_WIDTH)->width = columns;
}

/* The screen must show the line with the cursor at point. */
static void
expect_at(
	int source_line,
	const char *line,
	size_t point)
{
	struct item *item;

	item = add(ITEM_SCREEN);
	item->source_line = source_line;
	(void)snprintf(item->line, sizeof(item->line), "%s", line);
	item->point = point;
}

#define expect(line, point)	expect_at(__LINE__, line, point)

/* Edits a line from the script on a grid of columns, and checks what readline returns and what follows it. */
static void
edit(
	unsigned columns,
	const char *returned)
{
	static char shown[8192];
	static char expected[1024];
	char *line;
	size_t length;

	width = columns;
	terminal_screen_init(&screen, width, SCREEN_ROWS);
	terminal_screen_write(&screen, (const unsigned char *)OUTPUT, strlen(OUTPUT));
	item_next = 0U;
	line = readline(PROMPT);
	CHECK(item_next == item_count);
	CHECK(line != NULL && strcmp(line, returned) == 0);

	/* Each key's change of the screen is one write, so that a terminal never shows half of it. */
	CHECK(writes_most <= 1U);
	CHECK(writes <= 1U);
	writes_most = 0U;
	writes = 0U;

	/* The output after Enter starts on a row of its own. */
	terminal_screen_write(&screen, (const unsigned char *)"after\r\n", 7U);
	(void)snprintf(expected, sizeof(expected), "%s%s%s\nafter", OUTPUT_TEXT, PROMPT, returned);
	length = terminal_screen_text(&screen, shown, sizeof(shown) - 1U);
	shown[length] = '\0';
	checks++;
	if (strcmp(shown, expected) != 0) {
		failures++;
		fprintf(stderr, "FAIL after Enter: screen [%s]; want [%s]\n", shown, expected);
	}

	free(line);
	item_count = 0U;
}

/* Digits and letters, the same for the script and what is expected of it. */
static void
text_of(
	char *text,
	size_t count)
{
	size_t at;

	for (at = 0U; at < count; at++)
		text[at] = (char)('a' + at % 26U);
	text[count] = '\0';
}

/* ---- E1: a line that ends exactly at the right edge ---- */

static void
e1(void)
{
	char text[64];
	char more[64];

	/* 38 characters after the prompt are 40 cells: the cursor is at the next row's start. */
	text_of(text, 38U);
	text_of(more, 43U);
	keys(text);
	expect(text, 38U);
	keys(more + 38);
	expect(more, 43U);
	resize(80U);
	expect(more, 43U);
	keys("\r");
	edit(40U, more);
}

/* The row above the cursor after an exactly full row is marked as going on. */
static void
e1_mark(void)
{
	char text[64];

	text_of(text, 38U);
	keys(text);
	width = 40U;
	terminal_screen_init(&screen, width, SCREEN_ROWS);
	item_next = 0U;
	free(readline(PROMPT));
	CHECK(terminal_screen_line_wrap(&screen, 0UL) == TERMINAL_WRAP_FULL);
	item_count = 0U;
}

/* ---- E2: narrower and wider while a long line is typed ---- */

static void
e2(void)
{
	char text[128];
	char one[128];
	char two[128];
	char key[2];

	/* Sixty characters at 80, a key at 40, and a key at 80 again. */
	text_of(text, 60U);
	text_of(one, 61U);
	text_of(two, 62U);
	keys(text);
	expect(text, 60U);
	resize(40U);
	key[0] = one[60];
	key[1] = '\0';
	keys(key);
	expect(one, 61U);
	resize(80U);
	key[0] = two[61];
	keys(key);
	expect(two, 62U);
	keys("\r");
	edit(80U, two);
}

/* ---- E3: the cursor in the middle of the line ---- */

static void
e3(void)
{
	char text[128];
	char line[LINE_BYTES];

	text_of(text, 60U);
	keys(text);
	repeat("\002", 10U);
	expect(text, 50U);
	resize(40U);
	keys("\002");
	expect(text, 49U);
	keys("\006");
	expect(text, 50U);

	/* An insert, a delete under the cursor and a backspace before it. */
	keys("X");
	(void)snprintf(line, sizeof(line), "%.50sX%s", text, text + 50);
	expect(line, 51U);
	keys("\004");
	(void)snprintf(line, sizeof(line), "%.50sX%s", text, text + 51);
	expect(line, 51U);
	resize(80U);
	keys("\177");
	(void)snprintf(line, sizeof(line), "%.50s%s", text, text + 51);
	expect(line, 50U);
	resize(33U);
	keys("\001");
	expect(line, 0U);
	resize(70U);
	keys("\005");
	expect(line, 59U);
	resize(25U);
	keys("\033[D");
	expect(line, 58U);
	keys("\r");
	edit(80U, line);
}

/* ---- E4: wide characters ---- */

static void
e4_spare_cell(void)
{
	char line[LINE_BYTES];
	char more[LINE_BYTES * 2U];
	size_t at;
	unsigned index;

	/* Thirty wide characters: at 41 columns the twentieth leaves one cell of the first row. */
	line[0] = '\0';
	for (index = 0U; index < 30U; index++)
		(void)strcat(line, WIDE);
	keys(line);
	expect(line, 90U);
	resize(41U);
	keys("x");
	(void)snprintf(more, sizeof(more), "%sx", line);
	expect(more, 91U);

	/* Back over the wide characters to before the one that wrapped, and an insert there. */
	repeat("\002", 1U + 30U - 19U);
	at = 19U * 3U;
	expect(more, at);
	keys("y");
	(void)snprintf(more, sizeof(more), "%.*sy%sx", (int)at, line, line + at);
	expect(more, at + 1U);
	resize(60U);
	keys("\005");
	expect(more, strlen(more));
	resize(41U);
	keys("\001");
	expect(more, 0U);
	keys("\r");
	edit(80U, more);
}

/* The cursor on the wide character that the new width, or the old one, wraps with one cell to spare. */
static void
e4_cursor_on_the_wrapped(void)
{
	char line[LINE_BYTES];
	char more[LINE_BYTES * 2U];
	size_t at;
	unsigned index;

	line[0] = '\0';
	for (index = 0U; index < 30U; index++)
		(void)strcat(line, WIDE);
	at = 19U * 3U;

	/* Put there at 80, then 41 columns wraps that character. */
	keys(line);
	repeat("\002", 30U - 19U);
	expect(line, at);
	resize(41U);
	keys("z");
	(void)snprintf(more, sizeof(more), "%.*sz%s", (int)at, line, line + at);
	expect(more, at + 1U);

	/* Put there while it is wrapped, then a width that does not wrap it. */
	keys("\177");
	expect(line, at);
	resize(80U);
	keys("w");
	(void)snprintf(more, sizeof(more), "%.*sw%s", (int)at, line, line + at);
	expect(more, at + 1U);

	/* And one that wraps it again while the cursor is on it. */
	keys("\177");
	resize(41U);
	keys("\006");
	expect(line, at + 3U);
	keys("\002");
	resize(45U);
	keys("\006");
	expect(line, at + 3U);
	keys("\r");
	edit(80U, line);
}

static void
e4_between_bytes(void)
{
	char line[LINE_BYTES];
	char more[LINE_BYTES * 2U];
	unsigned index;

	line[0] = '\0';
	for (index = 0U; index < 20U; index++)
		(void)strcat(line, WIDE);
	keys(line);

	/* The width changes after the first byte of the next character; at the end of the line. */
	keys("\xe3");
	resize(37U);
	keys("\x81\x82");
	(void)snprintf(more, sizeof(more), "%s%s", line, WIDE);
	expect(more, strlen(more));

	/* The same in the middle of the line. */
	repeat("\002", 10U);
	keys("\xe3");
	resize(80U);
	keys("\x81\x82");
	(void)snprintf(more, sizeof(more), "%.33s%s%s", line, WIDE, line + 33);
	(void)strcat(more, WIDE);
	expect(more, 36U);
	keys("\r");
	edit(60U, more);
}

int
main(void)
{
	e1();
	e1_mark();
	e2();
	e3();
	e4_spare_cell();
	e4_between_bytes();
	e4_cursor_on_the_wrapped();

	printf("checks %d, failures %d\n", checks, failures);
	if (failures != 0) {
		printf("libedit-resize-host-test: FAIL\n");
		return 1;
	}
	printf("libedit-resize-host-test: PASS\n");
	return 0;
}
