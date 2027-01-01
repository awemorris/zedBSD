/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of what the page is told of a touch pad's scrolling
 * (userland/desktop/browser/shell/touch.c, with libkeiland's scroller, gesture
 * and motion unchanged): every pixel the fingers, and the glide after them,
 * moved the page's own scroll is told once, with the gesture when the view
 * answered it; what an inner scroller moved by, and what a finger on the screen
 * moved the page by, is not.  On a page that does not scroll nothing is lost
 * either: the view's answer has every move however late it comes while the
 * fingers are down, and without an answer they are turns of the wheel.  The
 * expected numbers are the sum of the fingers' moves and the scroll the touch
 * placed.
 */

#include "shell/touch.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define ROUND_US	16000ULL
#define LARGEST	5000.0
#define VIEW		800.0
#define INNER_HIGH	2000.0
#define STEP		20.0f
#define GLIDE_ROUNDS	400

/* The view never answers. */
#define NEVER		(-1)

/* A round without an input. */
#define NOTHING		(~0U)

static uint64_t now_us = 1000000;
static int failures;

/* One run: the touch, the page's scroll and how far it goes, the view's answer, and what the page and the inner scroller got. */
struct run {
	struct shell_touch touch;
	double scroll;
	double largest;
	uint32_t asked;
	uint64_t asked_us;
	int answer_after;
	int answer_kind;
	double told;
	double told_late;
	double inner;
	double turned;
};

static void run_open(struct run *run, double largest, int answer_after, int answer_kind);
static void run_round(struct run *run, unsigned type, float x, float y);
static double run_pad(struct run *run, int moves);
static void run_glide(struct run *run);
static void expect(const char *what, double got, double wanted);
static void test_page(void);
static void test_page_late(void);
static void test_inner(void);
static void test_finger(void);
static void test_still_inner(void);
static void test_still_late(void);

uint64_t
kl_clock_us(void)
{
	return now_us;
}

int
main(void)
{
	/* Each case. */
	test_page();
	test_page_late();
	test_inner();
	test_finger();
	test_still_inner();
	test_still_late();

	/* The verdict. */
	if (failures != 0) {
		printf("FAIL (%d)\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}

/* The page's own scroll: the fingers' moves and the glide are told, with the gesture. */
static void
test_page(void)
{
	struct run run;
	double sum;

	run_open(&run, LARGEST, 0, SHELL_TOUCH_ANSWER_PAGE);
	sum = run_pad(&run, 10);
	expect("page: told by the fingers", run.told, sum);
	run_glide(&run);
	expect("page: told with the glide", run.told, run.scroll);
	expect("page: told without a gesture", run.told_late, 0.0);
	if (run.scroll < sum + 50.0) {
		printf("page: the glide went only to %.1f\n", run.scroll);
		failures++;
	}
	shell_touch_close(&run.touch);
}

/* No answer in time: the page moved for the time being, and hears of all of it once. */
static void
test_page_late(void)
{
	struct run run;
	double sum;

	run_open(&run, LARGEST, NEVER, SHELL_TOUCH_ANSWER_PAGE);
	sum = run_pad(&run, 20);
	expect("late: told by the fingers", run.told + run.told_late, sum);
	run_glide(&run);
	expect("late: told with the glide", run.told + run.told_late, run.scroll);
	shell_touch_close(&run.touch);
}

/* An inner scroller, named while the page moved for the time being: the page is told nothing. */
static void
test_inner(void)
{
	struct run run;
	double sum;

	run_open(&run, LARGEST, 100000, SHELL_TOUCH_ANSWER_INNER);
	sum = run_pad(&run, 20);
	expect("inner: moved by the fingers", run.inner, sum);
	run_glide(&run);
	expect("inner: told", run.told + run.told_late, 0.0);
	shell_touch_close(&run.touch);
}

/* A finger on the screen scrolls and flings the page, and the page is told nothing. */
static void
test_finger(void)
{
	struct run run;
	int index;

	run_open(&run, LARGEST, 0, SHELL_TOUCH_ANSWER_PAGE);
	run_round(&run, SHELL_TOUCH_DOWN, 100.0f, 600.0f);
	for (index = 1; index <= 10; index++)
		run_round(&run, SHELL_TOUCH_MOTION, 100.0f, 600.0f - STEP * (float)index);
	run_round(&run, SHELL_TOUCH_UP, 100.0f, 400.0f);
	for (index = 0; index < GLIDE_ROUNDS; index++)
		run_round(&run, NOTHING, 0.0f, 0.0f);
	if (run.scroll < 150.0) {
		printf("finger: the page went only to %.1f\n", run.scroll);
		failures++;
	}
	expect("finger: told", run.told + run.told_late, 0.0);
	shell_touch_close(&run.touch);
}

/* A page that does not scroll, and an answer after the time a page that scrolls waits: the inner scroller has every move and the glide. */
static void
test_still_inner(void)
{
	struct run run;
	double sum;

	run_open(&run, 0.0, 300000, SHELL_TOUCH_ANSWER_INNER);
	sum = run_pad(&run, 30);
	expect("still: moved by the fingers", run.inner, sum);
	run_glide(&run);
	if (run.inner < sum + 50.0) {
		printf("still: the glide went only to %.1f\n", run.inner);
		failures++;
	}
	expect("still: turned", run.turned, 0.0);
	expect("still: told", run.told + run.told_late, 0.0);
	expect("still: the page", run.scroll, 0.0);
	shell_touch_close(&run.touch);
}

/* The same without an answer before the lift: the moves are turns of the wheel, each once. */
static void
test_still_late(void)
{
	struct run run;
	double sum;

	run_open(&run, 0.0, NEVER, SHELL_TOUCH_ANSWER_PAGE);
	sum = run_pad(&run, 30);
	run_glide(&run);
	expect("still, late: turned", run.turned, sum);
	expect("still, late: told", run.told + run.told_late, 0.0);
	expect("still, late: the page", run.scroll, 0.0);
	shell_touch_close(&run.touch);
}

/* Starts a run on a page that scrolls so far, with how the view answers. */
static void
run_open(
	struct run *run,
	double largest,
	int answer_after,
	int answer_kind)
{
	int error;

	/* The touch, a second after the run before. */
	memset(run, 0, sizeof(*run));
	error = shell_touch_open(&run->touch);
	if (error != 0) {
		printf("open: %d\n", error);
		failures++;
	}
	run->largest = largest;
	run->answer_after = answer_after;
	run->answer_kind = answer_kind;
	now_us += 1000000;
}

/* Moves a touch pad's fingers down some times, one a round, and gives the sum of it. */
static double
run_pad(
	struct run *run,
	int moves)
{
	int index;

	/* One move a round, then a round without one for what the last left. */
	for (index = 0; index < moves; index++)
		run_round(run, SHELL_TOUCH_PAD, 0.0f, STEP);
	run_round(run, NOTHING, 0.0f, 0.0f);

	/* The sum. */
	return (double)STEP * moves;
}

/* Lifts a touch pad's fingers and lets the glide come to its end. */
static void
run_glide(
	struct run *run)
{
	int index;

	/* The lift, then the time. */
	run_round(run, SHELL_TOUCH_PAD_STOP, 0.0f, 0.0f);
	for (index = 0; index < GLIDE_ROUNDS; index++)
		run_round(run, NOTHING, 0.0f, 0.0f);
}

/* One round of the main loop, with an input (NOTHING: none), in the order the shell has. */
static void
run_round(
	struct run *run,
	unsigned type,
	float x,
	float y)
{
	struct shell_touch_question question;
	struct shell_touch_event event;
	struct shell_touch_page page;
	uint32_t gesture;
	double scroll;
	double overscroll;
	double dx;
	double dy;
	int there;

	/* The page, and the view's answer when its time has come. */
	shell_touch_layout(&run->touch, 1, run->scroll, run->largest, VIEW, 0);
	shell_touch_page_uses(&run->touch, 0);
	if (run->asked != 0U && run->answer_after != NEVER && now_us >= run->asked_us + (uint64_t)run->answer_after) {
		shell_touch_target(&run->touch, run->asked, run->answer_kind, 0.0, 0.0, 0.0, 0.0, 0.0, INNER_HIGH, 300.0, 300.0);
		run->asked = 0U;
	}

	/* The input. */
	if (type != NOTHING) {
		memset(&event, 0, sizeof(event));
		event.type = type;
		event.id = 1;
		event.x = x;
		event.y = y;
		event.time = (uint32_t)(now_us / 1000U);
		event.arrival = now_us;
		shell_touch_event(&run->touch, &event);
	}

	/* The time, and the page's scroll. */
	(void)shell_touch_tick(&run->touch, now_us);
	there = shell_touch_scroll(&run->touch, &scroll, &overscroll);
	if (there)
		run->scroll = scroll;

	/* What the inner scroller and the page get. */
	there = shell_touch_inner(&run->touch, &gesture, &dx, &dy);
	if (there)
		run->inner += dy;
	there = shell_touch_pad_told(&run->touch, &gesture, &dy);
	if (there && gesture != 0U)
		run->told += dy;
	if (there && gesture == 0U)
		run->told_late += dy;

	there = shell_touch_pad_turned(&run->touch, &dx, &dy);
	if (there)
		run->turned += dy;

	/* The gesture's end, and the next question. */
	(void)shell_touch_ended(&run->touch);
	there = shell_touch_question(&run->touch, &question);
	if (there) {
		run->asked = question.gesture;
		run->asked_us = now_us;
	}

	/* What the touch made for the page is not looked at. */
	do {
		there = shell_touch_take_page(&run->touch, &page);
	} while (there);
	now_us += ROUND_US;
}

/* Compares a distance with the one wanted, to half a pixel. */
static void
expect(
	const char *what,
	double got,
	double wanted)
{
	double off;

	off = fabs(got - wanted);
	if (off >= 0.5) {
		printf("%s: %.1f, not %.1f\n", what, got, wanted);
		failures++;
	}
}
