/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Every thread of a parallel team runs the region once ([OMP52] 10.1).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. n = omp_get_max_threads() before the region; in the region each thread
 *    stores 1 in seen[omp_get_thread_num()] and adds 1 to its own slot of
 *    calls[], and thread 0 stores omp_get_num_threads() in size.  Expected:
 *    1 <= size <= n, seen[0] to seen[size - 1] are 1 and the rest 0, and
 *    every calls[t] for t < size is 1.
 * 2. Code after the region runs once on the initial thread: a counter
 *    incremented after the region is 1.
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
