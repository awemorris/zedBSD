/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for src/hal/arm64/watch-policy.h: the stall watch draws its
 * self check and its look at the other CPUs only until the stop is handed
 * to the kernel's fatal handler, so that they never draw over the kernel's
 * countdown.  The calling CPU's own fatal stop is always drawn.
 *
 * Build and run:
 *   cc -std=gnu11 -O1 -Wall -Wextra -Werror -I. -Iinclude \
 *     -fsanitize=address,undefined -fno-sanitize-recover=all \
 *     tests/arm64-watch-policy-host-test.c -o build/arm64-watch-policy-host-test && \
 *     ./build/arm64-watch-policy-host-test
 */

#include <stdio.h>
#include <stdlib.h>

#include "../src/hal/arm64/watch-policy.h"

static void expect(int condition, const char *what);
static void test_table(void);
static void test_handed_values(void);

/* How many checks failed. */
static int failures;

/*
 * Runs every check and reports whether all passed.
 */
int
main(
	void)
{
	/* Runs the checks. */
	test_table();
	test_handed_values();

	/* Reports the outcome. */
	if (failures != 0) {
		printf("FAIL: %d checks failed\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("PASS\n");
	return 0;
}

/*
 * Records one failed check without stopping the run.
 */
static void
expect(
	int condition,
	const char *what)
{
	/* Names the failed check so a run shows every failure. */
	if (!condition) {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

/*
 * The three kinds of report against the two states of the hand-over.
 */
static void
test_table(void)
{
	/* Before the hand-over every kind is drawn. */
	expect(arm64_watch_report_allowed(ARM64_WATCH_REPORT_FATAL, 0U) == 1,
	    "fatal is drawn before the hand-over");
	expect(arm64_watch_report_allowed(ARM64_WATCH_REPORT_SELF, 0U) == 1,
	    "self check is drawn before the hand-over");
	expect(arm64_watch_report_allowed(ARM64_WATCH_REPORT_OTHERS, 0U) == 1,
	    "look at the others is drawn before the hand-over");

	/* After it only the fatal stop's own text is. */
	expect(arm64_watch_report_allowed(ARM64_WATCH_REPORT_FATAL, 1U) == 1,
	    "fatal is drawn after the hand-over");
	expect(arm64_watch_report_allowed(ARM64_WATCH_REPORT_SELF, 1U) == 0,
	    "self check is not drawn after the hand-over");
	expect(arm64_watch_report_allowed(ARM64_WATCH_REPORT_OTHERS, 1U) == 0,
	    "look at the others is not drawn after the hand-over");
}

/*
 * Any nonzero value of the flag counts as handed over.
 */
static void
test_handed_values(void)
{
	/* A flag that is not exactly 1 still says handed. */
	expect(arm64_watch_report_allowed(ARM64_WATCH_REPORT_SELF, 2U) == 0,
	    "self check is not drawn when the flag is 2");
	expect(arm64_watch_report_allowed(ARM64_WATCH_REPORT_OTHERS, 0x80000000U) == 0,
	    "look at the others is not drawn when the flag is large");
	expect(arm64_watch_report_allowed(ARM64_WATCH_REPORT_FATAL, 0x80000000U) == 1,
	    "fatal is drawn when the flag is large");
}
