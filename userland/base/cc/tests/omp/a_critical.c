/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The critical construct ([OMP52] 15.2).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. Each thread adds 1 to a shared counter OMPTEST_ITERATIONS times inside
 *    critical: the total is the team size times OMPTEST_ITERATIONS.
 *
 * The control: built with -DOMPTEST_CONTROL, the construct under test is
 * left out, and with 4 threads that build must fail in some run.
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
