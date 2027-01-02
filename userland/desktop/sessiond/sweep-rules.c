/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The waits for what is left of a session (sweep-rules.h says what they are).
 *
 * The processes are asked to end with SIGTERM, and the sweep goes on as
 * soon as none is left; the next session or the greeter then takes the
 * screen in a fraction of a second.  Processes that are still there after
 * the caller's time (SESSIOND_SWEEP_LIMIT_MS, less while the machine stops)
 * are made to go with SIGKILL, sent again at every step until none is left
 * or SESSIOND_SWEEP_KILL_MS has passed.
 *
 * A session told to end is waited for SESSIOND_LEAVE_LIMIT_MS, then killed,
 * and left behind SESSIOND_LEAVE_KILL_MS after that.
 */

#include "sweep-rules.h"

#include <signal.h>
#include <stddef.h>

/*
 * Asks the user's processes to end, waits until none is left or ask_ms
 * milliseconds have passed, and kills what is still there until none is
 * left.  An ask_ms of 0 kills at once, without asking first.
 *
 * Returns 1 when none was seen to be left, 0 when some still were after the
 * kill's limit.
 */
int
sessiond_sweep_run(
	const struct sessiond_sweep_ops *ops,
	void *context,
	long long ask_ms)
{
	long long start;
	long long elapsed;
	int left;

	/* Asks them to end, and looks again every step until none is left or the limit has passed. */
	if (ask_ms > 0) {
		start = ops->now(context);
		ops->send(context, SIGTERM);
		for (;;) {
			left = ops->remains(context);
			if (!left)
				return 1;
			elapsed = ops->now(context) - start;
			if (elapsed >= ask_ms)
				break;
			ops->pause(context, SESSIOND_SWEEP_STEP_MS);
		}
	}

	/* Makes the rest go, again at every step, since a process may have started another meanwhile. */
	start = ops->now(context);
	for (;;) {
		ops->send(context, SIGKILL);
		left = ops->remains(context);
		if (!left)
			return 1;
		elapsed = ops->now(context) - start;
		if (elapsed >= SESSIOND_SWEEP_KILL_MS)
			break;
		ops->pause(context, SESSIOND_SWEEP_STEP_MS);
	}

	/* Some are still there. */
	return 0;
}

/*
 * Notes that a session has been told to end; only the first time counts.
 */
void
sessiond_leave_ask(
	struct sessiond_leave *leave,
	long long now_ms)
{
	/* A session asked before keeps its first time. */
	if (leave->asked)
		return;

	/* The wait starts now. */
	leave->asked = 1;
	leave->asked_ms = now_ms;
}

/*
 * Decides what the wait for a session told to end does next.
 *
 * Reports SESSIOND_LEAVE_KILL once, when the session has had its time, and
 * SESSIOND_LEAVE_GIVE_UP when the kill has had its time too; otherwise
 * SESSIOND_LEAVE_WAIT.
 */
enum sessiond_leave_step
sessiond_leave_step(
	struct sessiond_leave *leave,
	long long now_ms)
{
	/* A session not told to end is waited for without limit. */
	if (!leave->asked)
		return SESSIOND_LEAVE_WAIT;

	/* The session has its time, then it is killed, once. */
	if (!leave->killed) {
		if (now_ms - leave->asked_ms < SESSIOND_LEAVE_LIMIT_MS)
			return SESSIOND_LEAVE_WAIT;
		leave->killed = 1;
		leave->killed_ms = now_ms;
		return SESSIOND_LEAVE_KILL;
	}

	/* A killed one has its time to be collected. */
	if (now_ms - leave->killed_ms < SESSIOND_LEAVE_KILL_MS)
		return SESSIOND_LEAVE_WAIT;

	/* Succeeded: it is not waited for any longer. */
	return SESSIOND_LEAVE_GIVE_UP;
}
