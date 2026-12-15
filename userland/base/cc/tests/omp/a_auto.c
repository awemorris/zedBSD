/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * schedule(auto) ([OMP52] 11.5.3).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. schedule(auto) over 1000 iterations: count[i] is 1 for every i.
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
