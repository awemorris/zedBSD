/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The + reduction ([OMP52] 5.5.8, 5.5.3).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. sum = 100 before; each thread adds 1 to sum OMPTEST_ITERATIONS times
 *    with reduction(+: sum): sum is 100 plus the team size times
 *    OMPTEST_ITERATIONS.
 * 2. The - identifier: the same combination as + (the partial results are
 *    added).
 *
 * The control: built with -DOMPTEST_CONTROL, the construct under test is
 * left out, and with 4 threads that build must fail in some run.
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
