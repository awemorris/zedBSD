/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the barrier (zomp_bar.h) on teams the test forms by hand with
 * pthreads.
 *
 * Cases to write, each with its expected values derived from the
 * specification or by hand:
 *  1. Teams of 1 to 4 threads, 10^5 barriers: in each round every thread
 *    writes its slot, waits, and checks every other slot of the round.
 *  2. The same with spin_limit 0 (blocking at once) and with the default.
 *  3. A barrier of size 1 returns and leaves the sense alone.
 *  4. Reset for another size after a run, then run again.
 *  5. The watchdog catches a lost wake-up; the jitter build reruns all.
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
	status = check_report("test_zomp_bar");
	return status;
}
