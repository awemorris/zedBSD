/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The combined parallel sections construct ([OMP52] 17.3, 17.4).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. parallel sections with three sections: each once.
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
