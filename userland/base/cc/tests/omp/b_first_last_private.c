/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A variable in both firstprivate and lastprivate ([OMP52] 5.4.4, 5.4.5).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. x = 10 before; for over i from 0 to 99 with firstprivate(x)
 *    lastprivate(x), where every iteration checks that its copy is 10 and
 *    the last iteration (i == 99) sets its copy to x + 1: x is 11 after the
 *    loop and no check failed.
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
