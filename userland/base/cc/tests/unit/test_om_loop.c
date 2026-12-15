/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the worksharing loop builder, also used for sections, and
 * the last iteration mark ([OMP52] 11.5, 5.4.5).
 *
 * Loops are built in a parallel region, outlined, and run with the
 * interpreter as a team of 1 and as a sequential team of 4.
 *
 * Cases to write, each with its expected values derived from the
 * specification or by hand (never from the compiler's output):
 * 1. The IR shape of begin, body, latch and end, checked by ir_verify.
 * 2. Each logical iteration from 0 to count - 1 runs once, in order, with
 *    the schedules static, dynamic, guided, auto and runtime.
 * 3. last is 1 only in the thread that ran iteration count - 1.
 * 4. count 0: no iteration, and last is 1 in thread 0.
 * 5. continue in the body goes to the latch.
 * 6. A sections shape: count the number of sections, a switch on the index.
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
	status = check_report("test_om_loop");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
