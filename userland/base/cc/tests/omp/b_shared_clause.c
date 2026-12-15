/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The shared clause ([OMP52] 5.4.2).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. shared(x, a) with default(none): writes by thread 0 visible after the
 *    region; each thread writes its own a[t].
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
