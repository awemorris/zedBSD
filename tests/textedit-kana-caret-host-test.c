/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host pixel tests of Text Editor's cursor in kana input: a block over the
 * next character's cells (two past a line's end), the character inside it,
 * nothing in the hidden half of the blink, and the bar's frame where the block
 * is not drawn.  The expected places are worked out from the editor's cells.
 *
 *   sh tests/textedit-kana-caret-host-test.sh
 */

#include "textedit.h"

#include <keiland/keiland.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The light look's cursor and row ground. */
#define CURSOR		0xff2563ebU
#define ROW_NOW		0xfff1f5f9U

#define WIDTH		900
#define HEIGHT		680

static int test_passed;
static int test_failed;

static struct te_text font;
static struct te_app editor;
static struct te_canvas canvas;
static uint32_t pixels[WIDTH * HEIGHT];
static uint32_t direct_pixels[WIDTH * HEIGHT];
static struct te_rect text_rect;

/* Text Editor's log and clock. */
void
te_log(const char *format, ...)
{
	(void)format;
}

uint64_t
te_clock(void)
{
	return 1000U;
}

const char *
kl_tr_language(void)
{
	return "ja";
}

unsigned
kl_appearance_get(const struct kl_appearance *appearance)
{
	(void)appearance;
	return KL_APPEARANCE_LIGHT;
}

static void
check(int ok, const char *name)
{
	if (ok)
		test_passed++;
	else
		test_failed++;
	printf("%s %s\n", ok ? "ok" : "FAIL", name);
}

static void
draw(void)
{
	te_draw(&editor, &canvas);
}

/* A document with the cursor at a byte, focused and in the shown half of the blink. */
static void
open_document(const char *document, size_t cursor)
{
	static struct te_event event;

	te_app_release(&editor);
	te_app_init(&editor, &font, &font, WIDTH, HEIGHT);
	memset(&event, 0, sizeof(event));
	event.type = TE_EVENT_TEXT;
	snprintf(event.text, sizeof(event.text), "%s", document);
	if (document[0] != '\0')
		te_app_event(&editor, &event);
	editor.cursor = cursor;
	editor.anchor = cursor;
	editor.focused = 1;
	editor.now = 1000U;
	editor.blink_start = 1000U;
	te_app_text_rect(&editor, &text_rect);
}

/* Draws in direct input, keeping the frame, then in kana input. */
static void
draw_both(void)
{
	editor.kana = 0;
	draw();
	memcpy(direct_pixels, pixels, sizeof(pixels));
	editor.kana = 1;
	draw();
}

/* Whether the frame is the direct one. */
static int
same(void)
{
	return memcmp(direct_pixels, pixels, sizeof(pixels)) == 0;
}

/*
 * Whether the block covers cells cells at pixel offset left_x of a row (1 pixel
 * of room above and below) inside the visible text rectangle, with no cursor
 * colour immediately beside it.
 */
static int
block_at_x(unsigned row, int left, unsigned cells)
{
	int right;
	int top;
	int bottom;
	int x;
	int y;
	int found;

	right = left + (int)cells * editor.cell;
	if (left < text_rect.x || right > text_rect.x + text_rect.width)
		return 0;
	top = text_rect.y + (int)row * editor.row_height + te_app_px(&editor, 1);
	bottom = text_rect.y + (int)(row + 1U) * editor.row_height - te_app_px(&editor, 1);
	for (x = left; x < right; x++) {
		found = 0;
		for (y = top; y < bottom; y++) {
			if (pixels[y * WIDTH + x] == CURSOR)
				found = 1;
		}
		if (!found)
			return 0;
		if (pixels[top * WIDTH + x] != CURSOR)
			return 0;
	}
	for (y = top; y < bottom; y++) {
		if (left > 0 && pixels[y * WIDTH + left - 1] == CURSOR)
			return 0;
		if (right < WIDTH && pixels[y * WIDTH + right] == CURSOR)
			return 0;
	}
	return 1;
}

/*
 * Whether the block covers cells cells from a column of a row (1 pixel of room
 * above and below): each of its pixel columns has the cursor's colour, and its
 * top row is the cursor's colour but where the glyph is; none beside it.
 */
static int
block_at(unsigned row, unsigned column, unsigned cells)
{
	int left;

	left = text_rect.x + (int)column * editor.cell;
	return block_at_x(row, left, cells);
}

/* The row ground's pixels inside the block: the character redrawn in it. */
static int
reversed(unsigned row, unsigned column, unsigned cells)
{
	int left;
	int x;
	int y;
	int count;

	count = 0;
	left = text_rect.x + (int)column * editor.cell;
	for (y = text_rect.y + (int)row * editor.row_height + 1; y < text_rect.y + (int)(row + 1U) * editor.row_height - 1; y++) {
		for (x = left; x < left + (int)cells * editor.cell; x++) {
			if (pixels[y * WIDTH + x] == ROW_NOW)
				count++;
		}
	}
	return count;
}

static void
test_block(void)
{
	static const char document[] = "ab\t\xe3\x81\x82\xe3\x81\x84\nsecond";
	char long_line[161];
	int left;

	/* Before "a": one cell, the letter in it in the row's ground. */
	open_document(document, 0U);
	draw_both();
	check(!same(), "kana: not the bar");
	check(block_at(0U, 0U, 1U), "a narrow character: one cell");
	check(reversed(0U, 0U, 1U) > 0, "the character redrawn inside");

	/* A tab at a line's start reaches four cells; the block two at most. */
	open_document("\tx", 0U);
	draw_both();
	check(block_at(0U, 0U, 2U), "a tab: two cells");

	/* A full-width character: its two cells. */
	open_document(document, 3U);
	editor.kana = 1;
	draw();
	check(block_at(0U, editor.layout.tab, 2U), "a full-width character: two cells");
	check(reversed(0U, editor.layout.tab, 2U) > 0, "it too is redrawn inside");

	/* A line's end and an empty document: two cells. */
	open_document(document, 9U);
	draw_both();
	check(block_at(0U, editor.layout.tab + 4U, 2U), "a line's end: a full-width character");
	open_document("", 0U);
	draw_both();
	check(block_at(0U, 0U, 2U), "an empty document: a full-width character");

	/* The hidden half of the blink: the direct frame's hidden half, no block. */
	open_document(document, 0U);
	editor.now = editor.blink_start + 530U;
	draw_both();
	check(same(), "the hidden half: as without the mode");

	/* The mode changing while hidden shows at once when the blink starts again (the program restarts it). */
	editor.blink_start = editor.now;
	draw();
	check(block_at(0U, 0U, 1U), "the blink started again: the block");

	/* A selection and composed text keep the bar. */
	open_document(document, 2U);
	editor.anchor = 0U;
	draw_both();
	check(same(), "a selection: as direct");
	open_document(document, 0U);
	snprintf(editor.preedit, sizeof(editor.preedit), "%s", "\xe3\x81\x82");
	editor.preedit_begin = 3;
	editor.preedit_end = 3;
	draw_both();
	check(same(), "composed text: as direct");

	/* Without wrapping, revealing the end of a long line shows the full two-cell block. */
	memset(long_line, 'a', 160U);
	long_line[160] = '\0';
	open_document(long_line, 0U);
	te_app_action(&editor, TE_ACTION_WORD_WRAP);
	editor.cursor = 160U;
	editor.anchor = 160U;
	te_edit_reveal(&editor);
	te_app_text_rect(&editor, &text_rect);
	editor.kana = 1;
	draw();
	left = text_rect.x + (int)(160.0 * (double)editor.cell - editor.scroll_x);
	check(block_at_x(0U, left, 2U), "unwrapped long line end: full two cells");
}

int
main(void)
{
	if (te_text_open(&font, "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf", "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf") != 0)
		return 2;
	canvas.pixels = pixels;
	canvas.stride = WIDTH;
	canvas.width = WIDTH;
	canvas.height = HEIGHT;
	te_app_init(&editor, &font, &font, WIDTH, HEIGHT);
	test_block();
	te_app_release(&editor);
	printf("textedit-kana-caret-host-test: %d checks, %d failed\n", test_passed + test_failed, test_failed);
	if (test_failed != 0)
		return 1;
	printf("textedit-kana-caret: PASS\n");
	return 0;
}
