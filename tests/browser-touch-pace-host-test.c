/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of when the browser's fingers get their rounds
 * (browser/shell/touch.c, with libkeiland's scroller, gesture and motion
 * unchanged).  The main loop wakes every tenth of a millisecond here, as it
 * does when each round makes the page commit a frame, and the frames ask for
 * their scroll 60 times a second: a glide has one round for a frame, with the
 * place of that frame's time, and none in between.  A glide whose frames do
 * not come goes on by the clock, a rest wants no round, and a wait for an
 * answer looks at every wake.  A glide of an inner scroller, whose distances
 * the main loop gives the view, has the same rounds, also when the view
 * commits a frame only for a distance it was given.
 *
 * Built and run by tests/browser-touch-pace-host-test.sh.
 */

#include "shell/touch.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* How often the main loop wakes, how long a frame is, and how long the run is, in microseconds. */
#define TEST_WAKE_US	100U
#define TEST_FRAME_US	16700U
#define TEST_RUN_US	1002000U

/* The page: how far it scrolls and the view's height, in pixels. */
#define TEST_RANGE	100000.0
#define TEST_VIEW	800.0

/* The clock, which the cases move. */
static uint64_t now_us = 1000000U;

/* The fingers, their pace, and where their rounds put the page last. */
static struct shell_touch touch;
static struct shell_touch_pace pace;
static double placed;

/* Whether the view answers that the gesture moves an inner scroller, and whether the last round gave it a distance. */
static int inner;
static int gave;

/* The frames the view asks for: none, 60 a second, or one only after a round that moved something. */
#define TEST_FRAMES_NONE	0
#define TEST_FRAMES_STEADY	1
#define TEST_FRAMES_CHAINED	2

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void check(int condition, const char *name);
static int test_round(int input, float step);
static void test_glide_begin(void);
static unsigned test_run(int frames, unsigned *jumps);
static void case_one_round_for_a_frame(void);
static void case_no_frame_goes_by_the_clock(void);
static void case_rest_wants_no_round(void);
static void case_answer_is_looked_for(void);
static void case_inner_one_round_for_a_frame(int frames, const char *name);

/* The cases' clock. */
uint64_t
kl_clock_us(
	void)
{
	return now_us;
}

/* Counts a check and says one that failed. */
static void
check(
	int condition,
	const char *name)
{
	/* One that holds says nothing. */
	checks++;
	if (condition)
		return;

	/* One that failed is counted and named. */
	failures++;
	printf("FAIL: %s\n", name);
}

/* A wake of the main loop, with an input of the touch pad (its kind) or without one (0); reports whether the round ran. */
static int
test_round(
	int input,
	float step)
{
	struct shell_touch_event event;
	struct shell_touch_question question;
	double scroll;
	double overscroll;
	double dx;
	double dy;
	uint32_t gesture;
	int given;
	int ready;
	int moved;
	int due;
	int asked;

	/* The round is left out unless it is due. */
	ready = shell_touch_pace_ready(&pace, &touch, now_us);
	if (input == 0 && !ready)
		return 0;

	/* The page is where the last round put it. */
	shell_touch_layout(&touch, 1U, placed, TEST_RANGE, TEST_VIEW, 0);

	/* The input. */
	if (input != 0) {
		memset(&event, 0, sizeof(event));
		event.type = (unsigned)input;
		event.y = step;
		event.time = (uint32_t)(now_us / 1000U);
		event.arrival = now_us;
		shell_touch_event(&touch, &event);
	}

	/* The scroll of this time, and the time of the next round. */
	due = shell_touch_tick(&touch, now_us);
	moved = shell_touch_scroll(&touch, &scroll, &overscroll);
	if (moved)
		placed = scroll;

	/* An inner scroller's distance, which the main loop gives the view. */
	given = shell_touch_inner(&touch, &gesture, &dx, &dy);
	if (given) {
		placed += dy;
		moved = 1;
	}
	gave = moved;
	shell_touch_pace_set(&pace, &touch, due, moved, now_us);

	/* The view answers a question at once: the page's own scroll, or an inner scroller. */
	asked = shell_touch_question(&touch, &question);
	if (asked && inner)
		shell_touch_target(&touch, question.gesture, SHELL_TOUCH_ANSWER_INNER, 0.0, 0.0, 0.0, 0.0, 0.0, TEST_RANGE, TEST_VIEW, TEST_VIEW);
	else if (asked)
		shell_touch_target(&touch, question.gesture, SHELL_TOUCH_ANSWER_PAGE, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0);
	return 1;
}

/* The touch pad's fingers move the page fast for a tenth of a second and lift: it glides. */
static void
test_glide_begin(
	void)
{
	unsigned step;
	int error;

	/* A page at its top, and nothing due. */
	placed = 0.0;
	memset(&pace, 0, sizeof(pace));
	error = shell_touch_open(&touch);
	check(error == 0, "the gestures are made");

	/* The moves, 8 ms apart, and the lift. */
	for (step = 0U; step < 12U; step++) {
		(void)test_round(SHELL_TOUCH_PAD, 40.0f);
		now_us += 8000U;
	}
	(void)test_round(SHELL_TOUCH_PAD_STOP, 0.0f);
}

/* Lets the main loop wake for a second, with frames that ask or without; reports the rounds, and in *jumps the frames the page did not move for. */
static unsigned
test_run(
	int frames,
	unsigned *jumps)
{
	uint64_t end;
	uint64_t frame;
	double before;
	unsigned rounds;
	int ran;

	/* A wake every tenth of a millisecond. */
	rounds = 0U;
	*jumps = 0U;
	end = now_us + TEST_RUN_US;
	frame = now_us + TEST_FRAME_US;
	for (; now_us < end; now_us += TEST_WAKE_US) {
		/* A frame asks for its scroll, and is drawn at the one this wake places. */
		before = placed;
		if (frames != TEST_FRAMES_NONE && now_us >= frame) {
			frame += TEST_FRAME_US;
			if (frames == TEST_FRAMES_CHAINED && !gave)
				continue;
			shell_touch_pace_ask(&pace);
			ran = test_round(0, 0.0f);
			if (!ran || placed <= before)
				(*jumps)++;
			if (ran)
				rounds++;
			continue;
		}

		/* Any other wake. */
		ran = test_round(0, 0.0f);
		if (ran)
			rounds++;
	}
	return rounds;
}

/* Each frame of a glide has a round of its own, at its time. */
static void
case_one_round_for_a_frame(
	void)
{
	unsigned rounds;
	unsigned jumps;
	double begin;

	/* A second of a glide with 60 frames. */
	test_glide_begin();
	begin = placed;
	rounds = test_run(TEST_FRAMES_STEADY, &jumps);
	printf("rounds with frames: %u\n", rounds);
	check(rounds >= 59U && rounds <= 62U, "frames: one round for each");
	check(jumps == 0U, "frames: the page moves for each");
	check(placed > begin + 500.0, "frames: the page glides");
	shell_touch_close(&touch);
}

/* A glide whose frames are not drawn goes on, a few times a second. */
static void
case_no_frame_goes_by_the_clock(
	void)
{
	unsigned rounds;
	unsigned jumps;
	double begin;

	/* A second of a glide without a frame. */
	test_glide_begin();
	begin = placed;
	rounds = test_run(TEST_FRAMES_NONE, &jumps);
	printf("rounds without frames: %u\n", rounds);
	check(rounds >= 15U && rounds <= 25U, "no frames: the clock has the rounds");
	check(placed > begin + 500.0, "no frames: the page glides");
	shell_touch_close(&touch);
}

/* Nothing is due before a touch, nor after the glide rests. */
static void
case_rest_wants_no_round(
	void)
{
	unsigned jumps;
	unsigned second;
	int wait;

	/* Before the first touch. */
	memset(&pace, 0, sizeof(pace));
	wait = shell_touch_pace_wait(&pace, now_us);
	check(wait == -1, "rest: nothing is due before a touch");

	/* The glide ends within ten seconds. */
	test_glide_begin();
	for (second = 0U; second < 10U && pace.on; second++)
		(void)test_run(TEST_FRAMES_STEADY, &jumps);
	wait = shell_touch_pace_wait(&pace, now_us);
	check(wait == -1, "rest: nothing is due after the glide");

	/* A round asked for is due at once, and the clock's wait is rounded up. */
	shell_touch_pace_ask(&pace);
	wait = shell_touch_pace_wait(&pace, now_us);
	check(wait == 0, "rest: one asked for is due at once");
	shell_touch_pace_set(&pace, &touch, 16, 0, now_us);
	wait = shell_touch_pace_wait(&pace, now_us + 100U);
	check(wait == 16, "rest: one that moved nothing is due by the fingers' time");
	shell_touch_close(&touch);
}

/* While the view is asked which scroller a gesture moves, every wake looks for its answer. */
static void
case_answer_is_looked_for(
	void)
{
	int ready;
	int wait;

	/* A glide between two frames looks at nothing. */
	test_glide_begin();
	now_us += 1000U;
	(void)test_round(0, 0.0f);
	now_us += TEST_WAKE_US;
	shell_touch_pace_set(&pace, &touch, 16, 1, now_us);
	ready = shell_touch_pace_ready(&pace, &touch, now_us + TEST_WAKE_US);
	check(ready == 0, "answer: a glide waits for its frame");

	/* The question is open. */
	touch.target = SHELL_TOUCH_TARGET_ASKING;
	ready = shell_touch_pace_ready(&pace, &touch, now_us + TEST_WAKE_US);
	check(ready == 1, "answer: every wake looks for it");
	shell_touch_pace_set(&pace, &touch, 16, 1, now_us);
	wait = shell_touch_pace_wait(&pace, now_us);
	check(wait == 16, "answer: the wait for it is as long as before");
	shell_touch_close(&touch);
}

/* A glide of an inner scroller has a round for each frame, and moves it for each. */
static void
case_inner_one_round_for_a_frame(
	int frames,
	const char *name)
{
	unsigned rounds;
	unsigned jumps;
	double begin;
	char text[128];

	/* A second of a glide with the view's frames. */
	inner = 1;
	test_glide_begin();
	begin = placed;
	rounds = test_run(frames, &jumps);
	printf("rounds %s: %u\n", name, rounds);
	snprintf(text, sizeof(text), "%s: one round for each", name);
	check(rounds >= 59U && rounds <= 62U, text);
	snprintf(text, sizeof(text), "%s: the scroller moves for each", name);
	check(jumps == 0U, text);
	snprintf(text, sizeof(text), "%s: the scroller glides", name);
	check(placed > begin + 500.0, text);
	shell_touch_close(&touch);
	inner = 0;
}

/* Runs the cases and reports them. */
int
main(
	void)
{
	/* Runs each case with gestures of its own. */
	case_one_round_for_a_frame();
	case_no_frame_goes_by_the_clock();
	case_rest_wants_no_round();
	case_answer_is_looked_for();
	case_inner_one_round_for_a_frame(TEST_FRAMES_STEADY, "inner-frames");
	case_inner_one_round_for_a_frame(TEST_FRAMES_CHAINED, "inner-chain");

	/* Says that a check failed. */
	if (failures != 0U) {
		printf("browser-touch-pace-host-test: FAIL (%u checks, %u failed)\n", checks, failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("browser-touch-pace-host-test: PASS (%u checks, 0 failed)\n", checks);
	return 0;
}
