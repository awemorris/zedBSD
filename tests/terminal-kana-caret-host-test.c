/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host pixel tests of Terminal's cursor in kana input: a blue block over the
 * next character (two cells at a line's end, one at the grid's right edge),
 * the ordinary cursor with composed text, a selection, the search bar or in
 * direct input, and the rows built again when the mode changes.  The expected
 * cells are worked out from the characters' widths.
 *
 *   sh tests/terminal-kana-caret-host-test.sh
 */

#include "render-cpu.h"
#include "terminal.h"
#include "userland/desktop/picture/color-glyph.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_MONO	"userland/desktop/fonts/mahora/Mahora-Mono.ttf"
#define TEST_COMPANION	"userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf"
#define TEST_FALLBACK	"userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf"
#define TEST_COLUMNS	40U
#define TEST_WIDTH	600U
#define TEST_HEIGHT	120U

/* The accent's blues. */
#define BLUE_ON_LIGHT	0xff2563ebU
#define BLUE_ON_DARK	0xff60a5faU

static struct terminal_cpu cpu;
static struct terminal_font font;
static struct terminal_screen screen;
static struct terminal_window window;
static uint32_t saved[TEST_WIDTH * TEST_HEIGHT];
static uint32_t typed[TEST_WIDTH * TEST_HEIGHT];
static int test_passed;
static int test_failed;
static uint32_t blue;

int
kl_color_glyph(struct truetype_face *face, unsigned glyph, unsigned pixels, struct kl_color_image *out)
{
	(void)face;
	(void)glyph;
	(void)pixels;
	(void)out;
	return ENOENT;
}

int
kl_color_glyph_metrics(struct truetype_face *face, unsigned glyph, unsigned pixels, struct kl_color_image *out)
{
	(void)face;
	(void)glyph;
	(void)pixels;
	(void)out;
	return ENOENT;
}

static void
check(int ok, const char *name)
{
	if (ok) {
		test_passed++;
		return;
	}
	test_failed++;
	printf("FAIL theme %u: %s\n", window.theme, name);
}

static void
draw(void)
{
	struct kl_rect parts[TERMINAL_CPU_BANDS];
	unsigned count;

	(void)terminal_cpu_draw(&cpu, &screen, &font, &window, parts, &count);
}

/* Draws and tells whether what was painted lies on the grid's first row, and is not nothing. */
static int
draw_first_row(void)
{
	struct kl_rect parts[TERMINAL_CPU_BANDS];
	unsigned count;
	unsigned index;

	count = 0U;
	(void)terminal_cpu_draw(&cpu, &screen, &font, &window, parts, &count);
	for (index = 0U; index < count; index++) {
		if (parts[index].y < (int)font.padding ||
		    parts[index].y + parts[index].height > (int)(font.padding + font.cell_height))
			return 0;
	}
	return count != 0U;
}

static void
write_text(const char *text)
{
	terminal_screen_write(&screen, (const unsigned char *)text, strlen(text));
}

/* A screen with a text, drawn once in direct input and kept. */
static void
open_screen(const char *text)
{
	terminal_screen_init(&screen, TEST_COLUMNS, 3U);
	write_text(text);
	window.kana = 0;
	window.preedit[0] = '\0';
	window.search_open = 0;
	window.search_query[0] = '\0';
	window.search_length = 0U;
	window.search_found = 0;
	cpu.whole = 1;
	draw();
	memcpy(saved, cpu.pixels, sizeof(saved));
}

static int
same(void)
{
	return memcmp(saved, cpu.pixels, sizeof(saved)) == 0;
}

/* Whether the grid rows above the search bar match the saved frame. */
static int
same_grid(void)
{
	unsigned limit_y;
	int diff;

	limit_y = font.padding + (screen.rows - 1U) * font.cell_height;
	diff = memcmp(saved, cpu.pixels, (size_t)limit_y * TEST_WIDTH * sizeof(uint32_t));
	return diff == 0;
}

/*
 * Whether the search bar row has a solid caret block of colour covering
 * [first, first + cells), and neither immediately adjacent pixel column
 * shows a solid block of that colour.
 */
static int
bar_block(unsigned first, unsigned cells, uint32_t colour)
{
	unsigned x;
	unsigned y;
	unsigned top;
	unsigned bottom;
	unsigned left;
	unsigned right;

	top = font.padding + (screen.rows - 1U) * font.cell_height;
	bottom = top + font.cell_height;
	left = font.padding + first * font.cell_width;
	right = left + cells * font.cell_width;
	for (y = top; y < bottom; y++) {
		for (x = left; x < right; x++) {
			if (cpu.pixels[y * TEST_WIDTH + x] != colour)
				return 0;
		}
	}
	if (left > 0U && cpu.pixels[top * TEST_WIDTH + left - 1U] == colour)
		return 0;
	if (right < TEST_WIDTH && cpu.pixels[top * TEST_WIDTH + right] == colour)
		return 0;
	return 1;
}

/* Whether the search bar pixels from column onward match the saved frame. */
static int
bar_tail_same(unsigned column)
{
	unsigned y;
	unsigned top;
	unsigned bottom;
	unsigned start_x;
	size_t count;
	int diff;

	top = font.padding + (screen.rows - 1U) * font.cell_height;
	bottom = top + font.cell_height;
	start_x = font.padding + column * font.cell_width;
	count = (size_t)(TEST_WIDTH - start_x) * sizeof(uint32_t);
	for (y = top; y < bottom; y++) {
		diff = memcmp(&saved[y * TEST_WIDTH + start_x], &cpu.pixels[y * TEST_WIDTH + start_x], count);
		if (diff != 0)
			return 0;
	}
	return 1;
}

/* The blue on the top pixel row of the grid's first row: the columns [first, first + cells), and no other. */
static int
block(unsigned first, unsigned cells)
{
	unsigned x;
	unsigned y;
	unsigned left;
	unsigned right;

	y = font.padding;
	left = font.padding + first * font.cell_width;
	right = left + cells * font.cell_width;
	for (x = 0U; x < TEST_WIDTH; x++) {
		if ((cpu.pixels[y * TEST_WIDTH + x] == blue) != (x >= left && x < right))
			return 0;
	}
	return 1;
}

/* Whether no blue is on any pixel of the frame. */
static int
no_blue(void)
{
	unsigned at;

	for (at = 0U; at < TEST_WIDTH * TEST_HEIGHT; at++) {
		if (cpu.pixels[at] == blue)
			return 0;
	}
	return 1;
}

/* Draws the screen kept in direct input again in kana input, without asking for the whole frame. */
static void
kana(void)
{
	window.kana = 1;
	draw();
}

/* Composes a text with its cursor at a byte and draws it in kana input. */
static void
composed(const char *preedit, int cursor)
{
	snprintf(window.preedit, sizeof(window.preedit), "%s", preedit);
	window.preedit_begin = cursor;
	window.preedit_end = cursor;
	window.kana = 1;
	cpu.whole = 1;
	draw();
}

static void
test_theme(unsigned theme)
{
	uint32_t fg;
	char edge_query[34];

	window.theme = theme;
	blue = theme == TERMINAL_THEME_LIGHT ? BLUE_ON_LIGHT : BLUE_ON_DARK;
	fg = 0xff000000U | terminal_build_theme(&window)->foreground;

	/* At the line's end: two cells; the rows built again only for the mode. */
	open_screen("abc");
	check(no_blue(), "direct: no blue");
	kana();
	check(block(3U, 2U), "the line's end: two cells");
	window.kana = 0;
	draw();
	check(same(), "direct again: as before");

	/* Over a letter and over a blank with text after it: one cell. */
	open_screen("abc\033[1;2H");
	kana();
	check(block(1U, 1U), "over a letter: one cell");
	open_screen("a b\033[1;2H");
	kana();
	check(block(1U, 1U), "a blank within the line: one cell");

	/* Over a full-width character: its two cells. */
	open_screen("\xe6\x9c\xac\xe6\x97\xa5\033[1;1H");
	kana();
	check(block(0U, 2U), "a full-width character: two cells");

	/* At the grid's right edge: one cell. */
	open_screen("\033[1;40H");
	kana();
	check(block(39U, 1U), "the right edge: one cell");

	/* A program hiding the cursor: nothing. */
	open_screen("abc\033[?25l");
	kana();
	check(no_blue(), "a hidden cursor: nothing");

	/* Composed text: the block follows it, two cells at the line's end. */
	open_screen("abc");
	composed("\xe3\x81\x82", 3);
	check(block(5U, 2U), "composed: two cells after it");

	/* A consonant: the same block, one cell on. */
	open_screen("abc");
	composed("k", 1);
	check(block(4U, 2U), "composed k: the same block");

	/* The cursor inside the composed text: that character's cells. */
	open_screen("abc");
	composed("ab", 1);
	check(block(4U, 1U), "inside the composed text: one cell");
	open_screen("abc");
	composed("a\xe3\x81\x82", 1);
	check(block(4U, 2U), "inside the composed text: a full-width character");

	/* A character of the grid after the composed text: its cell. */
	open_screen("abc\033[1;2H");
	composed("x", 1);
	check(block(2U, 1U), "composed over a letter: one cell");

	/* The right half of a full-width character after it: two blank cells. */
	open_screen("\xe6\x9c\xac\033[1;1H");
	composed("x", 1);
	check(block(1U, 2U), "composed over a right half: two cells");

	/* At the grid's right edge: one cell; past it, the thin bar. */
	open_screen("\033[1;39H");
	composed("x", 1);
	check(block(39U, 1U), "composed at the right edge: one cell");
	open_screen("\033[1;40H");
	composed("x", 1);
	check(no_blue(), "composed past the right edge: the bar");

	/* A text on no ground: the frame of the same text written, the block after it. */
	open_screen("abck");
	window.kana = 1;
	cpu.whole = 1;
	draw();
	memcpy(typed, cpu.pixels, sizeof(typed));
	open_screen("abc");
	snprintf(window.preedit, sizeof(window.preedit), "%s", "k");
	window.preedit_begin = 1;
	window.preedit_end = -2;
	window.kana = 1;
	cpu.whole = 1;
	draw();
	check(memcmp(typed, cpu.pixels, sizeof(typed)) == 0, "bare: as the text written");

	/* A segment being converted: no cursor, as in direct input. */
	open_screen("abc");
	snprintf(window.preedit, sizeof(window.preedit), "%s", "\xe3\x81\x82");
	window.preedit_begin = 0;
	window.preedit_end = 3;
	draw();
	memcpy(saved, cpu.pixels, sizeof(saved));
	kana();
	check(same(), "a segment: as direct");

	/* Composing begins and ends in kana: only the cursor's row is painted. */
	open_screen("abc\r\ndef\r\nghi\033[1;4H");
	kana();
	snprintf(window.preedit, sizeof(window.preedit), "%s", "\xe3\x81\x82");
	window.preedit_begin = 3;
	window.preedit_end = 3;
	check(draw_first_row(), "composing begins: its row alone");
	window.preedit[0] = '\0';
	check(draw_first_row(), "composing ends: its row alone");

	/* A selection: the direct frame's pixels. */
	open_screen("abc");
	screen.selected = 1;
	cpu.whole = 1;
	draw();
	memcpy(saved, cpu.pixels, sizeof(saved));
	kana();
	check(same(), "a selection: as direct");

	/* The search bar taking the keys: the grid rows stay as in direct input. */
	open_screen("abc");
	window.search_open = 1;
	cpu.whole = 1;
	draw();
	memcpy(saved, cpu.pixels, sizeof(saved));
	kana();
	check(same_grid(), "the search bar: as direct");

	/* Search bar (a): direct input draws a 1-cell foreground caret block. */
	open_screen("abc");
	window.search_open = 1;
	cpu.whole = 1;
	draw();
	check(bar_block(6U, 1U, fg) && no_blue(), "search bar direct: 1-cell foreground");

	/* Search bar (b): kana input draws a 2-cell blue caret block. */
	kana();
	check(bar_block(6U, 2U, blue), "search bar kana: 2-cell blue");

	/* Search bar (c): kana with not-found keeps "not found" at the same column as direct. */
	open_screen("abc");
	window.search_open = 1;
	snprintf(window.search_query, sizeof(window.search_query), "xyz");
	window.search_length = 3U;
	window.search_found = 0;
	cpu.whole = 1;
	draw();
	memcpy(saved, cpu.pixels, sizeof(saved));
	kana();
	check(bar_block(9U, 2U, blue) && bar_tail_same(11U), "search bar kana not found: aligned");

	/* Search bar (d): composing in the search bar shows the block after it, two blank cells. */
	open_screen("abc");
	window.search_open = 1;
	composed("\xe3\x81\x82", 3);
	check(bar_block(8U, 2U, blue), "search bar composing: two cells after it");

	/* Search bar right edge: kana input shrinks to 1 cell when 2 cells do not fit. */
	memset(edge_query, 'a', 33U);
	edge_query[33] = '\0';
	open_screen("abc");
	window.search_open = 1;
	snprintf(window.search_query, sizeof(window.search_query), "%s", edge_query);
	window.search_length = 33U;
	window.search_found = 1;
	cpu.whole = 1;
	draw();
	kana();
	check(bar_block(39U, 1U, blue), "search bar right edge: 1-cell blue");
}

int
main(void)
{
	int error;

	error = terminal_font_open(&font, TEST_MONO, TEST_COMPANION, 16U);
	if (error == 0)
		error = terminal_font_fallback(&font, TEST_FALLBACK);
	if (error == 0)
		error = terminal_cpu_open(&cpu, &font);
	if (error == 0)
		error = terminal_cpu_resize(&cpu, TEST_WIDTH, TEST_HEIGHT);
	if (error != 0)
		return 2;
	font.padding = TERMINAL_PADDING;

	test_theme(TERMINAL_THEME_DARK);
	test_theme(TERMINAL_THEME_LIGHT);
	test_theme(TERMINAL_THEME_CONTRAST);

	printf("terminal-kana-caret-host-test: %d checks, %d failed\n", test_passed + test_failed, test_failed);
	if (test_failed != 0)
		return 1;
	printf("terminal-kana-caret: PASS\n");
	return 0;
}
