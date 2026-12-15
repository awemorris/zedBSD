/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * firstprivate of a structure ([OMP52] 5.4.4).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. A struct with an int, a double, a char array and a nested struct: each
 *    copy has the original's members; changes do not reach the original.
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
