/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the translation of OpenMP constructs to IR: the order of
 * slots around parallel regions, clause expressions, firstprivate copies,
 * lastprivate, reductions, worksharing, synchronization and atomic.
 *
 * Each source is opened with fe_test_open (with code generation) and openmp
 * is set in both pp_options and options before the first token is read; a
 * C99 or later case sets the standard and initializes the lexer again. The
 * IR text is checked, and the outlined program is run with the interpreter
 * as a team of 1 and as a sequential team of 4.
 *
 * Cases to write, each with its expected values derived from the
 * specification or by hand (never from the compiler's output):
 * 1. Before the translation is written, an FE_S_OMP statement gives "OpenMP
 *    constructs are not supported yet" and no internal error.
 * 2. parallel for over an outer i: the slot of the shadow of i is inside
 *    the region's range; the same for for inside parallel.
 * 3. Outer parallel private(x), inner parallel reading x: the slot of x is
 *    inside the outer range and outside the inner one; the own private slot
 *    is not in the context.
 * 4. default(private), default(firstprivate) and default(none) around a use
 *    of x: the deferred shadow's slot in the range, every thread sees the
 *    value from just before the construct, the error for none.
 * 5. Outer private(s), inner reduction(+:s), then use(s): the slot of the
 *    outer shadow inside the outer range and outside the inner one;
 *    ir_verify accepts it.
 * 6. parallel for lastprivate(x) schedule(dynamic, ch) with deferred
 *    shadows of x and ch: the same.
 * 7. master, masked, single, critical, barrier and flush: the IR shape; a
 *    structured block ending in goto.
 * 8. for and sections with firstprivate, lastprivate (the barrier when a
 *    variable is both), count 0 (lastprivate of the loop variable is the
 *    bound), and the combined constructs.
 * 9. Loops from the canonical loop tests with a variable bound, a pointer
 *    loop variable and a step of 0 at run time: the count, each value and
 *    the lastprivate value agree with the hand computations.
 * 10. Reduction on parallel and on worksharing: the value is the sum of the
 *     contributions of the sequential team of 4.
 * 11. atomic with each memory order: the lowering of the order table.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"
#include "fe/fe_omp.h"
#include "tests/unit/fe_testlib.h"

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
	status = check_report("test_fe_omp_irgen");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
