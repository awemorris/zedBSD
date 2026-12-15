/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the IR additions for OpenMP: the operand positions of every
 * instruction, the deep copy of instructions, the region descriptions with
 * their verification rules, and their text form.
 *
 * Cases to write, each with its expected values derived from the
 * specification or by hand (never from the compiler's output):
 * 1. ir_inst_operand_count and ir_inst_operand_at for every operation:
 *    three inline positions, and for a call the callee, each argument and
 *    the result address in that order (a table by hand from the instruction
 *    layout).
 * 2. ir_inst_copy of a call and of a switch: the copy and the original
 *    share no call description, argument array or case table; changing the
 *    copy leaves the original unchanged.
 * 3. The optimizer's results are unchanged after it uses the public operand
 *    functions: the existing IR tests and the -O1 output stay the same.
 * 4. A function made by ir_func_new has an empty omp_regions, freed with
 *    the module.
 * 5. Text round trip of region lines ("omp parallel r0 parent - blocks
 *    [b3,b10) slots [s4,s8) vregs [v20,v56) nthreads v3 if - flags 0"):
 *    printed and parsed back the same.
 * 6. Each verification rule broken once (a jump out of the range, a jump
 *    into the middle, a slot or register used outside, an outer register
 *    assigned inside, va_start inside, overlapping siblings, num_threads
 *    made inside, a region reaching the optimizer): one error each.
 * 7. A well-formed nest of regions: the verifier accepts it.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"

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
	status = check_report("test_ir_omp");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
