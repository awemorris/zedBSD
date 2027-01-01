/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the judging of the windows' answers to the frame
 * callbacks (userland/desktop/wayland/frame-pace.c), with made-up times.
 *
 * At 60 Hz the interval is 16666 us.  A frame of the compositor's 5.8 ms
 * needs (5800 + 1000) / 16666 + 1 = 1 blank, so an answer shown after 2 is
 * late: queued when the window's 6 ms and the frame fit in 1 blank (6000 +
 * 5800 + 3000 = 14800), slow with 14 ms (14000 + 5800 + 3000 = 22800 need 2).
 * An answer of two intervals (33332) or more is not counted.  Three slow of
 * the last eight begin the early pace, which ends when fewer than three of the
 * last 32 would be slow without it, or with an answer a second after the last.
 * A frame's cost leaves the interval less itself and 2000 us to spare.
 */

#include "userland/desktop/wayland/frame-pace.h"

#include <stdio.h>
#include <string.h>

/* The refresh in millihertz and the interval the cases are shown at. */
#define REFRESH		60000U
#define INTERVAL	16666U

/* The compositor's time of the ordinary frames, in microseconds. */
#define COST		5800U

/* A telling's time the cases count from. */
#define TOLD		1000000U

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void check(unsigned long long got, unsigned long long want, const char *name);
static void frame(struct kwl_frame_pace *pace, struct kwl_frame_pace_counts *counts, unsigned app_us, unsigned blanks, unsigned cost_us, uint32_t refresh);
static void answer(struct kwl_frame_pace *pace, unsigned app_us, unsigned commit_us, uint32_t refresh);
static void case_fits(void);
static void case_queued(void);
static void case_slow(void);
static void case_alternate(void);
static void case_far(void);
static void case_two_answers(void);
static void case_long_frame(void);
static void case_refresh(void);
static void case_early_commit(void);
static void case_spare(void);
static void early_frame(struct kwl_frame_pace *pace, struct kwl_frame_pace_counts *counts, unsigned app_us, unsigned commit_us, unsigned cost_us);
static void case_early_goes_on(void);
static void case_early_ends(void);
static void case_early_sum(void);
static void case_early_rest(void);
static void case_early_other_pace(void);

/* Runs every case and reports. */
int
main(void)
{
	case_fits();
	case_queued();
	case_slow();
	case_alternate();
	case_far();
	case_two_answers();
	case_long_frame();
	case_refresh();
	case_early_commit();
	case_spare();
	case_early_goes_on();
	case_early_ends();
	case_early_sum();
	case_early_rest();
	case_early_other_pace();

	if (failures != 0U) {
		printf("wayland-frame-pace-host-test: FAIL (%u of %u)\n", failures, checks);
		return 1;
	}

	printf("wayland-frame-pace-host-test: PASS (%u checks)\n", checks);
	return 0;
}

/* One check of a value. */
static void
check(
	unsigned long long got,
	unsigned long long want,
	const char *name)
{
	checks++;
	if (got != want) {
		failures++;
		printf("FAIL %s: got %llu, want %llu\n", name, got, want);
	}
}

/* Gives an answer of a time, its commit after the telling by commit_us. */
static void
answer(
	struct kwl_frame_pace *pace,
	unsigned app_us,
	unsigned commit_us,
	uint32_t refresh)
{
	struct kwl_frame_pace_sample sample;

	sample.told_us = TOLD;
	sample.committed_us = TOLD + commit_us;
	sample.ready_us = TOLD + app_us;
	kwl_frame_pace_answered(pace, &sample, refresh);
}

/* One frame: an answer of app_us, taken by the frame, shown blanks after the telling. */
static void
frame(
	struct kwl_frame_pace *pace,
	struct kwl_frame_pace_counts *counts,
	unsigned app_us,
	unsigned blanks,
	unsigned cost_us,
	uint32_t refresh)
{
	struct kwl_frame_pace_sample sample;
	uint64_t interval;

	interval = 1000000000U / refresh;
	answer(pace, app_us, app_us / 2U, refresh);
	kwl_frame_pace_take(pace, &sample);
	kwl_frame_pace_shown(pace, &sample, cost_us, TOLD + blanks * interval, refresh, counts);
}

/* An answer that fits, shown after one blank, is on time. */
static void
case_fits(void)
{
	struct kwl_frame_pace pace;
	struct kwl_frame_pace_counts counts;
	unsigned index;

	memset(&pace, 0, sizeof(pace));
	memset(&counts, 0, sizeof(counts));
	for (index = 0U; index < 100U; index++)
		frame(&pace, &counts, 6000U, 1U, COST, REFRESH);
	check(counts.samples, 100U, "fits samples");
	check(counts.queued, 0U, "fits queued");
	check(counts.slow, 0U, "fits slow");
	check(counts.entered, 0U, "fits entered");
	check(counts.app_us, 600000U, "fits app sum");
	check(counts.cpu_us, 300000U, "fits cpu sum");
	check(counts.frame_us, 580000U, "fits frame sum");
}

/* A fitting answer shown after two blanks was queued. */
static void
case_queued(void)
{
	struct kwl_frame_pace pace;
	struct kwl_frame_pace_counts counts;

	memset(&pace, 0, sizeof(pace));
	memset(&counts, 0, sizeof(counts));
	frame(&pace, &counts, 6000U, 2U, COST, REFRESH);
	check(counts.samples, 1U, "queued samples");
	check(counts.queued, 1U, "queued queued");
	check(counts.slow, 0U, "queued slow");
}

/* Ten slow answers: the third begins the early pace, whose answers are not counted as late. */
static void
case_slow(void)
{
	struct kwl_frame_pace pace;
	struct kwl_frame_pace_counts counts;
	unsigned index;

	memset(&pace, 0, sizeof(pace));
	memset(&counts, 0, sizeof(counts));
	for (index = 1U; index <= 10U; index++) {
		frame(&pace, &counts, 14000U, 2U, COST, REFRESH);
		check(counts.entered, index < 3U ? 0U : 1U, "slow entered at");
		check(pace.early, index < 3U ? 0U : 1U, "slow early from");
	}

	check(counts.samples, 10U, "slow samples");
	check(counts.slow, 3U, "slow slow");
	check(counts.early, 7U, "slow early");
	check(counts.queued, 0U, "slow queued");
}

/* Slow and on time by turns: three slow only by the fifth frame. */
static void
case_alternate(void)
{
	struct kwl_frame_pace pace;
	struct kwl_frame_pace_counts counts;
	unsigned index;

	memset(&pace, 0, sizeof(pace));
	memset(&counts, 0, sizeof(counts));
	for (index = 1U; index <= 8U; index++) {
		if (index % 2U == 1U)
			frame(&pace, &counts, 14000U, 2U, COST, REFRESH);
		else
			frame(&pace, &counts, 6000U, 1U, COST, REFRESH);
		check(counts.entered, index < 5U ? 0U : 1U, "alternate entered");
	}

	check(counts.slow, 3U, "alternate slow");
}

/* An answer of two intervals or more is not an answer. */
static void
case_far(void)
{
	struct kwl_frame_pace pace;
	struct kwl_frame_pace_counts counts;
	struct kwl_frame_pace_sample sample;

	memset(&pace, 0, sizeof(pace));
	memset(&counts, 0, sizeof(counts));
	answer(&pace, 34000U, 100U, REFRESH);
	kwl_frame_pace_take(&pace, &sample);
	check(sample.told_us, 0U, "far kept");
	kwl_frame_pace_shown(&pace, &sample, COST, TOLD + 3U * INTERVAL, REFRESH, &counts);
	check(counts.samples, 0U, "far samples");

	/* Just under two intervals is counted. */
	answer(&pace, 33000U, 100U, REFRESH);
	kwl_frame_pace_take(&pace, &sample);
	check(sample.told_us, TOLD, "near kept");

	/* A frame whose completion was not heard of is not counted. */
	kwl_frame_pace_shown(&pace, &sample, 0U, TOLD + 3U * INTERVAL, REFRESH, &counts);
	check(counts.samples, 0U, "no cost samples");
}

/* The slowest of the answers before a frame is the one it shows, whichever came first. */
static void
case_two_answers(void)
{
	struct kwl_frame_pace pace;
	struct kwl_frame_pace_sample sample;

	memset(&pace, 0, sizeof(pace));
	answer(&pace, 3000U, 100U, REFRESH);
	answer(&pace, 12000U, 100U, REFRESH);
	kwl_frame_pace_take(&pace, &sample);
	check(sample.ready_us - sample.told_us, 12000U, "slower second");
	answer(&pace, 12000U, 100U, REFRESH);
	answer(&pace, 3000U, 100U, REFRESH);
	kwl_frame_pace_take(&pace, &sample);
	check(sample.ready_us - sample.told_us, 12000U, "slower first");

	/* Taken once. */
	kwl_frame_pace_take(&pace, &sample);
	check(sample.told_us, 0U, "taken once");
}

/* A compositor's time of more than an interval needs two blanks by itself. */
static void
case_long_frame(void)
{
	struct kwl_frame_pace pace;
	struct kwl_frame_pace_counts counts;

	memset(&pace, 0, sizeof(pace));
	memset(&counts, 0, sizeof(counts));
	frame(&pace, &counts, 200U, 2U, 17500U, REFRESH);
	check(counts.samples, 1U, "long samples");
	check(counts.queued, 0U, "long queued");
	check(counts.slow, 0U, "long slow");
}

/* Another refresh forgets the bits and the answer kept; no refresh counts nothing. */
static void
case_refresh(void)
{
	struct kwl_frame_pace pace;
	struct kwl_frame_pace_counts counts;
	struct kwl_frame_pace_sample sample;

	memset(&pace, 0, sizeof(pace));
	memset(&counts, 0, sizeof(counts));

	/* Two slow at 60 Hz, then slow ones at 120 Hz (8333 us): three of those are needed again. */
	frame(&pace, &counts, 14000U, 2U, COST, REFRESH);
	frame(&pace, &counts, 14000U, 2U, COST, REFRESH);
	frame(&pace, &counts, 14000U, 2U, COST, 120000U);
	check(counts.entered, 0U, "refresh keeps no bits");
	frame(&pace, &counts, 14000U, 2U, COST, 120000U);
	frame(&pace, &counts, 14000U, 2U, COST, 120000U);
	check(counts.entered, 1U, "refresh enters anew");

	/* An answer kept at one refresh is gone at another. */
	answer(&pace, 12000U, 100U, REFRESH);
	answer(&pace, 5000U, 100U, 120000U);
	kwl_frame_pace_take(&pace, &sample);
	check(sample.ready_us - sample.told_us, 5000U, "refresh drops the answer");

	/* No refresh. */
	memset(&counts, 0, sizeof(counts));
	answer(&pace, 6000U, 100U, 0U);
	kwl_frame_pace_take(&pace, &sample);
	check(sample.told_us, 0U, "no refresh answer");
	sample.told_us = TOLD;
	sample.committed_us = TOLD;
	sample.ready_us = TOLD + 6000U;
	kwl_frame_pace_shown(&pace, &sample, COST, TOLD + INTERVAL, 0U, &counts);
	check(counts.samples, 0U, "no refresh shown");
}

/* A commit that arrived before the telling has no time of its own. */
static void
case_early_commit(void)
{
	struct kwl_frame_pace pace;
	struct kwl_frame_pace_sample sample;
	struct kwl_frame_pace_sample early;

	memset(&pace, 0, sizeof(pace));
	early.told_us = TOLD;
	early.committed_us = TOLD - 3000U;
	early.ready_us = TOLD + 6000U;
	kwl_frame_pace_answered(&pace, &early, REFRESH);
	kwl_frame_pace_take(&pace, &sample);
	check(sample.committed_us - sample.told_us, 0U, "early commit");

	/* Taken before it was told: the times are the wrong way round. */
	early.ready_us = TOLD - 1000U;
	kwl_frame_pace_answered(&pace, &early, REFRESH);
	kwl_frame_pace_take(&pace, &sample);
	check(sample.told_us, 0U, "backwards");
}

/* What the compositor's frames leave of the interval: the dearest counts at once, and is forgotten slowly. */
static void
case_spare(void)
{
	struct kwl_frame_pace pace;

	/* Nothing measured, nothing promised. */
	memset(&pace, 0, sizeof(pace));
	check(kwl_frame_pace_spare(&pace), 0U, "spare before a frame");
	kwl_frame_pace_cost(&pace, COST, 0U);
	check(kwl_frame_pace_spare(&pace), 0U, "spare with no refresh");

	/* A frame, a dearer one, and a cheaper one: an eighth of the way back (8800 - 3000 / 8 = 8425). */
	kwl_frame_pace_cost(&pace, COST, REFRESH);
	check(kwl_frame_pace_spare(&pace), INTERVAL - 2000U - COST, "spare");
	kwl_frame_pace_cost(&pace, 8800U, REFRESH);
	check(kwl_frame_pace_spare(&pace), INTERVAL - 2000U - 8800U, "spare after a dear frame");
	kwl_frame_pace_cost(&pace, COST, REFRESH);
	check(kwl_frame_pace_spare(&pace), INTERVAL - 2000U - 8425U, "spare after a cheap frame");

	/* A frame that fills the interval but for the margin leaves nothing; another refresh starts anew. */
	kwl_frame_pace_cost(&pace, INTERVAL - 2000U, REFRESH);
	check(kwl_frame_pace_spare(&pace), 0U, "spare of a full interval");
	kwl_frame_pace_cost(&pace, 3000U, 120000U);
	check(kwl_frame_pace_spare(&pace), 8333U - 2000U - 3000U, "spare at another refresh");

	/* Three tenths of the interval are the least: 4999 us of 16666, 2499 us of 8333. */
	memset(&pace, 0, sizeof(pace));
	kwl_frame_pace_cost(&pace, INTERVAL - 2000U - 4999U, REFRESH);
	check(kwl_frame_pace_spare(&pace), 4999U, "the least spare");
	kwl_frame_pace_cost(&pace, INTERVAL - 2000U - 4998U, REFRESH);
	check(kwl_frame_pace_spare(&pace), 0U, "less than the least");
	kwl_frame_pace_cost(&pace, 8333U - 2000U - 2499U, 120000U);
	check(kwl_frame_pace_spare(&pace), 2499U, "the least at another refresh");
	kwl_frame_pace_cost(&pace, 8333U - 2000U - 2498U, 120000U);
	check(kwl_frame_pace_spare(&pace), 0U, "less than the least at another refresh");

	/* The refresh lost: nothing is promised, and its coming back starts anew. */
	kwl_frame_pace_cost(&pace, COST, REFRESH);
	kwl_frame_pace_cost(&pace, COST, 0U);
	check(kwl_frame_pace_spare(&pace), 0U, "spare with the refresh lost");
	kwl_frame_pace_cost(&pace, 3000U, REFRESH);
	check(kwl_frame_pace_spare(&pace), INTERVAL - 2000U - 3000U, "spare with the refresh back");
}

/* One frame at a pace already early: its answer, told as the frame before was drawn, is shown two blanks later. */
static void
early_frame(
	struct kwl_frame_pace *pace,
	struct kwl_frame_pace_counts *counts,
	unsigned app_us,
	unsigned commit_us,
	unsigned cost_us)
{
	struct kwl_frame_pace_sample sample;

	answer(pace, app_us, commit_us, REFRESH);
	kwl_frame_pace_take(pace, &sample);
	kwl_frame_pace_shown(pace, &sample, cost_us, TOLD + 2U * INTERVAL, REFRESH, counts);
}

/* Times that do not fit one after the other stay early, however many frames come. */
static void
case_early_goes_on(void)
{
	struct kwl_frame_pace pace;
	struct kwl_frame_pace_counts counts;
	unsigned index;

	/* The window's 10.5 ms and the frame's 9.1 ms need two blanks: early at the third. */
	memset(&pace, 0, sizeof(pace));
	memset(&counts, 0, sizeof(counts));
	for (index = 0U; index < 3U; index++)
		frame(&pace, &counts, 10500U, 2U, 9100U, REFRESH);
	check(pace.early, 1U, "goes on: begins");

	/* A commit after 6 ms and an image after 14: 14000 + 6000 + 3000 need two blanks at the ordinary pace. */
	for (index = 0U; index < 200U; index++)
		early_frame(&pace, &counts, 14000U, 6000U, 9000U);
	check(pace.early, 1U, "goes on: early");
	check(counts.early, 200U, "goes on: frames");
	check(counts.entered, 1U, "goes on: entered once");

	/* Another refresh, or none, ends it. */
	kwl_frame_pace_cost(&pace, COST, 120000U);
	check(pace.early, 0U, "goes on: another refresh");
}

/* Times that fit end the early pace after the thirtieth frame, a slow one or two among them or not. */
static void
case_early_ends(void)
{
	struct kwl_frame_pace pace;
	struct kwl_frame_pace_counts counts;
	unsigned index;

	memset(&pace, 0, sizeof(pace));
	memset(&counts, 0, sizeof(counts));
	for (index = 0U; index < 3U; index++)
		frame(&pace, &counts, 14000U, 2U, COST, REFRESH);

	/* An image after 6 ms, its commit after 3: 6000 + 3000 + 3000 fit in one blank. */
	for (index = 0U; index < 29U; index++)
		early_frame(&pace, &counts, 6000U, 3000U, COST);
	check(pace.early, 1U, "ends: not yet");
	early_frame(&pace, &counts, 6000U, 3000U, COST);
	check(pace.early, 0U, "ends: after thirty");

	/* The eight start anew: two slow do not begin it again. */
	frame(&pace, &counts, 14000U, 2U, COST, REFRESH);
	frame(&pace, &counts, 14000U, 2U, COST, REFRESH);
	check(pace.early, 0U, "ends: two slow");
	frame(&pace, &counts, 14000U, 2U, COST, REFRESH);
	check(pace.early, 1U, "ends: three slow");

	/* One that would be slow in every sixteen does not keep it. */
	for (index = 1U; index <= 32U; index++)
		early_frame(&pace, &counts, index % 16U == 0U ? 14000U : 6000U, 3000U, COST);
	check(pace.early, 0U, "ends: two slow of the last 32");
}

/* What the two would take one after the other: the longer of the answer and the frame, and the shorter of the commit's time and the frame. */
static void
case_early_sum(void)
{
	struct kwl_frame_pace pace;
	struct kwl_frame_pace_counts counts;
	unsigned index;

	/* An answer of 6 ms in a frame of 11, its commit after 5: 11000 + 5000 + 3000 do not fit. */
	memset(&pace, 0, sizeof(pace));
	memset(&counts, 0, sizeof(counts));
	pace.refresh_mhz = REFRESH;
	pace.early = 1U;
	pace.slow = ~0U;
	pace.answered_us = TOLD;
	for (index = 0U; index < 64U; index++)
		early_frame(&pace, &counts, 6000U, 5000U, 11000U);
	check(pace.early, 1U, "sum: the frame is the longer");

	/* An answer of 7.5 ms, its commit after 7, in a frame of 4: 7500 + 4000 + 3000 fit. */
	for (index = 0U; index < 32U; index++)
		early_frame(&pace, &counts, 7500U, 7000U, 4000U);
	check(pace.early, 0U, "sum: the frame is the shorter");
}

/* An answer a second after the last one ends the early pace, also one too long to count; a shorter rest does not. */
static void
case_early_rest(void)
{
	struct kwl_frame_pace pace;
	struct kwl_frame_pace_counts counts;
	struct kwl_frame_pace_sample sample;
	unsigned index;

	memset(&pace, 0, sizeof(pace));
	memset(&counts, 0, sizeof(counts));
	for (index = 0U; index < 3U; index++)
		frame(&pace, &counts, 14000U, 2U, COST, REFRESH);

	/* Told once at the last frame, answered 0.9 s after the last answer: too long to count, and still early. */
	memset(&sample, 0, sizeof(sample));
	sample.told_us = TOLD + 2U * INTERVAL;
	sample.committed_us = TOLD + 14000U + 900000U;
	sample.ready_us = sample.committed_us;
	kwl_frame_pace_answered(&pace, &sample, REFRESH);
	check(pace.early, 1U, "rest: 0.9 s");

	/* A second. */
	sample.committed_us = TOLD + 14000U + 1000000U;
	sample.ready_us = sample.committed_us;
	kwl_frame_pace_answered(&pace, &sample, REFRESH);
	check(pace.early, 0U, "rest: a second");
	check(pace.slow, 0U, "rest: the eight anew");
}

/* A frame drawn at the other pace than the one it is shown at is counted, and judges neither. */
static void
case_early_other_pace(void)
{
	struct kwl_frame_pace pace;
	struct kwl_frame_pace_counts counts;
	struct kwl_frame_pace_sample before;
	struct kwl_frame_pace_sample during;
	unsigned index;

	/* Two slow, and a frame drawn before the third is shown. */
	memset(&pace, 0, sizeof(pace));
	memset(&counts, 0, sizeof(counts));
	frame(&pace, &counts, 14000U, 2U, COST, REFRESH);
	frame(&pace, &counts, 14000U, 2U, COST, REFRESH);
	answer(&pace, 14000U, 3000U, REFRESH);
	kwl_frame_pace_take(&pace, &before);
	frame(&pace, &counts, 14000U, 2U, COST, REFRESH);
	check(pace.early, 1U, "other: begins");
	kwl_frame_pace_shown(&pace, &before, COST, TOLD + 2U * INTERVAL, REFRESH, &counts);
	check(counts.early, 0U, "other: not an early frame");
	check(pace.slow, ~0U, "other: judges nothing");

	/* A frame drawn early and shown after the pace ended. */
	answer(&pace, 14000U, 3000U, REFRESH);
	kwl_frame_pace_take(&pace, &during);
	for (index = 0U; index < 32U; index++)
		early_frame(&pace, &counts, 6000U, 3000U, COST);
	check(pace.early, 0U, "other: ends");
	kwl_frame_pace_shown(&pace, &during, COST, TOLD + 2U * INTERVAL, REFRESH, &counts);
	check(pace.slow & 1U, 0U, "other: not slow");
	check(counts.slow, 3U, "other: slow");
}
