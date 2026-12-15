/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the critical, reduction and atomic locks (zomp_sync.h and the
 * __zomp_critical_*, __zomp_reduce_*, __zomp_atomic_* entries).
 *
 * Cases to write, each with its expected values derived from the
 * specification or by hand:
 *  1. Mutual exclusion counted under contention (teams of 4) for a named
 *    critical, the unnamed one, the reduction and the atomic lock.
 *  2. Two cache words of the same name share one lock; "unnamed" and NULL do
 *    not; zomp_crit_lookup returns the same lock for the same name.
 *  3. Two program pthreads, each the primary of its own team, enter the
 *    critical of the same name: exclusion across the teams (counted).
 *  4. After critical and atomic have been used, fork() (the registered
 *    handlers only; the test does not call zomp_sync_fork_* itself): the
 *    child takes and releases both locks, and so does the parent.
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
	status = check_report("test_zomp_sync");
	return status;
}
