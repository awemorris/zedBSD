/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A worksharing loop with schedule(static) ([OMP52] 11.5, 11.5.3).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. for over i from 0 to 999: count[i] is 1 for every i after the loop.
 * 2. A loop of 3 iterations in a team of 4: every iteration once, nothing
 *    else written.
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
