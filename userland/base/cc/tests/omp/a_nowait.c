/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A worksharing loop with nowait ([OMP52] 15.6).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. Two loops in one region, the first with nowait, writing a[] and b[]:
 *    after the region (its implicit barrier) a[i] and b[i] are right for
 *    every i.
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
