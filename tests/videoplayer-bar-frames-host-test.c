/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks Video Player's vp_frame_due() rule cut out of main.c over 12 seconds
 * of virtual time at 59.94 pictures per second with a 10 ms maximum loop wait
 * and a control bar shown for the first 3 seconds.  Also verifies that the
 * legacy rule (drawing on every wakeup for bar_until + 3 s) fails the same
 * criteria.
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vp-frame-due.inc"

/* Virtual playback parameters: 12 seconds at 60000/1001 fps and 10 ms max loop wait. */
#define SIM_SECONDS		12U
#define SIM_RUN_US		12000000ULL
#define SIM_START_US		1000000ULL
#define SIM_LOOP_MAX_US		10000ULL
#define SIM_PICTURE_NUM_US	1001000ULL
#define SIM_PICTURE_DEN		60ULL

/* Acceptance bounds for frames emitted without a new picture. */
#define SIM_MAX_BAR_PER_SEC	4U
#define SIM_MIN_PICTURES	718U

/*
 * Counts collected during one 12-second virtual playback run.
 */
struct sim_result {
	unsigned frames;
	unsigned pictures;
	unsigned bar_repeats[SIM_SECONDS];
	unsigned bar_repeats_total;
	unsigned hide_repeats;
	unsigned after_repeats;
};

static void run_simulation(int use_legacy, uint64_t bar_offset_us, struct sim_result *result);
static int judge_simulation(const struct sim_result *result);
static void print_simulation(const char *name, const struct sim_result *result, int passed);
static int check_unit_cases(void);

/*
 * Runs the virtual-time simulations and unit checks for vp_frame_due().
 */
int
main(void)
{
	struct sim_result fixed_start;
	struct sim_result fixed_offset;
	struct sim_result legacy_start;
	int fixed_start_ok;
	int fixed_offset_ok;
	int legacy_ok;
	int units_ok;
	int failed;

	/* Run the fixed rule with the bar shown from the start for 3 seconds. */
	run_simulation(0, 0ULL, &fixed_start);
	fixed_start_ok = judge_simulation(&fixed_start);
	print_simulation("fixed-start", &fixed_start, fixed_start_ok);

	/* Run the fixed rule with the bar triggered between pictures so bar steps fire on wakeups. */
	run_simulation(0, 5000ULL, &fixed_offset);
	fixed_offset_ok = judge_simulation(&fixed_offset);
	if (fixed_offset.bar_repeats_total == 0U)
		fixed_offset_ok = 0;

	/* Print the offset-bar summary line. */
	print_simulation("fixed-offset", &fixed_offset, fixed_offset_ok);

	/* Run the legacy rule through the same simulation and confirm it fails. */
	run_simulation(1, 0ULL, &legacy_start);
	legacy_ok = judge_simulation(&legacy_start);
	print_simulation("legacy-start", &legacy_start, legacy_ok);

	/* Exercise direct boundary cases of vp_frame_due(). */
	units_ok = check_unit_cases();

	/* Fail if either fixed simulation failed, the legacy rule passed, or a unit check failed. */
	failed = 0;
	if (!fixed_start_ok) {
		failed = 1;
	} else if (!fixed_offset_ok) {
		failed = 1;
	} else if (legacy_ok) {
		failed = 1;
	} else if (!units_ok) {
		failed = 1;
	}

	/* Report failure when any check did not match expectations. */
	if (failed) {
		printf("videoplayer-bar-frames-host-test: FAIL\n");
		return 1;
	}

	/* Succeeded: all virtual-time and boundary checks passed. */
	printf("videoplayer-bar-frames-host-test: PASS\n");
	return 0;
}

/* Simulates 12 seconds of 59.94 fps playback with at most a 10 ms loop wait. */
static void
run_simulation(
	int use_legacy,
	uint64_t bar_offset_us,
	struct sim_result *result)
{
	uint64_t now_us;
	uint64_t end_us;
	uint64_t bar_start_us;
	uint64_t bar_until_us;
	uint64_t picture_index;
	uint64_t next_picture_us;
	uint64_t next_event_us;
	uint64_t remain_us;
	uint64_t wait_us;
	uint64_t overlay_us;
	unsigned second;
	int bar_triggered;
	int bar_shown;
	int dirty;
	int overlay_dirty;
	int has_picture;
	int bar;
	int frame_due;
	int overlay_step;

	/* Initialize the virtual clock, bar window, and first picture time. */
	memset(result, 0, sizeof(*result));
	now_us = SIM_START_US;
	end_us = SIM_START_US + SIM_RUN_US;
	bar_start_us = SIM_START_US + bar_offset_us;
	bar_until_us = bar_start_us + VP_BAR_US;
	picture_index = 0ULL;
	next_picture_us = SIM_START_US;
	overlay_us = SIM_START_US;
	bar_triggered = 0;
	bar_shown = 0;
	dirty = 1;
	overlay_dirty = 1;

	/* Advance the virtual event loop across the full 12-second run. */
	while (now_us < end_us) {
		/* Trigger the bar on a simulated pointer move when offset from start. */
		if (bar_offset_us != 0ULL && !bar_triggered && now_us >= bar_start_us) {
			bar_triggered = 1;
			dirty = 1;
			overlay_dirty = 1;
		}

		/* Take the next video picture once its presentation time arrives. */
		has_picture = 0;
		if (now_us >= next_picture_us) {
			has_picture = 1;
			dirty = 1;
			picture_index++;
			next_picture_us = SIM_START_US + picture_index * SIM_PICTURE_NUM_US / SIM_PICTURE_DEN;
		}

		/* Determine whether the control bar is currently visible. */
		bar = 0;
		if (now_us >= bar_start_us && now_us <= bar_until_us)
			bar = 1;

		/* Decide whether this loop turn emits a frame under the selected rule. */
		if (use_legacy) {
			frame_due = 0;
			if (dirty) {
				frame_due = 1;
			} else if (now_us >= bar_start_us && now_us <= bar_until_us + VP_BAR_US) {
				frame_due = 1;
			}
		} else {
			frame_due = vp_frame_due(dirty, 1, bar, bar_shown, overlay_us, now_us);
		}

		/* Account for the emitted frame and update overlay state as vp_draw_gpu does. */
		if (frame_due) {
			/* Count every emitted frame and classify whether it carried a new picture. */
			result->frames++;
			if (has_picture) {
				result->pictures++;
			} else if (bar) {
				/* Clamp the per-second bucket index to the array bounds. */
				second = (unsigned)((now_us - bar_start_us) / 1000000ULL);
				if (second >= SIM_SECONDS)
					second = SIM_SECONDS - 1U;

				/* Record a repeat frame emitted while the bar was visible. */
				result->bar_repeats[second]++;
				result->bar_repeats_total++;
			} else if (bar_shown) {
				result->hide_repeats++;
			} else {
				result->after_repeats++;
			}

			/* Check whether a bar step interval has elapsed since the last overlay draw. */
			overlay_step = 0;
			if (now_us >= overlay_us && now_us - overlay_us >= VP_BAR_STEP_US)
				overlay_step = 1;

			/* Refresh the bar timestamp whenever the overlay is redrawn. */
			if (bar && (overlay_dirty || !bar_shown || overlay_step))
				overlay_us = now_us;

			/* Record whether the presented frame carried the bar and clear dirty flags. */
			bar_shown = bar;
			dirty = 0;
			overlay_dirty = 0;
		}

		/* Pick the next known event time for vp_wait's bounded sleep. */
		next_event_us = next_picture_us;
		if (bar_offset_us != 0ULL && !bar_triggered && bar_start_us < next_event_us)
			next_event_us = bar_start_us;

		/* Sleep up to 10 ms, truncated to whole milliseconds as vp_wait does. */
		wait_us = SIM_LOOP_MAX_US;
		if (next_event_us > now_us) {
			/* Cap the sleep at the time remaining until the next picture or bar event. */
			remain_us = next_event_us - now_us;
			if (remain_us < wait_us) {
				/* Truncate multi-millisecond waits to whole milliseconds, else wake at the event. */
				if (remain_us >= 1000ULL) {
					wait_us = (remain_us / 1000ULL) * 1000ULL;
				} else {
					wait_us = remain_us;
				}
			}
		} else {
			wait_us = 1000ULL;
		}

		/* Advance the virtual clock to the next wakeup. */
		now_us += wait_us;
	}
}

/* Judges whether a simulation run met the bar-repeat and picture bounds. */
static int
judge_simulation(
	const struct sim_result *result)
{
	unsigned sec;

	/* Reject runs that missed pictures. */
	if (result->pictures < SIM_MIN_PICTURES)
		return 0;

	/* Reject runs that emitted more than 4 repeat frames in any second while the bar showed. */
	for (sec = 0U; sec < SIM_SECONDS; sec++) {
		if (result->bar_repeats[sec] > SIM_MAX_BAR_PER_SEC)
			return 0;
	}

	/* Require exactly one repeat frame when the bar disappears. */
	if (result->hide_repeats != 1U)
		return 0;

	/* Require zero repeat frames once the bar has hidden. */
	if (result->after_repeats != 0U)
		return 0;

	/* Succeeded: all repeat-frame bounds held. */
	return 1;
}

/* Prints one simulation summary line for test diagnostics. */
static void
print_simulation(
	const char *name,
	const struct sim_result *result,
	int passed)
{
	/* Print the frame counts and per-second bar repeats for the first three seconds. */
	printf("%s: frames=%u pictures=%u bar_s0=%u bar_s1=%u bar_s2=%u bar_total=%u hide=%u after=%u judge=%s\n",
	    name,
	    result->frames,
	    result->pictures,
	    result->bar_repeats[0],
	    result->bar_repeats[1],
	    result->bar_repeats[2],
	    result->bar_repeats_total,
	    result->hide_repeats,
	    result->after_repeats,
	    passed ? "PASS" : "FAIL");
}

/* Verifies direct edge cases of vp_frame_due(). */
static int
check_unit_cases(void)
{
	int due;

	/* Dirty always requests a frame even when paused and without a bar. */
	due = vp_frame_due(1, 0, 0, 0, 1000000ULL, 1000000ULL);
	if (due != 1)
		return 0;

	/* Visible bar while playing waits until a full VP_BAR_STEP_US has elapsed. */
	due = vp_frame_due(0, 1, 1, 1, 1000000ULL, 1000000ULL + VP_BAR_STEP_US - 1ULL);
	if (due != 0)
		return 0;

	/* Visible bar while playing requests a frame once VP_BAR_STEP_US has elapsed. */
	due = vp_frame_due(0, 1, 1, 1, 1000000ULL, 1000000ULL + VP_BAR_STEP_US);
	if (due != 1)
		return 0;

	/* Out-of-order timestamp before overlay_us must not underflow into a redraw. */
	due = vp_frame_due(0, 1, 1, 1, 2000000ULL, 1000000ULL);
	if (due != 0)
		return 0;

	/* Visible bar while paused or ended stays idle without dirty input. */
	due = vp_frame_due(0, 0, 1, 1, 1000000ULL, 1000000ULL + 10ULL * VP_BAR_STEP_US);
	if (due != 0)
		return 0;

	/* Hidden bar while the previous frame showed it draws once to clear it. */
	due = vp_frame_due(0, 1, 0, 1, 1000000ULL, 4000001ULL);
	if (due != 1)
		return 0;

	/* Hidden bar once cleared stays idle when playing without a new picture. */
	due = vp_frame_due(0, 1, 0, 0, 1000000ULL, 4010000ULL);
	if (due != 0)
		return 0;

	/* Hidden bar once cleared stays idle when paused without dirty input. */
	due = vp_frame_due(0, 0, 0, 0, 1000000ULL, 4010000ULL);
	if (due != 0)
		return 0;

	/* Succeeded: every boundary case returned the expected decision. */
	return 1;
}
