/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the outlining pass: one region, nested and sibling regions,
 * the walk over the children, the renumbering, the context layout and the
 * report.
 *
 * The inputs are IR text with regions; the outlined text is compared with
 * the expected text written by hand, ir_verify accepts it, and the
 * interpreter gives the same result before outlining (team 1) and after it
 * (team 1 and the sequential team 4).
 *
 * Cases to write, each with its expected values derived from the
 * specification or by hand (never from the compiler's output):
 * 1. One region: the child "<parent>.region0" with a context pointer and a
 *    thread number, the new entry block reading the context once, the
 *    parent's entry turned into the context set-up and the __zomp_fork
 *    call.
 * 2. Outer slots go by address, live-in registers by value, in the order of
 *    first use; own private slots are not in the context (report).
 * 3. The if value gives the serial flag; num_threads is passed; proc_bind
 *    flags pass unchanged.
 * 4. __zomp_thread_num calls in the region's own blocks become the thread
 *    number argument.
 * 5. calls_alloca of the child follows its alloca instructions.
 * 6. Three nested regions and three siblings: the children in order,
 *    deterministic names.
 * 7. The parent's dead blocks and moved slots are renumbered once; switch
 *    tables and parameter slots follow.
 * 8. discardable and section are inherited by the child, keep is 0.
 * 9. omp_runtime_used without a region: the ABI mark object is added.
 * 10. A module with no region and no runtime use: unchanged.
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
	status = check_report("test_om_outline");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
