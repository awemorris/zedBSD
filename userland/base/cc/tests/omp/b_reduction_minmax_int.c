/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The min and max reductions on integers ([OMP52] 5.5.3).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. reduction(min: lo) reduction(max: hi) over a loop of 1000 values with
 *    known extremes: lo and hi are those extremes, or the old values when
 *    they are beyond them.
 * 2. unsigned, long long and char types: the same.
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
