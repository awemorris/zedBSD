/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Privatization in nested regions ([OMP52] 5.4.3, 5.1.1).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. An outer region with private(x) and an inner region (inactive with one
 *    active level) using x as shared: the inner region sees the outer
 *    thread's copy.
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
