/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the browser's touch (userland/desktop/browser/shell/
 * touch.c, with libkeiland's scroller, gesture and motion unchanged) with a
 * view that runs the scroll it is given some rounds later, as a view of its
 * own thread does: the scroll the touch reads back stays the old one until
 * then, and the view says the placed scroll is pending.  A pad's drag must
 * go on from the scroll the fingers placed, not from the old one: the
 * scroll sent never goes back, the glide is not stopped on the way, the
 * distance is the sum of the pad's, and a flick glides on after the lift.
 * A scroll the page placed itself (nothing pending) is still taken over,
 * and so is another page while one is pending.
 *
 * cc -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *    -Iapps/keiland/include -Iuserland/desktop/browser \
 *    tests/browser-touch-lag-host-test.c \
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

#define QUEUE_MAX	256
#define DRAG_ROUNDS	50
#define GLIDE_ROUNDS	70
#define ROUND_US	16000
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

/* A view of its own thread: the scrolls queued, run `lag` rounds after the first possible one. */
struct fake_view {
	double queue[QUEUE_MAX];
	int round[QUEUE_MAX];
	int head;
	int tail;
	double published;
	int lag;
	uint32_t asked;
};

/* The view takes the touch's question of which scroller a gesture moves, at the end of a round. */
static void
view_ask(struct shell_touch *touch, struct fake_view *view)
{
	struct shell_touch_question question;

	if (shell_touch_question(touch, &question))
		view->asked = question.gesture;
}

/* The view's answer for the gesture asked, at the start of the next round: the page's own scroll. */
static void
view_answer(struct shell_touch *touch, struct fake_view *view)
{
	if (view->asked == 0U || shell_touch_asking(touch) != view->asked)
		return;
	shell_touch_target(touch, view->asked, SHELL_TOUCH_ANSWER_PAGE, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0);
	view->asked = 0U;
}

/* Runs the scrolls due at this round. */
static void
fake_run(struct fake_view *view, int round)
{
	while (view->head < view->tail && view->round[view->head] + 1 + view->lag <= round) {
		view->published = view->queue[view->head];
		view->head++;
	}
}

static void
fake_place(struct fake_view *view, int round, double scroll)
{
	view->queue[view->tail] = scroll;
	view->round[view->tail] = round;
	view->tail++;
}

/* The result of a run. */
struct run {
	int backs;
	int stops;
	int flings;
	double top;
	double at_lift;
	double sum;
	double after;
};

/* Counts what the touch printed (it prints to stdout). */
static char *captured;
static size_t captured_size;
static FILE *saved;

static void
capture_begin(void)
{
	fflush(stdout);
	saved = stdout;
	stdout = open_memstream(&captured, &captured_size);
}

static void
capture_end(struct run *run)
{
	const char *at;

	fflush(stdout);
	fclose(stdout);
	stdout = saved;
	run->stops = 0;
	run->flings = 0;
	for (at = captured; (at = strstr(at, "TOUCH stop")) != NULL; at++)
		run->stops++;
	for (at = captured; (at = strstr(at, "KINETIC fling")) != NULL; at++)
		run->flings++;
	free(captured);
	captured = NULL;
}

/* One round of the main loop: the view's scrolls run, the touch reads the page, takes the event, and its scroll is placed. */
static int
round_once(struct shell_touch *touch, struct fake_view *view, int round, unsigned long token, int type, float step,
    int use_pending, double *sent)
{
	struct shell_touch_event event;
	double scroll;
	double overscroll;
	int pending;
	int moved;

	fake_run(view, round);
	pending = use_pending && view->head < view->tail;
	shell_touch_layout(touch, token, view->published, DOCUMENT, VIEW, pending);
	view_answer(touch, view);
	if (type != 0) {
		memset(&event, 0, sizeof(event));
		event.type = (unsigned)type;
		event.y = step;
		event.time = (uint32_t)(now_us / 1000U);
		event.arrival = now_us;
		shell_touch_event(touch, &event);
	}
	(void)shell_touch_tick(touch, now_us);
	moved = shell_touch_scroll(touch, &scroll, &overscroll);
	if (moved) {
		fake_place(view, round, scroll);
		*sent = scroll;
	}
	view_ask(touch, view);
	now_us += ROUND_US;
	return moved;
}

/* A drag of the pad whose steps alternate, a lift, and the glide; the view lags behind by `lag`. */
static void
drag(int lag, int use_pending, struct run *run)
{
	struct shell_touch touch;
	struct fake_view view;
	double sent;
	double last;
	int round;
	int moved;

	memset(&view, 0, sizeof(view));
	memset(run, 0, sizeof(*run));
	view.lag = lag;
	CHECK(shell_touch_open(&touch) == 0, "open");
	sent = 0.0;
	last = 0.0;
	capture_begin();
	for (round = 0; round < DRAG_ROUNDS + GLIDE_ROUNDS; round++) {
		float step;
		int type;

		type = 0;
		step = 0.0f;
		if (round < DRAG_ROUNDS) {
			type = SHELL_TOUCH_PAD;
			step = (round % 3 == 0) ? 15.0f : 3.0f;
			run->sum += step;
		} else if (round == DRAG_ROUNDS) {
			type = SHELL_TOUCH_PAD_STOP;
		}
		moved = round_once(&touch, &view, round, 1, type, step, use_pending, &sent);
		if (moved) {
			if (sent < last - 0.5)
				run->backs++;
			last = sent;
			if (sent > run->top)
				run->top = sent;
		}
		if (round == DRAG_ROUNDS - 1)
			run->at_lift = last;
	}
	run->after = last;
	capture_end(run);
	shell_touch_close(&touch);
}

static void
test_lag(void)
{
	struct run base;
	struct run run;
	int lag;

	/* No lag: the baseline of the distance. */
	drag(0, 1, &base);
	CHECK(base.backs == 0, "no lag: %d steps back", base.backs);
	CHECK(base.stops == 0, "no lag: %d stops", base.stops);
	CHECK(base.flings >= 1, "no lag: no fling");
	CHECK(base.after > base.at_lift, "no lag: no glide after the lift (%.0f, %.0f)", base.at_lift, base.after);

	/* Any lag with the pending scroll known: the same as with none. */
	for (lag = 1; lag <= 4; lag++) {
		drag(lag, 1, &run);
		CHECK(run.backs == 0, "lag %d: %d steps back", lag, run.backs);
		CHECK(run.stops == 0, "lag %d: %d stops", lag, run.stops);
		CHECK(run.flings >= 1, "lag %d: no fling", lag);
		CHECK(run.at_lift > base.at_lift - 0.5 && run.at_lift < base.at_lift + 0.5,
		    "lag %d: the drag went %.1f, not %.1f", lag, run.at_lift, base.at_lift);
		CHECK(run.after > run.at_lift, "lag %d: no glide after the lift (%.0f, %.0f)", lag, run.at_lift, run.after);
		CHECK(run.top > base.at_lift, "lag %d: the glide stopped at %.0f", lag, run.top);
	}
	CHECK(base.at_lift > base.sum - 0.5 && base.at_lift < base.sum + 0.5, "the drag %.1f is not the pad's %.1f", base.at_lift, base.sum);

	/* The fault itself: without the pending scroll, a lag steps back (the check can fail). */
	drag(3, 0, &run);
	CHECK(run.backs > 0, "the old read of the scroll did not step back: the check is not sharp");
}

/* A scroll the page placed itself, with none pending, is taken over; so is another page, pending or not. */
static void
test_taken_over(void)
{
	struct shell_touch touch;
	struct fake_view view;
	struct run run;
	double sent;
	int round;

	memset(&view, 0, sizeof(view));
	memset(&run, 0, sizeof(run));
	CHECK(shell_touch_open(&touch) == 0, "open");
	sent = 0.0;
	capture_begin();
	for (round = 0; round < 20; round++)
		(void)round_once(&touch, &view, round, 1, SHELL_TOUCH_PAD, 10.0f, 1, &sent);
	CHECK(sent > 150.0, "drag did not go on: %.0f", sent);

	/* The page scrolled itself: nothing pending, the published scroll is the page's. */
	view.head = view.tail;
	view.published = 1000.0;
	(void)round_once(&touch, &view, round++, 1, SHELL_TOUCH_PAD, 10.0f, 1, &sent);
	CHECK(sent > 1000.0 && sent < 1100.0, "a scroll of the page was not taken over: %.0f", sent);

	/* Another page while a scroll is pending: taken over all the same. */
	view.lag = 3;
	(void)round_once(&touch, &view, round++, 1, SHELL_TOUCH_PAD, 10.0f, 1, &sent);
	CHECK(view.head < view.tail, "a scroll is not pending");
	view.published = 20.0;
	(void)round_once(&touch, &view, round++, 2, SHELL_TOUCH_PAD, 10.0f, 1, &sent);
	CHECK(sent < 100.0, "another page was not taken over: %.0f", sent);
	capture_end(&run);
	shell_touch_close(&touch);
}

int
main(void)
{
	test_lag();
	test_taken_over();
	if (failures != 0) {
		printf("FAIL (%d)\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}
