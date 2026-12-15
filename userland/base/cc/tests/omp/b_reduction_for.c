/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * reduction on a worksharing loop ([OMP52] 5.5.8).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. for reduction(+: s) over i from 1 to 1000 adding i: s is 500500 plus
 *    its old value, with schedule(static), dynamic and guided.
 * 2. Two reduction clauses on one loop: both right.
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
