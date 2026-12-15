/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The * reduction ([OMP52] 5.5.3).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. p = 3 before; each thread multiplies p by 2 once with reduction(*: p):
 *    p is 3 times 2 to the team size.
 * 2. double with reduction(*: d) over a loop of factors 1.0 and 0.5: the
 *    exact power of two.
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
