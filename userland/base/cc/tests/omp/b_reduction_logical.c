/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The && and || reductions ([OMP52] 5.5.3).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. all = 1 before; reduction(&&: all) with every copy set to 1: all is 1;
 *    again with thread 0's copy set to 0: 0; all = 0 before with every copy
 *    1: 0 (the original takes part).
 * 2. any = 0 before; reduction(||: any) with only the last thread's copy set
 *    to 1: 1; with no copy set: 0; any = 1 before with no copy set: 1.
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
