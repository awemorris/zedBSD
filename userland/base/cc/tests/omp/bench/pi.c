/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The integral of 4 / (1 + x * x) from 0 to 1 by the midpoint rule with
 * 100000000 steps: a compute-bound reduction.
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
 * 1. Variant "reduction": parallel for reduction(+: sum).
 * 2. Check: the result is within 1e-9 of 3.14159265358979323846.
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
