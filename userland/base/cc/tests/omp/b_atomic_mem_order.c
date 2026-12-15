/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The memory-order clauses of atomic ([OMP52] 15.8.1, 15.8.4).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. atomic update with seq_cst, acq_rel, release and relaxed, atomic read
 *    with acquire and atomic write with release: totals and values right.
 * 2. A release write of a flag after a plain write of data, and an acquire
 *    read of the flag in another thread: data is seen (teams of 2 or more; a
 *    team of 1 passes).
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
