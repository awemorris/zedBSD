/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The browser shell's cards (prompt.c: the About card, the question about a
 * page that does not respond and the question whether a page may read the
 * clipboard) with the real libkeiland widgets and gestures: how the cards
 * give way to each other, what answers the clipboard's one, and what fingers
 * do while a card shows.  The fingers' round is the shell's own: the card
 * takes over the fingers the page has, then each input goes to the card or
 * to the page's scroller (touch.c).
 *
 *   browser-card-host-test FONT
 */

#include "shell/internal.h"

#include <errno.h>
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
static int card_given;
static int card_late;
static uint64_t card_us;
static const char *view_url = "https://example.invalid/";
static int asked_count;
static int asked_error;
static int asked_again;
static int asked_again_error;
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
static void asked(void *context, int error);
static int ask_clipboard(void);
static void click(const struct kl_rect *button);
static void key(uint32_t code);
static void test_clipboard(void);
static void test_clipboard_narrow(void);
static void test_low(void);
static void check_buttons(const char *what);
static int title_drawn(void);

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

/* The resubmit card's answer (its checks are browser-shell-resubmit-host-test's). */
int
browser_view_resubmit_answer(
	struct browser_view *view,
	uint64_t id,
	int again)
{
	(void)view;
	(void)id;
	(void)again;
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
	return view_url;
}

/* The card's copy to the drawing thread: counted.  A card after none is in the window at once, unless the test keeps its frame back. */
void
shell_render_overlay(
	struct shell_render *target,
	const uint32_t *pixels,
	uint32_t width,
	uint32_t height,
	int top)
{
	(void)target;
	(void)width;
	(void)height;
	(void)top;
	overlays++;
	if (pixels != NULL && !card_given)
		card_us = card_late ? 0U : now_us;
	card_given = pixels != NULL;
}

/* When the first frame with the card was shown. */
uint64_t
shell_render_card_us(
	struct shell_render *target)
{
	(void)target;
	return card_us;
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
	check(prompt.shown && prompt.kind == SHELL_PROMPT_ABOUT, "About shows");
	check(strcmp(prompt.wait_label, "OK") == 0, "About's button is OK");

	/* A page stops responding: the question takes its place, with its own words. */
	now_us += 1000000U;
	ask();
	check(prompt.shown && prompt.kind != SHELL_PROMPT_ABOUT, "the question takes About's place");
	check(strcmp(prompt.wait_label, "Wait") == 0, "the question's main button is Wait");
	check(prompt.title[0] != '\0' && strcmp(prompt.title, "Browser") != 0 && strcmp(prompt.title, "Mikuscape") != 0,
	    "the question's title");

	/* About does not open over the question. */
	shell_prompt_about(&prompt, &render, shell_clock());
	check(prompt.shown && prompt.kind != SHELL_PROMPT_ABOUT, "About does not replace the question");

	/* The task ends while the question shows: it goes. */
	view_busy = 0;
	(void)shell_prompt_round(&prompt, NULL, &render, shell_clock());
	check(!prompt.shown, "the question goes with its task");

	/* Asked again and answered with Enter (Wait), no script stopped. */
	now_us += 1000000U;
	ask();
	check(prompt.shown && prompt.kind != SHELL_PROMPT_ABOUT, "the question again");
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
	check(prompt.shown && prompt.kind == SHELL_PROMPT_ABOUT, "About shows again");
	check(strcmp(prompt.wait_label, "OK") == 0, "its button is OK again");
	event.key = KL_KEY_ESC;
	(void)shell_prompt_input(&prompt, NULL, &render, &event, shell_clock());
	check(!prompt.shown && prompt.kind != SHELL_PROMPT_ABOUT, "Esc closes About");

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
	check(prompt.shown && prompt.kind != SHELL_PROMPT_ABOUT, "the question replaces About under the button");
	mouse_release_ok();
	check(prompt.shown && prompt.kind != SHELL_PROMPT_ABOUT, "the press on About does not answer the question");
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
	check(prompt.shown && prompt.kind != SHELL_PROMPT_ABOUT, "the question replaces About under the finger");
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

/* Records the clipboard card's answer, and asks again from inside it when the test says so. */
static void
asked(
	void *context,
	int error)
{
	(void)context;
	asked_count++;
	asked_error = error;
	if (asked_again) {
		asked_again = 0;
		asked_again_error = shell_prompt_clipboard(&prompt, NULL, &render, asked, NULL, shell_clock());
	}
}

/* Asks the clipboard's question, with no answer taken yet. */
static int
ask_clipboard(void)
{
	asked_count = 0;
	asked_error = -1;
	return shell_prompt_clipboard(&prompt, NULL, &render, asked, NULL, shell_clock());
}

/* The mouse's primary button pressed and let go over a button of the card. */
static void
click(
	const struct kl_rect *button)
{
	struct shell_event event;

	memset(&event, 0, sizeof(event));
	event.type = SHELL_EVENT_BUTTON;
	event.button = SHELL_BUTTON_LEFT;
	event.x = prompt.x + button->x + button->width / 2;
	event.y = prompt.y + button->y + button->height / 2;
	event.pressed = 1;
	(void)shell_prompt_input(&prompt, NULL, &render, &event, shell_clock());
	now_us += 10000U;
	event.pressed = 0;
	(void)shell_prompt_input(&prompt, NULL, &render, &event, shell_clock());
}

/* A key pressed. */
static void
key(
	uint32_t code)
{
	struct shell_event event;

	memset(&event, 0, sizeof(event));
	event.type = SHELL_EVENT_KEY;
	event.key = code;
	event.pressed = 1;
	(void)shell_prompt_input(&prompt, NULL, &render, &event, shell_clock());
}

/* The card that asks whether a page may read the clipboard: its words, its answers and how it gives way. */
static void
test_clipboard(void)
{
	static char long_url[320];
	int error;
	size_t index;

	/* The host names it (not the title), with Allow and Block. */
	error = ask_clipboard();
	check(error == 0 && prompt.shown && prompt.kind == SHELL_PROMPT_CLIPBOARD, "the clipboard card shows");
	check(strstr(prompt.title, "example.invalid") != NULL && strstr(prompt.title, "A page") == NULL, "it names the host");
	check(strcmp(prompt.wait_label, "Allow") == 0 && strcmp(prompt.stop_label, "Block") == 0, "Allow and Block");
	check(prompt.title_lines >= 1, "its title has lines");

	/* A press too soon after it came is not taken, and neither is Enter. */
	click(&prompt.wait);
	check(prompt.shown && asked_count == 0, "a press just after it came is not taken");
	key(KL_KEY_ENTER);
	check(prompt.shown && asked_count == 0, "Enter chooses nothing");

	/* Later a press on Allow allows, once. */
	now_us += 600000U;
	click(&prompt.wait);
	check(!prompt.shown && asked_count == 1 && asked_error == 0, "Allow answers 0");

	/* A page whose frame takes a second: the half second starts with the card's first frame. */
	card_late = 1;
	(void)ask_clipboard();
	card_late = 0;
	now_us += 1000000U;
	click(&prompt.wait);
	check(prompt.shown && asked_count == 0, "a press on a card not in the window yet is not taken");
	card_us = now_us;
	now_us += 400000U;
	click(&prompt.wait);
	check(prompt.shown && asked_count == 0, "nor one just after it is");
	now_us += 200000U;
	click(&prompt.wait);
	check(!prompt.shown && asked_count == 1 && asked_error == 0, "and one half a second later is");

	/* Block refuses. */
	(void)ask_clipboard();
	now_us += 600000U;
	click(&prompt.stop);
	check(!prompt.shown && asked_count == 1 && asked_error == EACCES, "Block answers EACCES");

	/* Esc closes it with no answer. */
	(void)ask_clipboard();
	key(KL_KEY_ESC);
	check(!prompt.shown && asked_count == 1 && asked_error == ECANCELED, "Esc answers ECANCELED");

	/* Dismissed, and the tab's switch: the same, once. */
	(void)ask_clipboard();
	shell_prompt_dismiss(&prompt, &render);
	shell_prompt_dismiss(&prompt, &render);
	check(!prompt.shown && asked_count == 1 && asked_error == EPERM, "a dismissed card answers once");
	(void)ask_clipboard();
	shell_prompt_switch(&prompt, &render);
	check(!prompt.shown && asked_count == 1 && asked_error == EPERM, "another tab takes it away, which is not closing it");

	/* A read asked from the answer: refused when the card gives way, asked when the person answered. */
	(void)ask_clipboard();
	asked_again = 1;
	shell_prompt_switch(&prompt, &render);
	check(!prompt.shown && asked_again_error == EPERM, "nothing is asked while the tab leaves");
	(void)ask_clipboard();
	asked_again = 1;
	key(KL_KEY_ESC);
	check(prompt.shown && asked_error == ECANCELED && asked_again_error == 0, "a closed card's answer may ask");
	key(KL_KEY_ESC);

	/* About gives its place; a second question and About do not take its. */
	shell_prompt_about(&prompt, &render, shell_clock());
	error = ask_clipboard();
	check(error == 0 && prompt.kind == SHELL_PROMPT_CLIPBOARD, "it takes About's place");
	error = shell_prompt_clipboard(&prompt, NULL, &render, asked, NULL, shell_clock());
	check(error == EPERM && asked_count == 0, "one question at a time");
	shell_prompt_about(&prompt, &render, shell_clock());
	check(prompt.kind == SHELL_PROMPT_CLIPBOARD, "About does not replace it");

	/* A page that does not respond takes its place, and it is not asked while that shows. */
	now_us += 1000000U;
	ask();
	check(prompt.shown && prompt.kind == SHELL_PROMPT_PAGE, "the question about the page replaces it");
	check(asked_count == 1 && asked_error == EPERM, "and the person closed nothing");
	error = ask_clipboard();
	check(error == EPERM && asked_count == 0, "nothing asked over the question");
	shell_prompt_dismiss(&prompt, &render);
	check(prompt.shown, "dismiss leaves the question");
	view_busy = 0;
	view_waits = 0;
	(void)shell_prompt_round(&prompt, NULL, &render, shell_clock());
	check(!prompt.shown, "the question goes");

	/* A user's name in the location is not the host; a long host keeps its end. */
	view_url = "https://good.example@evil.invalid:8443/path";
	(void)ask_clipboard();
	check(strcmp(prompt.name, "evil.invalid:8443") == 0, "the host without the user's name");
	shell_prompt_dismiss(&prompt, &render);
	(void)snprintf(long_url, sizeof(long_url), "https://");
	for (index = 0U; index < 20U; index++)
		(void)snprintf(long_url + strlen(long_url), sizeof(long_url) - strlen(long_url), "sub%02u.", (unsigned)index);
	(void)snprintf(long_url + strlen(long_url), sizeof(long_url) - strlen(long_url), "evil.invalid/");
	view_url = long_url;
	(void)ask_clipboard();
	check(strlen(prompt.name) <= 96U && strstr(prompt.name, "evil.invalid") != NULL, "a long host keeps its end");
	check(strncmp(prompt.name, "\xe2\x80\xa6", 3) == 0 && prompt.title_lines >= 2, "with an ellipsis, on several lines");
	shell_prompt_dismiss(&prompt, &render);

	/* A location without a host. */
	view_url = "about:blank";
	(void)ask_clipboard();
	check(prompt.name[0] == '\0' && strstr(prompt.title, "this page") != NULL, "this page without a host");
	shell_prompt_dismiss(&prompt, &render);
	view_url = "https://example.invalid/";
}

/* Whether the card's lines draw the whole of its title (17 px, bold, within the card's padding, as it draws it). */
static int
title_drawn(void)
{
	size_t done;
	size_t length;
	int line;

	done = 0U;
	for (line = 0; line < prompt.title_lines; line++) {
		length = kl_text_break(&prompt.text, prompt.title + done, 17U, 1, prompt.width - 40);
		if (length == 0U)
			break;
		done += length;
		while (prompt.title[done] == ' ')
			done++;
	}
	return prompt.title[done] == '\0';
}

/* In the narrowest window, in every language, the title is drawn whole and keeps the end of the host, which says whose it is. */
static void
test_clipboard_narrow(void)
{
	static const char *const languages[] = { "en", "ja", "de", "fr", "es", "zh" };
	static const char *const urls[] = {
		"https://accounts.google.com-signin-v2-session-check.evil.invalid/",
		"https://accounts.google.com.mmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmm.evil.invalid/",
		"https://example.invalid/"
	};
	size_t language;
	size_t url;
	size_t length;
	int error;

	shell_prompt_resize(&prompt, &render, 200U, TEST_HEIGHT, KL_SCALE_BASE, shell_clock());
	for (language = 0U; language < sizeof(languages) / sizeof(languages[0]); language++) {
		kl_tr_close();
		if (language != 0U) {
			error = kl_tr_open_directory("userland/desktop/locale", "browser", languages[language]);
			check(error == 0, "the catalog is read");
		}
		for (url = 0U; url < sizeof(urls) / sizeof(urls[0]); url++) {
			view_url = urls[url];
			(void)ask_clipboard();
			length = strlen(prompt.title);
			printf("card %s width=%d lines=%d title=%s\n", languages[language], prompt.width, prompt.title_lines, prompt.title);
			check(prompt.shown && prompt.title_lines <= 4 && title_drawn(), "a narrow card draws its whole title");
			check(length > 8U && strcmp(prompt.title + length - 8U, ".invalid") != 0, "a narrow card still asks its question");
			check(length != 0U && strstr(prompt.title, ".invalid") != NULL, "a narrow card keeps the end of the host");
			if (url != 2U)
				check(strstr(prompt.title, "evil.invalid") != NULL, "a narrow card keeps whose the host is");
			shell_prompt_dismiss(&prompt, &render);
		}
	}
	kl_tr_close();
	view_url = "https://example.invalid/";
	shell_prompt_resize(&prompt, &render, TEST_WIDTH, TEST_HEIGHT, KL_SCALE_BASE, shell_clock());
}

/* Checks that the card and its buttons are in the window, and that its title and its explanation do not reach into the buttons. */
static void
check_buttons(
	const char *what)
{
	struct kl_text_line title;
	int bottom;
	int inside;

	inside = prompt.x >= 0 && prompt.y >= 0 && prompt.x + prompt.pixel_width <= (int)prompt.window_width &&
	    prompt.y + prompt.pixel_height <= (int)prompt.window_height;
	check(inside, what);
	inside = prompt.wait.x >= 0 && prompt.wait.x + prompt.wait.width <= prompt.width && prompt.wait.y + prompt.wait.height <= prompt.height;
	if (prompt.kind != SHELL_PROMPT_ABOUT && (prompt.stop.x < 0 || prompt.stop.x + prompt.stop.width > prompt.wait.x))
		inside = 0;
	check(inside, what);
	kl_text_metrics(&prompt.text, 17U, &title);
	bottom = prompt.pad + prompt.title_lines * title.height;
	if (prompt.lines > 0)
		bottom += prompt.gap + prompt.lines * 20;
	check(bottom <= prompt.wait.y, what);
}

/* Every card in windows as low and narrow as a popup may be, in every language: the buttons are in them, and a press on one is taken. */
static void
test_low(void)
{
	static const char *const languages[] = { "en", "ja", "de", "fr", "es", "zh" };
	static const char *const urls[] = {
		"https://accounts.google.com-signin-v2-session-check.evil.invalid/",
		"https://example.invalid/"
	};
	static const uint32_t sizes[][2] = { { 200U, 150U }, { 200U, 100U }, { 240U, 180U }, { 400U, 150U }, { 800U, 90U }, { 300U, 225U } };
	size_t language;
	size_t size;
	size_t url;
	int error;

	for (language = 0U; language < sizeof(languages) / sizeof(languages[0]); language++) {
		kl_tr_close();
		if (language != 0U) {
			error = kl_tr_open_directory("userland/desktop/locale", "browser", languages[language]);
			check(error == 0, "the catalog is read");
		}
		for (size = 0U; size < sizeof(sizes) / sizeof(sizes[0]); size++) {
			shell_prompt_resize(&prompt, &render, sizes[size][0], sizes[size][1], KL_SCALE_BASE, shell_clock());
			for (url = 0U; url < sizeof(urls) / sizeof(urls[0]); url++) {
				view_url = urls[url];
				(void)ask_clipboard();
				printf("low %s %ux%u card=%dx%d lines=%d+%d title=%s\n", languages[language], (unsigned)sizes[size][0],
				    (unsigned)sizes[size][1], prompt.width, prompt.height, prompt.title_lines, prompt.lines, prompt.title);
				check_buttons("the clipboard card in a low window");
				check(strstr(prompt.title, ".invalid") != NULL && title_drawn(), "a low card names the host");
				now_us += 600000U;
				click(&prompt.stop);
				check(!prompt.shown && asked_error == EACCES, "Block in a low window");
			}

			/* The question about the page, and About. */
			now_us += 1000000U;
			ask();
			check(prompt.shown && prompt.kind == SHELL_PROMPT_PAGE, "the question in a low window");
			check_buttons("the question's card in a low window");
			view_busy = 0;
			view_waits = 0;
			(void)shell_prompt_round(&prompt, NULL, &render, shell_clock());
			shell_prompt_about(&prompt, &render, shell_clock());
			check_buttons("the About card in a low window");
			click(&prompt.wait);
			check(!prompt.shown, "OK in a low window");
		}
	}
	kl_tr_close();
	view_url = "https://example.invalid/";

	/* A twice as dense screen has the same room; a window that grows gives the explanation back. */
	shell_prompt_resize(&prompt, &render, 400U, 300U, KL_SCALE_BASE * 2U, shell_clock());
	(void)ask_clipboard();
	check_buttons("a low window of a dense screen");
	check(prompt.lines == 0, "a low card has no explanation");
	shell_prompt_resize(&prompt, &render, TEST_WIDTH, TEST_HEIGHT, KL_SCALE_BASE, shell_clock());
	check(prompt.lines > 0 && prompt.pad == 20 && prompt.gap == 10, "a high window has the whole card");
	check_buttons("the card in a high window");
	shell_prompt_dismiss(&prompt, &render);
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
	reset(argv[1]);
	test_clipboard();
	reset(argv[1]);
	test_clipboard_narrow();
	reset(argv[1]);
	test_low();
	shell_prompt_close(&prompt);
	shell_touch_close(&touch);
	if (failures != 0) {
		printf("FAIL (%d checks)\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}
