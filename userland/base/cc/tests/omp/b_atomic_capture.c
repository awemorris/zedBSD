/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * atomic capture ([OMP52] 15.8.4, 4.3.1.3).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. v = x++ by each thread OMPTEST_ITERATIONS times: the captured values
 *    are all different and cover 0 to the total minus 1.
 * 2. The block forms { v = x; x += 1; } and { x += 1; v = x; }, v = ++x, v =
 *    x--: the captured values are the old or the new value as the form says.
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
