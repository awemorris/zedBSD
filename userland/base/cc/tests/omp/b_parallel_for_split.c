/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Clauses of a combined construct go to the right leaf ([OMP52] 17.2).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. parallel for private(t) firstprivate(k) lastprivate(x) reduction(+: s)
 *    shared(a) schedule(static) num_threads(2): every result as with the
 *    separate parallel and for constructs.
 * 2. parallel sections lastprivate(x) reduction(+: s): the same.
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
