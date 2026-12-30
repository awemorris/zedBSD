/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of terminal's combining characters: how the grid keeps them
 * with its cells, how copying and finding read them, and how the glyph
 * atlas and the frame's quads draw them (with the desktop's fonts).
 *
 * The expected values are derived from the rules (which cell a mark goes
 * to, which pairs compose, where a mark is laid), not from a run.
 *
 * Built and run by tests/terminal-marks-host-test.sh from the top of the
 * tree; the argument is a directory with the script fonts under their
 * installed names.
 */

#include "userland/desktop/terminal/terminal.h"
#include "userland/desktop/picture/color-glyph.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_MONO	"userland/desktop/fonts/mahora/Mahora-Mono.ttf"
#define TEST_COMPANION	"userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf"
#define TEST_FALLBACK	"userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf"
#define TEST_ATLAS	2048U

static unsigned test_checks;
static unsigned test_failures;
static struct terminal_screen test_screen;
static const char *test_scripts;

static void test_check(const char *what, int passed);
static void test_init(unsigned columns, unsigned rows);
static void test_write(const char *text);
static unsigned test_marks_of(unsigned column, unsigned row, uint32_t *marks);
static unsigned test_total_marks(void);
static void test_grid(void);
static void test_placing(void);
static void test_editing(void);
static void test_history(void);
static void test_resize(void);
static void test_copy(void);
static void test_search(void);
static void test_pairs(void);
static void test_table(void);
static void test_font_open(struct terminal_font *font, unsigned char *atlas, unsigned pixels, unsigned width, unsigned height);
static unsigned test_pixel(const struct terminal_font *font, unsigned slot, unsigned x, unsigned y);
static unsigned test_cluster(struct terminal_font *font, uint32_t base, const uint32_t *marks, unsigned count, unsigned cells);
static int test_added_rows(const struct terminal_font *font, unsigned plain, unsigned marked, unsigned cells, int *first, int *last);
static int test_first_row(const struct terminal_font *font, unsigned slot, unsigned cells);
static int test_keeps(const struct terminal_font *font, unsigned plain, unsigned marked, unsigned cells);
static void test_glyphs(unsigned char *atlas);
static void test_glyphs_at(unsigned char *atlas, unsigned pixels);
static void test_cluster_limit(unsigned char *atlas);
static unsigned test_quad_slot(const struct terminal_build *build, const struct terminal_font *font, size_t quad);
static void test_frames(unsigned char *atlas);
static void test_written(unsigned char *atlas);

/* The colour decoder is not linked: no font here is a colour font. */
int
kl_color_glyph(
	struct truetype_face *face,
	unsigned glyph,
	unsigned pixels,
	struct kl_color_image *out)
{
	(void)face;
	(void)glyph;
	(void)pixels;
	(void)out;
	return ENOENT;
}

/* The same for the measuring call. */
int
kl_color_glyph_metrics(
	struct truetype_face *face,
	unsigned glyph,
	unsigned pixels,
	struct kl_color_image *out)
{
	(void)face;
	(void)glyph;
	(void)pixels;
	(void)out;
	return ENOENT;
}

/* Runs every check and reports the summary. */
int
main(
	int argc,
	char **argv)
{
	unsigned char *atlas;

	if (argc != 2) {
		fprintf(stderr, "usage: terminal-marks-host-test SCRIPT-FONT-DIRECTORY\n");
		return 2;
	}
	test_scripts = argv[1];
	atlas = malloc((size_t)TEST_ATLAS * TEST_ATLAS * 4U);
	if (atlas == NULL)
		return 2;

	test_grid();
	test_placing();
	test_editing();
	test_history();
	test_resize();
	test_copy();
	test_search();
	test_pairs();
	test_glyphs(atlas);
	test_cluster_limit(atlas);
	test_frames(atlas);
	test_written(atlas);

	/* The full table comes last: it leaves the process's table with no room. */
	test_table();

	free(atlas);
	printf("checks %u, failures %u\n", test_checks, test_failures);
	if (test_failures != 0U) {
		printf("terminal-marks-host-test: FAIL\n");
		return 1;
	}
	printf("terminal-marks-host-test: PASS\n");
	return 0;
}

/* Records one check's result and prints a failure line when it fails. */
static void
test_check(
	const char *what,
	int passed)
{
	test_checks++;
	if (!passed) {
		test_failures++;
		printf("FAIL: %s\n", what);
	}
}

/* Starts an empty screen of a size. */
static void
test_init(
	unsigned columns,
	unsigned rows)
{
	terminal_screen_init(&test_screen, columns, rows);
}

/* Writes a text to the screen. */
static void
test_write(
	const char *text)
{
	terminal_screen_write(&test_screen, (const unsigned char *)text, strlen(text));
}

/* Gives the combining characters of a cell of the screen (room for 16) and how many there are. */
static unsigned
test_marks_of(
	unsigned column,
	unsigned row,
	uint32_t *marks)
{
	return terminal_marks_read(terminal_screen_cell(&test_screen, column, row)->marks, marks);
}

/* Counts the cells of the screen that carry combining characters. */
static unsigned
test_total_marks(void)
{
	unsigned column;
	unsigned row;
	unsigned total;

	total = 0U;
	for (row = 0U; row < test_screen.rows; row++) {
		for (column = 0U; column < test_screen.columns; column++) {
			if (terminal_screen_cell(&test_screen, column, row)->marks != 0U)
				total++;
		}
	}
	return total;
}

/* The cell's size and a combining character after ordinary and wide characters. */
static void
test_grid(void)
{
	uint32_t marks[16];
	unsigned count;

	test_check("the cell stays 16 bytes", sizeof(struct terminal_cell) == 16U);

	test_init(10U, 3U);
	test_write("e\xcc\x81x");
	count = test_marks_of(0U, 0U, marks);
	test_check("e carries U+0301", terminal_screen_cell(&test_screen, 0U, 0U)->codepoint == 'e' && count == 1U && marks[0] == 0x301U);
	test_check("x carries nothing", terminal_screen_cell(&test_screen, 1U, 0U)->codepoint == 'x' && terminal_screen_cell(&test_screen, 1U, 0U)->marks == 0U);
	test_check("the mark does not move the cursor", test_screen.cursor_column == 2U);

	/* A wide character keeps the mark in its left half. */
	test_init(10U, 3U);
	test_write("\xe3\x81\x8b\xcc\x81");
	count = test_marks_of(0U, 0U, marks);
	test_check("the wide character carries U+0301", count == 1U && marks[0] == 0x301U);
	test_check("the right half carries nothing", terminal_screen_cell(&test_screen, 1U, 0U)->marks == 0U);
}

/* Which cell a mark goes to at the margins and after a move. */
static void
test_placing(void)
{
	uint32_t marks[16];
	unsigned count;
	unsigned index;
	static const uint32_t five[5] = { 0x300U, 0x301U, 0x302U, 0x303U, 0x304U };

	/* With the wrap pending the mark goes to the last column's cell. */
	test_init(10U, 3U);
	test_write("abcdefghij\xcc\x81");
	count = test_marks_of(9U, 0U, marks);
	test_check("pending wrap: the mark is on column 9", count == 1U && marks[0] == 0x301U);
	test_check("pending wrap: column 8 carries nothing", terminal_screen_cell(&test_screen, 8U, 0U)->marks == 0U);
	test_check("pending wrap: the cursor and the wrap stay", test_screen.cursor_column == 9U && test_screen.wrap_pending == 1 && test_screen.cursor_row == 0U);

	/* A wide character in the last two columns. */
	test_init(10U, 3U);
	test_write("abcdefgh\xe3\x81\x8b\xcc\x81");
	test_check("pending wrap after a wide character: column 8", terminal_screen_cell(&test_screen, 8U, 0U)->marks != 0U);
	test_check("pending wrap after a wide character: not column 9", terminal_screen_cell(&test_screen, 9U, 0U)->marks == 0U);

	/* At the start of a row there is nothing to follow. */
	test_init(10U, 3U);
	test_write("\xcc\x81");
	test_check("home: nothing changes", test_total_marks() == 0U);
	test_write("ab\r\xcc\x81");
	test_check("after CR: nothing changes", test_total_marks() == 0U);
	test_write("\r\n\xcc\x81");
	test_check("after LF: nothing changes, the row above included", test_total_marks() == 0U);

	/* After a move the mark goes to the cell left of the cursor, a blank one included. */
	test_init(10U, 3U);
	test_write("\x1b[5G\xcc\x81");
	count = test_marks_of(3U, 0U, marks);
	test_check("after ESC[5G: the blank at column 3 carries it", terminal_screen_cell(&test_screen, 3U, 0U)->codepoint == ' ' && count == 1U && marks[0] == 0x301U);
	test_check("after ESC[5G: only one cell", test_total_marks() == 1U);

	/* Five marks: four are kept, in order. */
	test_init(10U, 3U);
	test_write("a\xcc\x80\xcc\x81\xcc\x82\xcc\x83\xcc\x84");
	count = test_marks_of(0U, 0U, marks);
	test_check("five marks: four kept", count == 4U);
	for (index = 0U; index < 4U && index < count; index++)
		test_check("five marks: the order is kept", marks[index] == five[index]);
}

/* Overwriting and erasing clear the marks; inserting and deleting move them with their base. */
static void
test_editing(void)
{
	uint32_t marks[16];
	unsigned count;

	test_init(10U, 4U);
	test_write("e\xcc\x81\rz");
	test_check("overwriting clears the mark", terminal_screen_cell(&test_screen, 0U, 0U)->marks == 0U);

	/* The cell that becomes a wide character's right half. */
	test_init(10U, 4U);
	test_write("ab\xcc\x81\r\xe3\x81\x8b");
	test_check("a wide character's right half clears the mark", terminal_screen_cell(&test_screen, 1U, 0U)->continuation == 1 && terminal_screen_cell(&test_screen, 1U, 0U)->marks == 0U);

	test_init(10U, 4U);
	test_write("a\xcc\x81" "b\xcc\x81\r\x1b[K");
	test_check("ESC[K clears", test_total_marks() == 0U);
	test_write("a\xcc\x81\r\n" "b\xcc\x81\x1b[H\x1b[J");
	test_check("ESC[J clears", test_total_marks() == 0U);
	test_write("a\xcc\x81\r\x1b[2X");
	test_check("ESC[X clears", test_total_marks() == 0U);
	test_write("a\xcc\x81\x1b[2J");
	test_check("ESC[2J clears", test_total_marks() == 0U);

	/* Delete and insert characters. */
	test_init(10U, 4U);
	test_write("abc\xcc\x81\r\x1b[P");
	count = test_marks_of(1U, 0U, marks);
	test_check("ESC[P moves the mark with c", terminal_screen_cell(&test_screen, 1U, 0U)->codepoint == 'c' && count == 1U && test_total_marks() == 1U);
	test_write("\r\x1b[2@");
	count = test_marks_of(3U, 0U, marks);
	test_check("ESC[@ moves the mark with c", terminal_screen_cell(&test_screen, 3U, 0U)->codepoint == 'c' && count == 1U && test_total_marks() == 1U);

	/* Insert and delete lines. */
	test_init(10U, 4U);
	test_write("a\xcc\x81\x1b[H\x1b[L");
	test_check("ESC[L moves the row's mark down", terminal_screen_cell(&test_screen, 0U, 1U)->marks != 0U && test_total_marks() == 1U);
	test_write("\x1b[M");
	test_check("ESC[M moves the row's mark up", terminal_screen_cell(&test_screen, 0U, 0U)->marks != 0U && test_total_marks() == 1U);

	/* A resize keeps the marks of the cells that fit. */
	test_init(10U, 4U);
	test_write("a\xcc\x81");
	terminal_screen_resize(&test_screen, 20U, 6U);
	test_check("a resize keeps the mark", terminal_screen_cell(&test_screen, 0U, 0U)->marks != 0U && test_total_marks() == 1U);

	/* The alternate screen starts blank, and leaving it brings the main screen back. */
	test_init(10U, 4U);
	test_write("e\xcc\x81");
	test_check("the mark is there before the alternate screen", test_total_marks() == 1U);
	test_write("\x1b[?1049h");
	test_check("switching to the alternate screen clears the marks", test_total_marks() == 0U);
	test_write("\x1b[?1049l");
	test_check("leaving the alternate screen brings the mark back", test_total_marks() == 1U);
}

/* The scrollback keeps marks, and a slot used again keeps none past a narrower grid. */
static void
test_history(void)
{
	struct terminal_cell *cell;
	uint32_t marks[16];
	unsigned index;

	/* A marked line scrolls into the scrollback. */
	test_init(10U, 2U);
	test_write("a\xcc\x81\r\n\r\n");
	cell = terminal_screen_line_cell(&test_screen, 0U, 0UL);
	test_check("the scrollback keeps the mark", cell != NULL && terminal_marks_read(cell->marks, marks) == 1U);

	/* A wide grid's marked line, then a narrow grid fills the ring to use its slot again. */
	test_init(40U, 2U);
	test_write("\x1b[31G" "a\xcc\x81\r\n\r\n");
	cell = terminal_screen_line_cell(&test_screen, 30U, 0UL);
	test_check("column 30 of the first line is marked", cell != NULL && cell->marks != 0U);
	terminal_screen_resize(&test_screen, 10U, 2U);
	for (index = 0U; index < TERMINAL_HISTORY; index++)
		test_write("\r\n");
	terminal_screen_resize(&test_screen, 40U, 2U);
	cell = terminal_screen_line_cell(&test_screen, 30U, test_screen.scrolled - 1UL);
	test_check("a reused slot has no mark past the narrower grid", cell != NULL && cell->marks == 0U);
}

/* A lower grid keeps the row of the cursor, its rows above in the scrollback; a higher one takes them back. */
static void
test_resize(void)
{
	struct terminal_cell *cell;

	/* Four rows of text, the cursor on the last. */
	test_init(10U, 4U);
	test_write("a\r\nb\r\nc\r\nd$");
	terminal_screen_resize(&test_screen, 10U, 2U);
	cell = terminal_screen_cell(&test_screen, 0U, 1U);
	test_check("a lower grid keeps the cursor's row", cell->codepoint == 'd' && test_screen.cursor_row == 1U);
	cell = terminal_screen_line_cell(&test_screen, 0U, 0UL);
	test_check("the rows above are in the scrollback", test_screen.history_count == 2U && cell != NULL && cell->codepoint == 'a');

	/* Higher again: the rows come back, and the rest is empty. */
	terminal_screen_resize(&test_screen, 10U, 6U);
	test_check("a higher grid takes the rows back", terminal_screen_cell(&test_screen, 0U, 0U)->codepoint == 'a' && test_screen.history_count == 0U);
	test_check("the cursor follows its row", terminal_screen_cell(&test_screen, 0U, 3U)->codepoint == 'd' && test_screen.cursor_row == 3U && test_screen.scrolled == 0UL);

	/* A cursor that has room below moves nothing. */
	terminal_screen_resize(&test_screen, 10U, 5U);
	test_check("a grid with room keeps its top", terminal_screen_cell(&test_screen, 0U, 0U)->codepoint == 'a' && test_screen.cursor_row == 3U);

	/* A program's alternate screen leaves nothing in the scrollback; the main screen set aside keeps its rows there when lower. */
	test_write("\x1b[?1049h\x1b[5;1Hx");
	terminal_screen_resize(&test_screen, 10U, 2U);
	cell = terminal_screen_line_cell(&test_screen, 0U, 0UL);
	test_check("the alternate screen is not kept", test_screen.history_count == 2U && cell != NULL && cell->codepoint == 'a');
}

/* Copying gives back the bytes written, and a short buffer is cut at a whole row. */
static void
test_copy(void)
{
	static const char input[] = "e\xcc\x81x\r\na \xcc\x81  \r\nplain   ";
	static const char expected[] = "e\xcc\x81x\na \xcc\x81\nplain";
	char text[256];
	char *small;
	size_t length;

	test_init(20U, 4U);
	test_write(input);
	length = terminal_screen_text(&test_screen, text, sizeof(text));
	test_check("copy gives the bytes back, a marked trailing space kept", length == sizeof(expected) - 1U && memcmp(text, expected, length) == 0);

	/*
	 * A row is written whole, its trailing spaces included, and then cut to
	 * its text: on a grid of 6 columns row one is 8 bytes while written and 4
	 * kept.  9 bytes cannot take row two, so only row one comes back.
	 */
	test_init(6U, 4U);
	test_write(input);
	small = malloc(9U);
	length = terminal_screen_text(&test_screen, small, 9U);
	test_check("a short buffer ends at the last whole row", length == 4U && memcmp(small, expected, 4U) == 0);
	free(small);

	/* Exactly the first row as written. */
	small = malloc(8U);
	length = terminal_screen_text(&test_screen, small, 8U);
	test_check("a buffer of exactly one row", length == 4U && memcmp(small, expected, 4U) == 0);
	free(small);

	/* A buffer that cannot even take the first row. */
	small = malloc(7U);
	length = terminal_screen_text(&test_screen, small, 7U);
	test_check("a buffer too small for any row", length == 0U);
	free(small);

	/* A voiced kana written in two characters is copied as two characters, not composed. */
	test_init(10U, 2U);
	test_write("\xe3\x81\x8b");
	terminal_screen_cell(&test_screen, 0U, 0U)->marks = (uint16_t)terminal_marks_add(0U, 0x3099U);
	length = terminal_screen_text(&test_screen, text, sizeof(text));
	test_check("copy keeps a decomposed kana", length == 6U && memcmp(text, "\xe3\x81\x8b\xe3\x82\x99", 6U) == 0);
}

/* Finding reads composed pairs and overlooks the other marks. */
static void
test_search(void)
{
	uint32_t query[TERMINAL_SEARCH_LENGTH];
	unsigned long line;
	unsigned column;
	unsigned cells;
	size_t count;
	size_t index;
	char many[128];
	int found;

	test_init(20U, 3U);
	test_write("\xe3\x81\x8b");
	terminal_screen_cell(&test_screen, 0U, 0U)->marks = (uint16_t)terminal_marks_add(0U, 0x3099U);
	count = terminal_search_decode("\xe3\x81\x8c", 3U, query, TERMINAL_SEARCH_LENGTH);
	found = terminal_search_find(&test_screen, query, count, 100UL, 0U, 1, &line, &column, &cells);
	test_check("U+304C finds a decomposed kana", found == 1 && column == 0U && cells == 2U);

	test_init(20U, 3U);
	test_write("caf" "e\xcc\x81");
	count = terminal_search_decode("e", 1U, query, TERMINAL_SEARCH_LENGTH);
	found = terminal_search_find(&test_screen, query, count, 100UL, 0U, 1, &line, &column, &cells);
	test_check("e finds e with U+0301", found == 1 && column == 3U && cells == 1U);
	count = terminal_search_decode("e\xcc\x81", 3U, query, TERMINAL_SEARCH_LENGTH);
	test_check("a mark in the text looked for is not counted", count == 1U && query[0] == 'e');
	found = terminal_search_find(&test_screen, query, count, 100UL, 0U, 1, &line, &column, &cells);
	test_check("e with U+0301 finds it too", found == 1 && column == 3U);

	/* The bar's caret counts cells, not marks. */
	test_check("the bar's caret after e U+0301", terminal_search_bar_column("e\xcc\x81", 3U, 0) == 7U);
	test_check("the bar's caret after a wide kana and e", terminal_search_bar_column("\xe3\x81\x8b" "e", 4U, 0) == 9U);

	/* A query full to its limit still reads the mark of its last character and takes no more. */
	memset(many, 'a', sizeof(many));
	count = terminal_search_decode(many, sizeof(many), query, TERMINAL_SEARCH_LENGTH);
	test_check("the query stops at its limit", count == TERMINAL_SEARCH_LENGTH);
	for (index = 0U; index < count; index++) {
		if (query[index] != 'a')
			break;
	}
	test_check("the query holds only its characters", index == count);
}

/* Which pairs compose. */
static void
test_pairs(void)
{
	test_check("ka", terminal_marks_pair(0x304bU, 0x3099U) == 0x304cU);
	test_check("ha voiced", terminal_marks_pair(0x306fU, 0x3099U) == 0x3070U);
	test_check("ha semi-voiced", terminal_marks_pair(0x306fU, 0x309aU) == 0x3071U);
	test_check("ho semi-voiced", terminal_marks_pair(0x307bU, 0x309aU) == 0x307dU);
	test_check("tsu", terminal_marks_pair(0x3064U, 0x3099U) == 0x3065U);
	test_check("u", terminal_marks_pair(0x3046U, 0x3099U) == 0x3094U);
	test_check("hiragana iteration", terminal_marks_pair(0x309dU, 0x3099U) == 0x309eU);
	test_check("katakana chi", terminal_marks_pair(0x30c1U, 0x3099U) == 0x30c2U);
	test_check("katakana to", terminal_marks_pair(0x30c8U, 0x3099U) == 0x30c9U);
	test_check("katakana ho", terminal_marks_pair(0x30dbU, 0x309aU) == 0x30ddU);
	test_check("katakana u", terminal_marks_pair(0x30a6U, 0x3099U) == 0x30f4U);
	test_check("katakana wa", terminal_marks_pair(0x30efU, 0x3099U) == 0x30f7U);
	test_check("katakana wo", terminal_marks_pair(0x30f2U, 0x3099U) == 0x30faU);
	test_check("katakana iteration", terminal_marks_pair(0x30fdU, 0x3099U) == 0x30feU);
	test_check("hangul LV", terminal_marks_pair(0x1100U, 0x1161U) == 0xac00U);
	test_check("hangul LVT", terminal_marks_pair(0xac00U, 0x11a8U) == 0xac01U);
	test_check("hangul last LV", terminal_marks_pair(0x1112U, 0x1175U) == 0xd788U);
	test_check("hangul LVT takes no second T", terminal_marks_pair(0xac01U, 0x11a8U) == 0U);
	test_check("a has no voiced form", terminal_marks_pair(0x3042U, 0x3099U) == 0U);
	test_check("n has no voiced form", terminal_marks_pair(0x3093U, 0x3099U) == 0U);
	test_check("small tsu has no voiced form", terminal_marks_pair(0x3063U, 0x3099U) == 0U);
	test_check("ka has no semi-voiced form", terminal_marks_pair(0x304bU, 0x309aU) == 0U);
	test_check("latin is not composed", terminal_marks_pair('e', 0x301U) == 0U);
}

/* The lists' numbers as the table grows and once it is full. */
static void
test_table(void)
{
	static const char input[] = "e\xcc\x82\xcc\xa3\xcc\x81 o\xcc\x9b\xcc\x80";
	uint32_t marks[16];
	/* Room for whole rows: a row is written with its trailing spaces before they are cut. */
	char text[512];
	size_t length;
	unsigned first;
	unsigned second;
	unsigned number;
	unsigned count;
	unsigned largest;
	uint32_t mark;

	/* Lists made before the table grows several times are found again and read the same. */
	first = terminal_marks_add(0U, 0x10000U);
	second = terminal_marks_add(first, 0x301U);
	for (mark = 0x10001U; mark < 0x10001U + 5000U; mark++)
		(void)terminal_marks_add(0U, mark);
	test_check("a list keeps its number as the table grows", terminal_marks_add(0U, 0x10000U) == first && terminal_marks_add(first, 0x301U) == second);
	count = terminal_marks_read(second, marks);
	test_check("and reads the same", count == 2U && marks[0] == 0x10000U && marks[1] == 0x301U);

	/* A screen written after the table has grown copies every character. */
	test_init(80U, 3U);
	test_write(input);
	length = terminal_screen_text(&test_screen, text, sizeof(text));
	test_check("a new screen after the growth copies its marks", length == sizeof(input) - 1U && memcmp(text, input, length) == 0);

	/* Up to the last number. */
	largest = second;
	for (mark = 0x20000U; mark < 0x20000U + 70000U; mark++) {
		number = terminal_marks_add(0U, mark);
		if (number > largest)
			largest = number;
	}
	test_check("the numbers stop at 65535", largest == 65535U);
	test_check("a list made before keeps its number", terminal_marks_add(0U, 0x10000U) == first);
	test_check("a new list in a full table keeps the old number", terminal_marks_add(first, 0x100000U) == first);
	test_check("a new list from none in a full table is none", terminal_marks_add(0U, 0x100000U) == 0U);
	test_check("a number that names no list reads nothing", terminal_marks_read(TERMINAL_MARKS_SETS, marks) == 0U);
	test_check("a number that names no list is kept", terminal_marks_add(TERMINAL_MARKS_SETS, 0x301U) == TERMINAL_MARKS_SETS);
}

/* Opens the desktop's fonts at a size over an atlas. */
static void
test_font_open(
	struct terminal_font *font,
	unsigned char *atlas,
	unsigned pixels,
	unsigned width,
	unsigned height)
{
	int error;

	error = terminal_font_open(font, TEST_MONO, TEST_COMPANION, pixels);
	test_check("the font opens", error == 0);
	error = terminal_font_fallback(font, TEST_FALLBACK);
	test_check("the fallback opens", error == 0);
	font->script_directory = test_scripts;
	error = terminal_font_attach(font, atlas, (size_t)TEST_ATLAS * 4U, width, height);
	test_check("the atlas attaches", error == 0);
}

/* The coverage of a pixel of a slot (or of the slot after it, for x past one cell). */
static unsigned
test_pixel(
	const struct terminal_font *font,
	unsigned slot,
	unsigned x,
	unsigned y)
{
	unsigned per_row;
	unsigned origin_x;
	unsigned origin_y;
	const uint32_t *row;

	per_row = font->atlas_width / font->cell_width;
	origin_x = (slot % per_row) * font->cell_width;
	origin_y = (slot / per_row) * font->cell_height;
	row = (const uint32_t *)(font->pixels + (size_t)(origin_y + y) * font->row_pitch);
	return row[origin_x + x] >> 24;
}

/* The slot of a base with a list of marks. */
static unsigned
test_cluster(
	struct terminal_font *font,
	uint32_t base,
	const uint32_t *marks,
	unsigned count,
	unsigned cells)
{
	unsigned list;
	unsigned index;

	list = 0U;
	for (index = 0U; index < count; index++)
		list = terminal_marks_add(list, marks[index]);
	return terminal_font_cluster_slot(font, base, list, cells);
}

/* Finds the rows a marked slot covers more than a plain one; returns how many pixels. */
static int
test_added_rows(
	const struct terminal_font *font,
	unsigned plain,
	unsigned marked,
	unsigned cells,
	int *first,
	int *last)
{
	unsigned x;
	unsigned y;
	int added;

	added = 0;
	*first = -1;
	*last = -1;
	for (y = 0U; y < font->cell_height; y++) {
		for (x = 0U; x < cells * font->cell_width; x++) {
			if (test_pixel(font, marked, x, y) <= test_pixel(font, plain, x, y))
				continue;
			added++;
			if (*first < 0)
				*first = (int)y;
			*last = (int)y;
		}
	}
	return added;
}

/* The first row of a slot with any coverage, or -1. */
static int
test_first_row(
	const struct terminal_font *font,
	unsigned slot,
	unsigned cells)
{
	unsigned x;
	unsigned y;

	for (y = 0U; y < font->cell_height; y++) {
		for (x = 0U; x < cells * font->cell_width; x++) {
			if (test_pixel(font, slot, x, y) != 0U)
				return (int)y;
		}
	}
	return -1;
}

/* Tells whether every pixel of the plain slot is kept in the marked one. */
static int
test_keeps(
	const struct terminal_font *font,
	unsigned plain,
	unsigned marked,
	unsigned cells)
{
	unsigned x;
	unsigned y;

	for (y = 0U; y < font->cell_height; y++) {
		for (x = 0U; x < cells * font->cell_width; x++) {
			if (test_pixel(font, marked, x, y) < test_pixel(font, plain, x, y))
				return 0;
		}
	}
	return 1;
}

/* The glyphs at the two sizes. */
static void
test_glyphs(
	unsigned char *atlas)
{
	test_glyphs_at(atlas, 16U);
	test_glyphs_at(atlas, 24U);
}

/* What the atlas draws for base characters with marks. */
static void
test_glyphs_at(
	unsigned char *atlas,
	unsigned pixels)
{
	struct terminal_font font;
	static const uint32_t voiced[1] = { 0x3099U };
	static const uint32_t acute[1] = { 0x301U };
	static const uint32_t slash[1] = { 0x338U };
	static const uint32_t thai[2] = { 0x0e34U, 0x0e48U };
	static const uint32_t missing[1] = { 0x1affU };
	static const uint32_t joiner[1] = { 0x200dU };
	static const uint32_t selector[1] = { 0xfe0fU };
	static const uint32_t keycap[2] = { 0xfe0fU, 0x20e3U };
	static const uint32_t circle[1] = { 0x20ddU };
	unsigned plain;
	unsigned marked;
	unsigned twice;
	unsigned base;
	unsigned one;
	unsigned two;
	unsigned used;
	int x_top;
	int added;
	int first;
	int last;
	int top_row;
	int vowel_first;
	int vowel_last;
	int tone_first;
	int tone_last;

	test_font_open(&font, atlas, pixels, TEST_ATLAS, TEST_ATLAS);

	/* A composed pair is the composed character's own slot. */
	plain = terminal_font_wide_slot(&font, 0x304cU);
	marked = test_cluster(&font, 0x304bU, voiced, 1U, 2U);
	test_check("ka with U+3099 is U+304C's slot", marked == plain);

	/* An accent over e: its own slot, e kept, pixels added above the x-height, and the same again. */
	plain = terminal_font_slot(&font, 'e');
	marked = test_cluster(&font, 'e', acute, 1U, 1U);
	test_check("e with U+0301 has its own slot", marked != plain);
	test_check("e is kept under its accent", test_keeps(&font, plain, marked, 1U));
	x_top = test_first_row(&font, terminal_font_slot(&font, 'x'), 1U);
	added = test_added_rows(&font, plain, marked, 1U, &first, &last);
	test_check("the accent is above the x-height", added > 0 && first < x_top);
	used = font.used;
	twice = test_cluster(&font, 'e', acute, 1U, 1U);
	test_check("the same cluster keeps its slot", twice == marked && font.used == used);
	test_check("the plain e is still e's", terminal_font_slot(&font, 'e') == plain);

	/* An overlay mark crosses its base and keeps every pixel of it. */
	plain = terminal_font_slot(&font, 'H');
	marked = test_cluster(&font, 'H', slash, 1U, 1U);
	test_check("H with U+0338 has its own slot", marked != plain);
	test_check("H is kept under the slash", test_keeps(&font, plain, marked, 1U));
	added = test_added_rows(&font, plain, marked, 1U, &first, &last);
	test_check("the slash adds pixels", added > 0);

	/* An accent over a capital leaves a clear row between them. */
	plain = terminal_font_slot(&font, 'A');
	marked = test_cluster(&font, 'A', acute, 1U, 1U);
	top_row = test_first_row(&font, plain, 1U);
	added = test_added_rows(&font, plain, marked, 1U, &first, &last);
	test_check("the accent on A is there", added > 0);
	test_check("a clear row lies between A and its accent", last < top_row - 1);

	/* Thai: the tone mark sits above the vowel above the consonant. */
	base = terminal_font_slot(&font, 0x0e01U);
	one = test_cluster(&font, 0x0e01U, thai, 1U, 1U);
	two = test_cluster(&font, 0x0e01U, thai, 2U, 1U);
	test_check("the Thai cluster has its own slot", one != base && two != one);
	added = test_added_rows(&font, base, one, 1U, &vowel_first, &vowel_last);
	test_check("the Thai vowel is drawn", added > 0);
	added = test_added_rows(&font, one, two, 1U, &tone_first, &tone_last);
	test_check("the Thai tone is above the vowel", added > 0 && tone_first < vowel_first && tone_last < vowel_last);

	/* A mark no font has, and invisible ones, leave the base's slot. */
	plain = terminal_font_slot(&font, 'a');
	test_check("a mark no font has", test_cluster(&font, 'a', missing, 1U, 1U) == plain);
	test_check("ZERO WIDTH JOINER", test_cluster(&font, 'a', joiner, 1U, 1U) == plain);
	test_check("VARIATION SELECTOR-16", test_cluster(&font, 'a', selector, 1U, 1U) == plain);

	/* A mark much wider than the cell is not drawn; in two cells it fits and is. */
	plain = terminal_font_slot(&font, '1');
	test_check("a keycap on 1 is 1's slot", test_cluster(&font, '1', keycap, 2U, 1U) == plain);
	plain = terminal_font_slot(&font, 'a');
	test_check("an enclosing circle on a is a's slot", test_cluster(&font, 'a', circle, 1U, 1U) == plain);
	test_check("an accent on a has its own slot", test_cluster(&font, 'a', acute, 1U, 1U) != plain);
	plain = terminal_font_wide_slot(&font, 0x3042U);
	marked = test_cluster(&font, 0x3042U, circle, 1U, 2U);
	added = test_added_rows(&font, plain, marked, 2U, &first, &last);
	test_check("an enclosing circle round a wide kana is drawn", marked != plain && added > 0);

	terminal_font_close(&font);
}

/*
 * The slots of characters with marks are kept to a quarter of the atlas,
 * whatever the plain characters take, and the table of drawn characters
 * keeps empty places however many characters share a slot.
 */
static void
test_cluster_limit(
	unsigned char *atlas)
{
	struct terminal_font font;
	uint32_t marks[2];
	unsigned plain;
	unsigned slot;
	unsigned again;
	unsigned used;
	unsigned shared;
	unsigned index;
	unsigned wide;
	uint32_t codepoint;
	int own;
	int same;

	test_font_open(&font, atlas, 16U, 10U * 10U, 22U * 4U);
	test_check("a small atlas of 40 slots", font.slots == 40U);

	/* Plain characters past half the atlas do not stop a marked character from having its slot. */
	codepoint = 'a';
	while (font.used < 24U) {
		(void)terminal_font_slot(&font, codepoint);
		codepoint++;
	}
	plain = terminal_font_slot(&font, 'a');
	marks[0] = 0x300U;
	slot = test_cluster(&font, 'a', marks, 1U, 1U);
	test_check("past half full of plain characters, a marked one has its own slot", slot != plain && font.cluster_used == 1U);

	/* Nine slots of the ten that marked characters may have. */
	own = 1;
	for (index = 1U; index < 9U; index++) {
		marks[0] = 0x300U + index;
		slot = test_cluster(&font, 'a', marks, 1U, 1U);
		if (slot == plain)
			own = 0;
	}
	test_check("nine marked characters have slots", own == 1 && font.cluster_used == 9U);

	/* A wide one would take two of the one left: it shows its base alone. */
	wide = terminal_font_wide_slot(&font, 0x3042U);
	used = font.used;
	marks[0] = 0x301U;
	slot = test_cluster(&font, 0x3042U, marks, 1U, 2U);
	test_check("a wide one past the limit is the wide base's slot", slot == wide && font.used == used && font.cluster_used == 9U);

	/* The tenth takes the last, and the eleventh is its base. */
	marks[0] = 0x309U;
	slot = test_cluster(&font, 'a', marks, 1U, 1U);
	test_check("the tenth has its slot", slot != plain && font.cluster_used == 10U);
	used = font.used;
	marks[0] = 0x30aU;
	slot = test_cluster(&font, 'a', marks, 1U, 1U);
	test_check("the eleventh is the base's slot", slot == plain && font.used == used && font.cluster_used == 10U);
	shared = font.shared_used;
	again = test_cluster(&font, 'a', marks, 1U, 1U);
	test_check("and is remembered", again == plain && font.shared_used == shared);
	slot = terminal_font_slot(&font, 'Z');
	test_check("a new plain character is still drawn", slot == used && font.used == used + 1U);

	/* Many lists that share a slot (invisible marks, and ones past the limit) leave the table with room. */
	same = 1;
	for (index = 0U; index < 200U; index++) {
		marks[0] = 0xfe00U + index / 16U;
		marks[1] = 0xfe00U + index % 16U;
		if (test_cluster(&font, 'a', marks, 2U, 1U) != plain)
			same = 0;
		marks[0] = 0x300U + index % 100U;
		marks[1] = 0x300U + index / 100U;
		if (index >= 10U && test_cluster(&font, 'a', marks, 2U, 1U) != plain)
			same = 0;
	}
	test_check("every list that shares is the base's slot", same == 1);
	test_check("shared entries stop at a quarter of the slots", font.shared_used == 10U);
	slot = terminal_font_slot(&font, 'Y');
	test_check("the table still finds and adds characters", slot == used + 1U && terminal_font_slot(&font, 'Y') == slot);

	terminal_font_close(&font);
}

/* The slot a quad samples, from its first corner's atlas place. */
static unsigned
test_quad_slot(
	const struct terminal_build *build,
	const struct terminal_font *font,
	size_t quad)
{
	const float *vertex;
	unsigned x;
	unsigned y;

	vertex = build->vertices + quad * TERMINAL_QUAD_VERTICES * TERMINAL_VERTEX_FLOATS;
	x = (unsigned)(vertex[2] * (float)font->atlas_width + 0.5f);
	y = (unsigned)(vertex[3] * (float)font->atlas_height + 0.5f);
	return (y / font->cell_height) * (font->atlas_width / font->cell_width) + x / font->cell_width;
}

/* The frame's quads show clusters, and a mark alone rebuilds its row. */
static void
test_frames(
	unsigned char *atlas)
{
	static struct terminal_window window;
	struct terminal_font font;
	struct terminal_build build;
	const float *caret;
	uint32_t count;
	uint32_t quads;
	unsigned slot;
	unsigned expected;
	size_t row_quads;
	int error;

	test_font_open(&font, atlas, 16U, TEST_ATLAS, TEST_ATLAS);
	error = terminal_build_open(&build);
	test_check("the build opens", error == 0);
	build.width = 800U;
	build.height = 600U;

	/* Row 0 is e with an accent, row 1 a space with one, and the cursor is on row 2. */
	test_init(10U, 3U);
	test_write("e\xcc\x81\r\n\x1b[2G\xcc\x81\r\n");
	count = terminal_build_frame(&build, &test_screen, &font, NULL);
	test_check("a quad a cell", count == 30U * TERMINAL_QUAD_VERTICES);
	expected = terminal_font_cluster_slot(&font, 'e', terminal_screen_cell(&test_screen, 0U, 0U)->marks, 1U);
	test_check("e's quad shows the cluster", test_quad_slot(&build, &font, 0U) == expected && expected != terminal_font_slot(&font, 'e'));
	expected = terminal_font_cluster_slot(&font, ' ', terminal_screen_cell(&test_screen, 0U, 1U)->marks, 1U);
	test_check("a marked space's quad shows the cluster", test_quad_slot(&build, &font, 10U) == expected && expected != terminal_font_slot(&font, ' '));

	/* The same again builds no row. */
	count = terminal_build_frame(&build, &test_screen, &font, NULL);
	test_check("an unchanged frame builds nothing", build.range_count == 0U);

	/* A mark added to row 1's first cell rebuilds that row alone. */
	terminal_screen_cell(&test_screen, 4U, 1U)->marks = (uint16_t)terminal_marks_add(0U, 0x300U);
	count = terminal_build_frame(&build, &test_screen, &font, NULL);
	row_quads = 10U * TERMINAL_QUAD_VERTICES;
	test_check("a new mark rebuilds its row only", build.range_count == 1U && build.ranges[0].first == row_quads && build.ranges[0].count == row_quads);

	/* The input method's text: a character with its mark is one quad, and a leading mark has its own space. */
	memcpy(window.preedit, "e\xcc\x81x", 5U);
	window.preedit_begin = -1;
	window.preedit_end = -1;
	count = terminal_build_frame(&build, &test_screen, &font, &window);
	quads = count / TERMINAL_QUAD_VERTICES;
	test_check("the composed text takes two quads", quads == 32U);
	expected = terminal_font_cluster_slot(&font, 'e', terminal_marks_add(0U, 0x301U), 1U);
	test_check("the composed e shows its accent", test_quad_slot(&build, &font, 30U) == expected);
	memcpy(window.preedit, "\xcc\x81", 3U);
	count = terminal_build_frame(&build, &test_screen, &font, &window);
	quads = count / TERMINAL_QUAD_VERTICES;
	test_check("a leading mark takes one quad", quads == 31U);
	expected = terminal_font_cluster_slot(&font, ' ', terminal_marks_add(0U, 0x301U), 1U);
	slot = test_quad_slot(&build, &font, 30U);
	test_check("a leading mark is over a space", slot == expected);

	/* A cursor of the composed text is one quad more, a thin bar before the character it is at. */
	memcpy(window.preedit, "ab", 3U);
	window.preedit_begin = 1;
	window.preedit_end = 1;
	count = terminal_build_frame(&build, &test_screen, &font, &window);
	quads = count / TERMINAL_QUAD_VERTICES;
	test_check("a cursor adds one quad", quads == 33U);
	caret = build.vertices + (size_t)32U * TERMINAL_QUAD_VERTICES * TERMINAL_VERTEX_FLOATS;
	test_check("the cursor is before b", caret[0] == (float)(font.padding + 1U * font.cell_width));
	test_check("the cursor is two pixels wide", caret[TERMINAL_VERTEX_FLOATS] - caret[0] == 2.0f);
	window.preedit_begin = 2;
	window.preedit_end = 2;
	count = terminal_build_frame(&build, &test_screen, &font, &window);
	caret = build.vertices + (size_t)32U * TERMINAL_QUAD_VERTICES * TERMINAL_VERTEX_FLOATS;
	test_check("a cursor after the text", count / TERMINAL_QUAD_VERTICES == 33U && caret[0] == (float)(font.padding + 2U * font.cell_width));
	window.preedit_begin = 0;
	window.preedit_end = 2;
	count = terminal_build_frame(&build, &test_screen, &font, &window);
	test_check("a converted segment has no cursor", count / TERMINAL_QUAD_VERTICES == 32U);

	/* The search bar over the last row: its quads are one a cell, the query's mark sharing its base's. */
	window.preedit[0] = '\0';
	window.search_open = 1;
	memcpy(window.search_query, "e\xcc\x81", 4U);
	window.search_length = 3U;
	window.search_found = 1;
	window.search_line = 100UL;
	count = terminal_build_frame(&build, &test_screen, &font, &window);
	expected = terminal_font_cluster_slot(&font, 'e', terminal_marks_add(0U, 0x301U), 1U);
	/* "Find: " is six cells, then e, then the caret block: the bar's quads follow the 30 of the grid. */
	test_check("the bar draws the query's e with its accent", test_quad_slot(&build, &font, 36U) == expected);
	test_check("the bar fills its row", count / TERMINAL_QUAD_VERTICES == 40U);

	terminal_build_close(&build);
	terminal_font_close(&font);
}

/*
 * Decomposed kana and Hangul, Thai and the characters that show nothing, as a
 * program writes them: the cells that keep them, what copying gives back, how
 * finding reads them and which slot draws them.
 */
static void
test_written(
	unsigned char *atlas)
{
	/* ka with U+3099 and x; ko kai with its vowel and tone; the jamo of U+AC01; marks that show nothing. */
	static const char kana[] = "\xe3\x81\x8b\xe3\x82\x99x";
	static const char thai[] = "\xe0\xb8\x81\xe0\xb8\xb4\xe0\xb9\x88";
	static const char hangul[] = "\xe1\x84\x80\xe1\x85\xa1\xe1\x86\xa8";
	static const char invisible[] = "a\xe2\x80\x8b\xe2\x81\xa0" "b";
	static const char hyphen[] = "a\xc2\xad" "b";
	static const char copied[] = "\xe3\x81\x8b\xe3\x82\x99x\r\n"
	    "\xe0\xb8\x81\xe0\xb8\xb4\xe0\xb9\x88\r\n"
	    "\xe1\x84\x80\xe1\x85\xa1\xe1\x86\xa8\r\n"
	    "a\xe2\x80\x8b\xe2\x81\xa0" "b\r\n"
	    "a\xc2\xad" "b";
	static const char back[] = "\xe3\x81\x8b\xe3\x82\x99x\n"
	    "\xe0\xb8\x81\xe0\xb8\xb4\xe0\xb9\x88\n"
	    "\xe1\x84\x80\xe1\x85\xa1\xe1\x86\xa8\n"
	    "a\xe2\x80\x8b\xe2\x81\xa0" "b\n"
	    "a\xc2\xad" "b";
	struct terminal_font font;
	struct terminal_cell *cell;
	uint32_t query[TERMINAL_SEARCH_LENGTH];
	uint32_t marks[16];
	char text[512];
	unsigned long line;
	unsigned column;
	unsigned cells;
	unsigned count;
	size_t length;
	size_t found_count;
	int found;

	/* The mark of a kana stays with it, in the cell two wide. */
	test_init(20U, 3U);
	test_write(kana);
	count = test_marks_of(0U, 0U, marks);
	test_check("ka keeps U+3099", count == 1U && marks[0] == 0x3099U && test_screen.cursor_column == 3U);

	/* Thai's vowel and tone stay with the consonant, in one cell. */
	test_init(20U, 3U);
	test_write(thai);
	count = test_marks_of(0U, 0U, marks);
	test_check("ko kai keeps its vowel and tone", count == 2U && marks[0] == 0x0e34U && marks[1] == 0x0e48U && test_screen.cursor_column == 1U);

	/* The vowel and the trailing consonant join the leading one. */
	test_init(20U, 3U);
	test_write(hangul);
	count = test_marks_of(0U, 0U, marks);
	test_check("the jamo of U+AC01 are one cell two wide", count == 2U && marks[0] == 0x1161U && marks[1] == 0x11a8U && test_screen.cursor_column == 2U);

	/* The zero width space and the word joiner take no cell; the soft hyphen takes one. */
	test_init(20U, 3U);
	test_write(invisible);
	count = test_marks_of(0U, 0U, marks);
	test_check("U+200B and U+2060 stay with a", count == 2U && marks[0] == 0x200bU && marks[1] == 0x2060U && test_screen.cursor_column == 2U);
	test_init(20U, 3U);
	test_write(hyphen);
	test_check("U+00AD takes its own cell", terminal_screen_cell(&test_screen, 1U, 0U)->codepoint == 0xadU && test_screen.cursor_column == 3U);

	/* Copying gives back the characters as they were written. */
	test_init(20U, 8U);
	test_write(copied);
	length = terminal_screen_text(&test_screen, text, sizeof(text));
	test_check("copy gives the written characters back", length == sizeof(back) - 1U && memcmp(text, back, length) == 0);

	/* The text looked for is composed the same way, and a mark that composes with nothing is left out. */
	found_count = terminal_search_decode(kana, 6U, query, TERMINAL_SEARCH_LENGTH);
	test_check("the query composes a decomposed kana", found_count == 1U && query[0] == 0x304cU);
	found_count = terminal_search_decode(hangul, sizeof(hangul) - 1U, query, TERMINAL_SEARCH_LENGTH);
	test_check("the query composes the jamo", found_count == 1U && query[0] == 0xac01U);
	found_count = terminal_search_decode(thai, sizeof(thai) - 1U, query, TERMINAL_SEARCH_LENGTH);
	test_check("the query leaves Thai marks out", found_count == 1U && query[0] == 0x0e01U);
	found_count = terminal_search_decode(invisible, 4U, query, TERMINAL_SEARCH_LENGTH);
	test_check("the query leaves U+200B out", found_count == 1U && query[0] == 'a');
	test_check("the bar's caret after a decomposed kana and x", terminal_search_bar_column(kana, sizeof(kana) - 1U, 0) == 9U);

	/* The composed and the decomposed text both find what was written decomposed. */
	test_init(20U, 3U);
	test_write(kana);
	found_count = terminal_search_decode("\xe3\x81\x8c", 3U, query, TERMINAL_SEARCH_LENGTH);
	found = terminal_search_find(&test_screen, query, found_count, 100UL, 0U, 1, &line, &column, &cells);
	test_check("U+304C finds the written kana", found == 1 && column == 0U && cells == 2U);
	found_count = terminal_search_decode(kana, 6U, query, TERMINAL_SEARCH_LENGTH);
	found = terminal_search_find(&test_screen, query, found_count, 100UL, 0U, 1, &line, &column, &cells);
	test_check("the decomposed query finds it", found == 1 && column == 0U && cells == 2U);
	test_init(20U, 3U);
	test_write(hangul);
	found_count = terminal_search_decode("\xea\xb0\x81", 3U, query, TERMINAL_SEARCH_LENGTH);
	found = terminal_search_find(&test_screen, query, found_count, 100UL, 0U, 1, &line, &column, &cells);
	test_check("U+AC01 finds the written jamo", found == 1 && column == 0U && cells == 2U);
	test_init(20U, 3U);
	test_write(thai);
	found_count = terminal_search_decode("\xe0\xb8\x81", 3U, query, TERMINAL_SEARCH_LENGTH);
	found = terminal_search_find(&test_screen, query, found_count, 100UL, 0U, 1, &line, &column, &cells);
	test_check("ko kai is found under its marks", found == 1 && column == 0U && cells == 1U);

	/* The slots: the composed character for the kana and the jamo, the base's own for what shows nothing. */
	test_font_open(&font, atlas, 16U, TEST_ATLAS, TEST_ATLAS);
	test_init(20U, 3U);
	test_write(kana);
	cell = terminal_screen_cell(&test_screen, 0U, 0U);
	test_check("the written kana draws U+304C", terminal_font_cluster_slot(&font, cell->codepoint, cell->marks, 2U) == terminal_font_wide_slot(&font, 0x304cU));
	test_init(20U, 3U);
	test_write(hangul);
	cell = terminal_screen_cell(&test_screen, 0U, 0U);
	test_check("the written jamo draw U+AC01", terminal_font_cluster_slot(&font, cell->codepoint, cell->marks, 2U) == terminal_font_wide_slot(&font, 0xac01U));
	test_init(20U, 3U);
	test_write(thai);
	cell = terminal_screen_cell(&test_screen, 0U, 0U);
	test_check("the written Thai has its own slot", terminal_font_cluster_slot(&font, cell->codepoint, cell->marks, 1U) != terminal_font_slot(&font, 0x0e01U));
	test_init(20U, 3U);
	test_write(invisible);
	cell = terminal_screen_cell(&test_screen, 0U, 0U);
	test_check("U+200B and U+2060 draw nothing over a", terminal_font_cluster_slot(&font, cell->codepoint, cell->marks, 1U) == terminal_font_slot(&font, 'a'));
	terminal_font_close(&font);
}
