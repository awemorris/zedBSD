/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * default(private) ([OMP52] 5.4.1).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. x = 3 before; with default(private) each thread sets its own x; x is 3
 *    after the region.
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
