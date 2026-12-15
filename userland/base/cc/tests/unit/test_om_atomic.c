/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the atomic builder: each form of read, write, update and
 * capture for each type class, and the lowering of the memory order
 * ([OMP52] 4.3.1.3, 15.8.4).
 *
 * Each form and type is built in a small function and run with the
 * interpreter; the values are computed by hand.
 *
 * Cases to write, each with its expected values derived from the
 * specification or by hand (never from the compiler's output):
 * 1. Integers of 8 to 64 bits: add, sub, and, or, xor with x on the left as
 *    an atomic read-modify-write; the others as a compare-exchange loop;
 *    read and write as atomic load and store.
 * 2. _Bool: every update as a compare-exchange loop, the result 0 or 1.
 * 3. Pointers: add and sub scaled by the element size.
 * 4. float and double: a compare-exchange loop on the integer of the same
 *    width.
 * 5. om_atomic_lock_enter and om_atomic_lock_exit (the front end's path
 *    for long double and complex): __zomp_atomic_enter and
 *    __zomp_atomic_exit, with a seq_cst fence before the enter and after
 *    the exit only for seq_cst.  om_atomic with a long double or complex
 *    type is an internal error (checked by the description, not run).
 * 6. Capture of the old and of the new value: the result register holds the
 *    right value.
 * 7. value on the left (x = value - x): computed in that order.
 * 8. The memory order table: seq_cst everywhere; acq_rel gives acquire for
 *    read, release for write and acq_rel for update; release on read and
 *    acquire on write become relaxed; the failure order is relaxed.
 * 9. op_type: signed char x = -128 with x /= -1 and op_type int: x becomes
 *    -128 (128 converted back to signed char, the wrap of the target), and
 *    no I8 division is emitted (an I8 sdiv of -128 by -1 traps on x86_64).
 * 10. int x = 1 with x += 0.5 and op_type double: x stays 1 (1.5 truncated);
 *     x = 3 with x -= 0.5: 2.
 * 11. _Bool x = 0 with x += 2 and op_type int: x becomes 1; x = 1 with
 *     x -= 1: 0.
 * 12. Shifts: unsigned char x = 0x81 with x <<= 1 and op_type int: x
 *     becomes 0x02 (0x102 converted back); int x = -8 with x >>= 1: -4
 *     (the arithmetic shift the compiler documents for negative values).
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
	status = check_report("test_om_atomic");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
