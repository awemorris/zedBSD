/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the rules of the suspended state (suspended-rules.c):
 * every combination of the facts against the order of the table, and the
 * wait before a window out of sight is suspended.
 *
 * Built and run by wayland-suspended-rules-host-test.sh.
 */

#include "suspended-rules.h"

#include <stdio.h>
#include <string.h>

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

static void test_check(int passed, const char *what);
static unsigned test_expected(unsigned bits);
static void test_table(void);
static void test_wait(void);

int
main(
	void)
{
	/* The facts, then the time. */
	test_table();
	test_wait();

	/* The result. */
	if (test_failures != 0U) {
		printf("FAIL: %u of %u checks\n", test_failures, test_checks);
		return 1;
	}
	printf("PASS %u checks\n", test_checks);
	return 0;
}

/* Counts one check and says a failed one. */
static void
test_check(
	int passed,
	const char *what)
{
	test_checks++;
	if (passed)
		return;
	test_failures++;
	fprintf(stderr, "FAIL: %s\n", what);
}

/* The reason the table gives for the facts whose bits are set, in the table's order. */
static unsigned
test_expected(
	unsigned bits)
{
	static const unsigned answer[9] = {
		KWL_SUSPENDED_SEEN,
		KWL_SUSPENDED_SEEN,
		KWL_SUSPENDED_OFF,
		KWL_SUSPENDED_LOCK,
		KWL_SUSPENDED_SEEN,
		KWL_SUSPENDED_SEEN,
		KWL_SUSPENDED_HOME,
		KWL_SUSPENDED_HIDDEN,
		KWL_SUSPENDED_COVERED
	};
	unsigned row;

	/* The first row whose fact is set decides. */
	for (row = 0U; row < 9U; row++) {
		if ((bits & (1U << row)) != 0U)
			return answer[row];
	}
	return KWL_SUSPENDED_SEEN;
}

/* All 512 combinations of the nine facts. */
static void
test_table(
	void)
{
	struct kwl_suspended_facts facts;
	unsigned bits;
	unsigned reason;

	for (bits = 0U; bits < 512U; bits++) {
		memset(&facts, 0, sizeof(facts));
		facts.gpu_away = (bits >> 0) & 1U;
		facts.recorded = (bits >> 1) & 1U;
		facts.screen_off = (bits >> 2) & 1U;
		facts.locked = (bits >> 3) & 1U;
		facts.moving = (bits >> 4) & 1U;
		facts.overview = (bits >> 5) & 1U;
		facts.home = (bits >> 6) & 1U;
		facts.hidden = (bits >> 7) & 1U;
		facts.covered = (bits >> 8) & 1U;
		reason = kwl_suspended_decide(&facts);
		if (reason != test_expected(bits))
			fprintf(stderr, "bits %u: %s\n", bits, kwl_suspended_reason_name(reason));
		test_check(reason == test_expected(bits), "the facts decide by the table");
	}

	test_check(strcmp(kwl_suspended_reason_name(KWL_SUSPENDED_COVERED), "covered") == 0, "the last reason's word");
	test_check(strcmp(kwl_suspended_reason_name(99U), "unknown") == 0, "a number that is no reason");
}

/* The wait before a window out of sight is suspended. */
static void
test_wait(
	void)
{
	uint64_t since;
	uint64_t due;
	unsigned suspended;

	/* Out of sight at 1000: suspended at 1500, not before. */
	since = 0U;
	due = 0U;
	suspended = kwl_suspended_next(0U, KWL_SUSPENDED_HOME, &since, 1000U, &due);
	test_check(suspended == 0U && since == 1000U && due == 1500U, "the wait starts");
	due = 0U;
	suspended = kwl_suspended_next(0U, KWL_SUSPENDED_HOME, &since, 1499U, &due);
	test_check(suspended == 0U && due == 1500U, "1499 is too early");
	due = 0U;
	suspended = kwl_suspended_next(0U, KWL_SUSPENDED_LOCK, &since, 1500U, &due);
	test_check(suspended == 1U && due == 0U, "1500 suspends, whatever the reason by then");

	/* Another reason keeps it; seen ends it at once. */
	suspended = kwl_suspended_next(1U, KWL_SUSPENDED_OFF, &since, 1600U, &due);
	test_check(suspended == 1U, "a suspended window stays so");
	suspended = kwl_suspended_next(1U, KWL_SUSPENDED_SEEN, &since, 1700U, &due);
	test_check(suspended == 0U && since == 0U, "seen is not suspended and starts over");

	/* The earliest end is kept. */
	since = 0U;
	due = 1200U;
	(void)kwl_suspended_next(0U, KWL_SUSPENDED_HOME, &since, 1000U, &due);
	test_check(due == 1200U, "an earlier due time stays");
	since = 0U;
	due = 1600U;
	(void)kwl_suspended_next(0U, KWL_SUSPENDED_HOME, &since, 1000U, &due);
	test_check(due == 1500U, "a later due time is lowered");

	/* A clock at 0 is not taken for "seen". */
	since = 0U;
	due = 0U;
	suspended = kwl_suspended_next(0U, KWL_SUSPENDED_HOME, &since, 0U, &due);
	test_check(suspended == 0U && since == 1U, "the wait can start at time 0");
}
