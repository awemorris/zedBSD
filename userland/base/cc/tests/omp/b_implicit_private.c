/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implicitly private variables ([OMP52] 5.1.1).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. The iteration variable of a worksharing loop: each thread's iterations
 *    are right even though it is declared outside.
 * 2. A local declared inside the region: each thread's copy is its own.
 * 3. A static local declared inside the region is shared: a value thread 0
 *    stores in it is read by main after the region.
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
