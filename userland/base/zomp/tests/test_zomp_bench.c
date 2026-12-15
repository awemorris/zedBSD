/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host measurement of reference timings of the runtime on the host (fork and join,
 * barrier, a static and a dynamic loop, the reduction lock).  The numbers
 * are printed, never judged.
 *
 * Cases to write, each with its expected values derived from the
 * specification or by hand:
 *  1. Each measurement with teams of 1 to 4, repeated, reported as the time
 *    of one operation.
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
	status = check_report("test_zomp_bench");
	return status;
}
