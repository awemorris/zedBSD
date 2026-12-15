/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * How schedule(static) gives iterations to threads ([OMP52] 11.5.3).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. schedule(static) over 1000 iterations: each thread gets at most one
 *    contiguous run of iterations, and the runs are in thread number order
 *    and differ in size by at most one.
 * 2. schedule(static, 7): iteration i runs on thread (i / 7) %
 *    omp_get_num_threads().
 * 3. Two loops with the same schedule(static) and the same count in one
 *    region: every iteration runs on the same thread in both.
 *
 * Not run as a sequential team: a thread waits for or reads what another
 * thread wrote outside worksharing, or the check is about which thread runs
 * what.
 */

#define OMPTEST_NO_SEQ 1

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
