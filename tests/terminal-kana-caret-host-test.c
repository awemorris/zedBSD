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
	cpu.whole = 1;
	draw();
	memcpy(saved, cpu.pixels, sizeof(saved));
}

static int
same(void)
{
	return memcmp(saved, cpu.pixels, sizeof(saved)) == 0;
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

static void
test_theme(unsigned theme)
{
	window.theme = theme;
	blue = theme == TERMINAL_THEME_LIGHT ? BLUE_ON_LIGHT : BLUE_ON_DARK;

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

	/* Composed text: the direct frame's pixels. */
	open_screen("abc");
	snprintf(window.preedit, sizeof(window.preedit), "%s", "\xe3\x81\x82");
	window.preedit_begin = 3;
	window.preedit_end = 3;
	draw();
	memcpy(saved, cpu.pixels, sizeof(saved));
	kana();
	check(same(), "composing: as direct");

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

	/* The search bar taking the keys: the direct frame's pixels. */
	open_screen("abc");
	window.search_open = 1;
	cpu.whole = 1;
	draw();
	memcpy(saved, cpu.pixels, sizeof(saved));
	kana();
	check(same(), "the search bar: as direct");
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
