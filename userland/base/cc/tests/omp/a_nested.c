/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Nested parallel regions with one active level ([OMP52] 10.1.1, 18.2.15).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. omp_set_max_active_levels(1); an outer region and an inner region in
 *    it.  Each outer thread runs the inner region on a team of 1: inside it
 *    omp_get_num_threads() 1, omp_get_thread_num() 0, omp_get_level() 2 and
 *    omp_get_active_level() equal to the outer region's.
 * 2. Each outer thread runs the inner body once: per-outer-thread counters
 *    are all 1.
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
