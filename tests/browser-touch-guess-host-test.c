/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of a drag whose scroller the view has not named yet (userland/
 * desktop/browser/shell/touch.c, with libkeiland's scroller, gesture and motion
 * unchanged), for a finger on the screen and a touch pad's two fingers.  The
 * drag waits for the view's answer only 48 ms; then it moves the page for the
 * time being, and keeps the question open until 150 ms after it was made.  An
 * answer naming an inner scroller within that puts the page's scroll back to
 * where it was when the page began to move and gives the inner scroller the
 * whole drag; an answer naming the page changes nothing; an answer of an inner
 * scroller after the 150 ms leaves the page as it was moved.  A drag whose
 * fingers lifted before the answer is kept: when the answer comes (or the 48 ms
 * pass) it moves as far as it had and flies on at the speed it was lifted with;
 * another touch that begins first gives it up.  The expected numbers are worked out from the design (the drag's
 * distance is the sum of the fingers' steps, the page's scroll after a take back
 * is the one it had), not read from the code's output.
 *
 * cc -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *    -Iapps/keiland/include -Iuserland/desktop/browser \
 *    tests/browser-touch-guess-host-test.c \
 *    userland/desktop/browser/shell/touch.c \
 *    userland/desktop/libkeiland/scroll.c \
 *    userland/desktop/libkeiland/scroll-pad.c \
 *    userland/desktop/libkeiland/gesture.c \
 *    userland/desktop/libkeiland/motion.c -lm -o <out> && <out>
 */

#include "shell/touch.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ROUND_US	16000ULL
#define DOCUMENT	5000.0
#define VIEW		800.0
#define INNER_HIGH	2000.0

/* How the view answers: never, or after some microseconds since the question, with a kind. */
#define NEVER		(-1)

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

/* One run: the touch, the page's scroll as the touch placed it, what went to the inner scroller, and what the touch printed. */
struct env {
	struct shell_touch touch;
	double scroll;
	double overscroll;

	/* The gesture the view was asked about, when, and how it answers (answer_after: microseconds after the question, NEVER for none). */
	uint32_t asked;
	uint64_t asked_us;
	int answer_after;
	int answer_kind;

	/* How many pages' touch-action the page is asked for (page_uses): 0 for a page with none. */
	int uses;

	/* The inner scroller's distance given to the view, the gestures ended, and the page's lowest and highest scroll. */
	double inner;
	unsigned ended;
	uint32_t ended_gesture;
	double high;

	/* The input of the coming round (type 0: none). */
	struct shell_touch_event input;

	/* The touch's printed lines. */
	char *text;
	size_t text_size;
	FILE *saved;
};

static void
env_open(struct env *env, int answer_after, int answer_kind)
{
	memset(env, 0, sizeof(*env));
	CHECK(shell_touch_open(&env->touch) == 0, "open");
	env->answer_after = answer_after;
	env->answer_kind = answer_kind;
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

static int
printed(struct env *env, const char *text)
{
	fflush(stdout);
	return env->text != NULL && strstr(env->text, text) != NULL;
}

/* The view answers the question, when its time has come (the page has no touch-action). */
static void
poll(struct env *env)
{
	shell_touch_page_uses(&env->touch, env->uses);
	if (env->asked == 0U || env->answer_after == NEVER)
		return;
	if (now_us < env->asked_us + (uint64_t)env->answer_after)
		return;
	shell_touch_target(&env->touch, env->asked, env->answer_kind, 0.0, 0.0, 0.0, 0.0, 0.0, INNER_HIGH, 300.0, 300.0);
	env->asked = 0U;
}

/* One round of the main loop: the page read, the view's answer, the time, the scroll placed, the inner distance and the end given to the view. */
static void
round_once(struct env *env)
{
	struct shell_touch_question question;
	struct shell_touch_page page;
	uint32_t gesture;
	double scroll;
	double overscroll;
	double dx;
	double dy;

	shell_touch_layout(&env->touch, 1, env->scroll, DOCUMENT, VIEW, 0);
	poll(env);
	if (env->input.arrival != 0U) {
		shell_touch_event(&env->touch, &env->input);
		memset(&env->input, 0, sizeof(env->input));
	}
	(void)shell_touch_tick(&env->touch, now_us);
	if (shell_touch_scroll(&env->touch, &scroll, &overscroll)) {
		env->scroll = scroll;
		env->overscroll = overscroll;
	}
	if (env->scroll > env->high)
		env->high = env->scroll;
	if (shell_touch_inner(&env->touch, &gesture, &dx, &dy))
		env->inner += dy;
	gesture = shell_touch_ended(&env->touch);
	if (gesture != 0U) {
		env->ended++;
		env->ended_gesture = gesture;
	}
	if (shell_touch_question(&env->touch, &question)) {
		env->asked = question.gesture;
		env->asked_us = env->touch.ask_us;
	}
	while (shell_touch_take_page(&env->touch, &page))
		;
	now_us += ROUND_US;
}

/* Queues the input of the round that comes: the main loop gives it to the touch after the view's answer. */
static void
feed(struct env *env, unsigned type, int id, float x, float y)
{
	memset(&env->input, 0, sizeof(env->input));
	env->input.type = type;
	env->input.id = id;
	env->input.x = x;
	env->input.y = y;
	env->input.time = (uint32_t)(now_us / 1000U);
	env->input.arrival = now_us;
}

/* A finger goes down and drags up by `step` pixels each round, for some rounds. */
static void
finger_drag(struct env *env, int rounds, float step, float *y)
{
	int index;

	for (index = 0; index < rounds; index++) {
		*y -= step;
		feed(env, SHELL_TOUCH_MOTION, 1, 100.0f, *y);
		round_once(env);
	}
}

static void
finger_down(struct env *env, float *y)
{
	*y = 600.0f;
	feed(env, SHELL_TOUCH_DOWN, 1, 100.0f, *y);
	round_once(env);
}

/* How long after the question the page moved first (microseconds), found by running rounds of the drag one at a time. */
#define STEP		6.0f

/* (a) Nothing answers: the page moves 48 ms after the question (not 150), the question stays open, and closes at 150 ms. */
static void
test_finger_no_answer(void)
{
	struct env env;
	float y;
	int index;
	int moved_at;

	env_open(&env, NEVER, SHELL_TOUCH_ANSWER_PAGE);
	finger_down(&env, &y);
	moved_at = -1;
	for (index = 0; index < 40; index++) {
		finger_drag(&env, 1, STEP, &y);
		if (env.asked != 0U && moved_at < 0 && env.scroll > 0.0)
			moved_at = (int)((now_us - env.asked_us) / 1000U);
		if (env.asked != 0U && now_us - env.asked_us < 40000U)
			CHECK(env.scroll == 0.0, "the page moved %.1f before the guess", env.scroll);
		if (env.asked != 0U && now_us - env.asked_us > 80000U && now_us - env.asked_us < 120000U) {
			CHECK(env.scroll > 0.0, "no move at %llu ms", (unsigned long long)((now_us - env.asked_us) / 1000U));
			CHECK(env.touch.target == SHELL_TOUCH_TARGET_ASKING && env.touch.guessed, "the question is not open while the page moves");
		}
	}
	CHECK(moved_at > 40 && moved_at <= 80, "the page first moved %d ms after the question, not at 48..80", moved_at);
	CHECK(printed(&env, "ZBROWSER TOUCH target=guess"), "the guess line is missing");
	CHECK(printed(&env, "ZBROWSER TOUCH owner=scroll"), "the owner line is missing");
	CHECK(printed(&env, "late"), "the question did not close as late");
	CHECK(env.touch.target == SHELL_TOUCH_TARGET_PAGE && !env.touch.guessed, "the question stayed open");
	CHECK(env.ended >= 1U, "the view was not told the gesture ended");
	CHECK(env.scroll > 100.0, "the page did not go on: %.1f", env.scroll);
	env_close(&env);
}

/* (b) An inner scroller is the answer at 100 ms: the page goes back to where it was, the whole drag goes to the inner one. */
static void
test_finger_inner(void)
{
	struct env env;
	double before;
	double moved;
	float y;
	int index;

	env_open(&env, 100000, SHELL_TOUCH_ANSWER_INNER);
	finger_down(&env, &y);
	before = 0.0;
	for (index = 0; index < 20; index++) {
		before = env.scroll;
		finger_drag(&env, 1, STEP, &y);
		if (printed(&env, "target=inner"))
			break;
	}
	CHECK(printed(&env, "ZBROWSER TOUCH guess back="), "no guess back line");
	CHECK(before > STEP, "the page had not moved for the time being: %.1f", before);

	/* The page's scroll is where it was when the page began to move: the document's top. */
	CHECK(fabs(env.scroll) < 0.5, "the page's scroll is %.1f after the take back, not 0", env.scroll);
	CHECK(env.touch.target == SHELL_TOUCH_TARGET_INNER, "the target is not the inner scroller");
	CHECK(!env.touch.guessed, "still guessing");

	/* Everything the page was moved went to the inner scroller (within a step: the round's own move). */
	moved = env.inner;
	CHECK(moved > before - 1.0 && moved < before + 2.0 * STEP, "the inner scroller got %.1f of the %.1f the page moved", moved, before);

	/* The drag goes on in the inner scroller, and the page stays. */
	finger_drag(&env, 10, STEP, &y);
	CHECK(env.inner > moved + 5.0 * STEP, "the drag did not go on in the inner scroller (%.1f after %.1f)", env.inner, moved);
	CHECK(fabs(env.scroll) < 0.5, "the page moved again: %.1f", env.scroll);
	CHECK(env.high < before + 2.0 * STEP, "the page was moved to %.1f", env.high);
	env_close(&env);
}

/* (c) The page is the answer at 100 ms: nothing jumps and the page keeps going. */
static void
test_finger_page(void)
{
	struct env env;
	double last;
	float y;
	int index;

	env_open(&env, 100000, SHELL_TOUCH_ANSWER_PAGE);
	finger_down(&env, &y);
	last = 0.0;
	for (index = 0; index < 30; index++) {
		finger_drag(&env, 1, STEP, &y);
		CHECK(env.scroll >= last - 0.5, "the page went back from %.1f to %.1f", last, env.scroll);
		last = env.scroll;
	}
	CHECK(printed(&env, "ZBROWSER TOUCH target=guess"), "the guess line is missing");
	CHECK(printed(&env, "ZBROWSER TOUCH target=page"), "the page's answer is missing");
	CHECK(!printed(&env, "guess back"), "the page was taken back");
	CHECK(!env.touch.guessed && env.touch.target == SHELL_TOUCH_TARGET_PAGE, "the question stayed open");
	CHECK(env.inner == 0.0, "the inner scroller got %.1f", env.inner);
	CHECK(env.scroll > 100.0, "the page did not go on: %.1f", env.scroll);
	env_close(&env);
}

/* (d) The finger lifts at about 80 ms; the inner answer at 100 ms finds the drag over: the page stays, the view is told the gesture ended. */
static void
test_finger_after_lift(void)
{
	struct env env;
	double at_lift;
	float y;
	int index;

	env_open(&env, 100000, SHELL_TOUCH_ANSWER_INNER);
	finger_down(&env, &y);
	for (index = 0; index < 30 && !env.touch.guessed; index++)
		finger_drag(&env, 1, STEP, &y);
	CHECK(env.touch.guessed, "the page did not move for the time being");
	at_lift = env.scroll;
	CHECK(at_lift > 0.0, "nothing moved");
	feed(&env, SHELL_TOUCH_UP, 1, 0.0f, 0.0f);
	round_once(&env);
	CHECK(env.touch.target == SHELL_TOUCH_TARGET_PAGE && !env.touch.guessed, "the question is open after the lift");
	CHECK(env.ended >= 1U, "the view was not told the gesture ended");
	CHECK(env.ended_gesture == env.touch.next_scroll_gesture, "the end is of gesture %u, not the one asked", (unsigned)env.ended_gesture);
	for (index = 0; index < 20; index++)
		round_once(&env);
	CHECK(env.scroll >= at_lift - 0.5, "the page went back from %.1f to %.1f", at_lift, env.scroll);
	CHECK(env.inner == 0.0, "the inner scroller got %.1f", env.inner);
	CHECK(!printed(&env, "guess back"), "the page was taken back");
	env_close(&env);
}

/* (f) The inner answer after 150 ms is not heard: the page stays. */
static void
test_finger_too_late(void)
{
	struct env env;
	double last;
	float y;
	int index;

	env_open(&env, NEVER, SHELL_TOUCH_ANSWER_INNER);
	finger_down(&env, &y);
	for (index = 0; index < 20 && !printed(&env, "late"); index++)
		finger_drag(&env, 1, STEP, &y);
	CHECK(printed(&env, "late"), "the question did not close");
	last = env.scroll;
	CHECK(last > 0.0, "the page did not move");

	/* The view's answer, 200 ms after the question, is dropped. */
	shell_touch_target(&env.touch, env.touch.next_scroll_gesture, SHELL_TOUCH_ANSWER_INNER, 0.0, 0.0, 0.0, 0.0, 0.0, INNER_HIGH, 300.0, 300.0);
	finger_drag(&env, 10, STEP, &y);
	CHECK(env.scroll > last, "the page stopped: %.1f after %.1f", env.scroll, last);
	CHECK(env.touch.target == SHELL_TOUCH_TARGET_PAGE, "the late answer was taken");
	CHECK(env.inner == 0.0, "the inner scroller got %.1f", env.inner);
	CHECK(!printed(&env, "guess back"), "the page was taken back");
	env_close(&env);
}

/* (g) The finger lifts before the guess, the inner answer comes after: the drag and its fling go to the inner scroller, the page stays, a tap later moves nothing. */
static void
test_finger_lift_before_guess(void)
{
	struct env env;
	float y;
	int index;
	double inner;

	env_open(&env, NEVER, SHELL_TOUCH_ANSWER_INNER);
	env.scroll = 1000.0;
	finger_down(&env, &y);
	for (index = 0; index < 8 && env.asked == 0U; index++)
		finger_drag(&env, 1, 20.0f, &y);
	finger_drag(&env, 1, 20.0f, &y);
	CHECK(env.asked != 0U && !env.touch.guessed, "no question open before the guess");
	feed(&env, SHELL_TOUCH_UP, 1, 0.0f, 0.0f);
	round_once(&env);
	CHECK(env.touch.target == SHELL_TOUCH_TARGET_ASKING && env.touch.lifted, "the lifted drag was not kept");
	CHECK(env.ended == 0U, "the view was told the gesture ended");
	shell_touch_target(&env.touch, env.asked, SHELL_TOUCH_ANSWER_INNER, 0.0, 0.0, 0.0, 0.0, 0.0, INNER_HIGH, 300.0, 300.0);
	/* The fling of 1250 px/s goes on for about 2.4 s; 200 rounds are 3.2 s. */
	for (index = 0; index < 200; index++)
		round_once(&env);
	CHECK(printed(&env, "lifted"), "no lifted release");
	CHECK(env.inner > 40.0, "the inner scroller got only %.1f", env.inner);
	CHECK(fabs(env.scroll - 1000.0) < 0.5, "the page moved to %.1f", env.scroll);
	CHECK(env.touch.target == SHELL_TOUCH_TARGET_PAGE && env.ended >= 1U, "the inner gesture did not end at rest");
	inner = env.inner;
	feed(&env, SHELL_TOUCH_DOWN, 2, 100.0f, 600.0f);
	round_once(&env);
	feed(&env, SHELL_TOUCH_UP, 2, 0.0f, 0.0f);
	for (index = 0; index < 10; index++)
		round_once(&env);
	CHECK(env.inner == inner, "the tap moved the inner scroller by %.1f", env.inner - inner);
	CHECK(fabs(env.scroll - 1000.0) < 0.5, "the tap moved the page to %.1f", env.scroll);
	env_close(&env);
}

/* (g2) The finger lifts before the guess and nothing answers: at 48 ms the page moves by the drag and flies on. */
static void
test_finger_lift_no_answer(void)
{
	struct env env;
	float y;
	int index;

	env_open(&env, NEVER, SHELL_TOUCH_ANSWER_PAGE);
	env.scroll = 1000.0;
	finger_down(&env, &y);
	for (index = 0; index < 8 && env.asked == 0U; index++)
		finger_drag(&env, 1, 20.0f, &y);
	finger_drag(&env, 1, 20.0f, &y);
	feed(&env, SHELL_TOUCH_UP, 1, 0.0f, 0.0f);
	round_once(&env);
	for (index = 0; index < 200; index++)
		round_once(&env);
	CHECK(printed(&env, "target=guess"), "no guess");
	CHECK(printed(&env, "KINETIC fling"), "no fling");
	CHECK(env.scroll > 1100.0, "the page went only to %.1f", env.scroll);
	CHECK(env.touch.target == SHELL_TOUCH_TARGET_PAGE && !env.touch.lifted && env.touch.owner == SHELL_TOUCH_OWNER_NONE, "not over");
	CHECK(env.ended >= 1U, "the view was not told the gesture ended");
	env_close(&env);
}

/* (g3) The finger lifts before the guess, the inner answer comes in the same round as the next finger: nothing jumps. */
static void
test_finger_lift_answer_then_down(void)
{
	struct env env;
	float y;
	int index;

	env_open(&env, NEVER, SHELL_TOUCH_ANSWER_INNER);
	env.scroll = 1000.0;
	finger_down(&env, &y);
	for (index = 0; index < 8 && env.asked == 0U; index++)
		finger_drag(&env, 1, 20.0f, &y);
	feed(&env, SHELL_TOUCH_UP, 1, 0.0f, 0.0f);
	round_once(&env);
	shell_touch_target(&env.touch, env.asked, SHELL_TOUCH_ANSWER_INNER, 0.0, 0.0, 0.0, 0.0, 0.0, INNER_HIGH, 300.0, 300.0);
	feed(&env, SHELL_TOUCH_DOWN, 2, 100.0f, 600.0f);
	round_once(&env);
	feed(&env, SHELL_TOUCH_UP, 2, 0.0f, 0.0f);
	for (index = 0; index < 10; index++)
		round_once(&env);
	CHECK(env.inner == 0.0, "the inner scroller got %.1f", env.inner);
	CHECK(fabs(env.scroll - 1000.0) < 0.5, "the page moved to %.1f", env.scroll);
	CHECK(env.touch.target == SHELL_TOUCH_TARGET_PAGE, "target %d", env.touch.target);
	env_close(&env);
}

/* The page answers the touch-action of every finger it was asked about. */
static void
page_answer(struct env *env, unsigned actions)
{
	uint32_t contact[SHELL_TOUCH_FINGERS];
	unsigned count;
	unsigned index;

	count = shell_touch_unanswered(&env->touch, contact, SHELL_TOUCH_FINGERS);
	for (index = 0; index < count; index++)
		shell_touch_answer(&env->touch, contact[index], actions);
}

/* A page with a touch-action: the finger drags until the view is asked. */
static void
drag_until_asked(struct env *env, float *y)
{
	int index;

	finger_down(env, y);
	for (index = 0; index < 8 && env->asked == 0U; index++)
		finger_drag(env, 1, 20.0f, y);
}

/*
 * The page has a touch-action; the view answers (kind) while the finger is down (when 0) or with its lift (when 1), and the page allows the
 * scroll after the lift.  Returns how far the flick moved what the answer named (the inner scroller, or the page from 1000); *waiting is
 * what went to the inner scroller before the page's answer.
 */
static double
lift_flick(int when, int kind, double *waiting)
{
	struct env env;
	double moved;
	float y;
	int index;

	env_open(&env, NEVER, kind);
	env.uses = 1;
	env.scroll = 1000.0;
	drag_until_asked(&env, &y);
	CHECK(env.asked != 0U, "g4: not asked");
	if (when == 0) {
		shell_touch_target(&env.touch, env.asked, kind, 0.0, 0.0, 0.0, 0.0, 0.0, INNER_HIGH, 300.0, 300.0);
		round_once(&env);
	}
	feed(&env, SHELL_TOUCH_UP, 1, 0.0f, 0.0f);
	if (when == 1)
		shell_touch_target(&env.touch, env.asked, kind, 0.0, 0.0, 0.0, 0.0, 0.0, INNER_HIGH, 300.0, 300.0);
	round_once(&env);
	*waiting = env.inner;
	page_answer(&env, SHELL_TOUCH_ACTIONS_ALL);
	for (index = 0; index < 100; index++)
		round_once(&env);
	moved = env.scroll - 1000.0;
	if (kind == SHELL_TOUCH_ANSWER_INNER) {
		CHECK(fabs(env.scroll - 1000.0) < 0.5, "g4/%d: the page moved to %.1f", when, env.scroll);
		moved = env.inner;
	}
	env_close(&env);
	return moved;
}

/*
 * (g4) The page has a touch-action; the view answers inner, the finger lifts, then the page allows the scroll: the inner scroller moves
 * nothing while the page is waited for, then as far as the page does for the same flick answered as the page's, and the page stays.
 */
static void
test_finger_lift_inner_then_page(void)
{
	double page;
	double inner;
	double waiting;
	int when;

	for (when = 0; when < 2; when++) {
		page = lift_flick(when, SHELL_TOUCH_ANSWER_PAGE, &waiting);
		inner = lift_flick(when, SHELL_TOUCH_ANSWER_INNER, &waiting);
		CHECK(page > 40.0, "g4/%d: the page's flick moved only %.1f", when, page);
		CHECK(fabs(waiting) < 0.5, "g4/%d: the inner scroller moved %.1f before the page answered", when, waiting);
		CHECK(fabs(inner - page) < 0.5, "g4/%d: the inner scroller moved %.1f, the page's flick %.1f", when, inner, page);
	}
}

/* (g6) The finger stays down; the view answers inner while the page is waited for, a script scrolls the page, the page keeps the touch: nothing moves inside, the page's scroll stays. */
static void
test_finger_inner_page_keeps(void)
{
	struct env env;
	float y;
	int index;

	env_open(&env, NEVER, SHELL_TOUCH_ANSWER_INNER);
	env.uses = 1;
	env.scroll = 1000.0;
	drag_until_asked(&env, &y);
	shell_touch_target(&env.touch, env.asked, SHELL_TOUCH_ANSWER_INNER, 0.0, 0.0, 0.0, 0.0, 0.0, INNER_HIGH, 300.0, 300.0);
	round_once(&env);
	env.scroll = 1200.0;
	round_once(&env);
	CHECK(fabs(env.inner) < 0.5 && fabs(env.scroll - 1200.0) < 0.5, "g6: inner %.1f scroll %.1f while the page is waited for", env.inner, env.scroll);
	page_answer(&env, 0U);
	finger_drag(&env, 3, 20.0f, &y);
	feed(&env, SHELL_TOUCH_UP, 1, 0.0f, 0.0f);
	for (index = 0; index < 20; index++)
		round_once(&env);
	CHECK(fabs(env.inner) < 0.5 && fabs(env.scroll - 1200.0) < 0.5, "g6: inner %.1f scroll %.1f", env.inner, env.scroll);
	env_close(&env);
}

/* (g5) The finger lifts, the view answers inner, the compositor cancels: no inner scroller is left, and a tap after it moves nothing. */
static void
test_finger_lift_cancel(void)
{
	struct env env;
	float y;
	int index;
	double inner;

	env_open(&env, NEVER, SHELL_TOUCH_ANSWER_INNER);
	env.uses = 1;
	env.scroll = 1000.0;
	drag_until_asked(&env, &y);
	feed(&env, SHELL_TOUCH_UP, 1, 0.0f, 0.0f);
	round_once(&env);
	round_once(&env);
	shell_touch_target(&env.touch, env.asked, SHELL_TOUCH_ANSWER_INNER, 0.0, 0.0, 0.0, 0.0, 0.0, INNER_HIGH, 300.0, 300.0);
	round_once(&env);
	feed(&env, SHELL_TOUCH_CANCEL, -1, 0.0f, 0.0f);
	round_once(&env);
	CHECK(env.touch.target == SHELL_TOUCH_TARGET_PAGE && env.touch.owner == SHELL_TOUCH_OWNER_NONE, "g5: target %d owner %d after the cancel", env.touch.target, env.touch.owner);
	inner = env.inner;
	feed(&env, SHELL_TOUCH_DOWN, 2, 100.0f, 500.0f);
	round_once(&env);
	feed(&env, SHELL_TOUCH_UP, 2, 0.0f, 0.0f);
	round_once(&env);
	for (index = 0; index < 20; index++)
		round_once(&env);
	CHECK(fabs(env.scroll - 1000.0) < 0.5, "g5: the tap moved the page to %.1f", env.scroll);
	CHECK(fabs(env.inner - inner) < 0.5, "g5: the tap moved the inner scroller by %.1f", env.inner - inner);
	env_close(&env);
}

/* A touch pad's two fingers move by `step` each round. */
static double
pad_moves(struct env *env, int rounds, float step)
{
	int index;

	for (index = 0; index < rounds; index++) {
		memset(&env->input, 0, sizeof(env->input));
		env->input.type = SHELL_TOUCH_PAD;
		env->input.y = step;
		env->input.time = (uint32_t)(now_us / 1000U);
		env->input.arrival = now_us;
		round_once(env);
	}
	return (double)step * rounds;
}

/* (e1) The pad: nothing answers, the page moves after 48 ms with every move since the first, and the question closes at 150 ms. */
static void
test_pad_no_answer(void)
{
	struct env env;
	double sum;
	int index;

	env_open(&env, NEVER, SHELL_TOUCH_ANSWER_PAGE);
	sum = 0.0;
	for (index = 0; index < 5; index++) {
		sum += pad_moves(&env, 1, 5.0f);
		if (env.asked != 0U && now_us - env.asked_us < 40000U)
			CHECK(env.scroll == 0.0, "the page moved %.1f before the guess", env.scroll);
	}
	/* 80 ms since the question: moved. */
	sum += pad_moves(&env, 2, 5.0f);
	CHECK(env.touch.guessed, "the page did not move for the time being");
	CHECK(env.scroll > 0.0, "the page did not move");
	CHECK(env.scroll > sum - 1.0 && env.scroll < sum + 1.0, "the page moved %.1f of the pad's %.1f", env.scroll, sum);
	sum += pad_moves(&env, 10, 5.0f);
	CHECK(printed(&env, "late"), "the question did not close as late");
	CHECK(!env.touch.guessed && env.touch.target == SHELL_TOUCH_TARGET_PAGE, "the question stayed open");
	CHECK(env.ended >= 1U, "the view was not told the gesture ended");
	CHECK(env.scroll > sum - 1.0 && env.scroll < sum + 1.0, "the page moved %.1f of the pad's %.1f", env.scroll, sum);
	env_close(&env);
}

/* (e2) The pad: an inner answer at 100 ms takes the page back and gives the inner scroller every move since the first. */
static void
test_pad_inner(void)
{
	struct env env;
	double sum;
	double moved;
	int index;

	env_open(&env, 100000, SHELL_TOUCH_ANSWER_INNER);
	sum = 0.0;
	for (index = 0; index < 20 && !printed(&env, "target=inner"); index++)
		sum += pad_moves(&env, 1, 5.0f);
	CHECK(printed(&env, "ZBROWSER TOUCH guess back="), "no guess back line");
	CHECK(fabs(env.scroll) < 0.5, "the page's scroll is %.1f after the take back, not 0", env.scroll);
	CHECK(env.touch.target == SHELL_TOUCH_TARGET_INNER, "the target is not the inner scroller");
	CHECK(!env.touch.guessed, "still guessing");

	/* Every move before the answer's round is the inner scroller's (the answer comes before the round's own move). */
	moved = env.inner;
	CHECK(moved > sum - 5.0 - 0.5 && moved < sum + 0.5, "the inner scroller got %.1f of the pad's %.1f", moved, sum);

	/* The drag goes on in the inner scroller, and the page stays. */
	sum += pad_moves(&env, 10, 5.0f);
	CHECK(env.inner > sum - 5.5 && env.inner < sum + 0.5, "the inner scroller got %.1f of the pad's %.1f", env.inner, sum);
	CHECK(fabs(env.scroll) < 0.5, "the page moved again: %.1f", env.scroll);
	env_close(&env);
}

/* (e3) The pad lifts before the guess: at 48 ms its moves go to the page and it flies on. */
static void
test_pad_lift_no_answer(void)
{
	struct env env;
	double sum;
	int index;

	env_open(&env, NEVER, SHELL_TOUCH_ANSWER_PAGE);
	sum = pad_moves(&env, 3, 30.0f);
	memset(&env.input, 0, sizeof(env.input));
	env.input.type = SHELL_TOUCH_PAD_STOP;
	env.input.time = (uint32_t)(now_us / 1000U);
	env.input.arrival = now_us;
	round_once(&env);
	CHECK(env.scroll == 0.0, "moved at the lift: %.1f", env.scroll);
	for (index = 0; index < 200; index++)
		round_once(&env);
	CHECK(printed(&env, "pad-carry"), "no carry");
	CHECK(printed(&env, "KINETIC fling"), "no fling");
	CHECK(env.scroll > sum + 10.0, "the page went only to %.1f of %.1f", env.scroll, sum);
	CHECK(!env.touch.pad_lifted && !env.touch.pad_waiting && env.touch.target == SHELL_TOUCH_TARGET_PAGE, "not over");
	env_close(&env);
}

/* (e4) The pad lifts in the round it was asked: the question is not given and nothing ends before it begins. */
static void
test_pad_same_round(void)
{
	struct env env;
	struct shell_touch_question question;
	struct shell_touch_event event;

	env_open(&env, NEVER, SHELL_TOUCH_ANSWER_PAGE);
	shell_touch_layout(&env.touch, 1, 0.0, DOCUMENT, VIEW, 0);
	memset(&event, 0, sizeof(event));
	event.type = SHELL_TOUCH_PAD;
	event.y = 30.0f;
	event.time = (uint32_t)(now_us / 1000U);
	event.arrival = now_us;
	shell_touch_event(&env.touch, &event);
	now_us += 8000;
	event.time = (uint32_t)(now_us / 1000U);
	event.arrival = now_us;
	shell_touch_event(&env.touch, &event);
	event.type = SHELL_TOUCH_PAD_STOP;
	shell_touch_event(&env.touch, &event);
	(void)shell_touch_tick(&env.touch, now_us);
	CHECK(shell_touch_ended(&env.touch) == 0U, "an end before the question");
	CHECK(shell_touch_question(&env.touch, &question) == 1, "no question");
	env_close(&env);
}

int
main(void)
{
	test_finger_no_answer();
	test_finger_inner();
	test_finger_page();
	test_finger_after_lift();
	test_finger_too_late();
	test_finger_lift_before_guess();
	test_finger_lift_no_answer();
	test_finger_lift_answer_then_down();
	test_finger_lift_inner_then_page();
	test_finger_lift_cancel();
	test_finger_inner_page_keeps();
	test_pad_no_answer();
	test_pad_inner();
	test_pad_lift_no_answer();
	test_pad_same_round();
	if (failures != 0) {
		printf("FAIL (%d)\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}
