/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The simple and nestable lock routines ([OMP52] 18.9.1, 18.9.3 to 18.9.6).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. A lock around a shared counter incremented OMPTEST_ITERATIONS times by
 *    each thread: the total is the team size times OMPTEST_ITERATIONS.
 * 2. omp_test_lock on an unset lock returns nonzero and sets it; on a set
 *    lock (held by another thread) it returns 0.
 * 3. A nestable lock set three times by one thread: omp_test_nest_lock then
 *    returns the nesting count 4 to the owner; after four unsets another
 *    thread can set it.
 * 4. The checks between two threads pass with nothing to do on a team of 1.
 * 5. Every lock is destroyed at the end.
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
