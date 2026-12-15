/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The barrier construct ([OMP52] 15.3.1).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. a[t] = t + 1 by each thread t, a barrier, then each thread reads a[(t +
 *    1) % n]: it is (t + 1) % n + 1.
 * 2. Two rounds of the same with a second array: right in both.
 *
 * The control: built with -DOMPTEST_CONTROL, the construct under test is
 * left out, and with 4 threads that build must fail in some run.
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
