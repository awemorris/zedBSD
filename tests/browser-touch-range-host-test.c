/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of an inner scroller's lift: a glide whose range the view
 * finds only on the way, and a scroller that snaps, released to the view
 * (shell_touch_gliding, shell_touch_range, shell_touch_snaps and
 * shell_touch_released of userland/desktop/browser/
 * shell/touch.c, with libkeiland's scroller, gesture and motion unchanged): a
 * finger drags an inner scroller that seems to have no end and lets go.  When
 * the view then says the range ended, the glide stops there and the gesture is
 * over; while the finger is down no gesture is said to glide; and the range the
 * scroller has already changes nothing of the glide.  An inner scroller that
 * snaps does not glide: a finger's or a touch pad's lift ends its gesture with
 * the velocity of its scroll (20 pixels each 16 ms: 1250 a second).
 */

#include "shell/touch.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define ROUND_US	16000ULL
#define FAR		10000000.0

/* A round without an input. */
#define NOTHING		0xffffU

/* The rounds a glide may take to come to rest by itself. */
#define ROUNDS		400

/* The clock the touch reads, moved on by the test. */
static uint64_t now_us = 1000000;

/* How many checks failed. */
static int failures;

/* One run: the touch, the gesture the view was asked about, the distance the inner scroller got, the gestures ended, whether it snaps and the releases. */
struct run {
	struct shell_touch touch;
	uint32_t gesture;
	double inner;
	unsigned ended;
	int snaps;
	unsigned released;
	double velocity;
};

static void check(int condition, const char *text);
static void run_round(struct run *run, unsigned type, float y);
static void run_fling(struct run *run);
static void run_snap(struct run *run, unsigned move, unsigned lift);
static int run_rest(struct run *run);

uint64_t
kl_clock_us(void)
{
	return now_us;
}

/* Checks the three; the last line is PASS or FAIL. */
int
main(void)
{
	struct run run;
	double plain;
	double here;
	int rounds;
	int same;

	/* The glide by itself, for the others to be compared with. */
	run_fling(&run);
	check(shell_touch_gliding(&run.touch) == run.gesture, "the fling does not glide");
	here = run.inner;
	rounds = run_rest(&run);
	plain = run.inner;
	check(plain > here + 50.0 && rounds > 10, "the glide went nowhere");
	shell_touch_close(&run.touch);

	/* The range it has already, said each round, changes nothing. */
	run_fling(&run);
	for (same = 0; same < ROUNDS && shell_touch_gliding(&run.touch) != 0U; same++) {
		shell_touch_range(&run.touch, -FAR, FAR, -FAR, FAR);
		run_round(&run, NOTHING, 0.0f);
	}
	check(same == rounds, "the same range changed how long it glides");
	check(fabs(run.inner - plain) < 0.5, "the same range changed how far it glides");
	shell_touch_close(&run.touch);

	/* The range ends where the scroller is: the glide is over soon, hardly further, and the gesture ends. */
	run_fling(&run);
	run_round(&run, NOTHING, 0.0f);
	here = run.inner;
	shell_touch_range(&run.touch, -FAR, FAR, -FAR, 1.0);
	check(run.touch.inner_high_y >= here - 0.5, "the range ends behind the glide");
	rounds = run_rest(&run);
	check(rounds < ROUNDS / 4, "the glide goes on past its end");
	check(fabs(run.inner - here) < 1.0, "the scroller moved past its end");
	check(run.ended == 1U, "the gesture did not end");
	shell_touch_close(&run.touch);

	/* A finger that holds the scroller again: no gesture glides, so its range is left as it is. */
	run_fling(&run);
	run_round(&run, SHELL_TOUCH_DOWN, 400.0f);
	check(shell_touch_gliding(&run.touch) == 0U, "a held scroller glides");
	shell_touch_close(&run.touch);

	/* A finger lifts from a scroller that snaps: released once at the finger's speed, with what it moved, and nothing glides. */
	run_snap(&run, SHELL_TOUCH_MOTION, SHELL_TOUCH_UP);
	check(run.ended == 1U && run.released == 1U, "a finger's lift from a snapping scroller does not release it");
	check(fabs(run.velocity - 1250.0) < 1.0, "the finger's release has another speed");
	check(run.inner > 50.0, "what the finger moved did not reach the scroller");
	check(shell_touch_gliding(&run.touch) == 0U, "a snapping scroller glides after the finger");
	shell_touch_close(&run.touch);

	/* A touch pad's too, with all its moves. */
	run_snap(&run, SHELL_TOUCH_PAD, SHELL_TOUCH_PAD_STOP);
	check(run.ended == 1U && run.released == 1U, "a touch pad's lift from a snapping scroller does not release it");
	check(fabs(run.velocity - 1250.0) < 1.0, "the touch pad's release has another speed");
	check(fabs(run.inner - 240.0) < 0.5, "the touch pad's moves did not reach the scroller");
	check(shell_touch_gliding(&run.touch) == 0U, "a snapping scroller glides after the touch pad");
	shell_touch_close(&run.touch);

	/* Tells how it went. */
	if (failures != 0) {
		printf("FAIL %d\n", failures);
		return 1;
	}

	/* Succeeded. */
	printf("PASS\n");
	return 0;
}

/* Counts a check that failed, with what it says. */
static void
check(
	int condition,
	const char *text)
{
	if (condition)
		return;
	printf("not so: %s\n", text);
	failures++;
}

/* One round of the main loop with an input (NOTHING: none); the view answers at once that an inner scroller without an end has the gesture. */
static void
run_round(
	struct run *run,
	unsigned type,
	float y)
{
	struct shell_touch_event event;
	struct shell_touch_question question;
	struct shell_touch_page page;
	uint32_t gesture;
	double scroll;
	double overscroll;
	double dx;
	double dy;
	double vx;
	double vy;
	uint32_t ended;

	/* The page, whose scroll stays at its start, and the input. */
	shell_touch_layout(&run->touch, 1, 0.0, 5000.0, 800.0, 0);
	shell_touch_page_uses(&run->touch, 0);
	if (type != NOTHING) {
		memset(&event, 0, sizeof(event));
		event.type = type;
		event.id = 1;
		event.x = type == SHELL_TOUCH_PAD ? 0.0f : 100.0f;
		event.y = y;
		event.time = (uint32_t)(now_us / 1000U);
		event.arrival = now_us;
		shell_touch_event(&run->touch, &event);
	}

	/* The time, and what the program takes from the touch. */
	(void)shell_touch_tick(&run->touch, now_us);
	(void)shell_touch_scroll(&run->touch, &scroll, &overscroll);
	if (shell_touch_inner(&run->touch, &gesture, &dx, &dy))
		run->inner += dy;
	ended = shell_touch_ended(&run->touch);
	if (ended != 0U) {
		run->ended++;
		if (shell_touch_released(&run->touch, ended, &vx, &vy)) {
			run->released++;
			run->velocity = vy;
		}
	}
	while (shell_touch_take_page(&run->touch, &page))
		;

	/* The question which scroller the drag moves. */
	if (shell_touch_question(&run->touch, &question)) {
		run->gesture = question.gesture;
		shell_touch_target(&run->touch, question.gesture, SHELL_TOUCH_ANSWER_INNER, 0.0, 0.0, -FAR, FAR, -FAR, FAR, 300.0, 300.0);
		if (run->snaps)
			shell_touch_snaps(&run->touch, question.gesture);
	}
	now_us += ROUND_US;
}

/* Drags the inner scroller with a finger and lets it go in motion; no gesture glides before. */
static void
run_fling(
	struct run *run)
{
	float y;
	int index;

	memset(run, 0, sizeof(*run));
	check(shell_touch_open(&run->touch) == 0, "the touch does not open");
	now_us += 1000000;
	y = 600.0f;
	run_round(run, SHELL_TOUCH_DOWN, y);
	for (index = 0; index < 12; index++) {
		y -= 20.0f;
		run_round(run, SHELL_TOUCH_MOTION, y);
		check(shell_touch_gliding(&run->touch) == 0U, "a scroller under the finger glides");
	}
	run_round(run, SHELL_TOUCH_UP, y);
	check(run->inner > 50.0, "the inner scroller did not follow the finger");
}

/*
 * Scrolls a snapping inner scroller down by 12 moves of 20 pixels, with a finger (move MOTION, lift UP) or a touch pad
 * (PAD, PAD_STOP), and lifts it in motion.
 */
static void
run_snap(
	struct run *run,
	unsigned move,
	unsigned lift)
{
	float y;
	int index;

	memset(run, 0, sizeof(*run));
	run->snaps = 1;
	check(shell_touch_open(&run->touch) == 0, "the touch does not open");
	now_us += 1000000;
	y = 600.0f;
	if (move == SHELL_TOUCH_MOTION)
		run_round(run, SHELL_TOUCH_DOWN, y);
	for (index = 0; index < 12; index++) {
		y -= 20.0f;
		run_round(run, move, move == SHELL_TOUCH_PAD ? 20.0f : y);
	}
	run_round(run, lift, y);
	for (index = 0; index < 4; index++)
		run_round(run, NOTHING, 0.0f);
}

/* Runs rounds until no gesture glides: how many. */
static int
run_rest(
	struct run *run)
{
	int rounds;

	for (rounds = 0; rounds < ROUNDS && shell_touch_gliding(&run->touch) != 0U; rounds++)
		run_round(run, NOTHING, 0.0f);

	/* The last distance and the end are taken. */
	run_round(run, NOTHING, 0.0f);
	return rounds;
}
