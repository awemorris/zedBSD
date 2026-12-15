/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The barrier at the end of a worksharing loop ([OMP52] 15.3.2).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. A loop writes a[i] = i + 1 with no nowait; after it, in the same
 *    region, every thread sums a[] and gets n * (n + 1) / 2.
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
