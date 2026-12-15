/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The num_threads clause ([OMP52] 10.1.1, 10.1.2).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. With omp_set_dynamic(0) and omp_get_max_threads() >= 3: num_threads(3)
 *    gives omp_get_num_threads() 3 in the region and three distinct thread
 *    numbers.
 * 2. num_threads(1): a team of 1, omp_in_parallel() 0.
 * 3. num_threads(k) with k a variable set to 2 at run time: a team of 2 when
 *    omp_get_max_threads() >= 2 (the expression is evaluated at run time,
 *    once).
 * 4. A region without the clause after one with it: the team size is
 *    omp_get_max_threads() again (the clause does not change nthreads-var).
 *
 * Not run as a sequential team: a thread waits for or reads what another
 * thread wrote outside worksharing, or the check is about which thread runs
 * what.
 */

#define OMPTEST_NO_SEQ 1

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
