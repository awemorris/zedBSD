/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * sections with nowait ([OMP52] 11.3, 15.6).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. Four sections with nowait: after the region every slot is set once.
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
