/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the reduction identities and combiners ([OMP52] 5.5.3,
 * Table 5.1 and Table 5.2).
 *
 * Each operation and type is run with the interpreter; the values are
 * computed by hand.
 *
 * Cases to write, each with its expected values derived from the
 * specification or by hand (never from the compiler's output):
 * 1. Identities: 0 for + - | ^ || and .neqv., 1 for * && and .eqv., all
 *    bits one for &, the least and greatest values of each integer type for
 *    max and min, minus and plus infinity for floating types.
 * 2. Combiners for each operation and integer, floating, _Bool (result 0 or
 *    1) and signed and unsigned max and min.
 * 3. om_reduce_lock and om_reduce_unlock emit the entry and exit calls.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "omp/om.h"

/*
 * Runs the cases and reports the result.
 */
int
main(void)
{
	int status;

	/* Counts the cases that are not written yet. */
	CHECK_TODO();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_om_reduce");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
