/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Orphaned worksharing and binding ([OMP52] 11.5, 11.3, 11.1).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. A function with a for directive called from a region: the loop is
 *    shared by the team, every iteration once.
 * 2. The same function called outside any region: it runs as a team of 1,
 *    every iteration once.
 * 3. An orphaned single and sections in a function called from a region:
 *    each body once.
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
