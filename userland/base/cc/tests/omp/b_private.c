/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The private clause ([OMP52] 5.4.3).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. private(x) with x = 7 before: each thread sets x to its number times 10
 *    and reads its own value back after a loop of 1000 steps; x is 7 after
 *    the region (the original is not written).
 * 2. private on an array and on a struct: each thread's copy is its own; the
 *    originals unchanged.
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
