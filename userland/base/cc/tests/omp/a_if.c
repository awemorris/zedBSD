/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The if clause of parallel ([OMP52] 3.4, 10.1.1).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. if(0): the region runs on a team of 1, omp_get_num_threads() 1 and
 *    omp_in_parallel() 0, and its body runs once.
 * 2. if(1) and if(parallel: 1): the same team size as without the clause.
 * 3. if(parallel: c) with c set at run time to 0 and then to 1: the team
 *    sizes of the two regions are 1 and the size without the clause.
 * 4. The condition is evaluated once: if(f()) with f counting its calls
 *    leaves the count at 1.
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
