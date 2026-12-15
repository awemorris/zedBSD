/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A histogram of 2 to the 24 pseudo-random values (a linear congruential
 * generator per index, so the values do not depend on the thread) into 256
 * bins: contended updates.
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
 * 1. Variants "atomic" (atomic update of the bin) and "critical" (a critical
 *    construct around it).
 * 2. Check: the bins sum to the number of values, and both variants give the
 *    same bins as the serial count.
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
