/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Judging the answers to the frame callbacks (frame-pace.h).  With T the
 * refresh interval, A the window's time and C the compositor's, the blanks
 * from the telling to the shown (rounded) are late when more than the
 * (C + margin) / T + 1 that C alone needs: queued if A + C fits in as many,
 * slow if not.
 */

#include "frame-pace.h"

#include <string.h>

/* The margins in microseconds: one for the compositor alone, one for both (a window that answers has its own delays). */
#define PACE_COST_MARGIN_US	1000U
#define PACE_BOTH_MARGIN_US	3000U

/* What a frame leaves unused before the blank it is for, in microseconds: its flip, and the threads' waking. */
#define PACE_SPARE_MARGIN_US	2000U

/*
 * The least of the interval worth waiting in, in tenths: 5 ms at 60 Hz.  The
 * frames of a slow GPU that leave less miss the blank as soon as the windows'
 * drawing or the present takes longer, and held one by one they then come out
 * at every other blank or later.
 */
#define PACE_SPARE_LEAST	3U

/* A frame cheaper than the cost kept lowers it by this part of the difference. */
#define PACE_COST_FALL		8U

/* How many of the last eight answers have to be slow for the early pace, and of the last 32 at it for it to go on. */
#define PACE_ENTER_SLOW		3U

/* The bits of the last eight answers. */
#define PACE_SLOW_MASK		0xffU

/* The early pace ends with an answer this long after the last one, in microseconds. */
#define PACE_EARLY_REST_US	1000000U

static void pace_early_shown(struct kwl_frame_pace *pace, const struct kwl_frame_pace_sample *sample, uint64_t cost_us, uint64_t period_us);
static uint64_t pace_period(struct kwl_frame_pace *pace, uint32_t refresh_mhz);
static uint64_t pace_interval(uint32_t refresh_mhz);
static uint64_t pace_blanks(uint64_t time_us, uint64_t margin_us, uint64_t period_us);
static unsigned pace_count(unsigned bits);

/*
 * Keeps a window's answer for the next frame drawn, the slowest of those that
 * come before it.
 *
 * An answer of two refresh intervals or more is not counted: such a window
 * draws at its own pace, not after the callback.  A commit that arrived before
 * the telling, or after its image was taken, is moved to the nearer of them.
 */
void
kwl_frame_pace_answered(
	struct kwl_frame_pace *pace,
	const struct kwl_frame_pace_sample *answer,
	uint32_t refresh_mhz)
{
	struct kwl_frame_pace_sample sample;
	uint64_t period;
	uint64_t app;

	/* No refresh, no measurement. */
	period = pace_period(pace, refresh_mhz);
	if (period == 0U)
		return;

	/* A sample with no telling, or with its times the wrong way round, is nothing. */
	if (answer->told_us == 0U)
		return;
	if (answer->ready_us < answer->told_us)
		return;

	/* After a rest the windows start at the ordinary pace (the first answer after one is often too long to count). */
	if (pace->early && answer->ready_us >= pace->answered_us + PACE_EARLY_REST_US) {
		pace->early = 0U;
		pace->slow = 0U;
	}

	/* Two intervals or more: not an answer. */
	app = answer->ready_us - answer->told_us;
	if (app >= 2U * period)
		return;
	pace->answered_us = answer->ready_us;

	/* The commit's time lies between the telling and the taking. */
	sample = *answer;
	if (sample.committed_us < sample.told_us)
		sample.committed_us = sample.told_us;
	if (sample.committed_us > sample.ready_us)
		sample.committed_us = sample.ready_us;

	/* The slowest answer the next frame shows is kept. */
	if (pace->answer.told_us != 0U && pace->answer.ready_us - pace->answer.told_us >= app)
		return;
	pace->answer = sample;
}

/* Hands the answer kept to a frame being drawn and starts the next one's (told_us 0 for none). */
void
kwl_frame_pace_take(
	struct kwl_frame_pace *pace,
	struct kwl_frame_pace_sample *sample)
{
	*sample = pace->answer;
	sample->early = pace->early;
	memset(&pace->answer, 0, sizeof(pace->answer));
}

/*
 * Counts a frame's answer once the frame is shown: whether it was late, and
 * whether by the order of the frames or by its time.
 *
 * A frame whose completion was not heard of (cost_us 0), or without an answer,
 * is not counted.
 */
void
kwl_frame_pace_shown(
	struct kwl_frame_pace *pace,
	const struct kwl_frame_pace_sample *sample,
	uint64_t cost_us,
	uint64_t now_us,
	uint32_t refresh_mhz,
	struct kwl_frame_pace_counts *counts)
{
	uint64_t period;
	uint64_t app;
	uint64_t since;
	uint64_t taken;
	uint64_t own;
	uint64_t both;

	/* Nothing to judge without an answer and the frame's time. */
	if (cost_us == 0U || sample->told_us == 0U)
		return;

	/* No refresh, no measurement. */
	period = pace_period(pace, refresh_mhz);
	if (period == 0U)
		return;

	/* A shown before the telling is a clock gone wrong. */
	if (now_us < sample->told_us)
		return;

	/* The answer's times, and the blanks from the telling to the screen, to the nearest. */
	app = sample->ready_us - sample->told_us;
	since = now_us - sample->told_us;
	taken = (since + period / 2U) / period;

	/* The sums for the line. */
	counts->samples++;
	counts->app_us += app;
	counts->cpu_us += sample->committed_us - sample->told_us;
	counts->frame_us += cost_us;

	/* A frame drawn at the pace left since tells nothing of the one now; the early pace is judged by itself. */
	counts->early += sample->early;
	if (sample->early != pace->early)
		return;
	if (pace->early) {
		pace_early_shown(pace, sample, cost_us, period);
		return;
	}

	/* A bit for this frame: the last eight are remembered. */
	pace->slow = (pace->slow << 1) & PACE_SLOW_MASK;

	/* On time: no more blanks than the compositor's own time needs. */
	own = pace_blanks(cost_us, PACE_COST_MARGIN_US, period);
	if (taken <= own)
		return;

	/* Late though both would fit in those blanks: the order of the frames. */
	both = pace_blanks(app + cost_us, PACE_BOTH_MARGIN_US, period);
	if (both <= own) {
		counts->queued++;
		return;
	}

	/* Late by the time. */
	counts->slow++;
	pace->slow |= 1U;

	/* Three of the last eight: the pace is early from the next frame on, for 32 frames at the least. */
	if (pace_count(pace->slow) < PACE_ENTER_SLOW)
		return;
	counts->entered++;
	pace->early = 1U;
	pace->slow = ~0U;
}

/*
 * Keeps what a completed frame cost the compositor, from its drawing's start.
 *
 * A dearer frame raises the cost kept at once; a cheaper one lowers it slowly,
 * so that one light frame among heavy ones does not promise the next a time it
 * will not have.
 */
void
kwl_frame_pace_cost(
	struct kwl_frame_pace *pace,
	uint64_t cost_us,
	uint32_t refresh_mhz)
{
	uint64_t period;

	/* No refresh, nothing to compare the cost with. */
	period = pace_period(pace, refresh_mhz);
	if (period == 0U)
		return;

	/* A dearer frame counts whole. */
	if (cost_us >= pace->cost_us) {
		pace->cost_us = cost_us;
		return;
	}

	/* A cheaper one brings the cost down a part of the way. */
	pace->cost_us -= (pace->cost_us - cost_us) / PACE_COST_FALL;
}

/*
 * Tells how much of a refresh interval the compositor's frames leave, in
 * microseconds: a frame started within that time after a blank is ready for
 * the next.
 *
 * Returns 0 when they leave too little to wait in, before a frame was
 * measured, and while the output says no refresh.
 */
uint64_t
kwl_frame_pace_spare(
	const struct kwl_frame_pace *pace)
{
	uint64_t period;
	uint64_t used;
	uint64_t least;

	/* No frame measured at a refresh yet. */
	period = pace_interval(pace->refresh_mhz);
	if (period == 0U || pace->cost_us == 0U)
		return 0U;

	/* The frame and its margin leave too little of the interval. */
	used = pace->cost_us + PACE_SPARE_MARGIN_US;
	least = period * PACE_SPARE_LEAST / 10U;
	if (used + least > period)
		return 0U;

	/* What is left of it. */
	return period - used;
}

/*
 * Judges a frame shown at the early pace, and ends the pace once hardly any of
 * the last would be slow at the ordinary one.  The window's work on the GPU
 * runs behind the compositor's now, so its answer may hold that wait: what is
 * added to the longer of the two is the shorter of the commit's time and the
 * compositor's.
 */
static void
pace_early_shown(
	struct kwl_frame_pace *pace,
	const struct kwl_frame_pace_sample *sample,
	uint64_t cost_us,
	uint64_t period_us)
{
	uint64_t app;
	uint64_t cpu;
	uint64_t both;

	/* The time both would take one after the other. */
	app = sample->ready_us - sample->told_us;
	cpu = sample->committed_us - sample->told_us;
	both = app > cost_us ? app : cost_us;
	both += cpu < cost_us ? cpu : cost_us;

	/* A bit for this frame: more blanks than the compositor alone needs. */
	pace->slow <<= 1;
	if (pace_blanks(both, PACE_BOTH_MARGIN_US, period_us) > pace_blanks(cost_us, PACE_COST_MARGIN_US, period_us))
		pace->slow |= 1U;
	if (pace_count(pace->slow) >= PACE_ENTER_SLOW)
		return;

	/* They fit again. */
	pace->early = 0U;
	pace->slow = 0U;
}

/*
 * Gives the refresh interval in microseconds, 0 for no refresh.  A refresh
 * other than the one the rest was measured at starts the measurement anew;
 * so does none, as what was measured tells nothing until the next.
 */
static uint64_t
pace_period(
	struct kwl_frame_pace *pace,
	uint32_t refresh_mhz)
{
	/* Another refresh, or none: what was remembered was judged against the other one. */
	if (refresh_mhz != pace->refresh_mhz) {
		memset(pace, 0, sizeof(*pace));
		pace->refresh_mhz = refresh_mhz;
	}

	/* The interval at the refresh. */
	return pace_interval(refresh_mhz);
}

/* Gives the interval of a refresh in microseconds, 0 for no refresh. */
static uint64_t
pace_interval(
	uint32_t refresh_mhz)
{
	/* No refresh. */
	if (refresh_mhz == 0U)
		return 0U;

	/* A second over the refresh in hertz. */
	return 1000000000U / refresh_mhz;
}

/* Counts the blanks a time needs with a margin. */
static uint64_t
pace_blanks(
	uint64_t time_us,
	uint64_t margin_us,
	uint64_t period_us)
{
	/* The intervals it fills, and the blank that ends the last. */
	return (time_us + margin_us) / period_us + 1U;
}

/* Counts the bits set. */
static unsigned
pace_count(
	unsigned bits)
{
	unsigned count;

	/* One lowest set bit at a time. */
	count = 0U;
	while (bits != 0U) {
		bits &= bits - 1U;
		count++;
	}

	return count;
}
