/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * atomic on long double and other types wider than the lock-free ones
 * ([OMP52] 15.8.4).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. long double update by every thread: the exact total.
 * 2. A long double member of a struct and a long double array element as x:
 *    the same.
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
