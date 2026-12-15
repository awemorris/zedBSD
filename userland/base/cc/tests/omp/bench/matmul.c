/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The product of two dense 1024 by 1024 double matrices: a memory- and
 * compute-bound loop nest.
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
 * 1. Variant "ikj": parallel for over the rows of the result, with the i, k,
 *    j loop order.
 * 2. Check: with A[i][k] = i + k and B[k][j] = k - j (small integers, so the
 *    sums are exact), every 64th element of the result equals the sum worked
 *    out in closed form.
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
