/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rules of the graphical login's failure (ws239-p001;
 * fallback-rules.h says what they are).
 *
 * A greeter (the compositor --greeter) has failed to start when it ended
 * before it said READY, whatever its status (it never took the display: it
 * exited at once, crashed during its start, or hung and was ended), or when
 * it ended with an error or a signal soon after its start (BUG-122).  After
 * SESSIOND_GREETER_FAILURES such greeters in a row, or once the failures in
 * a row have kept the screen for SESSIOND_FAILURE_STREAK_MS, sessiond gives
 * the screen back to the text console and init starts the console's getty.
 *
 * A user's session that crashes (a signal or an error, without a Log Out)
 * is started again for the same user without the login screen, so that a
 * machine without a keyboard (a tablet) is not left at a login it cannot
 * type; its third crash within two minutes brings the login screen.
 */

#include "fallback-rules.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

/*
 * Decides whether a greeter that ended without a login failed to start:
 * ready says it said READY, status is its wait status, seconds how long it
 * ran.  Returns 1 when it failed, 0 when it ended by itself.
 */
int
sessiond_greeter_failed(
	int ready,
	int status,
	long seconds)
{
	int exited;
	int code;

	/* It never took the display: an exit, a crash or a hang during its start. */
	if (!ready)
		return 1;

	/* A later end after a while is the greeter's own (it is started again with no count). */
	if (seconds >= SESSIOND_GREETER_QUICK_SECONDS)
		return 0;

	/* Killed by a signal soon after its start. */
	exited = WIFEXITED(status);
	if (!exited)
		return 1;

	/* An error soon after its start. */
	code = WEXITSTATUS(status);
	if (code != 0)
		return 1;

	/* Succeeded: a clean end, not a failure. */
	return 0;
}

/*
 * Decides whether the console's login takes over after greeters failed in
 * a row: failures of them, the first started streak_ms ago.  Returns 1 when
 * it does, 0 when another greeter is tried.
 */
int
sessiond_console_due(
	unsigned failures,
	long long streak_ms)
{
	/* Nothing failed. */
	if (failures == 0U)
		return 0;

	/* As many tries as the GPU is given to recover (BUG-122). */
	if (failures >= SESSIOND_GREETER_FAILURES)
		return 1;

	/* Slow failures (greeters that hang) keep the screen no longer than the bound, after a second try at least. */
	if (failures >= 2U && streak_ms >= SESSIOND_FAILURE_STREAK_MS)
		return 1;

	/* Succeeded: another greeter is tried. */
	return 0;
}

/* Forgets the failures in a row: nothing has failed. */
void
sessiond_streak_clear(
	struct sessiond_streak *streak)
{
	/* No failure, no start. */
	streak->failures = 0U;
	streak->start_ms = 0;
}

/*
 * Notes how the automatic login's session at boot ended: took says that
 * some session of that login took the display (said READY), error is the
 * last one's error.  Only a login that never took the display is the first
 * of the failures in a row, counted from autologin_ms, its start (BUG-614:
 * a session that took the display and then crashed too often is not one).
 */
void
sessiond_streak_autologin(
	struct sessiond_streak *streak,
	int took,
	int error,
	long long autologin_ms)
{
	/* A session that took the display, or ended without an error, is no failure to start. */
	if (took || error == 0)
		return;

	/* The first failure in a row, from the start of the login. */
	streak->failures = 1U;
	streak->start_ms = autologin_ms;
}

/*
 * Notes a greeter that failed, started at attempt_ms and ended at now_ms
 * (the first of the failures in a row starts the time they keep the
 * screen), and decides whether the console's login is due.  Returns what
 * sessiond_console_due says, and the time the failures have kept the
 * screen in *elapsed_ms.
 */
int
sessiond_streak_greeter_failed(
	struct sessiond_streak *streak,
	long long attempt_ms,
	long long now_ms,
	long long *elapsed_ms)
{
	/* One more failure in a row; the first of them starts the time. */
	streak->failures++;
	if (streak->failures == 1U)
		streak->start_ms = attempt_ms;

	/* Enough of them, by count or by time. */
	*elapsed_ms = now_ms - streak->start_ms;
	return sessiond_console_due(streak->failures, *elapsed_ms);
}

/*
 * Tells whether the greeter was already started again after a GPU probe
 * that opened, recoveries times in a row without reaching READY, as often
 * as is allowed: the console's login takes over then, with no more probes.
 */
int
sessiond_gpu_spent(
	unsigned recoveries)
{
	/* As many recoveries without a READY as are allowed. */
	return recoveries >= SESSIOND_GPU_RECOVERIES;
}

/*
 * Decides what the console's due judgment does when the greeters failed
 * for want of a GPU (no_gpu) and the probe of the GPU ended with
 * probe_errno (0 when it opened): EIO is a GPU that failed while it is
 * held, or whose reset failed (waited for); an open is a GPU to start the
 * greeter on; anything else, and any probe once recoveries (the greeter's
 * starts after a probe that opened, none of which reached READY) has spent
 * what is allowed, and any other reason of failing, is the console's.
 */
enum sessiond_gpu_step
sessiond_gpu_next(
	int no_gpu,
	int probe_errno,
	unsigned recoveries)
{
	/* A failure that was not for want of a GPU, or one the GPU cannot explain. */
	if (!no_gpu)
		return SESSIOND_GPU_CONSOLE;
	if (probe_errno != 0 && probe_errno != EIO)
		return SESSIOND_GPU_CONSOLE;

	/* The greeter was already started again as often as is allowed without a READY: the GPU is not waited for any longer. */
	if (sessiond_gpu_spent(recoveries))
		return SESSIOND_GPU_CONSOLE;

	/* The GPU is held and failed: the screen has nothing to show until it is free. */
	if (probe_errno == EIO)
		return SESSIOND_GPU_WAIT;

	/* Succeeded: it opens, so the greeter starts once more. */
	return SESSIOND_GPU_GREETER;
}

/*
 * Reports the wait before the probe that follows the probes-th one (0 for
 * the first wait): doubled from SESSIOND_GPU_PROBE_FIRST_SECONDS up to
 * SESSIOND_GPU_PROBE_LONGEST_SECONDS, in seconds.
 */
unsigned
sessiond_gpu_interval(
	unsigned probes)
{
	unsigned delay;
	unsigned count;

	/* Doubled for each probe, up to the longest. */
	delay = SESSIOND_GPU_PROBE_FIRST_SECONDS;
	for (count = 0U; count < probes && delay < SESSIOND_GPU_PROBE_LONGEST_SECONDS; count++)
		delay *= 2U;
	if (delay > SESSIOND_GPU_PROBE_LONGEST_SECONDS)
		delay = SESSIOND_GPU_PROBE_LONGEST_SECONDS;

	/* The wait. */
	return delay;
}

/*
 * The probe's work, run in the child that has become the greeter's
 * account: opens the GPU's node with open_function, closes it, and returns
 * 0 or the errno the open ended with.
 */
int
sessiond_gpu_probe_open(
	const char *path,
	sessiond_open_fn open_function)
{
	int descriptor;
	int error;

	/* The open is the probe: a failed GPU that nothing holds is reset by it. */
	descriptor = open_function(path, O_RDWR | O_CLOEXEC);
	if (descriptor < 0)
		return errno != 0 ? errno : EIO;

	/* Succeeded: the node opens. */
	error = close(descriptor);
	(void)error;
	return 0;
}

/*
 * Tells whether the line a greeter wrote about its end says it failed
 * because no GPU could be opened: a compositor's KWL EXIT line with error
 * ENODEV (what the compositor ends with when it found no GPU to open,
 * after its wait or without one; its number is the platform's, 13 on
 * zedBSD and 19 on Linux, so the line is built from the constant).  The
 * line says that no GPU could be opened, not why: a GPU that failed and is
 * in use, or whose reset failed, is one cause among others (a device that
 * was withdrawn, one the graphics library does not support).  Any other end, a stop (EINTR) or
 * another failure (EIO), is not.
 */
int
sessiond_reason_no_gpu(
	const char *line)
{
	char needle[32];

	/* No line, no reason. */
	if (line == NULL)
		return 0;

	/* The exit line with the error's number as a whole word. */
	if (strstr(line, "KWL EXIT") == NULL)
		return 0;
	if (snprintf(needle, sizeof(needle), " error=%d ", ENODEV) >= (int)sizeof(needle))
		return 0;
	if (strstr(line, needle) == NULL)
		return 0;

	/* Succeeded: it is the lack of a GPU. */
	return 1;
}

/*
 * Decides the next step of the wait for the display before the greeter
 * starts: present says /dev/gpu0 is there, attaching is hw.gpu.attaching,
 * waited_ms how long the wait has run and limit_ms its bound.
 *
 * The display alone is not enough while a GPU device is attaching: a
 * driver may publish its display node before its render node (PowerVR's
 * gpu0, then gpu1 from its later stage), and the greeter's Vulkan fixes
 * its set of nodes when it starts.  A machine where no device is
 * attaching gets its answer at once.
 */
enum sessiond_display_step
sessiond_display_next(
	int present,
	unsigned attaching,
	long long waited_ms,
	long long limit_ms)
{
	/* No device is on its way: the display is there or will not come. */
	if (attaching == 0U)
		return present ? SESSIOND_DISPLAY_READY : SESSIOND_DISPLAY_NONE;

	/* The wait is bounded: a driver that never settles gives its answer up. */
	if (waited_ms >= limit_ms)
		return SESSIOND_DISPLAY_TIMEOUT;

	/* Succeeded: a device is still attaching, so the wait goes on. */
	return SESSIOND_DISPLAY_WAIT;
}

/*
 * Decides whether a session that ended crashed: status is its wait status,
 * logged_out says it asked for the Log Out, stopping that sessiond or the
 * machine is ending.  A signal or an exit with an error is a crash; an exit
 * of 0 is the session's own end.  Returns 1 when it crashed.
 */
int
sessiond_session_crashed(
	int status,
	int logged_out,
	int stopping)
{
	int exited;

	/* A Log Out, or an end sessiond or the machine asked for. */
	if (logged_out || stopping)
		return 0;

	/* Killed by a signal. */
	exited = WIFEXITED(status);
	if (!exited)
		return 1;

	/* Succeeded: an error is a crash, 0 the session's own end. */
	return WEXITSTATUS(status) != 0;
}

/*
 * Notes a crash of the session at now_ms and decides whether the same
 * user's session starts again: not when it is the
 * SESSIOND_RESTART_CRASHES-th within SESSIOND_RESTART_WINDOW_MS (the
 * crashes are then forgotten, and the login screen comes).  Returns 1 when
 * the session starts again.
 */
int
sessiond_restart_due(
	struct sessiond_crashes *crashes,
	long long now_ms)
{
	unsigned index;
	unsigned kept;

	/* The crashes older than the window are forgotten. */
	kept = 0U;
	for (index = 0U; index < crashes->count; index++) {
		if (now_ms - crashes->at_ms[index] < SESSIOND_RESTART_WINDOW_MS)
			crashes->at_ms[kept++] = crashes->at_ms[index];
	}
	crashes->count = kept;

	/* This one, the oldest giving way when the list is full. */
	if (crashes->count == SESSIOND_RESTART_CRASHES) {
		for (index = 1U; index < crashes->count; index++)
			crashes->at_ms[index - 1U] = crashes->at_ms[index];
		crashes->count--;
	}
	crashes->at_ms[crashes->count] = now_ms;
	crashes->count++;

	/* Too many in the window: the login screen. */
	if (crashes->count >= SESSIOND_RESTART_CRASHES) {
		sessiond_crashes_clear(crashes);
		return 0;
	}

	/* Succeeded: the session starts again. */
	return 1;
}

/*
 * Returns the seconds to wait before a crashed session starts again: none
 * when the session had reached READY (it ran, and what it left is released
 * by now), SESSIOND_RESTART_PAUSE when it failed before READY.
 */
unsigned
sessiond_restart_pause(
	int was_ready)
{
	return was_ready ? 0U : SESSIOND_RESTART_PAUSE;
}

/* Forgets the seat's crashes: a new login's session starts with none. */
void
sessiond_crashes_clear(
	struct sessiond_crashes *crashes)
{
	unsigned index;

	/* No crash noted. */
	for (index = 0U; index < SESSIOND_RESTART_CRASHES; index++)
		crashes->at_ms[index] = 0;
	crashes->count = 0U;
}
