/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the runtime entry table, the ABI mark and the
 * synchronization builders: thread number, barrier, flush, single, the end
 * of worksharing and critical.
 *
 * Each builder is run on a hand-made function; the IR text is compared with
 * the expected text and ir_verify accepts it, and the interpreter runs it.
 *
 * Cases to write, each with its expected values derived from the
 * specification or by hand (never from the compiler's output):
 * 1. Each builder emits a call of the right runtime entry with the table's
 *    types, and sets omp_runtime_used.
 * 2. om_flush emits a seq_cst fence and no call.
 * 3. om_ws_end with and without nowait: the flag argument 1 and 0.
 * 4. om_critical_enter and om_critical_exit for a name, the same name
 *    again, another name and no name: one cache object and one name object
 *    per name, a null name pointer for the unnamed critical.
 * 5. Each builder called with no current block (after a return): a new
 *    block is made first and ir_verify accepts the function.
 * 6. om_rt_abi_mark: one internal kept object referring to __zomp_abi_v1,
 *    made once.
 * 7. The constants against the runtime's zomp.h (included here): each
 *    OM_SCHED_* equals the ZOMP_SCHED_* of the same name (the five kinds,
 *    KIND_MASK, MONOTONIC, NONMONOTONIC, ORDERED); OM_WS_NOWAIT equals
 *    ZOMP_WS_NOWAIT; OM_FORK_SERIAL equals ZOMP_FORK_SERIAL;
 *    IR_OMP_F_PROC_BIND_SHIFT and IR_OMP_F_PROC_BIND_MASK equal
 *    ZOMP_FORK_PROC_BIND_SHIFT and ZOMP_FORK_PROC_BIND_MASK; and no
 *    IR_OMP_F_* bit is inside 0xff (the bits of the fork flags below the
 *    proc_bind field).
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
#include "../zomp/zomp.h"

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
	status = check_report("test_om_sync");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
