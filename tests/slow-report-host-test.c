/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit test for the slow-step report decisions in
 * include/kern/slow-report.h: how a counter difference becomes a time, when
 * a step is long enough to be reported, and when a report of the same kind
 * may be written again.
 *
 * The expected values are worked out by hand from the rules of the report,
 * not taken from what the code answers.
 *
 * cc -std=c99 -O1 -Wall -Wextra -Werror -Iinclude \
 *    -fsanitize=address,undefined -fno-sanitize-recover=all \
 *    tests/slow-report-host-test.c -o <out> && <out>
 *
 * Prints one line per failed check and "slow-report-host-test: PASS" or
 * "FAIL"; the exit status is nonzero on a failure.
 */

#include <stdint.h>
#include <stdio.h>

#include <kern/slow-report.h>

static int checks;
static int failures;

static void
check(
	int condition,
	const char *what)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL: %s\n", what);
	}
}

static void
check_equal(
	uint64_t got,
	uint64_t want,
	const char *what)
{
	checks++;
	if (got != want) {
		failures++;
		printf("FAIL: %s: got %llu, want %llu\n", what,
		    (unsigned long long)got, (unsigned long long)want);
	}
}

int
main(void)
{
	struct slow_report_gate gate;
	int admitted;
	int index;

	/* A 24 MHz counter: 24,000,000 counts make one second. */
	check_equal(slow_report_elapsed(0, 24000000ULL, 24000000ULL, SLOW_REPORT_PER_SECOND_MS),
	    1000ULL, "one second in ms");
	check_equal(slow_report_elapsed(0, 24000000ULL, 24000000ULL, SLOW_REPORT_PER_SECOND_US),
	    1000000ULL, "one second in us");
	check_equal(slow_report_elapsed(12000000ULL, 24000000ULL, 24000000ULL, SLOW_REPORT_PER_SECOND_MS),
	    500ULL, "half a second from a start that is not zero");
	check_equal(slow_report_elapsed(12000000ULL, 24000000ULL, 24000000ULL, SLOW_REPORT_PER_SECOND_US),
	    500000ULL, "half a second in us");
	check_equal(slow_report_elapsed(0, 36000000ULL * 25ULL, 24000000ULL, SLOW_REPORT_PER_SECOND_US),
	    37500000ULL, "37.5 s in us");
	check_equal(slow_report_elapsed(0, 24000ULL, 24000000ULL, SLOW_REPORT_PER_SECOND_MS),
	    1ULL, "exactly one millisecond");
	check_equal(slow_report_elapsed(0, 23999ULL, 24000000ULL, SLOW_REPORT_PER_SECOND_MS),
	    0ULL, "just under a millisecond rounds down");
	check_equal(slow_report_elapsed(0, 24000ULL * 1500ULL + 23999ULL, 24000000ULL, SLOW_REPORT_PER_SECOND_MS),
	    1500ULL, "1.5 s and a bit less than a millisecond");
	check_equal(slow_report_elapsed(0, 36000000ULL * 25ULL, 24000000ULL, SLOW_REPORT_PER_SECOND_MS),
	    37500ULL, "37.5 s with a whole and a fractional part");

	/* A counter that gives no time. */
	check_equal(slow_report_elapsed(500, 100, 24000000ULL, SLOW_REPORT_PER_SECOND_MS),
	    0ULL, "a reading that went backwards");
	check_equal(slow_report_elapsed(0, 1000, 0, SLOW_REPORT_PER_SECOND_MS),
	    0ULL, "no frequency");
	check_equal(slow_report_elapsed(7, 7, 24000000ULL, SLOW_REPORT_PER_SECOND_MS),
	    0ULL, "no time passed");

	/* A very long time saturates, and the fraction does not overflow. */
	check_equal(slow_report_elapsed(0, UINT64_MAX, 1, SLOW_REPORT_PER_SECOND_MS),
	    UINT64_MAX, "a time too large for the unit saturates");
	check_equal(slow_report_elapsed(0, UINT64_MAX, 1000000000000ULL, SLOW_REPORT_PER_SECOND_MS),
	    UINT64_MAX / 1000000000000ULL * 1000ULL +
	    (UINT64_MAX % 1000000000000ULL) * 1000ULL / 1000000000000ULL,
	    "a large counter difference at a fast counter");

	/* The length of a step in ticks. */
	check_equal(slow_report_ticks(100ULL, 350ULL), 250ULL, "ticks between two readings");
	check_equal(slow_report_ticks(350ULL, 350ULL), 0ULL, "no ticks between equal readings");
	check_equal(slow_report_ticks(350ULL, 100ULL), 0ULL, "a reading that went backwards has no ticks");

	/* The threshold is reached at its value, not before. */
	check(!slow_report_reached(999, 1000), "999 ms does not reach 1000 ms");
	check(slow_report_reached(1000, 1000), "1000 ms reaches 1000 ms");
	check(slow_report_reached(1001, 1000), "1001 ms reaches 1000 ms");
	check(!slow_report_reached(0, 1000), "no time does not reach a threshold");
	check(slow_report_reached(0, 0), "a zero threshold is always reached");

	/* The first report of an unstarted gate is admitted; later ones wait the interval out. */
	gate.last_ms = 0;
	gate.armed = 0;
	check(slow_report_gate_admit(&gate, 5000ULL, 10000ULL), "the first report is admitted");
	check_equal(gate.last_ms, 5000ULL, "the first report is recorded");
	check(!slow_report_gate_admit(&gate, 5001ULL, 10000ULL), "a report right after is held back");
	check(!slow_report_gate_admit(&gate, 14999ULL, 10000ULL), "a report just before the interval is held back");
	check_equal(gate.last_ms, 5000ULL, "a held back report is not recorded");
	check(slow_report_gate_admit(&gate, 15000ULL, 10000ULL), "a report at the interval is admitted");
	check_equal(gate.last_ms, 15000ULL, "an admitted report is recorded");
	check(!slow_report_gate_admit(&gate, 24999ULL, 10000ULL), "the interval counts from the last admitted report");
	check(slow_report_gate_admit(&gate, 25000ULL, 10000ULL), "the next interval is admitted");

	/* Time going backwards admits nothing until it catches up. */
	check(!slow_report_gate_admit(&gate, 100ULL, 10000ULL), "a time that went backwards is held back");
	check_equal(gate.last_ms, 25000ULL, "a time that went backwards is not recorded");

	/* A started gate waits the interval out before its first report. */
	slow_report_gate_start(&gate, 1000ULL);
	check(!slow_report_gate_admit(&gate, 30999ULL, 30000ULL), "a started gate holds back before the interval");
	check(slow_report_gate_admit(&gate, 31000ULL, 30000ULL), "a started gate admits at the interval");

	/* A step that stays slow writes one line per interval, not one per look. */
	gate.last_ms = 0;
	gate.armed = 0;
	admitted = 0;
	for (index = 0; index < 100; index++) {
		if (slow_report_gate_admit(&gate, (uint64_t)index * 1000ULL, 10000ULL))
			admitted++;
	}
	check_equal((uint64_t)admitted, 10ULL, "100 s of looks at one a second give 10 reports at 10 s");

	/* A zero interval admits every report. */
	gate.last_ms = 0;
	gate.armed = 0;
	admitted = 0;
	for (index = 0; index < 5; index++) {
		if (slow_report_gate_admit(&gate, 42ULL, 0ULL))
			admitted++;
	}
	check_equal((uint64_t)admitted, 5ULL, "a zero interval admits all");

	printf("slow-report-host-test: %s (%d checks)\n", failures == 0 ? "PASS" : "FAIL", checks);
	return failures == 0 ? 0 : 1;
}
