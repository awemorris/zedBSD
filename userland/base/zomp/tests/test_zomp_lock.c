/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the lock routines of <omp.h>.
 *
 * Cases to write, each with its expected values derived from the
 * specification or by hand:
 *  1. Simple locks: init, set, unset, test (1 when free, 0 when held by
 *    another thread), destroy; mutual exclusion counted under contention.
 *  2. Nestable locks: the count reported by omp_test_nest_lock, nesting by
 *    the owner, exclusion of other threads, release at count 0.
 *  3. The with_hint forms with every hint.
 */

#define CHECK_IMPLEMENTATION
#include "check.h"

#include "../omp.h"
#include "../zomp.h"
#include "../zomp_icv.h"
#include "../zomp_test.h"
#include "../zomp_thr.h"

/*
 * Runs the cases and reports the result.
 */
int
main(void)
{
	int status;

	/* Stops the program if a case hangs. */
	check_watchdog(60);

	/* Counts the cases that are not written yet. */
	CHECK_TODO();

	/* Reports the summary line the runner reads. */
	status = check_report("test_zomp_lock");
	return status;
}
