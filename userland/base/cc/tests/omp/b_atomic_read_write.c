/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * atomic read and write ([OMP52] 15.8.4).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. atomic write of a long long alternating between two values while
 *    another thread reads with atomic read: every value read is one of the
 *    two.
 * 2. atomic read and write of double: the same.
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
