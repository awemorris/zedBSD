/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * schedule(runtime) and the run-sched-var routines ([OMP52] 11.5.3, 18.2.11,
 * 18.2.12).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. omp_set_schedule(omp_sched_dynamic, 2) then omp_get_schedule: kind
 *    omp_sched_dynamic, chunk 2.
 * 2. schedule(runtime) over 1000 iterations after each of omp_sched_static,
 *    omp_sched_dynamic, omp_sched_guided and omp_sched_auto: count[i] is 1
 *    for every i.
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
