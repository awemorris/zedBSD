/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Named critical constructs and the hint clause ([OMP52] 15.2, 15.1.2).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. Two counters, one under critical(a) and one under critical(b) with
 *    hint(omp_sync_hint_none), each incremented OMPTEST_ITERATIONS times per
 *    thread: both totals right.
 * 2. critical(a) in two different functions guards one counter: the total is
 *    right (one name is one lock).
 * 3. An unnamed critical in two functions guards one counter: the total is
 *    right.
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
