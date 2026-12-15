/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The flush construct between two threads ([OMP52] 15.8.5).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. With a team of 2 or more: thread 0 writes data = 42, flushes and sets
 *    flag with an atomic write; thread 1 waits with an atomic read of flag
 *    and a flush, then reads data 42. Skipped (passes) on a team of 1.
 * 2. flush with a list (flush(flag)) and with the acq_rel, release and
 *    acquire clauses in the same pattern: the same result.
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
