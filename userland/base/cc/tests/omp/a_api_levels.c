/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The nesting routines ([OMP52] 18.2.17 to 18.2.20).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. Outside any region: omp_get_level() 0, omp_get_active_level() 0,
 *    omp_get_ancestor_thread_num(0) 0, omp_get_team_size(0) 1, and -1 from
 *    both for level 1 and for -1.
 * 2. In a region: omp_get_level() 1, omp_get_active_level() 1 when the team
 *    is larger than 1 and 0 otherwise, omp_get_ancestor_thread_num(1) equal
 *    to omp_get_thread_num(), omp_get_team_size(1) equal to
 *    omp_get_num_threads(), and -1 for level 2.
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
