/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The STREAM triad a[i] = b[i] + s * c[i] over arrays of 2 to the 25
 * doubles: a memory-bound loop.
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
 * 1. Variant "static": parallel for schedule(static), repeated 10 times; the
 *    line also gives the bandwidth in the fifth field (bytes moved divided
 *    by the time).
 * 2. Check: every a[i] equals b[i] + s * c[i] computed again.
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
