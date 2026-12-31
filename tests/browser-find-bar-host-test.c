/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The browser shell's find bar (find.c) with a view of the test's, which
 * keeps the calls the bar makes (browser_view_find, _find_next and
 * _find_select), and a drawing thread of the test's, which keeps the picture
 * given to it (shell_render_bar).  The bar is driven with the window's input
 * (keys, an input method's text, the pointer and fingers) and its rounds.
 * With an argument, pictures of the bar are written into that directory as
 * PPM files.
 */

#include "shell/internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The row of tabs' height the bar stands below, and the window's width. */
#define TEST_TOP	36U
#define TEST_WIDTH	1280U

/* The middles of the bar's parts, in units, on a bar 440 units wide. */
#define AT_FIELD	98
#define AT_CASE		306
#define AT_PREVIOUS	344
#define AT_NEXT		376
#define AT_CLOSE	416
#define AT_MIDDLE	24

/* The evdev keys the test presses (the bar names its own). */
#define KEY_ESC_CODE	1U
#define KEY_BACK_CODE	14U
#define KEY_TAB_CODE	15U
#define KEY_ENTER_CODE	28U
#define KEY_F_CODE	33U
#define KEY_G_CODE	34U
#define KEY_V_CODE	47U
#define KEY_F3_CODE	61U
#define KEY_LEFT_CODE	105U

static int failures;
static struct shell_find find;
static struct shell_find_page first;
static struct shell_find_page second;
static struct kl_text text;
static int text_open;
static uint32_t *picture;
static uint32_t picture_width;
static uint32_t picture_height;
static int gives;
static char calls[4096];
static uint32_t window_width = TEST_WIDTH;
static unsigned window_scale = 96U;
static uint64_t now_ms = 1000U;
static const char *pictures_to;

static void check(int ok, const char *what);
static void note(const char *call);
static void calls_clear(void);
static void calls_are(const char *want, const char *what);
static int bar_round(void);
static int bar_key(uint32_t code, int pressed, uint32_t modifiers, int repeat);
static int bar_type(int type, const char *string);
static int bar_button(int x, int y, int pressed, int held);
static int bar_pointer(int type, int x, int y, int held);
static int at_x(int unit);
static int at_y(void);
static void bar_click(int unit);
static void told(unsigned count, unsigned current, int done, int capped);
static uint32_t *copy_picture(void);
static int same_picture(const uint32_t *copy);
static void write_picture(const char *name);
static size_t accent_in(int from, int to);
static void test_open(void);
static void test_words(void);
static void test_steps(void);
static void test_close(void);
static void test_tabs(void);
static void test_pointer(void);
static void test_touch(void);
static void test_sizes(void);
static void test_font(void);

/* The view's search: kept. */
int
browser_view_find(
	struct browser_view *view,
	const char *words,
	unsigned flags)
{
	char call[640];

	(void)view;
	(void)snprintf(call, sizeof(call), "find(%s,%u);", words, flags);
	note(call);
	return 0;
}

/* The view's step to the next or the one before: kept. */
int
browser_view_find_next(
	struct browser_view *view,
	int backward)
{
	char call[64];

	(void)view;
	(void)snprintf(call, sizeof(call), "next(%d);", backward != 0);
	note(call);
	return 0;
}

/* The view's selecting of the place marked: kept. */
int
browser_view_find_select(
	struct browser_view *view)
{
	(void)view;
	note("select;");
	return 0;
}

/* The drawing thread's picture, kept for the test. */
void
shell_render_bar(
	struct shell_render *render,
	const uint32_t *pixels,
	uint32_t width,
	uint32_t height)
{
	(void)render;
	gives++;
	picture_width = 0U;
	picture_height = 0U;
	if (pixels == NULL)
		return;
	free(picture);
	picture = malloc((size_t)width * height * sizeof(uint32_t));
	if (picture == NULL)
		exit(1);
	memcpy(picture, pixels, (size_t)width * height * sizeof(uint32_t));
	picture_width = width;
	picture_height = height;
}

int
main(
	int argc,
	char **argv)
{
	char fonts[1024];
	char primary[1100];
	char fallback[1100];
	int error;

	pictures_to = argc > 1 ? argv[1] : NULL;
	error = kl_data_directory(fonts, sizeof(fonts));
	check(error == 0, "data directory");
	(void)snprintf(primary, sizeof(primary), "%s/fonts/keiland.ttf", fonts);
	(void)snprintf(fallback, sizeof(fallback), "%s/fonts/keiland-fallback.ttf", fonts);
	error = kl_text_open(&text, primary, fallback);
	check(error == 0, "fonts");
	if (error == 0)
		text_open = 1;

	/* The rows, one after another on the same bar. */
	test_open();
	test_words();
	test_steps();
	test_close();
	test_tabs();
	test_pointer();
	test_touch();
	test_sizes();
	test_font();

	shell_find_close(&find);
	kl_text_close(&text);
	free(picture);
	if (failures != 0) {
		printf("browser-find-bar-host-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("browser-find-bar-host-test: PASS\n");
	return 0;
}

/* Counts and names a check that fails. */
static void
check(
	int ok,
	const char *what)
{
	if (ok)
		return;
	failures++;
	printf("FAIL: %s\n", what);
}

/* Adds a call to those kept. */
static void
note(
	const char *call)
{
	size_t length;

	length = strlen(calls);
	(void)snprintf(calls + length, sizeof(calls) - length, "%s", call);
}

static void
calls_clear(void)
{
	calls[0] = '\0';
}

/* Checks the calls kept since they were last cleared, and clears them. */
static void
calls_are(
	const char *want,
	const char *what)
{
	int same;

	same = strcmp(calls, want) == 0;
	check(same, what);
	if (!same)
		printf("  wanted \"%s\", got \"%s\"\n", want, calls);
	calls_clear();
}

/* One round of the window's loop for the bar. */
static int
bar_round(void)
{
	int timeout;

	now_ms += 1000U;
	timeout = shell_find_round(&find, NULL, text_open ? &text : NULL, NULL, window_width, window_scale, TEST_TOP, now_ms);
	return timeout;
}

static int
bar_key(
	uint32_t code,
	int pressed,
	uint32_t modifiers,
	int repeat)
{
	struct shell_event event;

	memset(&event, 0, sizeof(event));
	event.type = SHELL_EVENT_KEY;
	event.key = code;
	event.pressed = pressed;
	event.repeat = repeat;
	event.modifiers = modifiers;
	return shell_find_input(&find, &event, 0, now_ms);
}

/* The input method's text: a commit or the text being composed. */
static int
bar_type(
	int type,
	const char *string)
{
	struct shell_event event;

	memset(&event, 0, sizeof(event));
	event.type = type;
	(void)snprintf(event.text, sizeof(event.text), "%s", string);
	event.begin = (int32_t)strlen(string);
	event.end = (int32_t)strlen(string);
	return shell_find_input(&find, &event, 0, now_ms);
}

static int
bar_button(
	int x,
	int y,
	int pressed,
	int held)
{
	struct shell_event event;

	memset(&event, 0, sizeof(event));
	event.type = SHELL_EVENT_BUTTON;
	event.x = x;
	event.y = y;
	event.button = SHELL_BUTTON_LEFT;
	event.pressed = pressed;
	return shell_find_input(&find, &event, held, now_ms);
}

/* The pointer's motion, leave or scroll. */
static int
bar_pointer(
	int type,
	int x,
	int y,
	int held)
{
	struct shell_event event;

	memset(&event, 0, sizeof(event));
	event.type = type;
	event.x = x;
	event.y = y;
	return shell_find_input(&find, &event, held, now_ms);
}

/* The window's x of a place across the bar, in units from the bar's left. */
static int
at_x(
	int unit)
{
	return (int)(window_width - picture_width) + unit * (int)window_scale / 96;
}

/* The window's y of the middle of the bar. */
static int
at_y(void)
{
	return (int)TEST_TOP + AT_MIDDLE * (int)window_scale / 96;
}

/* A click at a place across the bar, with the rounds between. */
static void
bar_click(
	int unit)
{
	int x;

	x = at_x(unit);
	check(bar_button(x, at_y(), 1, 0) == 1, "a press on the bar is its");
	(void)bar_round();
	check(bar_button(x, at_y(), 0, 0) == 1, "a release on the bar is its");
	(void)bar_round();
}

/* What the search found, told to the front page. */
static void
told(
	unsigned count,
	unsigned current,
	int done,
	int capped)
{
	struct browser_find found;

	memset(&found, 0, sizeof(found));
	found.count = count;
	found.current = current;
	found.done = done;
	found.capped = capped;
	shell_find_told(&find, find.page, &found);
}

static uint32_t *
copy_picture(void)
{
	uint32_t *copy;

	copy = malloc((size_t)picture_width * picture_height * sizeof(uint32_t));
	if (copy == NULL)
		exit(1);
	memcpy(copy, picture, (size_t)picture_width * picture_height * sizeof(uint32_t));
	return copy;
}

static int
same_picture(
	const uint32_t *copy)
{
	return picture_width != 0U && memcmp(copy, picture, (size_t)picture_width * picture_height * sizeof(uint32_t)) == 0;
}

/* Writes the picture kept as a PPM into the directory, when asked. */
static void
write_picture(
	const char *name)
{
	FILE *file;
	char path[1200];
	size_t index;

	if (pictures_to == NULL || picture_width == 0U)
		return;
	(void)snprintf(path, sizeof(path), "%s/%s.ppm", pictures_to, name);
	file = fopen(path, "wb");
	if (file == NULL)
		return;
	fprintf(file, "P6\n%u %u\n255\n", (unsigned)picture_width, (unsigned)picture_height);
	for (index = 0; index < (size_t)picture_width * picture_height; index++) {
		fputc((int)((picture[index] >> 16) & 0xffU), file);
		fputc((int)((picture[index] >> 8) & 0xffU), file);
		fputc((int)(picture[index] & 0xffU), file);
	}
	(void)fclose(file);
}

/* Counts the pixels of a strong blue (the accent, shaded under the pointer or not) from, to across the picture, in units at 100 %. */
static size_t
accent_in(
	int from,
	int to)
{
	size_t found;
	uint32_t pixel;
	uint32_t y;
	uint32_t x;

	found = 0U;
	for (y = 0U; y < picture_height; y++) {
		for (x = (uint32_t)from; x < (uint32_t)to && x < picture_width; x++) {
			pixel = picture[(size_t)y * picture_width + x];
			if ((pixel & 0xffU) > ((pixel >> 16) & 0xffU) + 80U)
				found++;
		}
	}
	return found;
}

/* The bar comes out with the keyboard, and what was found is shown once per change. */
static void
test_open(void)
{
	int before;

	/* With no page, nothing comes out. */
	shell_find_select(&find, NULL);
	shell_find_ask(&find, 0);
	(void)bar_round();
	check(!find.focused && picture_width == 0U, "no page, no bar");

	/* Ctrl+F (the view's asking) brings it out; no words, nothing searched. */
	shell_find_select(&find, &first);
	shell_find_ask(&find, 0);
	check(first.open && find.focused, "asked: out, with the keyboard");
	(void)bar_round();
	check(picture_width == 440U && picture_height == 48U, "a bar 440 by 48");
	calls_are("", "no words, no search");
	check(shell_find_at(&find, (int)TEST_WIDTH - 1, (int)TEST_TOP), "at its top right");
	check(!shell_find_at(&find, (int)TEST_WIDTH - 441, at_y()), "not left of it");
	check(!shell_find_at(&find, at_x(AT_FIELD), (int)TEST_TOP + 48), "not below it");

	/* Words typed are searched at once. */
	check(bar_type(SHELL_EVENT_TEXT_COMMIT, "cat") == 1, "committed text is the bar's");
	(void)bar_round();
	calls_are("find(cat,0);", "the words are searched");

	/* What was found: drawn when it changes, not when it is the same. */
	before = gives;
	told(0U, 0U, 0, 0);
	(void)bar_round();
	check(gives == before + 1, "the looking is shown");
	told(12U, 3U, 1, 0);
	(void)bar_round();
	check(gives == before + 2, "the count is shown");
	write_picture("bar");
	told(12U, 3U, 1, 0);
	(void)bar_round();
	check(gives == before + 2, "the same count draws nothing");
}

/* The words: Aa, the text being composed, edits. */
static void
test_words(void)
{
	/* Aa searches the same words compared as typed; the keyboard stays in the field. */
	calls_clear();
	check(accent_in(AT_CASE - 16, AT_CASE + 16) < 10U, "Aa off has no accent");
	bar_click(AT_CASE);
	calls_are("find(cat,1);", "Aa searches again, case kept");
	check(first.match_case == 1, "Aa is on");
	(void)bar_round();
	check(accent_in(AT_CASE - 16, AT_CASE + 16) > 100U, "Aa is in the accent");
	write_picture("case");
	(void)bar_type(SHELL_EVENT_TEXT_COMMIT, "s");
	(void)bar_round();
	calls_are("find(cats,1);", "typing goes to the field after Aa");
	bar_click(AT_CASE);
	calls_are("find(cats,0);", "Aa off again");

	/* A text being composed is not searched; its commit is. */
	check(bar_type(SHELL_EVENT_TEXT_PREEDIT, "ne") == 1, "a composed text is the bar's");
	(void)bar_round();
	calls_are("", "composing searches nothing");
	(void)bar_type(SHELL_EVENT_TEXT_PREEDIT, "");
	(void)bar_type(SHELL_EVENT_TEXT_COMMIT, "x");
	(void)bar_round();
	calls_are("find(catsx,0);", "the commit is searched once");

	/* A key that erases. */
	(void)bar_key(KEY_BACK_CODE, 1, 0U, 0);
	(void)bar_key(KEY_BACK_CODE, 0, 0U, 0);
	(void)bar_round();
	calls_are("find(cats,0);", "Backspace searches what is left");
}

/* Enter, F3, Ctrl+G and the arrows step; the field keeps the keyboard. */
static void
test_steps(void)
{
	/* Three presses before one round step three times. */
	calls_clear();
	(void)bar_key(KEY_ENTER_CODE, 1, 0U, 0);
	(void)bar_key(KEY_ENTER_CODE, 1, 0U, 1);
	(void)bar_key(KEY_ENTER_CODE, 1, 0U, 1);
	(void)bar_round();
	calls_are("next(0);next(0);next(0);", "three Enters, three steps");
	(void)bar_key(KEY_ENTER_CODE, 1, SHELL_MOD_SHIFT, 0);
	(void)bar_round();
	calls_are("next(1);", "Shift+Enter goes back");
	(void)bar_key(KEY_F3_CODE, 1, 0U, 0);
	(void)bar_round();
	calls_are("next(0);", "F3");
	(void)bar_key(KEY_F3_CODE, 1, SHELL_MOD_SHIFT, 0);
	(void)bar_round();
	calls_are("next(1);", "Shift+F3");
	(void)bar_key(KEY_G_CODE, 1, SHELL_MOD_CTRL, 0);
	(void)bar_round();
	calls_are("next(0);", "Ctrl+G");
	(void)bar_key(KEY_G_CODE, 1, SHELL_MOD_CTRL | SHELL_MOD_SHIFT, 0);
	(void)bar_round();
	calls_are("next(1);", "Ctrl+Shift+G");

	/* The arrows, and Enter after them still steps: the field took the keyboard back. */
	bar_click(AT_NEXT);
	calls_are("next(0);", "v");
	bar_click(AT_PREVIOUS);
	calls_are("next(1);", "^");
	(void)bar_key(KEY_ENTER_CODE, 1, 0U, 0);
	(void)bar_round();
	calls_are("next(0);", "Enter after an arrow");

	/* Nothing found: the arrows do nothing. */
	told(0U, 0U, 1, 0);
	(void)bar_round();
	write_picture("none");
	bar_click(AT_NEXT);
	calls_are("", "v does nothing with nothing found");
	told(20000U, 3U, 1, 1);
	(void)bar_round();
	write_picture("capped");
	told(12U, 3U, 1, 0);
	(void)bar_round();
}

/* Losing and taking the keyboard, and closing. */
static void
test_close(void)
{
	/* A press outside: the page has the keyboard again, the bar stays. */
	calls_clear();
	check(bar_button(100, 300, 1, 0) == 0, "a press on the page is not the bar's");
	check(!find.focused, "the keyboard left");
	(void)bar_round();
	calls_are("", "nothing is searched for it");
	check(first.open && picture_width == 440U, "the bar stays");
	check(bar_button(100, 300, 0, 1) == 0, "its release is the page's");
	check(bar_key(KEY_V_CODE, 1, 0U, 0) == 0, "a letter is the page's");
	check(bar_key(KEY_V_CODE, 0, 0U, 0) == 0, "and its release");
	check(bar_type(SHELL_EVENT_TEXT_COMMIT, "v") == 0, "and its text");

	/* Asked again while out: the keyboard back, the words all selected, nothing searched. */
	shell_find_ask(&find, 0);
	(void)bar_round();
	calls_are("", "asking again searches nothing");
	check(find.focused && first.field.anchor == 0U && first.field.caret == first.field.length, "all the words selected");

	/* Ctrl+F in the field selects all. */
	(void)bar_key(KEY_LEFT_CODE, 1, 0U, 0);
	(void)bar_round();
	(void)bar_key(KEY_F_CODE, 1, SHELL_MOD_CTRL, 0);
	(void)bar_round();
	check(first.field.anchor == 0U && first.field.caret == first.field.length, "Ctrl+F selects all");
	calls_are("", "without searching");

	/* Esc: the bar goes, the place is selected, and the rest of that Esc is not the page's. */
	check(bar_key(KEY_ESC_CODE, 1, 0U, 0) == 1, "Esc is the bar's");
	(void)bar_round();
	calls_are("select;", "Esc selects the place");
	check(!first.open && !find.focused && picture_width == 0U, "and takes the bar off");
	check(bar_key(KEY_ESC_CODE, 1, 0U, 1) == 1, "its repeat is eaten");
	check(bar_key(KEY_ESC_CODE, 0, 0U, 0) == 1, "its release is eaten");
	check(bar_key(KEY_ESC_CODE, 1, 0U, 0) == 0, "the next Esc is the page's");
	check(bar_key(KEY_ESC_CODE, 0, 0U, 0) == 0, "and its release");

	/* F3 while closed with words: out without the keyboard, searched, not moved. */
	shell_find_ask(&find, 1);
	(void)bar_round();
	calls_are("find(cats,0);", "F3 searches the words again");
	check(first.open && !find.focused && picture_width == 440U, "out, the keyboard with the page");

	/* The x closes it. */
	bar_click(AT_CLOSE);
	calls_are("select;", "x selects the place");
	check(!first.open, "x closes");

	/* A button holding the keyboard (Tab) still closes by Esc. */
	shell_find_ask(&find, 0);
	(void)bar_round();
	(void)bar_key(KEY_TAB_CODE, 1, 0U, 0);
	(void)bar_round();
	calls_clear();
	(void)bar_key(KEY_ESC_CODE, 1, 0U, 0);
	(void)bar_round();
	calls_are("select;", "Esc on a button closes");
	(void)bar_key(KEY_ESC_CODE, 0, 0U, 0);
	check(!first.open, "closed");
}

/* Each tab has its own bar, words and count. */
static void
test_tabs(void)
{
	struct browser_find found;
	uint32_t *copy;

	/* The first tab's bar out without the keyboard. */
	shell_find_ask(&find, 1);
	(void)bar_round();
	told(12U, 3U, 1, 0);
	(void)bar_round();
	copy = copy_picture();

	/* The second tab, whose bar is out with its own words and count. */
	memset(&second, 0, sizeof(second));
	second.open = 1;
	kl_field_set(&second.field, "dog");
	second.told = 1;
	second.found.count = 5U;
	second.found.current = 2U;
	second.found.done = 1;
	calls_clear();
	shell_find_select(&find, &second);
	(void)bar_round();
	check(picture_width == 440U && !same_picture(copy) && !find.focused, "the other tab's words and count");
	calls_are("", "switching tabs searches nothing");

	/* Back: the first tab's as before. */
	shell_find_select(&find, &first);
	(void)bar_round();
	check(same_picture(copy), "back to the first tab's");
	free(copy);

	/* A count told after the bar was closed is dropped. */
	memset(&second, 0, sizeof(second));
	memset(&found, 0, sizeof(found));
	found.count = 7U;
	found.done = 1;
	shell_find_told(&find, &second, &found);
	check(!second.told, "a closed tab's count is dropped");

	/* No page, no bar. */
	shell_find_select(&find, NULL);
	(void)bar_round();
	check(picture_width == 0U && !find.shown, "no page takes it off");
	shell_find_select(&find, &first);
	(void)bar_round();
}

/* The pointer over the bar and over the page. */
static void
test_pointer(void)
{
	int inside_x;

	inside_x = at_x(AT_NEXT);
	check(bar_pointer(SHELL_EVENT_MOTION, inside_x, at_y(), 0) == 1, "motion over the bar");
	check(bar_pointer(SHELL_EVENT_MOTION, 100, 300, 0) == 0, "motion off it");
	check(bar_pointer(SHELL_EVENT_MOTION, inside_x, at_y(), 1) == 0, "a drag of the page's crosses it");
	check(bar_pointer(SHELL_EVENT_SCROLL, inside_x, at_y(), 0) == 1, "the wheel over the bar moves nothing");
	check(bar_pointer(SHELL_EVENT_SCROLL, 100, 300, 0) == 0, "the wheel on the page");
	check(bar_pointer(SHELL_EVENT_LEAVE, 0, 0, 0) == 0, "the leave is the page's too");
	check(bar_button(inside_x, at_y(), 1, 1) == 0, "a press while the page holds one");
	check(bar_button(inside_x, at_y(), 0, 1) == 0, "a release of the page's press");
	(void)bar_round();
}

/* Fingers: a tap presses a button; a finger on the page leaves the keyboard. */
static void
test_touch(void)
{
	struct shell_touch_event touch;

	calls_clear();
	memset(&touch, 0, sizeof(touch));
	touch.type = SHELL_TOUCH_DOWN;
	touch.id = 4;
	touch.x = (float)at_x(AT_NEXT);
	touch.y = (float)at_y();
	check(shell_find_touch(&find, &touch, now_ms) == 1, "a finger on the bar is its");
	(void)bar_round();
	touch.type = SHELL_TOUCH_UP;
	check(shell_find_touch(&find, &touch, now_ms) == 1, "its lift too");
	(void)bar_round();
	calls_are("next(0);", "a tap on v");
	check(find.focused, "the tap took the keyboard");

	/* A finger on the page. */
	touch.type = SHELL_TOUCH_DOWN;
	touch.id = 5;
	touch.x = 100.0f;
	touch.y = 300.0f;
	check(shell_find_touch(&find, &touch, now_ms) == 0, "a finger on the page is not the bar's");
	check(!find.focused, "and the keyboard leaves");
	touch.type = SHELL_TOUCH_UP;
	check(shell_find_touch(&find, &touch, now_ms) == 0, "nor its lift");

	/* A finger the compositor takes clicks nothing. */
	touch.type = SHELL_TOUCH_DOWN;
	touch.id = 6;
	touch.x = (float)at_x(AT_NEXT);
	touch.y = (float)at_y();
	(void)shell_find_touch(&find, &touch, now_ms);
	(void)bar_round();
	touch.type = SHELL_TOUCH_CANCEL;
	check(shell_find_touch(&find, &touch, now_ms) == 0, "a cancel goes on to the page");
	(void)bar_round();
	calls_are("", "and clicks nothing");
	shell_find_let_go(&find);
	(void)bar_round();
}

/* Narrow windows and 200 %. */
static void
test_sizes(void)
{
	/* 300 units: the bar fits the window. */
	window_width = 300U;
	(void)bar_round();
	check(picture_width == 300U, "a narrow window's bar");
	write_picture("narrow");

	/* 220: still within, and the x can be pressed. */
	window_width = 220U;
	(void)bar_round();
	check(picture_width != 0U && picture_width <= 220U, "a narrower window's bar");
	write_picture("narrower");
	calls_clear();
	bar_click(196);
	calls_are("select;", "the x of a narrow bar");

	/* At 200 % the bar is twice as large and its places are turned to units. */
	window_width = TEST_WIDTH;
	window_scale = 192U;
	shell_find_ask(&find, 0);
	(void)bar_round();
	check(picture_width == 880U && picture_height == 96U, "twice as large at 200 %");
	write_picture("large");
	calls_clear();
	bar_click(AT_CLOSE);
	calls_are("select;", "the x at 200 %");
	window_scale = 96U;
}

/* With no font the bar does not come out. */
static void
test_font(void)
{
	text_open = 0;
	shell_find_ask(&find, 0);
	check(bar_round() == -1, "no font: nothing to wait for");
	check(picture_width == 0U && !first.open && !find.focused, "no font, no bar");
}
