/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The min and max reductions on floating types ([OMP52] 5.5.3).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. float, double and long double over values with known extremes,
 *    including negative values and zero: the extremes.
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
