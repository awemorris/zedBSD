/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Thread numbers and the team routines inside and outside a region ([OMP52]
 * 18.2.2, 18.2.4, 18.2.5).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. Outside any region: omp_get_thread_num() 0, omp_get_num_threads() 1,
 *    omp_in_parallel() 0.
 * 2. Inside: omp_get_thread_num() is in [0, omp_get_num_threads()) and
 *    differs between threads (seen[] marks each number once), and
 *    omp_in_parallel() is 1 exactly when omp_get_num_threads() > 1 (the
 *    region is active).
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
