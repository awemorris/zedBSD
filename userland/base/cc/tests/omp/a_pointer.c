/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Pointer iteration variables ([OMP52] 4.4.1).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. char *p from a to a + 100: each element once.
 * 2. int *p from b to b + 100 by 2: the even elements once, the odd ones
 *    never.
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
