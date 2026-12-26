/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The browser shell's cards (prompt.c: the About card and the question
 * about a page that does not respond) with the real libkeiland widgets and
 * gestures: how the two cards give way to each other, and what fingers do
 * while a card shows.  The fingers' round is the shell's own: the card
 * takes over the fingers the page has, then each input goes to the card or
 * to the page's scroller (touch.c).
 *
 *   browser-card-host-test FONT
 */

#include "shell/internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The window of the test, in pixels. */
#define TEST_WIDTH		800U
#define TEST_HEIGHT		600U

/* A place on the page well outside the card. */
#define TEST_OUTSIDE_X		20.0f
#define TEST_OUTSIDE_Y		20.0f

static struct shell_prompt prompt;
static struct shell_touch touch;
static struct shell_render render;
static int view_busy;
static uint32_t view_task;
static uint32_t view_ran;
static int view_waits;
static int view_stops;
static unsigned overlays;
static uint64_t now_us;
static int failures;

static void check(int ok, const char *what);
static void feed(unsigned type, int32_t id, float x, float y);
static unsigned page_events(unsigned *kinds, unsigned max);
static unsigned page_count_of(unsigned kind);
static float ok_x(void);
static float ok_y(void);
static void ask(void);
static void reset(const char *font);
static void test_states(void);
static void test_fingers(void);
static void test_slides(void);
static void mouse_release_ok(void);

/* The view's running task, as the test sets it. */
int
browser_view_script_busy(
	const struct browser_view *view,
	uint32_t *task,
	uint32_t *milliseconds)
{
	(void)view;
	*task = view_task;
	*milliseconds = view_ran;
	return view_busy;
}

/* Whether an input waits for the page. */
int
browser_view_input_waiting(
	const struct browser_view *view,
	uint32_t *milliseconds)
{
	(void)view;
	*milliseconds = view_waits ? 500U : 0U;
	return view_waits;
}

/* Stop script: counted. */
int
browser_view_stop_script(
	struct browser_view *view,
	uint32_t task)
{
	(void)view;
	(void)task;
	view_stops++;
	return 0;
}

/* The page's title. */
const char *
browser_view_title(
	const struct browser_view *view)
{
	(void)view;
	return "A page";
}

/* The page's address. */
const char *
browser_view_url(
	const struct browser_view *view)
{
	(void)view;
	return "https://example.invalid/";
}

/* The card's copy to the drawing thread: counted. */
void
shell_render_overlay(
	struct shell_render *target,
	const uint32_t *pixels,
	uint32_t width,
	uint32_t height)
{
	(void)target;
	(void)pixels;
	(void)width;
	(void)height;
	overlays++;
}

/* The shell's clock, the test's time. */
uint64_t
shell_clock(void)
{
	return now_us / 1000U;
}

/* Counts a failed check. */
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

/* One touch input, as the shell's round of the fingers takes it. */
static void
feed(
	unsigned type,
	int32_t id,
	float x,
	float y)
{
	struct shell_touch_event event;
	int taken;

	now_us += 10000U;
	memset(&event, 0, sizeof(event));
	event.type = type;
	event.id = id;
	event.x = x;
	event.y = y;
	event.time = (uint32_t)(now_us / 1000U);
	event.arrival = now_us;
	shell_prompt_take_fingers(&prompt, &touch);
	taken = shell_prompt_touch(&prompt, NULL, &render, &event, shell_clock());
	if (!taken)
		shell_touch_event(&touch, &event);
}

/* Takes the events made for the page; gives their kinds. */
static unsigned
page_events(
	unsigned *kinds,
	unsigned max)
{
	struct shell_touch_page made;
	unsigned count;
	int taken;

	count = 0U;
	for (;;) {
		taken = shell_touch_take_page(&touch, &made);
		if (!taken)
			break;
		if (count < max)
			kinds[count] = made.kind;
		count++;
	}
	return count;
}

/* How many of the events the page is given are of a kind (it takes them all). */
static unsigned
page_count_of(
	unsigned kind)
{
	unsigned kinds[32];
	unsigned count;
	unsigned found;
	unsigned index;

	count = page_events(kinds, 32U);
	found = 0U;
	for (index = 0U; index < count && index < 32U; index++) {
		if (kinds[index] == kind)
			found++;
	}
	return found;
}

/* The middle of the card's main button, in the window's pixels (the scale of the test is one unit a pixel). */
static float
ok_x(void)
{
	return (float)(prompt.x + prompt.wait.x + prompt.wait.width / 2);
}

/* The middle of the card's main button, down the window. */
static float
ok_y(void)
{
	return (float)(prompt.y + prompt.wait.y + prompt.wait.height / 2);
}

/* A page that does not respond: the question shows. */
static void
ask(void)
{
	view_busy = 1;
	view_task++;
	view_ran = SHELL_UNRESPONSIVE_MS + 1000U;
	view_waits = 1;
	(void)shell_prompt_round(&prompt, NULL, &render, shell_clock());
}

/* A card's module and a page's fingers, new. */
static void
reset(
	const char *font)
{
	struct browser_fonts fonts;

	shell_prompt_close(&prompt);
	shell_touch_close(&touch);
	view_busy = 0;
	view_waits = 0;
	view_stops = 0;
	memset(&fonts, 0, sizeof(fonts));
	fonts.sans = font;
	fonts.fallback = font;
	shell_prompt_open(&prompt, &fonts);
	shell_prompt_resize(&prompt, &render, TEST_WIDTH, TEST_HEIGHT, KL_SCALE_BASE, shell_clock());
	check(shell_touch_open(&touch) == 0, "the touch screen opens");
}

/* The About card, the question in its place, the answer, and the About card again. */
static void
test_states(void)
{
	struct shell_event event;

	/* About shows with its one button. */
	shell_prompt_about(&prompt, &render, shell_clock());
	check(prompt.shown && prompt.about, "About shows");
	check(strcmp(prompt.wait_label, "OK") == 0, "About's button is OK");

	/* A page stops responding: the question takes its place, with its own words. */
	now_us += 1000000U;
	ask();
	check(prompt.shown && !prompt.about, "the question takes About's place");
	check(strcmp(prompt.wait_label, "Wait") == 0, "the question's main button is Wait");
	check(prompt.title[0] != '\0' && strcmp(prompt.title, "Browser") != 0 && strcmp(prompt.title, "Mikuscape") != 0,
	    "the question's title");

	/* About does not open over the question. */
	shell_prompt_about(&prompt, &render, shell_clock());
	check(prompt.shown && !prompt.about, "About does not replace the question");

	/* The task ends while the question shows: it goes. */
	view_busy = 0;
	(void)shell_prompt_round(&prompt, NULL, &render, shell_clock());
	check(!prompt.shown, "the question goes with its task");

	/* Asked again and answered with Enter (Wait), no script stopped. */
	now_us += 1000000U;
	ask();
	check(prompt.shown && !prompt.about, "the question again");
	memset(&event, 0, sizeof(event));
	event.type = SHELL_EVENT_KEY;
	event.key = KL_KEY_ENTER;
	event.pressed = 1;
	(void)shell_prompt_input(&prompt, NULL, &render, &event, shell_clock());
	check(!prompt.shown, "Enter answers the question");
	check(view_stops == 0, "Wait stops nothing");

	/* The next About card, whose words are its own again, closed with Esc. */
	view_busy = 0;
	view_waits = 0;
	shell_prompt_about(&prompt, &render, shell_clock());
	check(prompt.shown && prompt.about, "About shows again");
	check(strcmp(prompt.wait_label, "OK") == 0, "its button is OK again");
	event.key = KL_KEY_ESC;
	(void)shell_prompt_input(&prompt, NULL, &render, &event, shell_clock());
	check(!prompt.shown && !prompt.about, "Esc closes About");

	/* A card replaced under the pressed mouse button: the release on the new card's button clicks nothing. */
	shell_prompt_about(&prompt, &render, shell_clock());
	memset(&event, 0, sizeof(event));
	event.type = SHELL_EVENT_BUTTON;
	event.button = SHELL_BUTTON_LEFT;
	event.pressed = 1;
	event.x = (int)ok_x();
	event.y = (int)ok_y();
	(void)shell_prompt_input(&prompt, NULL, &render, &event, shell_clock());
	now_us += 1000000U;
	ask();
	check(prompt.shown && !prompt.about, "the question replaces About under the button");
	mouse_release_ok();
	check(prompt.shown && !prompt.about, "the press on About does not answer the question");
}

/* The fingers while a card shows. */
static void
test_fingers(void)
{
	struct shell_event event;
	unsigned kinds[32];
	unsigned count;

	/* Without a card a tap reaches the page (the harness sees taps). */
	feed(SHELL_TOUCH_DOWN, 1, TEST_OUTSIDE_X, TEST_OUTSIDE_Y);
	feed(SHELL_TOUCH_UP, 1, 0.0f, 0.0f);
	check(page_count_of(SHELL_TOUCH_PAGE_TAP) == 1U, "a tap reaches the page without a card");

	/* A touch of OK closes About, and the page sees nothing. */
	shell_prompt_about(&prompt, &render, shell_clock());
	feed(SHELL_TOUCH_DOWN, 1, ok_x(), ok_y());
	feed(SHELL_TOUCH_UP, 1, 0.0f, 0.0f);
	check(!prompt.shown, "a touch of OK closes About");
	count = page_events(kinds, 32U);
	check(count == 0U, "the touch of OK is not the page's");

	/* A touch outside the card does nothing: not to the card, not to the page. */
	shell_prompt_about(&prompt, &render, shell_clock());
	feed(SHELL_TOUCH_DOWN, 1, TEST_OUTSIDE_X, TEST_OUTSIDE_Y);
	feed(SHELL_TOUCH_UP, 1, 0.0f, 0.0f);
	check(prompt.shown, "a touch outside the card leaves it");
	check(page_events(kinds, 32U) == 0U, "a touch outside the card is not the page's");

	/* A second finger is dropped: only the first presses. */
	feed(SHELL_TOUCH_DOWN, 1, TEST_OUTSIDE_X, TEST_OUTSIDE_Y);
	feed(SHELL_TOUCH_DOWN, 2, ok_x(), ok_y());
	feed(SHELL_TOUCH_UP, 2, 0.0f, 0.0f);
	check(prompt.shown, "a second finger does not press");
	feed(SHELL_TOUCH_UP, 1, 0.0f, 0.0f);
	check(prompt.shown, "the first finger outside presses nothing");
	check(page_events(kinds, 32U) == 0U, "neither finger is the page's");

	/* The pad's moves are dropped. */
	feed(SHELL_TOUCH_PAD, 0, 0.0f, 40.0f);
	check(prompt.shown && page_events(kinds, 32U) == 0U, "the pad does not reach the page");
	feed(SHELL_TOUCH_UP, 1, 0.0f, 0.0f);
	shell_prompt_about(&prompt, &render, shell_clock());
	feed(SHELL_TOUCH_DOWN, 1, ok_x(), ok_y());
	feed(SHELL_TOUCH_UP, 1, 0.0f, 0.0f);
	check(!prompt.shown, "closed again");
	(void)page_events(kinds, 32U);

	/* A finger on the page before the card: cancelled once, and no tap when it lifts after the card went. */
	feed(SHELL_TOUCH_DOWN, 3, TEST_OUTSIDE_X, TEST_OUTSIDE_Y);
	count = page_events(kinds, 32U);
	check(count == 1U && kinds[0] == SHELL_TOUCH_PAGE_DOWN, "the page has the finger before the card");
	shell_prompt_about(&prompt, &render, shell_clock());
	shell_prompt_take_fingers(&prompt, &touch);
	count = page_events(kinds, 32U);
	check(count == 1U && kinds[0] == SHELL_TOUCH_PAGE_CANCEL, "the card cancels the page's finger");
	shell_prompt_take_fingers(&prompt, &touch);
	check(page_events(kinds, 32U) == 0U, "and only once");
	feed(SHELL_TOUCH_MOTION, 3, TEST_OUTSIDE_X + 2.0f, TEST_OUTSIDE_Y);
	feed(SHELL_TOUCH_DOWN, 4, ok_x(), ok_y());
	feed(SHELL_TOUCH_UP, 4, 0.0f, 0.0f);
	check(!prompt.shown, "another finger presses OK while the first is down");
	feed(SHELL_TOUCH_UP, 3, 0.0f, 0.0f);
	count = page_events(kinds, 32U);
	check(count == 0U, "the held finger makes no tap after the card went");

	/* The page's fingers work again after it. */
	feed(SHELL_TOUCH_DOWN, 3, TEST_OUTSIDE_X, TEST_OUTSIDE_Y);
	feed(SHELL_TOUCH_UP, 3, 0.0f, 0.0f);
	check(page_count_of(SHELL_TOUCH_PAGE_TAP) == 1U, "a later tap reaches the page");

	/* A finger that touched while the card showed and lifts after it went (Enter): nothing for the page. */
	shell_prompt_about(&prompt, &render, shell_clock());
	feed(SHELL_TOUCH_DOWN, 5, TEST_OUTSIDE_X, TEST_OUTSIDE_Y);
	memset(&event, 0, sizeof(event));
	event.type = SHELL_EVENT_KEY;
	event.key = KL_KEY_ENTER;
	event.pressed = 1;
	(void)shell_prompt_input(&prompt, NULL, &render, &event, shell_clock());
	check(!prompt.shown, "Enter closes About");
	feed(SHELL_TOUCH_MOTION, 5, TEST_OUTSIDE_X + 2.0f, TEST_OUTSIDE_Y);
	feed(SHELL_TOUCH_UP, 5, 0.0f, 0.0f);
	check(page_events(kinds, 32U) == 0U, "its later move and lift are nothing");

	/* The question takes About's place under a finger: that finger presses nothing on it, and the next one answers. */
	shell_prompt_about(&prompt, &render, shell_clock());
	feed(SHELL_TOUCH_DOWN, 6, ok_x(), ok_y());
	now_us += 1000000U;
	ask();
	check(prompt.shown && !prompt.about, "the question replaces About under the finger");
	feed(SHELL_TOUCH_UP, 6, 0.0f, 0.0f);
	check(prompt.shown, "the finger that pressed About presses nothing on the question");
	feed(SHELL_TOUCH_DOWN, 7, ok_x(), ok_y());
	feed(SHELL_TOUCH_UP, 7, 0.0f, 0.0f);
	check(!prompt.shown && view_stops == 0, "the next finger answers Wait");
	check(page_events(kinds, 32U) == 0U, "none of it is the page's");

	/* A cancel while the card is pressed clicks nothing. */
	view_busy = 0;
	view_waits = 0;
	shell_prompt_about(&prompt, &render, shell_clock());
	feed(SHELL_TOUCH_DOWN, 8, ok_x(), ok_y());
	feed(SHELL_TOUCH_CANCEL, -1, 0.0f, 0.0f);
	check(prompt.shown, "a cancel does not press OK");
	feed(SHELL_TOUCH_DOWN, 9, ok_x(), ok_y());
	feed(SHELL_TOUCH_UP, 9, 0.0f, 0.0f);
	check(!prompt.shown, "the next finger presses OK after a cancel");
}

/* The mouse's primary button released over the card's main button, with no press of its own: it clicks a press left behind. */
static void
mouse_release_ok(void)
{
	struct shell_event event;

	memset(&event, 0, sizeof(event));
	event.type = SHELL_EVENT_BUTTON;
	event.button = SHELL_BUTTON_LEFT;
	event.pressed = 0;
	event.x = (int)ok_x();
	event.y = (int)ok_y();
	(void)shell_prompt_input(&prompt, NULL, &render, &event, shell_clock());
}

/* A finger that slides while it presses the card. */
static void
test_slides(void)
{
	unsigned kinds[32];
	float beside_x;
	float beside_y;

	/* A place on the card with no button, at its top left. */
	shell_prompt_about(&prompt, &render, shell_clock());
	beside_x = (float)(prompt.x + 4);
	beside_y = (float)(prompt.y + 4);

	/* Slid off the button onto the card and lifted there: no click, and no press left behind. */
	feed(SHELL_TOUCH_DOWN, 1, ok_x(), ok_y());
	feed(SHELL_TOUCH_MOTION, 1, beside_x, beside_y);
	feed(SHELL_TOUCH_UP, 1, 0.0f, 0.0f);
	check(prompt.shown, "lifted beside the button: no click");
	mouse_release_ok();
	check(prompt.shown, "lifted beside the button: no press left");

	/* Slid out of the card and lifted there: the same. */
	feed(SHELL_TOUCH_DOWN, 1, ok_x(), ok_y());
	feed(SHELL_TOUCH_MOTION, 1, TEST_OUTSIDE_X, TEST_OUTSIDE_Y);
	feed(SHELL_TOUCH_UP, 1, 0.0f, 0.0f);
	check(prompt.shown, "lifted outside the card: no click");
	mouse_release_ok();
	check(prompt.shown, "lifted outside the card: no press left");

	/* Another finger's move does not move the pressing one. */
	feed(SHELL_TOUCH_DOWN, 1, ok_x(), ok_y());
	feed(SHELL_TOUCH_DOWN, 2, TEST_OUTSIDE_X, TEST_OUTSIDE_Y);
	feed(SHELL_TOUCH_MOTION, 2, beside_x, beside_y);
	feed(SHELL_TOUCH_UP, 2, 0.0f, 0.0f);
	check(prompt.shown, "the other finger clicks nothing");
	feed(SHELL_TOUCH_UP, 1, 0.0f, 0.0f);
	check(!prompt.shown, "the pressing finger still clicks");

	/* Slid off and back, then lifted on the button: a click. */
	shell_prompt_about(&prompt, &render, shell_clock());
	feed(SHELL_TOUCH_DOWN, 1, ok_x(), ok_y());
	feed(SHELL_TOUCH_MOTION, 1, TEST_OUTSIDE_X, TEST_OUTSIDE_Y);
	feed(SHELL_TOUCH_MOTION, 1, ok_x(), ok_y());
	feed(SHELL_TOUCH_UP, 1, 0.0f, 0.0f);
	check(!prompt.shown, "slid back to the button: a click");

	/* A cancel on the button: no click, and no press left behind. */
	shell_prompt_about(&prompt, &render, shell_clock());
	feed(SHELL_TOUCH_DOWN, 1, ok_x(), ok_y());
	feed(SHELL_TOUCH_CANCEL, -1, 0.0f, 0.0f);
	check(prompt.shown, "a cancel clicks nothing");
	mouse_release_ok();
	check(prompt.shown, "a cancel leaves no press");
	check(page_events(kinds, 32U) == 0U, "no slide reaches the page");
}

/* Runs the tests. */
int
main(
	int argc,
	char **argv)
{
	if (argc != 2) {
		printf("FAIL (usage)\n");
		return 1;
	}
	now_us = kl_clock_us();
	reset(argv[1]);
	test_states();
	reset(argv[1]);
	test_fingers();
	reset(argv[1]);
	test_slides();
	shell_prompt_close(&prompt);
	shell_touch_close(&touch);
	if (failures != 0) {
		printf("FAIL (%d checks)\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}
