/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Every operator of atomic update ([OMP52] 4.3.1.3).
 *
 * Checks, each with its expected result taken from the specification:
 * 1. x op= v for +, -, *, /, &, |, ^, << and >> on int and unsigned from a
 *    known start, run by one thread: the value C gives for the same
 *    expression.
 * 2. The forms x = x op expr and x = expr op x for the same operators, run
 *    by one thread: the same values.
 * 3. With the team, += and -= by every thread on one counter: the totals
 *    (the order does not matter).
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
