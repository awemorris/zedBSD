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
 * It checks that the compositor's exit line with error 19 (ENODEV, what a
 * start that could open no GPU ends with) is the lack of a GPU, and that
 * other errors (a stop, another failure), a number that only begins with
 * 19, other lines, an empty line and no line are not.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/sessiond tests/sessiond-gpu-reason-host-test.c -o <out> && <out>
 */

#include "userland/desktop/sessiond/fallback-rules.c"

#include <stdio.h>

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void check(int condition, const char *name);

/*
 * Runs every case and reports the count.
 */
int
main(
	void)
{
	/* The lack of a GPU. */
	check(sessiond_reason_no_gpu("KWL EXIT frames=0 error=19 cleanup_failed=0 pid=7 input_events=0 seat_events=0 at_ms=9") == 1, "error 19 is the lack of a GPU");

	/* Other ends. */
	check(sessiond_reason_no_gpu("KWL EXIT frames=0 error=5 cleanup_failed=0 pid=7") == 0, "error 5 is not");
	check(sessiond_reason_no_gpu("KWL EXIT frames=0 error=4 cleanup_failed=0 pid=7") == 0, "error 4 is not");
	check(sessiond_reason_no_gpu("KWL EXIT frames=0 error=190 cleanup_failed=0 pid=7") == 0, "error 190 is not");
	check(sessiond_reason_no_gpu("KWL EXIT frames=0 error=119 cleanup_failed=0 pid=7") == 0, "error 119 is not");
	check(sessiond_reason_no_gpu("KWL COMPOSE unavailable errno=19") == 0, "another line with 19 is not");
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
