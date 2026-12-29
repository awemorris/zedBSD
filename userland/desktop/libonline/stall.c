/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Stall and repeated-failure detector for transfers (stall.h).
 *
 * Progress means the highest confirmed byte offset (most) increased.  A single
 * restart after most last increased is allowed to reset the stall timer while
 * its own offset (now_at) advances so a multi-gigabyte upload whose session
 * expired can catch back up; further restarts only reset the timer once most
 * advances.  Gaps above 60 seconds in a single step are capped to 60 seconds
 * so host sleep is not charged against the 5-minute stall limit.
 */

#include "userland/desktop/libonline/stall.h"

#include <limits.h>
#include <stddef.h>
#include <string.h>

/* Thresholds governing stall detection, sleep capping and failure counts. */
#define STALL_TIMEOUT_MS	300000LL
#define STALL_STEP_MAX_MS	60000LL
#define STALL_FAILURES_MAX	5U

static int64_t stall_step(int64_t last, int64_t now);
static int64_t stall_add_still(int64_t current, int64_t delta);
static void stall_advance(struct ol_stall *stall, int64_t now);

/*
 * Initializes a stall detector for new content by clearing every field to zero.
 */
void
ol_stall_new(
	struct ol_stall *stall)
{
	/* Ignores a NULL structure pointer. */
	if (stall == NULL)
		return;

	/* Clears all byte high-water marks, timers, counters and running state. */
	memset(stall, 0, sizeof(*stall));
}

/*
 * Resets timers and failure counters for a user-initiated or 30-minute retry
 * while preserving the highest confirmed byte offset (most).
 */
void
ol_stall_retry(
	struct ol_stall *stall)
{
	uint64_t saved_most;

	/* Ignores a NULL structure pointer. */
	if (stall == NULL)
		return;

	/* Keeps most so repeated cutoffs at the same point are still caught. */
	saved_most = stall->most;
	memset(stall, 0, sizeof(*stall));
	stall->most = saved_most;
}

/*
 * Records whether the transfer is actively running (time counts) or paused
 * (offline, sync off, service wait, or waiting in queue).
 */
void
ol_stall_run(
	struct ol_stall *stall,
	int64_t now,
	int running)
{
	/* Ignores a NULL structure pointer. */
	if (stall == NULL)
		return;

	/* Accounts for elapsed time when already running and updates the active flag. */
	if (running != 0) {
		if (stall->running != 0) {
			stall_advance(stall, now);
		} else {
			/* Marks the start of a new active counting interval. */
			stall->running = 1;
			stall->last = now;
		}
	} else {
		if (stall->running != 0) {
			stall_advance(stall, now);

			/* Stops counting while paused or waiting for a turn. */
			stall->running = 0;
		} else {
			stall->last = now;
		}
	}
}

/*
 * Marks the start of a transfer attempt at byte offset at.
 *
 * Starting below most increments restarts so only the first restart since most
 * last grew may reset the stall timer by advancing now_at.
 */
void
ol_stall_begin(
	struct ol_stall *stall,
	int64_t now,
	uint64_t at)
{
	/* Ignores a NULL structure pointer. */
	if (stall == NULL)
		return;

	/* Advances any active interval or starts counting from now. */
	if (stall->running != 0) {
		stall_advance(stall, now);
	} else {
		/* An active attempt counts toward the stall timer immediately. */
		stall->running = 1;
		stall->last = now;
	}

	/* Classifies the starting offset against the highest confirmed position. */
	if (at > stall->most) {
		/* Resuming past the recorded high-water mark counts as forward progress. */
		stall->most = at;
		stall->now_at = at;
		stall->still = 0;
		stall->failures = 0U;
		stall->restarts = 0U;
	} else if (at < stall->most) {
		/* Counts a rollback to an earlier offset or to byte zero as a restart. */
		if (stall->restarts == 0U || at < stall->now_at || at == 0U) {
			if (stall->restarts < UINT_MAX)
				stall->restarts++;
		}

		/* Records where this restarted attempt begins. */
		stall->now_at = at;
	} else {
		stall->now_at = at;
	}
}

/*
 * Records that byte offset confirmed has been durably accepted by the service
 * (for an upload) or written to disk (for a download).
 */
void
ol_stall_at(
	struct ol_stall *stall,
	int64_t now,
	uint64_t confirmed)
{
	/* Ignores a NULL structure pointer. */
	if (stall == NULL)
		return;

	/* Accounts for elapsed active time before testing whether progress occurred. */
	if (stall->running != 0)
		stall_advance(stall, now);

	/* Resets all stall counters when confirmed advances the overall high-water mark. */
	if (confirmed > stall->most) {
		stall->most = confirmed;
		stall->now_at = confirmed;
		stall->still = 0;
		stall->failures = 0U;
		stall->restarts = 0U;
	} else if (stall->restarts == 1U && confirmed > stall->now_at) {
		/* Allows the first restart after a cutoff to catch back up to most. */
		stall->now_at = confirmed;
		stall->still = 0;
	} else if (confirmed > stall->now_at) {
		/* Tracks attempt position on later restarts without clearing still. */
		stall->now_at = confirmed;
	}
}

/*
 * Records that the current transfer attempt ended without success.
 */
void
ol_stall_failed(
	struct ol_stall *stall,
	int64_t now)
{
	/* Ignores a NULL structure pointer. */
	if (stall == NULL)
		return;

	/* Accounts for elapsed time spent in the failed attempt. */
	if (stall->running != 0)
		stall_advance(stall, now);

	/* Counts the consecutive failure since most last increased. */
	if (stall->failures < UINT_MAX)
		stall->failures++;

	/* Ends the active counting interval until the next attempt begins. */
	stall->running = 0;
}

/*
 * Reports whether the transfer is currently "failing", "stalled", or still
 * making acceptable progress (NULL).
 */
const char *
ol_stall_state(
	const struct ol_stall *stall,
	int64_t now)
{
	int64_t effective_still;
	int64_t delta;

	/* Returns NULL when no state structure is supplied. */
	if (stall == NULL)
		return NULL;

	/* Reports repeated failure as soon as five consecutive failures occur. */
	if (stall->failures >= STALL_FAILURES_MAX)
		return "failing";

	/* Includes any active time elapsed since the last timestamp update. */
	effective_still = stall->still;
	if (stall->running != 0) {
		delta = stall_step(stall->last, now);
		effective_still = stall_add_still(effective_still, delta);
	}

	/* Reports a stall once five counted minutes pass without progress. */
	if (effective_still >= STALL_TIMEOUT_MS)
		return "stalled";

	/* Succeeded: neither the stall limit nor the failure limit has been reached. */
	return NULL;
}

/* Computes one monotonic time step in milliseconds, capped at 60 seconds. */
static int64_t
stall_step(
	int64_t last,
	int64_t now)
{
	uint64_t gap;

	/* Ignores non-advancing or reversed timestamps so still never goes backwards. */
	if (now <= last)
		return 0;

	/* Caps any single interval above 60 seconds so sleep jumps are not charged. */
	gap = (uint64_t)now - (uint64_t)last;
	if (gap > (uint64_t)STALL_STEP_MAX_MS)
		gap = (uint64_t)STALL_STEP_MAX_MS;

	/* Reports the bounded elapsed interval in milliseconds. */
	return (int64_t)gap;
}

/* Adds a non-negative millisecond delta to still with saturation at INT64_MAX. */
static int64_t
stall_add_still(
	int64_t current,
	int64_t delta)
{
	/* Normalizes any negative stored value before adding. */
	if (current < 0)
		current = 0;

	/* Saturates at INT64_MAX to prevent signed overflow. */
	if (current > INT64_MAX - delta)
		return INT64_MAX;

	/* Reports the accumulated time without progress. */
	return current + delta;
}

/* Advances still and last for an actively running detector up to now. */
static void
stall_advance(
	struct ol_stall *stall,
	int64_t now)
{
	int64_t delta;

	/* Leaves last unchanged when the supplied clock did not move forward. */
	if (now <= stall->last)
		return;

	/* Accumulates the bounded step and records the new monotonic watermark. */
	delta = stall_step(stall->last, now);
	stall->still = stall_add_still(stall->still, delta);
	stall->last = now;
}
