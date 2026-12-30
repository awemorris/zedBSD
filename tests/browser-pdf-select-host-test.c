/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of selecting and copying text in the PDF viewer: the characters'
 * helpers on their own, then the view's public calls (pages served on
 * 127.0.0.1 by the shell script, a clipboard of the test's own).
 *
 *   host-pdf-select unit
 *   host-pdf-select HELPER PORT MODE     MODE: caller (the view on the caller's thread) or threads
 *
 * The served pdfs: text.pdf has three letter pages of three lines of
 * Helvetica at 24 points, their baselines 92, 132 and 172 points down from
 * the page's top and starting 72 points across; blank.pdf has one page with
 * no text; long.pdf has 150 pages of more characters than a reader gives of one
 * page (32768), more than 4 MiB of text together.  In a view
 * 800 x 600 at scale 1 the first zoom fits the width, so a point is 1.281046
 * CSS px, the box starts 8 across and 52 down, and the pages are 1014.588
 * tall with 8 between them.
 */

#include "browser/browser.h"
#include "pdf/pdf-client.h"
#include "pdf/pdf-text.h"
#include "shell/shell.h"
#include "userland/desktop/portable.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define VIEW_WIDTH	800
#define VIEW_HEIGHT	600

/*
 * The middles of the lines of page 1 at the first zoom, a place in the first
 * character and one past the ends of the first two lines (nearer them than the
 * longer third, whose distance down weighs four times).
 */
#define LINE0		162.0f
#define LINE1		213.0f
#define LINE2		265.0f
#define START		104.0f
#define PAST		345.0f

#define PAGE1		"one two three\nfour five six\nseven eight nine"
#define PAGE2		"red green blue\ngold grey pink\nbrown black white"
#define PAGE3		"cat dog fox\nant bee owl\nelk yak emu"

static int failures;
static unsigned long checks;

#define CHECK(ok, ...) do { checks++; if (!(ok)) { failures++; printf("  FAIL %s:%d ", __func__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static struct wb_pdf_character page[64];
static uint32_t page_count;

/* Adds a character 10 wide and 10 tall. */
static void
add(uint32_t character, float left, float top, int line_end)
{
	struct wb_pdf_character *at;

	at = &page[page_count++];
	at->character = character;
	at->left = left;
	at->top = top;
	at->right = left + 10.0f;
	at->bottom = top + 10.0f;
	at->line_end = line_end;
}

/* Adds a line of characters from a place, the last ending it. */
static void
line(const uint32_t *characters, size_t count, float left, float top)
{
	size_t index;

	for (index = 0; index < count; index++)
		add(characters[index], left + 10.0f * (float)index, top, index + 1 == count);
}

static void
expect_nearest(double x, double y, uint32_t want)
{
	uint32_t index;
	int found;

	index = 999U;
	found = wb_pdf_text_nearest(page, page_count, x, y, &index);
	CHECK(found && index == want, "at %.0f,%.0f: %d %u want %u", x, y, found, index, want);
}

static void
expect_unit(uint32_t index, int unit, uint32_t want_from, uint32_t want_to)
{
	uint32_t from;
	uint32_t to;

	wb_pdf_text_unit(page, page_count, index, unit, &from, &to);
	CHECK(from == want_from && to == want_to, "unit %d at %u: %u-%u want %u-%u", unit, index, from, to, want_from, want_to);
}

static void
expect_text(uint32_t from, uint32_t to, const char *want)
{
	struct wb_buffer out;
	int error;

	wb_buffer_init(&out);
	error = wb_pdf_text_write(page, from, to, &out);
	CHECK(error == 0 && strcmp(wb_buffer_string(&out), want) == 0, "write %u-%u: %d \"%s\"", from, to, error, wb_buffer_string(&out));
	wb_buffer_release(&out);
}

static void
test_unit(void)
{
	static const uint32_t hi[] = { 'H', 'i', ',' };
	static const uint32_t japanese[] = { 0x6f22, 0x5b57, 0x304b, 0x306a, 0x30ab, 0x30ca, 0x30fc, 0x3002 };
	static const uint32_t right[] = { 'c', 'd', ' ', 'e', 'f' };
	static const uint32_t emoji[] = { 0x1f600, 'z' };
	static const uint32_t ab[] = { 'a', 'b' };
	static const uint32_t cd[] = { 'c', 'd' };
	uint32_t index;

	printf("unit\n");
	page_count = 0U;
	line(hi, 3, 10.0f, 10.0f);		/* 0-2 */
	line(japanese, 8, 10.0f, 30.0f);	/* 3-10 */
	line(right, 5, 300.0f, 10.0f);		/* 11-15 */
	line(emoji, 2, 10.0f, 50.0f);		/* 16-17 */
	line(ab, 2, 100.0f, 70.0f);		/* 18-19 */
	line(cd, 2, 100.0f, 90.0f);		/* 20-21 */
	line(ab, 2, 10.0f, 200.0f);		/* 22-23 */
	line(japanese, 8, 10.0f, 212.0f);	/* 24-31 */

	/* Inside a box, beside a line (the other column's is nearer), between lines and below. */
	expect_nearest(15.0, 15.0, 0U);
	expect_nearest(200.0, 15.0, 11U);
	expect_nearest(45.0, 27.0, 6U);
	expect_nearest(5.0, 106.0, 16U);
	/* Right of a short line, at its height, the line itself wins over a longer one just below. */
	expect_nearest(80.0, 205.0, 23U);
	CHECK(!wb_pdf_text_nearest(page, 0U, 1.0, 1.0, &index), "no characters");


	/* Words stay within their line and kind. */
	expect_unit(0U, WB_PDF_UNIT_WORD, 0U, 1U);
	expect_unit(2U, WB_PDF_UNIT_WORD, 2U, 2U);
	expect_unit(3U, WB_PDF_UNIT_WORD, 3U, 4U);
	expect_unit(5U, WB_PDF_UNIT_WORD, 5U, 6U);
	expect_unit(7U, WB_PDF_UNIT_WORD, 7U, 9U);
	expect_unit(10U, WB_PDF_UNIT_WORD, 10U, 10U);
	expect_unit(12U, WB_PDF_UNIT_WORD, 11U, 12U);
	expect_unit(13U, WB_PDF_UNIT_WORD, 13U, 13U);
	expect_unit(15U, WB_PDF_UNIT_WORD, 14U, 15U);
	expect_unit(19U, WB_PDF_UNIT_WORD, 18U, 19U);
	expect_unit(20U, WB_PDF_UNIT_WORD, 20U, 21U);
	expect_unit(5U, WB_PDF_UNIT_LINE, 3U, 10U);
	expect_unit(0U, WB_PDF_UNIT_LINE, 0U, 2U);
	expect_unit(21U, WB_PDF_UNIT_LINE, 20U, 21U);
	expect_unit(5U, WB_PDF_UNIT_CHARACTER, 5U, 5U);

	/* A newline between lines, none after the last. */
	expect_text(0U, 15U, "Hi,\n\xe6\xbc\xa2\xe5\xad\x97\xe3\x81\x8b\xe3\x81\xaa\xe3\x82\xab\xe3\x83\x8a\xe3\x83\xbc\xe3\x80\x82\ncd ef");
	expect_text(16U, 17U, "\xf0\x9f\x98\x80z");
	expect_text(1U, 2U, "i,");

	/* Two columns: between two lines of the left one, the right one's line at the point's height is left alone. */
	page_count = 0U;
	line(ab, 2, 10.0f, 100.0f);		/* 0-1 */
	line(cd, 2, 200.0f, 106.0f);		/* 2-3 */
	line(ab, 2, 10.0f, 118.0f);		/* 4-5 */
	expect_nearest(25.0, 115.0, 5U);
	expect_nearest(25.0, 112.0, 1U);

	/* Right of a short line, in the half of its height next to a longer one, the line itself wins. */
	page_count = 0U;
	line(ab, 2, 10.0f, 200.0f);		/* 0-1 */
	line(japanese, 8, 10.0f, 212.0f);	/* 2-9 */
	expect_nearest(85.0, 208.0, 1U);
	expect_nearest(85.0, 213.0, 9U);
}

static const char *stack_base;
static char base[64];
static int threads;
static uint32_t pixels[VIEW_WIDTH * VIEW_HEIGHT];
static atomic_int woken;
static char clip[65536];
static unsigned writes;
static unsigned menus;
static unsigned menu_edits;

static void
pause_ms(long milliseconds)
{
	struct timespec time;

	time.tv_sec = milliseconds / 1000;
	time.tv_nsec = (milliseconds % 1000) * 1000000L;
	nanosleep(&time, NULL);
}

static double
now_s(void)
{
	struct timespec time;

	clock_gettime(CLOCK_MONOTONIC, &time);
	return (double)time.tv_sec + (double)time.tv_nsec / 1e9;
}

static void
on_wake(void *context)
{
	(void)context;
	atomic_fetch_add(&woken, 1);
}

/* The test's clipboard: a write is kept (its plain text) and answered at once. */
static int
on_clipboard(void *context, struct browser_view *view, const struct browser_clipboard_request *request)
{
	size_t index;
	size_t length;

	(void)context;
	if (request->operation != BROWSER_CLIPBOARD_WRITE)
		return 0;
	writes++;
	clip[0] = '\0';
	for (index = 0; index < request->item_count; index++) {
		if (strcmp(request->items[index].type, "text/plain") != 0)
			continue;
		length = request->items[index].length;
		if (length >= sizeof(clip))
			length = sizeof(clip) - 1U;
		memcpy(clip, request->items[index].data, length);
		clip[length] = '\0';
	}
	(void)browser_view_clipboard_answer(view, request->id, 0, NULL, 0);
	return 0;
}

static void
on_menu(void *context, struct browser_view *view, float x, float y, unsigned edits, const char *link)
{
	(void)context;
	(void)view;
	(void)x;
	(void)y;
	(void)link;
	menus++;
	menu_edits = edits;
}

static struct browser_view *
view_new(void)
{
	static struct browser_callbacks callbacks;
	struct browser_view_options options;
	static struct browser_fonts fonts;
	struct browser_view *view;
	int error;

	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.clipboard = on_clipboard;
	callbacks.context_menu = on_menu;
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = stack_base;
	options.width = VIEW_WIDTH;
	options.height = VIEW_HEIGHT;
	options.fetch = BROWSER_FETCH_BACKGROUND;
	options.threading = threads ? BROWSER_THREADING_OWN : BROWSER_THREADING_CALLER;
	options.wake = on_wake;
	error = browser_view_create(&options, &view);
	if (error != 0) {
		printf("view %d\n", error);
		exit(2);
	}
	return view;
}

/* Runs the view for a time, drawing it so that the viewers come up to the screen. */
static void
run_for(struct browser_view *view, double seconds)
{
	double end;

	end = now_s() + seconds;
	do {
		browser_view_process(view);
		(void)browser_view_draw_pixels(view, pixels, VIEW_WIDTH, VIEW_HEIGHT, VIEW_WIDTH * 4);
		pause_ms(10);
	} while (now_s() < end);
}

static unsigned
pixel(int x, int y)
{
	return pixels[y * VIEW_WIDTH + x] & 0xffffffU;
}

/* Says whether a pixel is near a colour. */
static int
near(unsigned got, unsigned want)
{
	int shift;
	int difference;

	for (shift = 0; shift < 24; shift += 8) {
		difference = (int)((got >> shift) & 0xffU) - (int)((want >> shift) & 0xffU);
		if (difference < -3 || difference > 3)
			return 0;
	}
	return 1;
}

/* How many pixels of a row have the selection's blue over white paper. */
static unsigned
blue_in_row(int y)
{
	unsigned count;
	int x;

	count = 0U;
	for (x = 0; x < VIEW_WIDTH; x++)
		count += (unsigned)near(pixel(x, y), 0xb8d8ffU);
	return count;
}

/* How many pixels of a row have the viewer's focus ring's colour. */
static unsigned
ring_in_row(int y)
{
	unsigned count;
	int x;

	count = 0U;
	for (x = 0; x < VIEW_WIDTH; x++)
		count += (unsigned)near(pixel(x, y), 0x8ab4f8U);
	return count;
}

static void
load(struct browser_view *view, const char *path)
{
	char url[256];
	int error;

	snprintf(url, sizeof(url), "%s%s", base, path);
	error = browser_view_load(view, url);
	CHECK(error == 0, "load %s: %d", url, error);
}

/* Loads a PDF and waits for its first page to be drawn (white paper at a place in it). */
static void
open_page(struct browser_view *view, const char *path, int x, int y)
{
	double end;

	memset(pixels, 0, sizeof(pixels));
	load(view, path);
	end = now_s() + 20.0;
	while (now_s() < end) {
		run_for(view, 0.05);
		if (pixel(x, y) == 0xffffffU)
			break;
	}
	CHECK(pixel(x, y) == 0xffffffU, "%s drawn: %06x", path, pixel(x, y));
	run_for(view, 0.7);
}

static void
key_now(struct browser_view *view, const char *name, uint32_t modifiers)
{
	(void)browser_view_key(view, name, name, NULL, 1, 0, modifiers);
	(void)browser_view_key(view, name, name, NULL, 0, 0, modifiers);
}

static void
key(struct browser_view *view, const char *name, uint32_t modifiers)
{
	key_now(view, name, modifiers);
	run_for(view, 0.2);
}

static void
button(struct browser_view *view, float x, float y, int which, int pressed, uint32_t modifiers)
{
	int error;

	error = browser_view_pointer_button(view, x, y, which, pressed, modifiers);
	CHECK(error == 0, "button %d: %d", pressed, error);
}

/* A press and a release, a time after any click before so that it is one click. */
static void
click(struct browser_view *view, float x, float y, uint32_t modifiers)
{
	run_for(view, 0.7);
	(void)browser_view_pointer_move(view, x, y, modifiers);
	button(view, x, y, BROWSER_BUTTON_PRIMARY, 1, modifiers);
	button(view, x, y, BROWSER_BUTTON_PRIMARY, 0, modifiers);
	run_for(view, 0.3);
}

/* A press, a move to another place, and the release there. */
static void
drag(struct browser_view *view, float x, float y, float to_x, float to_y)
{
	run_for(view, 0.7);
	(void)browser_view_pointer_move(view, x, y, 0);
	button(view, x, y, BROWSER_BUTTON_PRIMARY, 1, 0);
	(void)browser_view_pointer_move(view, to_x, to_y, 0);
	button(view, to_x, to_y, BROWSER_BUTTON_PRIMARY, 0, 0);
	run_for(view, 0.5);
}

/* Presses a number of times at a place, the last one held. */
static void
presses(struct browser_view *view, float x, float y, int count)
{
	int index;

	run_for(view, 0.7);
	(void)browser_view_pointer_move(view, x, y, 0);
	for (index = 1; index <= count; index++) {
		button(view, x, y, BROWSER_BUTTON_PRIMARY, 1, 0);
		if (index < count)
			button(view, x, y, BROWSER_BUTTON_PRIMARY, 0, 0);
	}
}

/* Copies with Control and C, and checks what the clipboard got. */
static void
expect_copy(struct browser_view *view, const char *what, const char *want)
{
	unsigned before;
	double end;

	before = writes;
	clip[0] = '\0';
	key(view, "c", BROWSER_MOD_CTRL);
	end = now_s() + 20.0;
	while (writes == before && now_s() < end)
		run_for(view, 0.05);
	CHECK(writes == before + 1U && strcmp(clip, want) == 0, "%s: %u writes \"%s\" want \"%s\"", what, writes - before, clip, want);
}

/* Checks that Control and C puts nothing on the clipboard. */
static void
expect_nothing(struct browser_view *view, const char *what)
{
	unsigned before;

	before = writes;
	key(view, "c", BROWSER_MOD_CTRL);
	run_for(view, 1.0);
	CHECK(writes == before, "%s: %u writes \"%s\"", what, writes - before, clip);
}

/* The mouse's drags and clicks, and the blue over what is selected. */
static void
test_mouse(struct browser_view *view)
{
	printf("mouse\n");
	open_page(view, "/text.pdf", 400, 300);
	expect_nothing(view, "nothing selected");
	CHECK(blue_in_row((int)LINE0) == 0U, "no blue before: %u", blue_in_row((int)LINE0));
	drag(view, START, LINE0, PAST, LINE1);
	CHECK(blue_in_row((int)LINE0) > 50U && blue_in_row((int)LINE1) > 50U, "blue: %u %u", blue_in_row((int)LINE0), blue_in_row((int)LINE1));
	CHECK(blue_in_row((int)LINE2) == 0U, "no blue below: %u", blue_in_row((int)LINE2));
	expect_copy(view, "drag over two lines", "one two three\nfour five six");
	drag(view, START, LINE0, 750.0f, LINE1);
	expect_copy(view, "far past the second line", "one two three\nfour five six");
	drag(view, PAST, LINE1, START, LINE0);
	expect_copy(view, "drag upwards", "one two three\nfour five six");
	click(view, 400.0f, LINE2, 0);
	CHECK(blue_in_row((int)LINE0) == 0U, "cleared: %u", blue_in_row((int)LINE0));
	expect_nothing(view, "after a click");

	/* A double click takes the word, a triple the line, and a drag goes on by the same unit. */
	presses(view, START, LINE0, 2);
	button(view, START, LINE0, BROWSER_BUTTON_PRIMARY, 0, 0);
	run_for(view, 0.3);
	expect_copy(view, "a word", "one");
	presses(view, START, LINE0, 3);
	button(view, START, LINE0, BROWSER_BUTTON_PRIMARY, 0, 0);
	run_for(view, 0.3);
	expect_copy(view, "a line", "one two three");
	presses(view, START, LINE0, 2);
	(void)browser_view_pointer_move(view, START, LINE1, 0);
	button(view, START, LINE1, BROWSER_BUTTON_PRIMARY, 0, 0);
	run_for(view, 0.3);
	expect_copy(view, "by words", "one two three\nfour");

	/* Shift extends from where the drag before began. */
	drag(view, START, LINE0, PAST, LINE0);
	expect_copy(view, "the first line", "one two three");
	click(view, PAST, LINE2, BROWSER_MOD_SHIFT);
	expect_copy(view, "extended", PAGE1);
}

/* A drag held at the bottom edge scrolls the pages and goes on selecting. */
static void
test_edge(struct browser_view *view)
{
	printf("edge\n");
	open_page(view, "/text.pdf", 400, 300);
	run_for(view, 0.7);
	(void)browser_view_pointer_move(view, START, LINE0, 0);
	button(view, START, LINE0, BROWSER_BUTTON_PRIMARY, 1, 0);
	(void)browser_view_pointer_move(view, PAST, 598.0f, 0);
	run_for(view, 5.0);
	CHECK(browser_view_scroll_y(view) > 700.0, "scrolled: %.1f", browser_view_scroll_y(view));
	button(view, PAST, 598.0f, BROWSER_BUTTON_PRIMARY, 0, 0);
	run_for(view, 0.5);
	clip[0] = '\0';
	key(view, "c", BROWSER_MOD_CTRL);
	run_for(view, 1.0);
	CHECK(strncmp(clip, PAGE1 "\nred green blue", strlen(PAGE1 "\nred green blue")) == 0, "across the pages: \"%s\"", clip);
}

/* Control A takes pages never shown; a reselection stops a copy that waits. */
static void
test_all(struct browser_view *view)
{
	unsigned before;

	printf("all\n");
	open_page(view, "/text.pdf", 400, 300);
	before = writes;
	key_now(view, "a", BROWSER_MOD_CTRL);
	key_now(view, "c", BROWSER_MOD_CTRL);
	(void)browser_view_pointer_move(view, 400.0f, LINE2, 0);
	button(view, 400.0f, LINE2, BROWSER_BUTTON_PRIMARY, 1, 0);
	button(view, 400.0f, LINE2, BROWSER_BUTTON_PRIMARY, 0, 0);
	run_for(view, 1.5);
	CHECK(writes == before, "a copy given up: %u \"%s\"", writes - before, clip);
	open_page(view, "/text.pdf", 400, 300);
	key(view, "a", BROWSER_MOD_CTRL);
	expect_copy(view, "all", PAGE1 "\n" PAGE2 "\n" PAGE3);
}

/* A press of the right button keeps the selection and offers Copy; a finger's long press takes the word. */
static void
test_menu(struct browser_view *view)
{
	int error;

	printf("menu\n");
	open_page(view, "/text.pdf", 400, 300);
	menus = 0U;
	button(view, 300.0f, LINE0, BROWSER_BUTTON_SECONDARY, 1, 0);
	button(view, 300.0f, LINE0, BROWSER_BUTTON_SECONDARY, 0, 0);
	run_for(view, 0.3);
	CHECK(menus == 1U && menu_edits == BROWSER_EDIT_SELECT_ALL, "menu with nothing: %u %u", menus, menu_edits);
	drag(view, START, LINE0, PAST, LINE0);
	button(view, 300.0f, LINE2, BROWSER_BUTTON_SECONDARY, 1, 0);
	button(view, 300.0f, LINE2, BROWSER_BUTTON_SECONDARY, 0, 0);
	run_for(view, 0.3);
	CHECK(menus == 2U && menu_edits == (BROWSER_EDIT_SELECT_ALL | BROWSER_EDIT_COPY), "menu: %u %u", menus, menu_edits);
	expect_copy(view, "kept by the right button", "one two three");

	/* A long press of a finger. */
	click(view, 400.0f, LINE2, 0);
	run_for(view, 0.7);
	(void)browser_view_touch(view, BROWSER_TOUCH_DOWN, 3, START + 10.0f, LINE1, 0);
	(void)browser_view_touch(view, BROWSER_TOUCH_UP, 3, START + 10.0f, LINE1, 0);
	error = browser_view_touch_tap(view, 3, START + 10.0f, LINE1, BROWSER_BUTTON_SECONDARY, 0);
	CHECK(error == 0, "long press: %d", error);
	run_for(view, 0.5);
	CHECK(menus == 3U && (menu_edits & BROWSER_EDIT_COPY) != 0U, "long press menu: %u %u", menus, menu_edits);
	expect_copy(view, "long press", "four");
}

/* At 125 % the drag finds the characters where they are drawn now. */
static void
test_zoomed(struct browser_view *view)
{
	int index;

	printf("zoomed\n");
	open_page(view, "/text.pdf", 400, 300);
	key(view, "+", BROWSER_MOD_CTRL);
	key(view, "+", BROWSER_MOD_CTRL);
	key(view, "+", BROWSER_MOD_CTRL);
	for (index = 0; index < 6; index++)
		key(view, "ArrowLeft", 0);
	run_for(view, 1.0);
	drag(view, 132.0f, 195.0f, 380.0f, 262.0f);
	expect_copy(view, "zoomed", "one two three\nfour five six");
	key(view, "0", BROWSER_MOD_CTRL);
}

/* A viewer in a frame selects in the frame. */
static void
test_frame(struct browser_view *view)
{
	printf("frame\n");
	open_page(view, "/framed", 350, 300);
	drag(view, 92.0f, 148.0f, 300.0f, 193.0f);
	expect_copy(view, "in a frame", "one two three\nfour five six");
}

/* With the page number's field focused, Control A and C are the field's. */
static void
test_field(struct browser_view *view)
{
	printf("field\n");
	open_page(view, "/text.pdf", 400, 300);
	key(view, "Tab", 0);
	key(view, "a", BROWSER_MOD_CTRL);
	expect_copy(view, "the field", "1");
}

/*
 * The pages take the focus with no ring around them, by a click or by Tab;
 * the page number's field has one, so the colour would show.
 */
static void
test_ring(struct browser_view *view)
{
	unsigned count;
	int index;
	int y;

	printf("ring\n");
	open_page(view, "/text.pdf", 400, 300);
	click(view, 400.0f, LINE2, 0);
	CHECK(ring_in_row(300) == 0U, "no ring after a click: %u", ring_in_row(300));
	open_page(view, "/text.pdf", 400, 300);
	key(view, "Tab", 0);
	count = 0U;
	for (y = 0; y < 44; y++)
		count += ring_in_row(y);
	CHECK(count > 0U, "the field's ring: %u", count);
	for (index = 0; index < 4; index++)
		key(view, "Tab", 0);
	CHECK(ring_in_row(300) == 0U, "no ring after Tab: %u", ring_in_row(300));
	count = 0U;
	for (y = 0; y < 44; y++)
		count += ring_in_row(y);
	CHECK(count == 0U, "the focus left the bar: %u", count);
}

/* A page with no text selects nothing. */
static void
test_blank(struct browser_view *view)
{
	printf("blank\n");
	open_page(view, "/blank.pdf", 400, 300);
	drag(view, START, LINE0, PAST, LINE1);
	expect_nothing(view, "blank drag");
	key(view, "a", BROWSER_MOD_CTRL);
	expect_nothing(view, "blank all");
}

/* A selection too long is not copied, and a note says so. */
static void
test_long(struct browser_view *view)
{
	unsigned before;
	double end;

	printf("long\n");
	open_page(view, "/long.pdf", 400, 590);
	before = writes;
	key(view, "a", BROWSER_MOD_CTRL);
	key(view, "c", BROWSER_MOD_CTRL);
	end = now_s() + 120.0;
	while (pixel(5, 60) != 0xfff3c4U && writes == before && now_s() < end)
		run_for(view, 0.1);
	CHECK(pixel(5, 60) == 0xfff3c4U, "the note: %06x", pixel(5, 60));
	CHECK(writes == before, "nothing copied: %u", writes - before);
}

int
main(int argc, char **argv)
{
	const char *stack = (const char *)PORTABLE_FRAME_ADDRESS();
	struct browser_view *view;
	struct wb_pdf_limits limits;
	static char helper[1024];

	setvbuf(stdout, NULL, _IOLBF, 0);
	if (argc == 2 && strcmp(argv[1], "unit") == 0) {
		test_unit();
		printf("unit: %lu checks, %d failed\n", checks, failures);
		return failures == 0 ? 0 : 1;
	}
	if (argc != 4)
		return 2;
	stack_base = stack;
	snprintf(helper, sizeof(helper), "%s", argv[1]);
	snprintf(base, sizeof(base), "http://127.0.0.1:%s", argv[2]);
	threads = strcmp(argv[3], "threads") == 0;
	if (browser_threads_set(shell_threads()) != 0)
		return 2;
	wb_pdf_client_limits(&limits);
	limits.helper = helper;
	wb_pdf_client_set_limits(&limits);

	view = view_new();
	test_mouse(view);
	test_edge(view);
	test_all(view);
	test_menu(view);
	test_zoomed(view);
	test_frame(view);
	test_field(view);
	test_ring(view);
	test_blank(view);
	test_long(view);
	browser_view_destroy(view);
	printf("%s: %lu checks, %d failed\n", argv[3], checks, failures);
	return failures == 0 ? 0 : 1;
}
