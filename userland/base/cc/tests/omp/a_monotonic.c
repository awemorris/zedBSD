/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The monotonic and nonmonotonic schedule modifiers ([OMP52] 11.5.3).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. schedule(monotonic: dynamic, 1) over 1000 iterations: each thread sees
 *    its iterations in increasing order (the last one it saw is below the
 *    next), and every iteration once.
 * 2. schedule(nonmonotonic: dynamic, 4) and schedule(monotonic: static):
 *    every iteration once.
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
