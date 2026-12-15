/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * atomic update on integers ([OMP52] 15.8.4, 4.3.1.3).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. Each thread adds 1 to a shared int OMPTEST_ITERATIONS times with
 *    atomic: the team size times OMPTEST_ITERATIONS.
 * 2. The same with atomic update and with the forms x++, ++x, x--, --x, x +=
 *    1, x = x + 1 and x = 1 + x (the decrements on a second counter).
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
