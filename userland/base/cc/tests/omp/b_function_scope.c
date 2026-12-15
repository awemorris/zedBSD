/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Data-sharing in functions called from a region ([OMP52] 5.1.2).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. A function's local variables are private to the calling thread; its
 *    static locals and file-scope variables are shared; a variable reached
 *    through a pointer argument has the sharing of what it points at.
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
