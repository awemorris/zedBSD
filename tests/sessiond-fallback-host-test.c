/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of how sessiond counts the graphical login's failures
 * and what it does before the console takes over (BUG-614 X4, X5:
 * userland/desktop/sessiond/fallback-rules.c).
 *
 * It replays the timelines of the T3 runs with a fake clock: the
 * automatic login's session took the display and crashed three times, then
 * the greeters failed for want of a GPU that came back about a minute and a
 * half after the reset (X4), or did not (X5).  It checks that
 *  - a login whose session took the display is not a failure to start, and
 *    one that never did is, counted from its start (F1);
 *  - the console's login is not due at the first greeter, whatever the
 *    uptime was when the automatic login started (F1);
 *  - the GPU is waited for with the intervals 2, 4, 8, 16, 30, 30 seconds
 *    while a probe says EIO, the greeter starts again at an open, the
 *    console takes over for any other answer and for any other reason (F2);
 *  - a greeter started again after a probe that opened and that never
 *    said READY is not started again by another probe: the console takes
 *    over (the loop ends);
 *  - the probe opens the node, closes it and returns 0 or the open's errno.
 *  - a crashed session that had reached READY starts again at once, one
 *    that failed before READY after the one second pause (BUG-715).
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/sessiond tests/sessiond-fallback-host-test.c -o <out> && <out>
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

#include "userland/desktop/sessiond/fallback-rules.c"

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

/* The wait before a greeter's next try, as main.c's main_retry_delay gives it (1, 2, 4, 8, 16). */
static unsigned
retry_delay(
	unsigned count)
{
	unsigned delay;
	unsigned index;

	delay = 1U;
	for (index = 1U; index < count && delay < 16U; index++)
		delay *= 2U;
	return delay;
}

static void
check(
	int condition,
	const char *name)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL %s\n", name);
	}
}

/*
 * One boot's timeline, in milliseconds on a clock that starts at boot_ms.
 * The automatic login's session took the display (took) and crashed; its
 * restarts gave up; greeters of 15 seconds then fail from reset_s + 14
 * seconds after boot, one after the other with the waits of main.c.
 * Greeter number ok_at (counted from 1, 0 for none) reaches READY and
 * stays instead of failing.  Returns the number of the greeter after which
 * the console was due (0 when it never was within the greeters tried).
 */
static unsigned
timeline(
	long long boot_ms,
	int took,
	unsigned ok_at,
	unsigned most)
{
	struct sessiond_streak streak;
	long long autologin_ms;
	long long attempt_ms;
	long long now_ms;
	long long elapsed_ms;
	unsigned number;
	int error;
	int due;

	sessiond_streak_clear(&streak);

	/* The automatic login's start, and its end 94 seconds in: the last session said nothing in its 15 seconds. */
	autologin_ms = boot_ms;
	now_ms = boot_ms + 94000LL;
	error = 5;
	sessiond_streak_autologin(&streak, took, error, autologin_ms);

	/* The greeters. */
	for (number = 1U; number <= most; number++) {
		attempt_ms = now_ms;
		now_ms = attempt_ms + 15000LL;
		if (number == ok_at)
			return 0;
		due = sessiond_streak_greeter_failed(&streak, attempt_ms, now_ms, &elapsed_ms);
		if (due)
			return number;
		now_ms += (long long)retry_delay(streak.failures) * 1000LL;
	}
	return 0;
}

static int
fake_open_eio(
	const char *path,
	int flags)
{
	(void)path;
	(void)flags;
	errno = EIO;
	return -1;
}

static int
fake_open_nodev(
	const char *path,
	int flags)
{
	(void)path;
	(void)flags;
	errno = ENODEV;
	return -1;
}

static int
fake_open_denied(
	const char *path,
	int flags)
{
	(void)path;
	(void)flags;
	errno = EACCES;
	return -1;
}

static int fake_path_flags;
static int fake_last_descriptor;

static int
fake_open_ok(
	const char *path,
	int flags)
{
	(void)path;
	fake_path_flags = flags;
	fake_last_descriptor = open("/dev/null", O_RDONLY);
	return fake_last_descriptor;
}

/*
 * Runs every case and reports the count.
 */
int
main(
	void)
{
	struct sessiond_streak streak;
	long long elapsed;
	unsigned recoveries;
	unsigned number;
	unsigned index;
	static const unsigned expected[] = { 2U, 4U, 8U, 16U, 30U, 30U, 30U };
	int due;

	/* F1: a login whose session took the display is no failure to start; one that never did is, from its start. */
	sessiond_streak_clear(&streak);
	sessiond_streak_autologin(&streak, 1, 0, 1800);
	check(streak.failures == 0U, "a login that took the display is no failure");
	sessiond_streak_clear(&streak);
	sessiond_streak_autologin(&streak, 1, 5, 1800);
	check(streak.failures == 0U, "a session that took the display and ended with an error is no failure to start");
	sessiond_streak_clear(&streak);
	sessiond_streak_autologin(&streak, 0, 5, 1800);
	check(streak.failures == 1U && streak.start_ms == 1800, "a login that never took the display is the first failure, from its start");
	sessiond_streak_clear(&streak);
	sessiond_streak_autologin(&streak, 0, 0, 1800);
	check(streak.failures == 0U, "a login that ended without an error and without the display is no failure");

	/* F1: X4 and X5, whatever the uptime when the automatic login started. */
	number = timeline(1800LL, 1, 0U, 12U);
	check(number >= 5U && number <= 6U, "X4 (the display taken): the console is due at the fifth or sixth greeter, not the first");
	check(timeline(80000LL, 1, 0U, 12U) == number, "the same with the automatic login at 80 s");
	check(timeline(3600000LL, 1, 0U, 12U) == number, "the same with the automatic login at one hour");
	check(timeline(86400000LL, 1, 0U, 12U) == number, "the same with the automatic login at one day");
	check(timeline(1800LL, 1, 4U, 12U) == 0U, "X4 with the GPU back for the fourth greeter: the console is never due");
	check(timeline(3600000LL, 1, 4U, 12U) == 0U, "X4 with the GPU back at one hour of uptime: the console is never due");

	/* A login that never took the display is counted from its start: the second greeter is due after a minute and a half. */
	check(timeline(1800LL, 0, 0U, 12U) == 1U, "no display at the login: the console is due at the first greeter (the streak is over a minute and a half old)");
	check(timeline(80000LL, 0, 0U, 12U) == 1U, "the same, autologin at 80 s");

	/* The count and the time bound of the greeters alone. */
	sessiond_streak_clear(&streak);
	due = 0;
	for (index = 0U; index < SESSIOND_GREETER_FAILURES; index++)
		due = sessiond_streak_greeter_failed(&streak, 1000LL * (long long)index, 1000LL * (long long)index + 500, &elapsed);
	check(due == 1 && streak.failures == SESSIOND_GREETER_FAILURES, "six quick failures are due");
	sessiond_streak_clear(&streak);
	check(sessiond_streak_greeter_failed(&streak, 100000LL, 115000LL, &elapsed) == 0 && elapsed == 15000LL, "one failure is not due");
	check(sessiond_streak_greeter_failed(&streak, 116000LL, 131000LL, &elapsed) == 0 && elapsed == 31000LL, "two failures within a minute and a half are not due");
	check(sessiond_streak_greeter_failed(&streak, 140000LL, 195000LL, &elapsed) == 1 && elapsed == 95000LL, "three failures kept the screen over a minute and a half: due");

	/* F2: the decision after the probe. */
	check(sessiond_gpu_next(1, EIO, 0U) == SESSIOND_GPU_WAIT, "no GPU and EIO: wait");
	check(sessiond_gpu_next(1, 0, 0U) == SESSIOND_GPU_GREETER, "no GPU and an open: the greeter");
	check(sessiond_gpu_next(1, ENODEV, 0U) == SESSIOND_GPU_CONSOLE, "no GPU and ENODEV: the console");
	check(sessiond_gpu_next(1, EACCES, 0U) == SESSIOND_GPU_CONSOLE, "no GPU and EACCES: the console");
	check(sessiond_gpu_next(1, ENOENT, 0U) == SESSIOND_GPU_CONSOLE, "no GPU and ENOENT: the console");
	check(sessiond_gpu_next(1, -1, 0U) == SESSIOND_GPU_CONSOLE, "no GPU and a probe that did not work: the console");
	check(sessiond_gpu_next(0, EIO, 0U) == SESSIOND_GPU_CONSOLE, "another reason and EIO: the console");
	check(sessiond_gpu_next(0, 0, 0U) == SESSIOND_GPU_CONSOLE, "another reason and an open: the console");

	/* F2: the intervals. */
	for (index = 0U; index < sizeof(expected) / sizeof(expected[0]); index++)
		check(sessiond_gpu_interval(index) == expected[index], "the probe's interval grows 2, 4, 8, 16 up to 30");

	/* F2: the loop ends: one greeter started after an open, no READY, and the next due judgment is the console's. */
	recoveries = 0U;
	check(!sessiond_gpu_spent(recoveries), "no recovery yet: not spent");
	check(sessiond_gpu_next(1, 0, recoveries) == SESSIOND_GPU_GREETER, "first probe that opens: the greeter");
	recoveries++;
	check(sessiond_gpu_spent(recoveries), "after one recovery without READY: spent");
	check(sessiond_gpu_next(1, 0, recoveries) == SESSIOND_GPU_CONSOLE, "a second open without READY in between: the console");
	check(sessiond_gpu_next(1, EIO, recoveries) == SESSIOND_GPU_CONSOLE, "a GPU failed again after a recovery without READY: the console, not a wait");
	recoveries = 0U;
	check(sessiond_gpu_next(1, 0, recoveries) == SESSIOND_GPU_GREETER, "after a READY (the count back to 0) a recovery is allowed again");

	/* F2: the probe opens the node with read and write, closes it, and returns 0 or the errno. */
	check(sessiond_gpu_probe_open("/dev/gpu0", fake_open_eio) == EIO, "the probe returns EIO");
	check(sessiond_gpu_probe_open("/dev/gpu0", fake_open_nodev) == ENODEV, "the probe returns ENODEV");
	check(sessiond_gpu_probe_open("/dev/gpu0", fake_open_denied) == EACCES, "the probe returns EACCES");
	check(sessiond_gpu_probe_open("/dev/gpu0", fake_open_ok) == 0, "the probe returns 0 at an open");
	check((fake_path_flags & O_ACCMODE) == O_RDWR, "the probe opens read and write");
	check((fake_path_flags & O_CLOEXEC) != 0, "the probe opens close-on-exec");
	check(fcntl(fake_last_descriptor, F_GETFD) < 0, "the probe closes the descriptor");

	/* The pause before a crashed session starts again: none after one that ran, the second before READY. */
	check(sessiond_restart_pause(1) == 0U, "a session that reached READY starts again at once");
	check(sessiond_restart_pause(0) == 1U, "a session that failed before READY waits a second");

	printf("sessiond-fallback-host-test: %u checks, %u failed\n", checks, failures);
	return failures == 0U ? 0 : 1;
}
