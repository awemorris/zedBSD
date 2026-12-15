/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The firstprivate clause ([OMP52] 5.4.4).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. firstprivate(x) with x = 5: every thread reads 5 first, writes its own
 *    value, and x is 5 after the region.
 * 2. firstprivate of a pointer: each copy points at the same object.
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
