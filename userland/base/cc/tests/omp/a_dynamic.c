/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * schedule(dynamic) ([OMP52] 11.5.3).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. schedule(dynamic, 3) over 1000 iterations: count[i] is 1 for every i,
 *    and the iterations 3k, 3k + 1 and 3k + 2 run on one thread.
 * 2. schedule(dynamic) with no chunk over 10 iterations: every iteration
 *    once.
 */

#include <omp.h>
#include "omptest.h"

/*
 * Runs the checks; the body is not written yet.
 */
int
main(void)
{
	return OMPTEST_TODO;
}
