/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * default(none) with every variable listed ([OMP52] 5.4.1).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. default(none) shared(a, n) private(t) firstprivate(k): the region runs
 *    and the results are as with the clauses alone.
 * 2. A const-qualified variable and a variable declared inside the region
 *    need no clause.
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
