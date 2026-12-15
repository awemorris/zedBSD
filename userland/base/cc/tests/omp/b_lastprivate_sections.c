/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * lastprivate on sections ([OMP52] 5.4.5).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. Three sections setting x to 1, 2 and 3 with lastprivate(x): x is 3
 *    after the construct.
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
