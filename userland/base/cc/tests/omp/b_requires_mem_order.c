/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The requires directive with atomic_default_mem_order ([OMP52] 8.2).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. requires atomic_default_mem_order(seq_cst) at file scope, then atomic
 *    updates with no clause: the totals right.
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
