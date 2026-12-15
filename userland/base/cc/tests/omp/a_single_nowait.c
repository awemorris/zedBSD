/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * single with nowait ([OMP52] 11.1, 15.6).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. Three single nowait constructs in a row: each body runs once, checked
 *    after the region.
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
