/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The cost of the constructs themselves: each is repeated many times; the
 * fourth field is the whole time and a fifth field the time of one (the
 * whole time divided by the repeat count).
 *
 * Like the conformance programs it calls only printf, malloc, free, abort
 * and the routines of <omp.h>, so omprun can run it on the host; the numbers
 * are judged only on real machines.  The same source built without -fopenmp
 * is the serial baseline.  Each measurement prints one line
 * "NAME,VARIANT,THREADS,SECONDS" (THREADS from omp_get_max_threads(), 1 in
 * the serial build), timed with omp_get_wtime around the work after one
 * untimed warm-up run.  The program checks its own result and ends with
 * status 0, or aborts through OMPTEST_CHECK.
 *
 * 1. Variants "parallel" (an empty parallel region, 10000 times), "barrier"
 *    (a barrier in one region, 100000 times), "for_static" and "for_dynamic"
 *    (an empty worksharing loop of team-size iterations, 100000 times), and
 *    "reduction" (a parallel region with reduction(+: s) of one addition,
 *    10000 times).
 * 2. Check: the reduction variant's sum equals the team size times the
 *    repeat count.
 */

#include <omp.h>
#include "omptest.h"

/*
 * Runs the measurements; the body is not written yet.
 */
int
main(void)
{
	return OMPTEST_TODO;
}
