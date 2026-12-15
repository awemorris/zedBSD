/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * lastprivate on the iteration variable ([OMP52] 5.4.5).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. for (i = 0; i < 100; i += 3) with lastprivate(i): i is 102 after the
 *    loop (the value after sequential execution).
 * 2. for (i = 5; i < 5; i++) with lastprivate(i): i is 5 (sequential
 *    execution assigns the initial value).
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
