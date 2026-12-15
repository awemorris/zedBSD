/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The combined parallel masked construct ([OMP52] 17.3, 17.4).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. parallel masked: the body runs once, on thread 0.
 * 2. parallel masked filter(0) num_threads(2): the same.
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
