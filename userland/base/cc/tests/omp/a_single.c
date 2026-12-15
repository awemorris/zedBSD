/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The single construct ([OMP52] 11.1).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. A single in a region: its body runs once (a counter is 1).
 * 2. A value the single body stores is read by every thread after the
 *    construct (its implicit barrier).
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
