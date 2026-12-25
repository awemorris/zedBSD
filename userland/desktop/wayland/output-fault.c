/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the output does after a result of its swapchain (output-fault.h says
 * what and why).
 */

#include "output-fault.h"

/* The most times the wait after a loss is doubled (more would pass the longest wait at any refresh). */
#define OUTPUT_LOSS_DOUBLINGS	5U

static uint64_t output_wait_ms(uint32_t refresh_mhz);
static void output_gone(struct kwl_output_fault *fault, uint64_t now_ms, uint32_t refresh_mhz);
static enum kwl_output_next output_refused(struct kwl_output_fault *fault, unsigned given_up, uint64_t now_ms, uint32_t refresh_mhz);

/*
 * Tells what the output does after a present's, an acquire's or a first
 * frame's result at now_ms.  given_up is set when the output is already
 * being given up (a later result of the same opening is not a new refusal);
 * refresh_mhz is the refresh the output shows, 0 when unknown.  A result
 * that neither goes on nor opens the output again ends the compositor.
 */
enum kwl_output_next
kwl_output_after(
	struct kwl_output_fault *fault,
	VkResult result,
	unsigned given_up,
	uint64_t now_ms,
	uint32_t refresh_mhz)
{
	enum kwl_output_next next;

	/* Shown, or queued. */
	if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR)
		return KWL_OUTPUT_GOES_ON;

	/* The display went: the output moves (one given up already was counted). */
	if (result == VK_ERROR_SURFACE_LOST_KHR || result == VK_ERROR_OUT_OF_DATE_KHR) {
		if (!given_up)
			output_gone(fault, now_ms, refresh_mhz);
		return KWL_OUTPUT_REOPEN;
	}

	/* The display refused the frame as in use. */
	if (result == VK_ERROR_NATIVE_WINDOW_IN_USE_KHR) {
		next = output_refused(fault, given_up, now_ms, refresh_mhz);
		return next;
	}

	/* Succeeded: any other result ends the compositor. */
	return KWL_OUTPUT_END;
}

/* Tells the wait of a few refreshes (ms) at the refresh the output shows, 0 when unknown. */
static uint64_t
output_wait_ms(
	uint32_t refresh_mhz)
{
	uint64_t wait_ms;

	/* A refresh not known is taken as the usual one. */
	if (refresh_mhz == 0U)
		refresh_mhz = KWL_OUTPUT_DEFAULT_MHZ;
	wait_ms = (uint64_t)KWL_OUTPUT_WAIT_FRAMES * 1000000U / refresh_mhz;

	/* Succeeded: the wait. */
	return wait_ms;
}

/*
 * Counts a loss of the display and sets when the output opens again: at
 * once for the first of a while, then after a few refreshes, twice as long
 * each time, at most KWL_OUTPUT_LOSS_WAIT_MS.  The compositor goes on
 * however often it happens.
 */
static void
output_gone(
	struct kwl_output_fault *fault,
	uint64_t now_ms,
	uint32_t refresh_mhz)
{
	uint64_t wait_ms;
	unsigned doublings;

	/* A window without a loss starts the run again. */
	if (now_ms - fault->lost_ms > KWL_OUTPUT_WINDOW_MS)
		fault->losses = 0U;

	/* The first of a run opens at once; one after another waits. */
	wait_ms = 0U;
	if (fault->losses != 0U) {
		doublings = fault->losses - 1U;
		if (doublings > OUTPUT_LOSS_DOUBLINGS)
			doublings = OUTPUT_LOSS_DOUBLINGS;
		wait_ms = output_wait_ms(refresh_mhz) << doublings;
		if (wait_ms > KWL_OUTPUT_LOSS_WAIT_MS)
			wait_ms = KWL_OUTPUT_LOSS_WAIT_MS;
	}
	fault->reopen_at_ms = now_ms + wait_ms;

	/* This loss is the run's newest. */
	fault->lost_ms = now_ms;
	fault->losses++;
}

/*
 * Counts a refusal as in use: too many within the window end the
 * compositor, else the output is opened again, after a wait when another
 * refusal is still within the window.
 */
static enum kwl_output_next
output_refused(
	struct kwl_output_fault *fault,
	unsigned given_up,
	uint64_t now_ms,
	uint32_t refresh_mhz)
{
	uint64_t wait_ms;
	unsigned index;

	/* The opening is given up already: its refusal was counted. */
	if (given_up)
		return KWL_OUTPUT_REOPEN;

	/* The oldest of the refusals kept is within the window: this one is one too many. */
	if (fault->refused == KWL_OUTPUT_REFUSALS - 1U && now_ms - fault->refused_ms[fault->refused - 1U] <= KWL_OUTPUT_WINDOW_MS)
		return KWL_OUTPUT_END;

	/* The first of a while opens at once; one after another waits a few refreshes, so the openings do not spin. */
	wait_ms = 0U;
	if (fault->refused != 0U && now_ms - fault->refused_ms[0] <= KWL_OUTPUT_WINDOW_MS)
		wait_ms = output_wait_ms(refresh_mhz);
	fault->reopen_at_ms = now_ms + wait_ms;

	/* Kept as the newest; the oldest falls off. */
	for (index = KWL_OUTPUT_REFUSALS - 2U; index > 0U; index--)
		fault->refused_ms[index] = fault->refused_ms[index - 1U];
	fault->refused_ms[0] = now_ms;
	if (fault->refused < KWL_OUTPUT_REFUSALS - 1U)
		fault->refused++;

	/* Succeeded: the output is opened again. */
	return KWL_OUTPUT_REOPEN;
}
