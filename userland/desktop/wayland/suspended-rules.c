/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rules of the suspended state (suspended-rules.h): the order in which a
 * pass's facts decide whether a window is seen, and the wait before a window
 * out of sight is told.
 */

#include "suspended-rules.h"

/*
 * Gives the reason a window with these facts is not seen.
 *
 * The first matching fact decides; a fact that keeps a window seen comes
 * before those that would suspend it.
 */
unsigned
kwl_suspended_decide(
	const struct kwl_suspended_facts *facts)
{
	/* Every client draws while the GPU is built again, so that it lets go of the lost device. */
	if (facts->gpu_away)
		return KWL_SUSPENDED_SEEN;

	/* A recording takes the picture of a window that is out of sight. */
	if (facts->recorded)
		return KWL_SUSPENDED_SEEN;

	/* The screen is dark. */
	if (facts->screen_off)
		return KWL_SUSPENDED_OFF;

	/* The login or the lock screen covers every window. */
	if (facts->locked)
		return KWL_SUSPENDED_LOCK;

	/* The window's own animation shows it on its way. */
	if (facts->moving)
		return KWL_SUSPENDED_SEEN;

	/* Small pictures of the windows are shown, and they move. */
	if (facts->overview)
		return KWL_SUSPENDED_SEEN;

	/* App Home is wholly open over every window. */
	if (facts->home)
		return KWL_SUSPENDED_HOME;

	/* The window is not drawn: minimized, on another desktop or behind the docked application. */
	if (facts->hidden)
		return KWL_SUSPENDED_HIDDEN;

	/* A fullscreen window alone covers it. */
	if (facts->covered)
		return KWL_SUSPENDED_COVERED;

	/* Succeeded: the window is seen. */
	return KWL_SUSPENDED_SEEN;
}

/*
 * Gives the word the log names a reason with.
 */
const char *
kwl_suspended_reason_name(
	unsigned reason)
{
	/* One word for each reason. */
	switch (reason) {
	case KWL_SUSPENDED_SEEN:
		return "seen";
	case KWL_SUSPENDED_OFF:
		return "off";
	case KWL_SUSPENDED_LOCK:
		return "lock";
	case KWL_SUSPENDED_HOME:
		return "home";
	case KWL_SUSPENDED_HIDDEN:
		return "hidden";
	case KWL_SUSPENDED_COVERED:
		return "covered";
	default:
		break;
	}

	/* Succeeded: a number that is no reason. */
	return "unknown";
}

/*
 * Tells whether a window is suspended after this pass.
 *
 * A window is suspended once it has been out of sight for KWL_SUSPENDED_MS,
 * and seen again at once.  since_ms keeps when it went out of sight (0 while
 * it is seen).  While the wait goes on, due_ms is lowered to its end (0 says
 * that nothing is due yet), so that the caller can wake a pass then.
 */
unsigned
kwl_suspended_next(
	unsigned suspended,
	unsigned reason,
	uint64_t *since_ms,
	uint64_t now_ms,
	uint64_t *due_ms)
{
	uint64_t end_ms;

	/* A window seen is not suspended, and its wait starts over. */
	if (reason == KWL_SUSPENDED_SEEN) {
		*since_ms = 0U;
		return 0U;
	}

	/* A suspended window stays so, whatever the reason it is out of sight for now. */
	if (suspended)
		return 1U;

	/* The wait starts at the first pass out of sight; 0 is kept for "seen". */
	if (*since_ms == 0U) {
		*since_ms = now_ms;
		if (now_ms == 0U)
			*since_ms = 1U;
	}

	/* The wait is over. */
	end_ms = *since_ms + KWL_SUSPENDED_MS;
	if (now_ms >= end_ms)
		return 1U;

	/* Keeps the earliest end of a wait. */
	if (*due_ms == 0U || end_ms < *due_ms)
		*due_ms = end_ms;

	/* Succeeded: the window is not suspended yet. */
	return 0U;
}
