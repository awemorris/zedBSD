/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the browser's mouse wheel gesture (browser/shell/touch.c, with
 * libkeiland's scroller, gesture and motion unchanged): the turns wait for
 * the view's answer, which scroller the wheel moves; the page's scroll is
 * placed by them (and the page told of the turns after it) when the answer
 * is the page's, or when it was not given in time; an inner scroller or a
 * page that may stop the wheel is the view's, the turns held included; a
 * late answer of that kind (within 2 s of the question, also after the
 * gesture's pause, and for the next gestures there that went on with the
 * question) takes the turns placed back to the view; an answer for the
 * page's scroll shortens the next gesture's wait there to 80 ms; a
 * pause, another place or another page begins another gesture.  The
 * expected numbers are worked out from the design, not read from the code's
 * output.
 *
 * cc -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *    -Iapps/keiland/include -Iuserland/desktop/browser \
 *    tests/browser-touch-wheel-host-test.c \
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

#define DOCUMENT	5000.0
#define VIEW		800.0
#define ROUND_US	16000ULL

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

/* One run: the page's scroll as the touch placed it, what the view was asked and given, and the page's notices. */
struct env {
	struct shell_touch touch;
	double scroll;
	unsigned token;

	/* The view's answer (-1: none yet; else SHELL_TOUCH_ANSWER_*), given once now_us reaches answer_at. */
	int answer;
	uint64_t answer_at;

	/* The questions made, the ends told, the notices and the turns for the view. */
	unsigned questions;
	unsigned ends;
	double notified;
	unsigned notices;
	double engine;
	unsigned engines;
};

static void
env_open(struct env *env, int answer, uint64_t delay)
{
	memset(env, 0, sizeof(*env));
	CHECK(shell_touch_open(&env->touch) == 0, "open");
	env->token = 1;
	env->answer = answer;
	now_us += 10000000;
	env->answer_at = now_us + delay;
}

static void
env_close(struct env *env)
{
	shell_touch_close(&env->touch);
}

/* One round of the main loop, as the shell runs it. */
static void
round_once(struct env *env)
{
	struct shell_touch_question question;
	uint32_t gesture;
	double scroll;
	double overscroll;
	double dx;
	double dy;
	float x;
	float y;

	shell_touch_layout(&env->touch, env->token, env->scroll, DOCUMENT, VIEW, 0);
	gesture = shell_touch_asking(&env->touch);
	if (gesture != 0U && env->answer >= 0 && now_us >= env->answer_at)
		shell_touch_target(&env->touch, gesture, env->answer, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0);
	(void)shell_touch_tick(&env->touch, now_us);
	if (shell_touch_scroll(&env->touch, &scroll, &overscroll)) {
		env->scroll = scroll;
		CHECK(overscroll == 0.0, "no stretch");
	}
	if (shell_touch_wheel_notify(&env->touch, &x, &y, &dx, &dy)) {
		env->notified += dy;
		env->notices++;
	}
	if (shell_touch_wheel_engine(&env->touch, &x, &y, &dx, &dy)) {
		env->engine += dy;
		env->engines++;
	}
	if (shell_touch_ended(&env->touch) != 0U)
		env->ends++;
	if (shell_touch_question(&env->touch, &question))
		env->questions++;
	now_us += ROUND_US;
}

/* A turn of the wheel at a place, taken in by the round that follows. */
static void
turn(struct env *env, double dy, float x, float y)
{
	shell_touch_wheel(&env->touch, 0.0, dy, x, y, now_us);
	round_once(env);
}

static void
rounds(struct env *env, unsigned count)
{
	while (count-- > 0U)
		round_once(env);
}

int
main(void)
{
	struct env env;
	double before;

	/* The page's answer in the next round: the first turn waits for it, then the page's scroll moves by the turns. */
	env_open(&env, SHELL_TOUCH_ANSWER_PAGE, 0);
	turn(&env, 45.0, 400.0f, 300.0f);
	CHECK(env.questions == 1U, "asked once: %u", env.questions);
	CHECK(env.scroll == 0.0, "a turn waits for the answer: %.0f", env.scroll);
	turn(&env, 45.0, 400.0f, 300.0f);
	CHECK(env.scroll == 90.0, "both turns scroll: %.0f", env.scroll);
	CHECK(env.notified == 90.0, "the page is told of both: %.0f", env.notified);
	CHECK(env.engines == 0U, "the view scrolls nothing");
	turn(&env, 45.0, 403.0f, 298.0f);
	CHECK(env.scroll == 135.0, "a turn in the gesture scrolls at once: %.0f", env.scroll);
	CHECK(env.questions == 1U, "no new question: %u", env.questions);
	CHECK(env.ends == 1U, "the answered gesture ended for the view once: %u", env.ends);
	env_close(&env);

	/* The wheel the other way, and at the top: inside the document. */
	env_open(&env, SHELL_TOUCH_ANSWER_PAGE, 0);
	turn(&env, -45.0, 400.0f, 300.0f);
	turn(&env, -45.0, 400.0f, 300.0f);
	CHECK(env.scroll == 0.0, "not above the top: %.0f", env.scroll);
	env_close(&env);

	/* An inner scroller or a page that may stop the wheel is the view's, with the turn that waited. */
	env_open(&env, SHELL_TOUCH_ANSWER_INNER, 0);
	turn(&env, 45.0, 400.0f, 300.0f);
	turn(&env, 45.0, 400.0f, 300.0f);
	CHECK(env.scroll == 0.0, "the page's scroll is not placed: %.0f", env.scroll);
	CHECK(env.engine == 90.0, "the view has both turns: %.0f", env.engine);
	CHECK(env.notices == 0U, "no notice");
	env_close(&env);
	env_open(&env, SHELL_TOUCH_ANSWER_HELD, 0);
	turn(&env, 45.0, 400.0f, 300.0f);
	turn(&env, 45.0, 400.0f, 300.0f);
	CHECK(env.scroll == 0.0 && env.engine == 90.0, "held: the view has the turns: %.0f %.0f", env.scroll, env.engine);
	env_close(&env);

	/* No answer in time: the page's scroll after 150 ms, the held turns with it. */
	env_open(&env, SHELL_TOUCH_ANSWER_PAGE, 10000000);
	turn(&env, 45.0, 400.0f, 300.0f);
	rounds(&env, 5);
	CHECK(env.scroll == 0.0, "still waiting at 80 ms: %.0f", env.scroll);
	rounds(&env, 6);
	CHECK(env.scroll == 45.0, "the page's scroll after the wait: %.0f", env.scroll);
	turn(&env, 45.0, 400.0f, 300.0f);
	CHECK(env.scroll == 90.0, "then at once: %.0f", env.scroll);
	env_close(&env);

	/* A gesture there a moment after one the view answered for the page's scroll waits 80 ms, then places; a later answer that it holds takes the turn back. */
	env_open(&env, SHELL_TOUCH_ANSWER_PAGE, 0);
	turn(&env, 45.0, 400.0f, 300.0f);
	turn(&env, 45.0, 400.0f, 300.0f);
	now_us += 600000;
	round_once(&env);
	before = env.scroll;
	env.answer = -1;
	turn(&env, 45.0, 404.0f, 300.0f);
	CHECK(env.scroll == before, "a known place still waits a little: %.0f", env.scroll);
	CHECK(env.questions == 2U, "the view is asked again: %u", env.questions);
	rounds(&env, 4);
	CHECK(env.scroll == before, "still waiting at 80 ms: %.0f", env.scroll);
	rounds(&env, 2);
	CHECK(env.scroll == before + 45.0, "then scrolls without the answer: %.0f", env.scroll);
	CHECK(env.notified == 90.0, "the page is not told of it before the answer: %.0f", env.notified);
	env.answer = SHELL_TOUCH_ANSWER_HELD;
	rounds(&env, 1);
	CHECK(env.scroll == before, "the answer that it holds takes the turn back: %.0f", env.scroll);
	CHECK(env.engine == 45.0, "and the view has it: %.0f", env.engine);
	turn(&env, 45.0, 404.0f, 300.0f);
	CHECK(env.engine == 90.0 && env.scroll == before, "the turns after go to the view: %.0f %.0f", env.engine, env.scroll);
	CHECK(env.notified == 90.0, "the page heard no notice of them: %.0f", env.notified);
	env_close(&env);

	/* After the page scrolled, a known place over an inner scroller: the answer in the next round has the turn before it is placed. */
	env_open(&env, SHELL_TOUCH_ANSWER_PAGE, 0);
	turn(&env, 45.0, 400.0f, 300.0f);
	turn(&env, 45.0, 400.0f, 300.0f);
	now_us += 600000;
	round_once(&env);
	before = env.scroll;
	env.answer = SHELL_TOUCH_ANSWER_INNER;
	turn(&env, 45.0, 400.0f, 300.0f);
	rounds(&env, 1);
	CHECK(env.scroll == before && env.engine == 45.0, "the inner scroller's: %.0f %.0f", env.scroll, env.engine);
	env_close(&env);

	/* A busy page's late answer that it holds: the turns placed meanwhile go back to the view, and the rest follow. */
	env_open(&env, SHELL_TOUCH_ANSWER_HELD, 400000);
	turn(&env, 45.0, 400.0f, 300.0f);
	rounds(&env, 5);
	turn(&env, 45.0, 400.0f, 300.0f);
	rounds(&env, 5);
	turn(&env, 45.0, 400.0f, 300.0f);
	rounds(&env, 5);
	CHECK(env.scroll == 135.0, "placed while the answer is late: %.0f", env.scroll);
	CHECK(env.notices == 0U, "no notice before the answer: %u", env.notices);
	turn(&env, 45.0, 400.0f, 300.0f);
	rounds(&env, 7);
	CHECK(env.scroll == 0.0, "the late answer takes them back: %.0f", env.scroll);
	CHECK(env.engine == 180.0, "the view has every turn: %.0f", env.engine);
	turn(&env, 45.0, 400.0f, 300.0f);
	CHECK(env.scroll == 0.0 && env.engine == 225.0, "and the next one: %.0f %.0f", env.scroll, env.engine);
	CHECK(env.notices == 0U, "never a notice: %u", env.notices);
	env_close(&env);

	/* The answer after the gesture's pause still takes the turns back. */
	env_open(&env, SHELL_TOUCH_ANSWER_HELD, 1000000);
	turn(&env, 45.0, 400.0f, 300.0f);
	turn(&env, 45.0, 400.0f, 300.0f);
	rounds(&env, 30);
	CHECK(env.scroll == 90.0, "placed after the wait: %.0f", env.scroll);
	rounds(&env, 40);
	CHECK(env.scroll == 0.0 && env.engine == 90.0, "taken back after the pause: %.0f %.0f", env.scroll, env.engine);
	CHECK(env.notices == 0U, "no notice: %u", env.notices);
	env_close(&env);

	/* Bursts with pauses over a busy page: the next gestures there go on with the open question, and its late answer that it holds takes all of them back. */
	env_open(&env, SHELL_TOUCH_ANSWER_HELD, 1500000);
	turn(&env, 45.0, 400.0f, 300.0f);
	turn(&env, 45.0, 400.0f, 300.0f);
	rounds(&env, 30);
	turn(&env, 45.0, 402.0f, 300.0f);
	turn(&env, 45.0, 402.0f, 300.0f);
	rounds(&env, 30);
	turn(&env, 45.0, 400.0f, 301.0f);
	turn(&env, 45.0, 400.0f, 301.0f);
	rounds(&env, 4);
	CHECK(env.scroll == 270.0, "the three bursts placed: %.0f", env.scroll);
	CHECK(env.questions == 1U && env.notices == 0U, "one question, no notice: %u %u", env.questions, env.notices);
	rounds(&env, 40);
	CHECK(env.scroll == 0.0 && env.engine == 270.0, "all taken back: %.0f %.0f", env.scroll, env.engine);
	CHECK(env.notices == 0U, "never a notice: %u", env.notices);
	env_close(&env);

	/* A burst far from the place the open question was asked for lets it go: the page keeps the first burst. */
	env_open(&env, SHELL_TOUCH_ANSWER_HELD, 1500000);
	turn(&env, 45.0, 400.0f, 300.0f);
	rounds(&env, 30);
	turn(&env, 45.0, 600.0f, 300.0f);
	CHECK(env.questions == 2U && env.notified == 45.0, "asked again, the first burst told: %u %.0f", env.questions, env.notified);
	env_close(&env);

	/* No answer at all: after 2 s the question is let go, and the page keeps the turns and is told of them. */
	env_open(&env, -1, 0);
	turn(&env, 45.0, 400.0f, 300.0f);
	rounds(&env, 30);
	CHECK(env.scroll == 45.0 && env.notices == 0U, "placed, not told yet: %.0f %u", env.scroll, env.notices);
	rounds(&env, 110);
	CHECK(env.scroll == 45.0 && env.notified == 45.0, "let go: kept and told: %.0f %.0f", env.scroll, env.notified);
	CHECK(env.ends == 1U, "the view is told the question is over: %u", env.ends);
	env_close(&env);

	/* Another place, or another page, asks again. */
	env_open(&env, SHELL_TOUCH_ANSWER_PAGE, 0);
	turn(&env, 45.0, 400.0f, 300.0f);
	turn(&env, 45.0, 400.0f, 300.0f);
	turn(&env, 45.0, 500.0f, 300.0f);
	CHECK(env.questions == 2U, "another place: asked again: %u", env.questions);
	env.token = 2;
	env.scroll = 0.0;
	turn(&env, 45.0, 500.0f, 300.0f);
	CHECK(env.questions == 3U, "another page: asked again: %u", env.questions);
	env_close(&env);

	/* A page that does not scroll is the view's. */
	env_open(&env, SHELL_TOUCH_ANSWER_PAGE, 0);
	shell_touch_wheel(&env.touch, 0.0, 45.0, 400.0f, 300.0f, now_us);
	shell_touch_layout(&env.touch, 1, 0.0, 0.0, VIEW, 0);
	(void)shell_touch_tick(&env.touch, now_us);
	CHECK(env.touch.wheel_engine && env.touch.wheel_engine_dy == 45.0, "a page of no range: the view's");
	env_close(&env);

	/* Fingers on the screen keep the wheel from the scroller. */
	env_open(&env, SHELL_TOUCH_ANSWER_PAGE, 0);
	{
		struct shell_touch_event down;

		memset(&down, 0, sizeof(down));
		down.type = SHELL_TOUCH_DOWN;
		down.id = 1;
		down.x = 100.0f;
		down.y = 100.0f;
		down.time = (uint32_t)(now_us / 1000U);
		down.arrival = now_us;
		shell_touch_layout(&env.touch, 1, 0.0, DOCUMENT, VIEW, 0);
		shell_touch_event(&env.touch, &down);
	}
	turn(&env, 45.0, 400.0f, 300.0f);
	CHECK(env.engine == 45.0 && env.questions == 0U, "a finger down: the view's turn, no question: %.0f %u", env.engine, env.questions);
	env_close(&env);

	if (failures != 0) {
		printf("FAIL (%d)\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}
