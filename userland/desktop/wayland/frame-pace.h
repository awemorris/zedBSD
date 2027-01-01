/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Measures how long a window's answer to a frame callback (its first commit
 * taken after the callback was sent) takes to reach the screen, and why it was
 * late: slow (the window's and the compositor's work do not fit together) or
 * queued (they would, but the frames' order added a blank).  The counts go to
 * the KWL PERF pace line (main.c).  While the answers are slow the pace is
 * early: the windows are told as a frame's drawing starts (compose.c).
 *
 * It also keeps what the compositor's frames cost, and tells how much of a
 * refresh interval they leave to spare: the compositor orders its frames by it
 * (compose.c, display.c).
 *
 * The module knows nothing of Wayland or Vulkan and reads no clock (times are
 * handed to it, in microseconds), so the host tests run it alone.
 */

#ifndef KWL_FRAME_PACE_H
#define KWL_FRAME_PACE_H

#include <stdint.h>

/*
 * One window's answer to its last telling, in microseconds of the monotonic
 * clock: when it was told, when its commit arrived, and when the commit's
 * image was taken (told_us is 0 for no answer); and the pace of its frame.
 */
struct kwl_frame_pace_sample {
	uint64_t told_us;
	uint64_t committed_us;
	uint64_t ready_us;
	unsigned early;
};

/*
 * What the measurement keeps between the frames: the refresh the rest was
 * measured at (in millihertz), what a frame costs the compositor (the slowest
 * of late, in microseconds; 0 before the first), the slowest answer the next
 * frame shows, a bit for each of the last eight frames with an answer that says
 * it was slow (at the early pace for each of the last 32, that it would be at
 * the ordinary one), whether the pace is early, and when the last answer came.
 * All zero is its starting state.
 */
struct kwl_frame_pace {
	uint32_t refresh_mhz;
	uint64_t cost_us;
	struct kwl_frame_pace_sample answer;
	unsigned slow;
	unsigned early;
	uint64_t answered_us;
};

/*
 * A report window's counts (KWL PERF pace): the answers shown, those late by
 * the order of the frames, those late by their time, the times the early pace
 * was entered, the tellings forgotten before an answer could be measured
 * against them (compose.c), the answers shown by frames of the early pace, and
 * the sums of the answers' and the frames' times.
 */
struct kwl_frame_pace_counts {
	uint32_t samples;
	uint32_t queued;
	uint32_t slow;
	uint32_t entered;
	uint32_t lost;
	uint32_t early;
	uint64_t app_us;
	uint64_t cpu_us;
	uint64_t frame_us;
};

void kwl_frame_pace_answered(struct kwl_frame_pace *pace, const struct kwl_frame_pace_sample *answer, uint32_t refresh_mhz);
void kwl_frame_pace_take(struct kwl_frame_pace *pace, struct kwl_frame_pace_sample *sample);
void kwl_frame_pace_shown(struct kwl_frame_pace *pace, const struct kwl_frame_pace_sample *sample, uint64_t cost_us, uint64_t now_us, uint32_t refresh_mhz, struct kwl_frame_pace_counts *counts);
void kwl_frame_pace_cost(struct kwl_frame_pace *pace, uint64_t cost_us, uint32_t refresh_mhz);
uint64_t kwl_frame_pace_spare(const struct kwl_frame_pace *pace);

#endif
