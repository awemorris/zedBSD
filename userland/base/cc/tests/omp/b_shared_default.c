/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Variables are shared by default ([OMP52] 5.1.1).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. A local of main declared before the region and written by thread 0 in
 *    the region: main reads the value after the region.
 * 2. A file-scope variable and a static local, each written by thread 0:
 *    visible after the region.
 * 3. A heap block reached through a shared pointer, written by each thread
 *    at its number: every slot set after the region.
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
