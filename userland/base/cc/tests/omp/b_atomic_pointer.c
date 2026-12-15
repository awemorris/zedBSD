/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * atomic on a pointer ([OMP52] 15.8.4).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. A shared char pointer advanced with atomic p++ by each thread
 *    OMPTEST_ITERATIONS times: it ends at the start plus the total.
 * 2. atomic capture v = p++: every captured pointer different.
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
