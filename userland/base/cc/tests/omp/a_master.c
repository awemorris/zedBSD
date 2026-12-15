/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The master directive, the deprecated name of masked ([OMP52] 10.5).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. master in a region: the body runs once, on thread 0 (it records
 *    omp_get_thread_num()).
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
