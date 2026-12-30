/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of who has the browser's fingers (userland/desktop/
 * browser/shell/touch.c, with libkeiland's scroller, gesture and motion
 * unchanged): the page, which is told of each finger as a touch pointer,
 * or the scroller.  A page with no touch-action leaves a drag to the
 * scroller at once (the page is told its fingers are taken away); an answer
 * that the touch-action allows no scroll in the direction of the drag
 * leaves the fingers to the page; an answer that has not come waits, a
 * while, and then the scroller scrolls with no jump.  A tap comes after
 * the lift, a long press is a tap of the secondary button, and a catch of a
 * glide taps nothing.
 *
 * cc -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *    -Iapps/keiland/include -Iuserland/desktop/browser \
 *    tests/browser-touch-owner-host-test.c \
 *    userland/desktop/browser/shell/touch.c \
 *    userland/desktop/libkeiland/scroll.c \
 *    userland/desktop/libkeiland/scroll-pad.c \
 *    userland/desktop/libkeiland/gesture.c \
 *    userland/desktop/libkeiland/motion.c -lm -o <out> && <out>
 */

#include "shell/touch.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LOG_MAX		512U
#define ROUND_US	16000ULL
#define DOCUMENT	5000.0
#define VIEW		800.0

static uint64_t now_us = 1000000;
static int failures;

uint64_t
kl_clock_us(void)
{
	return now_us;
}

#define CHECK(condition, ...) \
	do { \
		if (!(condition)) { \
			fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
			fprintf(stderr, __VA_ARGS__); \
			fprintf(stderr, "\n"); \
			failures++; \
		} \
	} while (0)

/* One run: the touch, the page's scroll as the touch placed it, the events the page got, and what the touch printed. */
struct env {
	struct shell_touch touch;
	double scroll;
	double overscroll;
	struct shell_touch_page log[LOG_MAX];
	unsigned log_count;

	/* Whether the page has a touch-action, and its answer for every finger (-1: none yet; else the actions, given once now_us reaches answer_at). */
	int uses;
	int answer;
	uint64_t answer_at;

	/* The gesture the view was asked which scroller it moves (0: none), answered at the next round: the page's scroll. */
	uint32_t asked;

	/* The touch's printed lines. */
	char *text;
	size_t text_size;
	FILE *saved;
};

static void
env_open(struct env *env, int uses, int answer)
{
	memset(env, 0, sizeof(*env));
	CHECK(shell_touch_open(&env->touch) == 0, "open");
	env->uses = uses;
	env->answer = answer;
	env->answer_at = 0;
	now_us += 1000000;
	fflush(stdout);
	env->saved = stdout;
	stdout = open_memstream(&env->text, &env->text_size);
}

static void
env_close(struct env *env)
{
	fflush(stdout);
	fclose(stdout);
	stdout = env->saved;
	free(env->text);
	shell_touch_close(&env->touch);
}

/* Whether the touch printed the text. */
static int
printed(struct env *env, const char *text)
{
	fflush(stdout);
	return env->text != NULL && strstr(env->text, text) != NULL;
}

/* The page answers the fingers it was told of, when its answer is due. */
static void
poll(struct env *env)
{
	uint32_t contacts[SHELL_TOUCH_FINGERS];
	unsigned count;
	unsigned index;

	shell_touch_page_uses(&env->touch, env->uses);
	if (env->asked != 0U && shell_touch_asking(&env->touch) == env->asked)
		shell_touch_target(&env->touch, env->asked, SHELL_TOUCH_ANSWER_PAGE, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0);
	env->asked = 0U;
	if (env->answer < 0 || now_us < env->answer_at)
		return;
	count = shell_touch_unanswered(&env->touch, contacts, SHELL_TOUCH_FINGERS);
	for (index = 0; index < count; index++)
		shell_touch_answer(&env->touch, contacts[index], (unsigned)env->answer);
}

/* Takes the events the touch made for the page. */
static void
drain(struct env *env)
{
	struct shell_touch_page event;

	while (shell_touch_take_page(&env->touch, &event)) {
		if (env->log_count < LOG_MAX)
			env->log[env->log_count++] = event;
	}
}

/* One round of the main loop: the page's answers, the time, the scroll placed, the events for the page. */
static void
round_once(struct env *env)
{
	struct shell_touch_question question;
	double scroll;
	double overscroll;

	shell_touch_layout(&env->touch, 1, env->scroll, DOCUMENT, VIEW, 0);
	poll(env);
	(void)shell_touch_tick(&env->touch, now_us);
	if (shell_touch_scroll(&env->touch, &scroll, &overscroll)) {
		env->scroll = scroll;
		env->overscroll = overscroll;
	}
	if (shell_touch_question(&env->touch, &question))
		env->asked = question.gesture;
	drain(env);
	now_us += ROUND_US;
}

/* A finger's input at the time now. */
static void
feed(struct env *env, unsigned type, int id, float x, float y)
{
	struct shell_touch_event event;

	shell_touch_layout(&env->touch, 1, env->scroll, DOCUMENT, VIEW, 0);
	poll(env);
	memset(&event, 0, sizeof(event));
	event.type = type;
	event.id = id;
	event.x = x;
	event.y = y;
	event.time = (uint32_t)(now_us / 1000U);
	event.arrival = now_us;
	if (type == SHELL_TOUCH_CANCEL) {
		event.id = -1;
		event.time = 0;
	}
	shell_touch_event(&env->touch, &event);
}

/* The rounds of a time. */
static void
rounds(struct env *env, int count)
{
	int index;

	for (index = 0; index < count; index++)
		round_once(env);
}

/* A finger down and the round after. */
static void
down(struct env *env, int id, float x, float y)
{
	feed(env, SHELL_TOUCH_DOWN, id, x, y);
	round_once(env);
}

/* A finger lifted and the round after. */
static void
up(struct env *env, int id)
{
	feed(env, SHELL_TOUCH_UP, id, 0.0f, 0.0f);
	round_once(env);
}

/* A finger moves by (dx, dy) each round, for some rounds (its place kept in *x, *y). */
static void
drag(struct env *env, int id, float *x, float *y, float dx, float dy, int count)
{
	int index;

	for (index = 0; index < count; index++) {
		*x += dx;
		*y += dy;
		feed(env, SHELL_TOUCH_MOTION, id, *x, *y);
		round_once(env);
	}
}

/* How many events of a kind the page got, and the place of the first one (log_count when there is none). */
static unsigned
count_kind(const struct env *env, unsigned kind)
{
	unsigned count;
	unsigned index;

	count = 0;
	for (index = 0; index < env->log_count; index++) {
		if (env->log[index].kind == kind)
			count++;
	}
	return count;
}

static unsigned
first_kind(const struct env *env, unsigned kind)
{
	unsigned index;

	for (index = 0; index < env->log_count; index++) {
		if (env->log[index].kind == kind)
			return index;
	}
	return env->log_count;
}

/* No touch-action in the page: the scroller scrolls at once and the page is told of the fingers' loss. */
static void
test_fast_path(void)
{
	struct env env;
	unsigned after;
	double scrolled;
	float x;
	float y;

	env_open(&env, 0, -1);
	x = 100.0f;
	y = 400.0f;
	down(&env, 7, x, y);
	CHECK(env.touch.owner == SHELL_TOUCH_OWNER_UNDECIDED, "owner %d after the finger went down", env.touch.owner);
	drag(&env, 7, &x, &y, 0.0f, -4.0f, 6);

	/* The page had the finger down, then lost it; the scroller took the drag. */
	CHECK(env.touch.owner == SHELL_TOUCH_OWNER_SCROLL, "owner %d, not the scroller's", env.touch.owner);
	CHECK(env.log_count >= 2U && env.log[0].kind == SHELL_TOUCH_PAGE_DOWN, "the page's first event is not the finger's down");
	CHECK(count_kind(&env, SHELL_TOUCH_PAGE_CANCEL) == 1U, "%u cancels", count_kind(&env, SHELL_TOUCH_PAGE_CANCEL));
	CHECK(env.log[env.log_count - 1U].kind == SHELL_TOUCH_PAGE_CANCEL, "the cancel is not the last");
	CHECK(env.log[0].contact != 0U && env.log[env.log_count - 1U].contact == env.log[0].contact, "the cancel is of another contact");
	CHECK(printed(&env, "ZBROWSER TOUCH owner=scroll"), "the owner line is missing");
	CHECK(printed(&env, "ZBROWSER TOUCH page-cancel contact="), "the page-cancel line is missing");

	/* The drag scrolls and the page hears nothing more of it. */
	drag(&env, 7, &x, &y, 0.0f, -4.0f, 10);
	scrolled = env.scroll;
	CHECK(scrolled > 20.0, "the drag scrolled %.1f", scrolled);
	after = env.log_count;
	drag(&env, 7, &x, &y, 0.0f, -12.0f, 5);
	up(&env, 7);
	CHECK(env.log_count == after, "the page got %u events after the cancel", env.log_count - after);
	CHECK(count_kind(&env, SHELL_TOUCH_PAGE_UP) == 0U, "the page got an up");
	CHECK(printed(&env, "KINETIC fling source=touch"), "no fling");
	rounds(&env, 10);
	CHECK(env.scroll > scrolled, "no glide");
	CHECK(env.touch.owner == SHELL_TOUCH_OWNER_NONE, "owner %d after the lift", env.touch.owner);
	env_close(&env);
}

/* An answer of none leaves the fingers to the page: the scroller does nothing. */
static void
test_page_keeps(void)
{
	struct env env;
	float x;
	float y;

	env_open(&env, 1, 0);
	x = 100.0f;
	y = 400.0f;
	down(&env, 3, x, y);
	drag(&env, 3, &x, &y, 0.0f, -4.0f, 12);
	CHECK(env.touch.owner == SHELL_TOUCH_OWNER_PAGE, "owner %d, not the page's", env.touch.owner);
	CHECK(printed(&env, "ZBROWSER TOUCH owner=page"), "the owner line is missing");
	CHECK(env.scroll < 0.5 && env.scroll > -0.5, "the page scrolled %.1f", env.scroll);
	CHECK(count_kind(&env, SHELL_TOUCH_PAGE_CANCEL) == 0U, "the page got a cancel");
	CHECK(count_kind(&env, SHELL_TOUCH_PAGE_MOVE) >= 1U, "the page got no move");

	/* The last move reaches the page, and so does the lift; nothing glides. */
	up(&env, 3);
	CHECK(env.log[env.log_count - 1U].kind == SHELL_TOUCH_PAGE_UP, "the page's last event is not the lift");
	CHECK(first_kind(&env, SHELL_TOUCH_PAGE_UP) > first_kind(&env, SHELL_TOUCH_PAGE_MOVE), "the lift is before a move");
	CHECK(!printed(&env, "KINETIC fling"), "a fling");
	rounds(&env, 20);
	CHECK(env.scroll < 0.5 && env.scroll > -0.5, "the page glided to %.1f", env.scroll);
	CHECK(env.touch.owner == SHELL_TOUCH_OWNER_NONE, "owner %d after the lift", env.touch.owner);
	CHECK(!env.touch.moving, "the scroller still owns the scroll");
	CHECK(printed(&env, "ZBROWSER TOUCH rest"), "the scroll did not rest");
	env_close(&env);
}

/* A touch-action of pan-y: the vertical drag is the scroller's, the horizontal one the page's. */
static void
test_direction(void)
{
	struct env env;
	float x;
	float y;

	/* Up (the page scrolls down, which the answer allows). */
	env_open(&env, 1, SHELL_TOUCH_PAN_UP | SHELL_TOUCH_PAN_DOWN);
	x = 300.0f;
	y = 400.0f;
	down(&env, 0, x, y);
	drag(&env, 0, &x, &y, 0.0f, -4.0f, 8);
	CHECK(env.touch.owner == SHELL_TOUCH_OWNER_SCROLL, "pan-y, vertical: owner %d", env.touch.owner);
	CHECK(env.scroll > 0.0, "pan-y, vertical: no scroll");
	CHECK(count_kind(&env, SHELL_TOUCH_PAGE_CANCEL) == 1U, "pan-y, vertical: no cancel");
	up(&env, 0);
	rounds(&env, 5);
	env_close(&env);

	/* Sideways: the answer has no pan-left or pan-right. */
	env_open(&env, 1, SHELL_TOUCH_PAN_UP | SHELL_TOUCH_PAN_DOWN);
	x = 300.0f;
	y = 400.0f;
	down(&env, 0, x, y);
	drag(&env, 0, &x, &y, -4.0f, 0.0f, 8);
	CHECK(env.touch.owner == SHELL_TOUCH_OWNER_PAGE, "pan-y, horizontal: owner %d", env.touch.owner);
	CHECK(env.scroll < 0.5, "pan-y, horizontal: scrolled %.1f", env.scroll);
	up(&env, 0);
	env_close(&env);

	/* Only the scroll down is allowed: the finger up is the scroller's, the finger down the page's. */
	env_open(&env, 1, SHELL_TOUCH_PAN_DOWN);
	x = 300.0f;
	y = 400.0f;
	down(&env, 0, x, y);
	drag(&env, 0, &x, &y, 0.0f, 4.0f, 8);
	CHECK(env.touch.owner == SHELL_TOUCH_OWNER_PAGE, "pan-down, finger down: owner %d", env.touch.owner);
	up(&env, 0);
	env_close(&env);

	env_open(&env, 1, SHELL_TOUCH_PAN_DOWN);
	x = 300.0f;
	y = 400.0f;
	down(&env, 0, x, y);
	drag(&env, 0, &x, &y, 0.0f, -4.0f, 8);
	CHECK(env.touch.owner == SHELL_TOUCH_OWNER_SCROLL, "pan-down, finger up: owner %d", env.touch.owner);
	up(&env, 0);
	env_close(&env);
}

/* An answer that has not come: the drag waits (no scroll), then the scroller has it with no jump; an answer in time decides. */
static void
test_waiting(void)
{
	struct env env;
	float x;
	float y;
	int round;
	double at_decision;

	/* No answer ever: waits 150 ms from the finger's down, then scrolls. */
	env_open(&env, 1, -1);
	x = 100.0f;
	y = 400.0f;
	down(&env, 0, x, y);
	drag(&env, 0, &x, &y, 0.0f, -4.0f, 4);
	CHECK(env.touch.owner == SHELL_TOUCH_OWNER_WAITING, "owner %d, not waiting", env.touch.owner);
	CHECK(env.scroll < 0.5, "scrolled %.1f while it waited", env.scroll);
	at_decision = -1.0;
	for (round = 0; round < 20 && env.touch.owner == SHELL_TOUCH_OWNER_WAITING; round++)
		drag(&env, 0, &x, &y, 0.0f, -4.0f, 1);
	CHECK(env.touch.owner == SHELL_TOUCH_OWNER_SCROLL, "owner %d after the wait", env.touch.owner);
	at_decision = env.scroll;
	CHECK(at_decision < 5.0, "the content jumped %.1f when the wait ended", at_decision);
	CHECK(printed(&env, "ZBROWSER TOUCH owner=scroll"), "the owner line is missing");
	CHECK(!printed(&env, "waited=0\n"), "the wait is not told");
	CHECK(count_kind(&env, SHELL_TOUCH_PAGE_CANCEL) == 1U, "no cancel after the wait");
	drag(&env, 0, &x, &y, 0.0f, -4.0f, 10);
	CHECK(env.scroll > at_decision + 20.0, "the drag does not go on (%.1f)", env.scroll);
	up(&env, 0);
	env_close(&env);

	/* An answer of none in time: the page has the fingers, the drag never scrolled. */
	env_open(&env, 1, 0);
	env.answer_at = now_us + 8U * ROUND_US;
	x = 100.0f;
	y = 400.0f;
	down(&env, 0, x, y);
	drag(&env, 0, &x, &y, 0.0f, -4.0f, 3);
	CHECK(env.touch.owner == SHELL_TOUCH_OWNER_WAITING, "late none: owner %d, not waiting", env.touch.owner);
	drag(&env, 0, &x, &y, 0.0f, -4.0f, 6);
	CHECK(env.touch.owner == SHELL_TOUCH_OWNER_PAGE, "late none: owner %d, not the page's", env.touch.owner);
	CHECK(env.scroll < 0.5, "late none: scrolled %.1f", env.scroll);
	up(&env, 0);
	env_close(&env);

	/* A finger lifted while it waits and no answer comes: at the guess the drag is carried out (it moves the page as far as the fingers moved, 4 moves of 6 pixels, at least a half of that), and the page was told of the lift. */
	env_open(&env, 1, -1);
	x = 100.0f;
	y = 400.0f;
	down(&env, 0, x, y);
	drag(&env, 0, &x, &y, 0.0f, -6.0f, 4);
	up(&env, 0);
	rounds(&env, 5);
	CHECK(env.touch.owner == SHELL_TOUCH_OWNER_NONE, "lifted while waiting: owner %d", env.touch.owner);
	CHECK(env.scroll > 12.0, "lifted while waiting: scrolled only %.1f", env.scroll);
	CHECK(env.log[env.log_count - 1U].kind == SHELL_TOUCH_PAGE_UP, "lifted while waiting: the page got no lift");
	env_close(&env);
}

/* A tap: after the lift, of the finger's contact; a catch of a glide taps nothing. */
static void
test_tap(void)
{
	struct env env;
	float x;
	float y;
	unsigned index;
	uint32_t contact;

	/* The page has touch-actions: down, up, and the tap after them. */
	env_open(&env, 1, SHELL_TOUCH_ACTIONS_ALL);
	down(&env, 5, 210.0f, 330.0f);
	rounds(&env, 3);
	up(&env, 5);
	rounds(&env, 3);
	CHECK(env.log_count == 3U, "tap: %u events", env.log_count);
	if (env.log_count == 3U) {
		CHECK(env.log[0].kind == SHELL_TOUCH_PAGE_DOWN, "tap: first is not the down");
		CHECK(env.log[1].kind == SHELL_TOUCH_PAGE_UP, "tap: second is not the up");
		CHECK(env.log[2].kind == SHELL_TOUCH_PAGE_TAP, "tap: third is not the tap");
		CHECK(env.log[2].button == SHELL_TOUCH_PRIMARY, "tap: button %d", env.log[2].button);
		CHECK(env.log[2].contact == env.log[0].contact, "tap: contact %u, not %u", (unsigned)env.log[2].contact, (unsigned)env.log[0].contact);
		CHECK(env.log[2].x > 209.0f && env.log[2].x < 211.0f && env.log[2].y > 329.0f && env.log[2].y < 331.0f, "tap: at %.1f, %.1f",
		    (double)env.log[2].x, (double)env.log[2].y);
	}

	/* A second tap is another contact. */
	contact = env.log[0].contact;
	down(&env, 5, 210.0f, 330.0f);
	up(&env, 5);
	rounds(&env, 3);
	index = first_kind(&env, SHELL_TOUCH_PAGE_TAP);
	CHECK(count_kind(&env, SHELL_TOUCH_PAGE_TAP) == 2U, "two taps: %u", count_kind(&env, SHELL_TOUCH_PAGE_TAP));
	CHECK(env.log[3].kind == SHELL_TOUCH_PAGE_DOWN && env.log[3].contact != 0U && env.log[3].contact != contact, "the second finger is not a new contact");
	CHECK(index == 2U, "the first tap is at %u", index);
	env_close(&env);

	/* A catch of a glide: the page hears the finger, the lift, and no tap. */
	env_open(&env, 0, -1);
	x = 100.0f;
	y = 600.0f;
	down(&env, 1, x, y);
	drag(&env, 1, &x, &y, 0.0f, -12.0f, 10);
	up(&env, 1);
	rounds(&env, 3);
	CHECK(env.touch.moving, "no glide to catch");
	env.log_count = 0;
	down(&env, 2, 100.0f, 300.0f);
	CHECK(env.touch.caught, "the glide was not caught");
	up(&env, 2);
	rounds(&env, 3);
	CHECK(count_kind(&env, SHELL_TOUCH_PAGE_DOWN) == 1U && count_kind(&env, SHELL_TOUCH_PAGE_UP) == 1U, "catch: no down and up");
	CHECK(count_kind(&env, SHELL_TOUCH_PAGE_TAP) == 0U, "catch: the page got a tap");
	env_close(&env);
}

/* A long press: after the lift, a tap of the secondary button. */
static void
test_long_press(void)
{
	struct env env;

	env_open(&env, 1, SHELL_TOUCH_ACTIONS_ALL);
	down(&env, 0, 150.0f, 250.0f);
	rounds(&env, 40);
	CHECK(printed(&env, "ZBROWSER TOUCH long-press"), "no long press");
	CHECK(count_kind(&env, SHELL_TOUCH_PAGE_TAP) == 0U, "the tap came before the lift");
	up(&env, 0);
	rounds(&env, 3);
	CHECK(env.log_count == 3U, "long press: %u events", env.log_count);
	if (env.log_count == 3U) {
		CHECK(env.log[1].kind == SHELL_TOUCH_PAGE_UP, "long press: second is not the up");
		CHECK(env.log[2].kind == SHELL_TOUCH_PAGE_TAP && env.log[2].button == SHELL_TOUCH_SECONDARY, "long press: no secondary tap");
		CHECK(env.log[2].contact == env.log[0].contact, "long press: another contact");
	}
	CHECK(printed(&env, "ZBROWSER TOUCH context"), "no context line");
	env_close(&env);
}

/* A cancel from the compositor ends the touch, with the page told. */
static void
test_cancel(void)
{
	struct env env;
	uint32_t first;
	float x;
	float y;

	env_open(&env, 1, 0);
	down(&env, 4, 100.0f, 300.0f);
	rounds(&env, 2);
	feed(&env, SHELL_TOUCH_CANCEL, -1, 0.0f, 0.0f);
	rounds(&env, 2);
	CHECK(env.log_count == 2U && env.log[1].kind == SHELL_TOUCH_PAGE_CANCEL, "cancel: %u events", env.log_count);
	CHECK(env.touch.owner == SHELL_TOUCH_OWNER_NONE, "cancel: owner %d", env.touch.owner);
	CHECK(env.touch.followed == 0U, "cancel: %u fingers", env.touch.followed);
	CHECK(printed(&env, "ZBROWSER TOUCH page-cancel contact="), "cancel: no page-cancel line");
	first = env.log[0].contact;

	/* A new touch is a new contact and is decided afresh. */
	down(&env, 4, 100.0f, 300.0f);
	CHECK(env.touch.owner == SHELL_TOUCH_OWNER_UNDECIDED, "after a cancel: owner %d", env.touch.owner);
	CHECK(env.log[env.log_count - 1U].kind == SHELL_TOUCH_PAGE_DOWN && env.log[env.log_count - 1U].contact > first,
	    "after a cancel: the contact is not new");
	x = 100.0f;
	y = 300.0f;
	drag(&env, 4, &x, &y, 0.0f, -4.0f, 6);
	CHECK(env.touch.owner == SHELL_TOUCH_OWNER_PAGE, "after a cancel: owner %d", env.touch.owner);
	up(&env, 4);
	env_close(&env);

	/* The scroller's touch: the page was told already, a cancel tells it nothing more. */
	env_open(&env, 0, -1);
	x = 100.0f;
	y = 300.0f;
	down(&env, 4, x, y);
	drag(&env, 4, &x, &y, 0.0f, -4.0f, 6);
	CHECK(env.touch.owner == SHELL_TOUCH_OWNER_SCROLL, "scroller's touch: owner %d", env.touch.owner);
	feed(&env, SHELL_TOUCH_CANCEL, -1, 0.0f, 0.0f);
	rounds(&env, 3);
	CHECK(count_kind(&env, SHELL_TOUCH_PAGE_CANCEL) == 1U, "scroller's touch: %u cancels", count_kind(&env, SHELL_TOUCH_PAGE_CANCEL));
	CHECK(env.touch.owner == SHELL_TOUCH_OWNER_NONE, "scroller's touch: owner %d", env.touch.owner);
	env_close(&env);
}

/* Two fingers: the page has both when it has the touch; the scroller's touch does not tell it of a finger that comes later. */
static void
test_two_fingers(void)
{
	struct env env;
	float x0;
	float y0;
	float x1;
	float y1;
	unsigned index;
	int index2;

	env_open(&env, 1, 0);
	x0 = 100.0f;
	y0 = 400.0f;
	x1 = 300.0f;
	y1 = 400.0f;
	down(&env, 0, x0, y0);
	down(&env, 1, x1, y1);
	CHECK(count_kind(&env, SHELL_TOUCH_PAGE_DOWN) == 2U, "two fingers: %u downs", count_kind(&env, SHELL_TOUCH_PAGE_DOWN));
	CHECK(env.log[0].contact != env.log[1].contact, "two fingers: the same contact");
	for (index2 = 0; index2 < 8; index2++) {
		y0 -= 4.0f;
		y1 -= 4.0f;
		feed(&env, SHELL_TOUCH_MOTION, 0, x0, y0);
		feed(&env, SHELL_TOUCH_MOTION, 1, x1, y1);
		round_once(&env);
	}
	CHECK(env.touch.owner == SHELL_TOUCH_OWNER_PAGE, "two fingers: owner %d", env.touch.owner);
	CHECK(env.scroll < 0.5, "two fingers: scrolled %.1f", env.scroll);
	index = env.log_count;
	up(&env, 0);
	up(&env, 1);
	CHECK(env.log_count == index + 2U, "two fingers: %u lifts", env.log_count - index);
	CHECK(env.touch.owner == SHELL_TOUCH_OWNER_NONE, "two fingers: owner %d at the end", env.touch.owner);
	env_close(&env);

	/* The scroller has the touch: the finger that comes later is not the page's. */
	env_open(&env, 0, -1);
	x0 = 100.0f;
	y0 = 400.0f;
	down(&env, 0, x0, y0);
	drag(&env, 0, &x0, &y0, 0.0f, -4.0f, 6);
	CHECK(env.touch.owner == SHELL_TOUCH_OWNER_SCROLL, "later finger: owner %d", env.touch.owner);
	index = env.log_count;
	down(&env, 1, 300.0f, 400.0f);
	CHECK(env.log_count == index, "later finger: the page was told of it");
	up(&env, 1);
	up(&env, 0);
	CHECK(env.log_count == index, "later finger: the page was told of its lift");
	env_close(&env);
}

/* Moves the page did not take yet are one; a lift and a cancel are not dropped by a full queue. */
static void
test_queue(void)
{
	struct env env;
	struct shell_touch_page event;
	int index;
	unsigned count;
	unsigned moves;

	env_open(&env, 1, SHELL_TOUCH_ACTIONS_ALL);
	feed(&env, SHELL_TOUCH_DOWN, 0, 100.0f, 400.0f);
	for (index = 0; index < 200; index++) {
		now_us += 100;
		feed(&env, SHELL_TOUCH_MOTION, 0, 100.0f + (float)(index % 3), 400.0f);
	}
	moves = 0;
	count = 0;
	while (shell_touch_take_page(&env.touch, &event)) {
		count++;
		if (event.kind == SHELL_TOUCH_PAGE_MOVE)
			moves++;
	}
	CHECK(moves <= 1U, "%u moves wait", moves);
	CHECK(count <= 3U, "%u events wait", count);
	feed(&env, SHELL_TOUCH_UP, 0, 0.0f, 0.0f);
	CHECK(shell_touch_take_page(&env.touch, &event) && event.kind == SHELL_TOUCH_PAGE_UP, "the lift was dropped");
	env_close(&env);
}

int
main(void)
{
	test_fast_path();
	test_page_keeps();
	test_direction();
	test_waiting();
	test_tap();
	test_long_press();
	test_cancel();
	test_two_fingers();
	test_queue();
	if (failures != 0) {
		printf("FAIL (%d)\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}
