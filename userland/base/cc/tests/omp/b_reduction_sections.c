/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * reduction on sections ([OMP52] 5.5.8).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. sections reduction(+: s) with three sections adding 1, 2 and 4: s is
 *    its old value plus 7.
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
