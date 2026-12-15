/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * atomic update on floating types ([OMP52] 15.8.4).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. Each thread adds 1.0 to a shared float, double and long double
 *    OMPTEST_ITERATIONS times: exact totals (the values stay below 2 to the
 *    24).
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
