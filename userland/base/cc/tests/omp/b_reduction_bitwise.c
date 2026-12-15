/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The &, | and ^ reductions ([OMP52] 5.5.3).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. reduction(|: m) with each thread setting bit t: m has bits 0 to n - 1
 *    and its old bits.
 * 2. a all ones before; reduction(&: a) with each thread clearing bit t of
 *    its copy: a has bits 0 to n - 1 cleared and the rest set.
 * 3. reduction(^: x) with every thread xoring 1: x is the old value xor (n &
 *    1).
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
