/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the interpreter's OpenMP mode: __zomp_fork runs the region
 * body once per thread of the team, one thread after another; every
 * worksharing goes to thread 0 and barriers do nothing.
 *
 * The inputs are IR text written by hand.
 *
 * Cases to write, each with its expected values derived from the
 * specification or by hand (never from the compiler's output):
 * 1. A fork with omp_team 4: the body runs for threads 0, 1, 2 and 3 in
 *    order, each seeing its number and the team size 4.
 * 2. omp_team 0 and 1, and a fork with the serial flag: a team of 1.
 * 3. A fork inside a region body (nested): a team of 1.
 * 4. The thread number and team size are inherited by functions the body
 *    calls.
 * 5. __zomp_ws_loop and __zomp_ws_next: thread 0 gets [0, count) once, then
 *    0; the other threads get 0 at once; count 0 gives 0.
 * 6. __zomp_ws_single: 1 in thread 0 only.
 * 7. __zomp_ws_end, __zomp_barrier, the reduce, atomic, critical and
 *    ordered entries: no effect.
 * 8. omp_get_thread_num, omp_get_num_threads, omp_get_max_threads,
 *    omp_in_parallel and omp_get_level inside and outside the region.
 * 9. omp_get_wtime: a deterministic value from the step count.
 * 10. A body that is not a function of the module: a trap.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"

/*
 * Runs the cases and reports the result.
 */
int
main(void)
{
	int status;

	/* Counts the cases that are not written yet. */
	CHECK_TODO();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_interp_omp");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
