/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * lastprivate on a worksharing loop ([OMP52] 5.4.5).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. for over i from 0 to 999 with x = i * 2 in the body and lastprivate(x):
 *    x is 1998 after the loop.
 * 2. The same with schedule(dynamic, 7) and schedule(guided): 1998.
 * 3. lastprivate of an array, each element set in the last iteration: the
 *    original gets those elements.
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
