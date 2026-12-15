/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * When the graphical login has failed to start and the text console's
 * login takes over (fallback-rules.c, ws239-p001; BUG-122 for the count),
 * and when a session that crashed starts again for its user.  Nothing
 * here reads a file or starts a program, so the host tests run it alone.
 */

#ifndef SESSIOND_FALLBACK_RULES_H
#define SESSIOND_FALLBACK_RULES_H

#include <stddef.h>

/* How many greeters in a row may fail before the console's login takes over (BUG-122: six, about half a minute). */
#define SESSIOND_GREETER_FAILURES	6U

/* A greeter that ends with an error within this many seconds of its start has failed. */
#define SESSIOND_GREETER_QUICK_SECONDS	20L

/* How long a greeter may take to say READY (to take the display) before it is ended as failed, in seconds. */
#define SESSIOND_GREETER_START_SECONDS	60L

/*
 * How long greeters failing in a row may keep the screen from the console,
 * in milliseconds, counted from the start of the first of them: two that
 * hang without READY (about two minutes) reach it, not six (six minutes).
 */
#define SESSIOND_FAILURE_STREAK_MS	90000LL

/*
 * A session that crashed is started again for the same user without the
 * login screen, unless it is the SESSIOND_RESTART_CRASHES-th crash within
 * SESSIOND_RESTART_WINDOW_MS: the login screen comes then, so that a
 * session that cannot run is not started again without end.
 */
#define SESSIOND_RESTART_CRASHES	3U
#define SESSIOND_RESTART_WINDOW_MS	120000LL

/* The wait, in seconds, before a session that failed before READY starts again; one that had run (it took the display) starts again at once. */
#define SESSIOND_RESTART_PAUSE		1U

/* The times of the seat's last crashes (the monotonic milliseconds), the oldest first. */
struct sessiond_crashes {
	long long at_ms[SESSIOND_RESTART_CRASHES];
	unsigned count;
};

/*
 * The failures in a row that make the console's login take over, and when
 * the first of them began (the monotonic milliseconds).  failures is 0
 * when nothing failed; start_ms is meaningful only while it is not.
 */
struct sessiond_streak {
	unsigned failures;
	long long start_ms;
};

/*
 * When the greeters failed for want of a GPU and the console's login is
 * due, the GPU is probed (opened by the greeter's account) before the
 * console takes over: a GPU that failed while something holds it is
 * waited for, a usable one starts the greeter again, any other answer
 * leaves it to the console.  The waits between probes: the first, the
 * longest, and how many times in a row the greeter may be started again
 * after a probe that opened without reaching READY before the console
 * takes over after all.
 */
#define SESSIOND_GPU_PROBE_FIRST_SECONDS	2U
#define SESSIOND_GPU_PROBE_LONGEST_SECONDS	30U
#define SESSIOND_GPU_RECOVERIES			1U

/* What the console's due judgment does after the GPU probe (sessiond_gpu_next). */
enum sessiond_gpu_step {
	SESSIOND_GPU_CONSOLE,		/* the console's login takes over */
	SESSIOND_GPU_WAIT,		/* the GPU is failed and held: probe again later */
	SESSIOND_GPU_GREETER		/* the GPU opens: the greeter starts again, the counts at 0 */
};

/* A function that opens a path like open(2) (the probe's seam for the host tests). */
typedef int (*sessiond_open_fn)(const char *path, int flags);

/* What the wait for the display does next (sessiond_display_next, ws270-p006a). */
enum sessiond_display_step {
	SESSIOND_DISPLAY_READY,		/* the display is there and no GPU device is attaching */
	SESSIOND_DISPLAY_NONE,		/* no display and no GPU device attaching: it will not come */
	SESSIOND_DISPLAY_WAIT,		/* a GPU device is attaching: look again after a moment */
	SESSIOND_DISPLAY_TIMEOUT	/* a GPU device is still attaching after the bound */
};

void sessiond_streak_clear(struct sessiond_streak *streak);
void sessiond_streak_autologin(struct sessiond_streak *streak, int took, int error, long long autologin_ms);
int sessiond_streak_greeter_failed(struct sessiond_streak *streak, long long attempt_ms, long long now_ms, long long *elapsed_ms);
int sessiond_gpu_spent(unsigned recoveries);
enum sessiond_gpu_step sessiond_gpu_next(int no_gpu, int probe_errno, unsigned recoveries);
unsigned sessiond_gpu_interval(unsigned probes);
int sessiond_gpu_probe_open(const char *path, sessiond_open_fn open_function);
int sessiond_greeter_failed(int ready, int status, long seconds);
enum sessiond_display_step sessiond_display_next(int present, unsigned attaching, long long waited_ms, long long limit_ms);
int sessiond_console_due(unsigned failures, long long streak_ms);
int sessiond_reason_no_gpu(const char *line);
int sessiond_session_crashed(int status, int logged_out, int stopping);
int sessiond_restart_due(struct sessiond_crashes *crashes, long long now_ms);
unsigned sessiond_restart_pause(int was_ready);
void sessiond_crashes_clear(struct sessiond_crashes *crashes);

#endif
