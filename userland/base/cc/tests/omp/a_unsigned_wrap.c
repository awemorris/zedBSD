/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unsigned iteration variables near the top of their range ([OMP52] 4.4.1,
 * 4.4.2).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. unsigned int i from 4294967285 while i < 4294967295 by 4: iterations
 *    4294967285, 4294967289 and 4294967293, each once (the next value would
 *    wrap; the iteration count is computed without it).
 * 2. unsigned char from 250 while < 255: 5 iterations.
 * 3. unsigned long from 0 while < 10 by 3: iterations 0, 3, 6 and 9.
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
