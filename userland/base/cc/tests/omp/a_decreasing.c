/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Decreasing loops and the != test ([OMP52] 4.4.1).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. for (i = 99; i >= 0; i--): every i once.
 * 2. for (i = 99; i > -1; i -= 3): i = 99, 96, ..., 0 once each.
 * 3. for (i = 0; i != 100; i++) and for (i = 100; i != 0; i--): every value
 *    once.
 * 4. long long i from 4000000000 down to 3999999000 by -7: the right count.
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
