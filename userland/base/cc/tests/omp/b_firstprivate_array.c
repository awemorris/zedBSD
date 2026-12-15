/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * firstprivate of an array ([OMP52] 5.4.4).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. int a[100] filled with i * 3: each thread's copy has the same elements;
 *    changes do not reach the original.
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
