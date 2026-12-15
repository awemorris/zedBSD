/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reductions on every arithmetic type ([OMP52] 5.5.3).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. + over char, short, int, long, long long, their unsigned types, float,
 *    double and long double with small values: the exact sums.
 * 2. + on unsigned int that wraps: the sum modulo 2 to the 32.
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
