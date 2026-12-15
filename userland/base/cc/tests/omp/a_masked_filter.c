/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The masked construct and the filter clause ([OMP52] 10.5, 10.5.1).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. masked: the body runs once, on thread 0.
 * 2. masked filter(1): the body runs once on thread 1 when the team has 2 or
 *    more threads, and not at all on a team of 1.
 * 3. masked filter(t) with t set at run time to the team size minus 1: the
 *    body runs once, on that thread.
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
