/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Loops with no iteration ([OMP52] 4.4.1, 11.5).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. for (i = 5; i < 5; i++), for (i = 5; i < 3; i++) and for (i = 0; i > 0;
 *    i--): the body never runs, and the threads pass the loop (no hang).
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
