/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The thread-count, timer and processor routines ([OMP52] 18.2.1, 18.2.3,
 * 18.2.6, 18.2.7, 18.7.1, 18.10.1, 18.10.2).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. omp_set_num_threads(2) then a region: a team of 2 when
 *    omp_get_max_threads() >= 2; omp_get_max_threads() returns 2 after the
 *    call.
 * 2. omp_set_dynamic(0) makes omp_get_dynamic() 0.
 * 3. omp_get_num_procs() >= 1.
 * 4. omp_get_wtime() does not decrease over 1000 calls, and omp_get_wtick()
 *    > 0.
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
