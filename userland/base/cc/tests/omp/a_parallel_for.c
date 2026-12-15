/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The combined parallel for construct ([OMP52] 17.3, 17.4).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. parallel for num_threads(2) schedule(dynamic, 5) over 1000 iterations:
 *    every iteration once, and omp_get_num_threads() in the body is at most
 *    2.
 * 2. parallel for if(0): every iteration once on a team of 1.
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
