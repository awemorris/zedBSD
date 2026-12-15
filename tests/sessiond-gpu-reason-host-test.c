/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the line sessiond tells the console when the greeters
 * failed for want of a GPU (sessiond_reason_no_gpu in
 * userland/desktop/sessiond/fallback-rules.c).
 *
 * It checks that the compositor's exit line with error ENODEV (what a
 * start that could open no GPU ends with) is the lack of a GPU, and that
 * other errors (a stop, another failure), a number that only begins with
 * ENODEV's, other lines, an empty line and no line are not.  The lines are
 * built from the platform's errno constants: zedBSD numbers them
 * differently from Linux (ENODEV is 13 there and 19 on Linux; BUG-854).
 *
 * It runs twice: with the host's errno values, and with
 * -DTEST_ZEDBSD_ERRNO, which sets the values zedBSD's include/uapi/errno.h
 * gives (ENODEV 13, EINTR 7, EIO 5) before the rules are included.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/sessiond tests/sessiond-gpu-reason-host-test.c -o <out> && <out>
 * (and again with -DTEST_ZEDBSD_ERRNO)
 */

#include <errno.h>
#include <stdio.h>

#ifdef TEST_ZEDBSD_ERRNO
/* zedBSD's numbers (include/uapi/errno.h) over the host's. */
#undef ENODEV
#define ENODEV 13
#undef EINTR
#define EINTR 7
#undef EIO
#define EIO 5
#endif

#include "userland/desktop/sessiond/fallback-rules.c"

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void check(int condition, const char *name);
static void exit_line(char *line, size_t size, int error, const char *tail);

/*
 * Runs every case and reports the count.
 */
int
main(
	void)
{
	char line[256];

	/* The lack of a GPU. */
	exit_line(line, sizeof(line), ENODEV, " cleanup_failed=0 pid=7 input_events=0 seat_events=0 at_ms=9");
	check(sessiond_reason_no_gpu(line) == 1, "error ENODEV is the lack of a GPU");

	/* Other ends. */
	exit_line(line, sizeof(line), EIO, " cleanup_failed=0 pid=7");
	check(sessiond_reason_no_gpu(line) == 0, "error EIO is not");
	exit_line(line, sizeof(line), EINTR, " cleanup_failed=0 pid=7");
	check(sessiond_reason_no_gpu(line) == 0, "error EINTR is not");
	exit_line(line, sizeof(line), ENODEV * 10, " cleanup_failed=0 pid=7");
	check(sessiond_reason_no_gpu(line) == 0, "error ENODEV times ten is not");
	exit_line(line, sizeof(line), ENODEV + 100, " cleanup_failed=0 pid=7");
	check(sessiond_reason_no_gpu(line) == 0, "error ENODEV with a hundred added is not");

	/* The other platform's number for ENODEV is not this platform's. */
	exit_line(line, sizeof(line), ENODEV == 19 ? 13 : 19, " cleanup_failed=0 pid=7");
	check(sessiond_reason_no_gpu(line) == 0, "the other platform's ENODEV is not");

	/* Other lines, and none. */
	snprintf(line, sizeof(line), "KWL COMPOSE unavailable errno=%d", ENODEV);
	check(sessiond_reason_no_gpu(line) == 0, "another line with ENODEV is not");
	check(sessiond_reason_no_gpu("") == 0, "an empty line is not");
	check(sessiond_reason_no_gpu(NULL) == 0, "no line is not");

	/* The result. */
	printf("sessiond-gpu-reason-host-test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;
	return 0;
}

/*
 * Counts a check and reports a failed one.
 */
static void
check(
	int condition,
	const char *name)
{
	/* One check more. */
	checks++;

	/* A failed one is told by its name. */
	if (!condition) {
		failures++;
		printf("FAIL %s\n", name);
	}
}

/*
 * Writes a compositor's exit line with the given error and the rest of the
 * line after it.
 */
static void
exit_line(
	char *line,
	size_t size,
	int error,
	const char *tail)
{
	/* The line's head, the error, and the rest. */
	snprintf(line, size, "KWL EXIT frames=0 error=%d%s", error, tail);
}
