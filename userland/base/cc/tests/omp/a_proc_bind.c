/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The proc_bind clause, accepted with no effect on results ([OMP52] 10.1.4,
 * 18.3.1).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. proc_bind(primary), proc_bind(close), proc_bind(spread) and
 *    proc_bind(master): each region runs on the usual team and every thread
 *    runs the body once.
 * 2. omp_get_proc_bind() returns one of the omp_proc_bind_t values.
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
