/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the split of combined constructs into leaves: where each
 * clause goes, the shared clauses added on the outer leaf, nowait on a
 * combined construct, and the links between the leaves ([OMP52] 17.2,
 * 17.4).
 *
 * Each source is opened with fe_test_open (FE_TEST_NO_CODEGEN unless
 * stated) and openmp is set in both pp_options and options before the first
 * token is read; a C99 or later case sets the standard and initializes the
 * lexer again. The loops are canonical and the nesting right, so that later
 * passes add no error.
 *
 * Cases to write, each with its expected values derived from the
 * specification or by hand (never from the compiler's output):
 * 1. parallel for with private, firstprivate, lastprivate, reduction,
 *    shared, default, if, num_threads, proc_bind, schedule and order: outer
 *    gets shared, default, if, num_threads, proc_bind and the added shared
 *    of the firstprivate, lastprivate and reduction variables; inner gets
 *    private, firstprivate, lastprivate, reduction, schedule and order;
 *    leaf of each clause per the table.
 * 2. parallel sections with the same clauses but schedule and order: the
 *    same split, inner kind SECTIONS.
 * 3. parallel masked private firstprivate reduction filter(1): outer gets
 *    the data-sharing clauses, inner the filter, nothing added.
 * 4. parallel master: inner MASKED with master_spelling 1, no clause.
 * 5. parallel for nowait, parallel sections nowait, parallel masked nowait:
 *    one error each "'nowait' cannot appear on ...", split_outer stays
 *    NULL.
 * 6. firstprivate(x) lastprivate(x): one added shared item.
 * 7. shared(x) reduction(+:x): only the duplicate error of the data-sharing
 *    checks (no shared added).
 * 8. if(parallel: n): on the outer leaf, modifiers 1.
 * 9. private(a) default(private): inner own holds the shadows of a and i,
 *    outer own the deferred shadow of y.
 * 10. The tree of 1: outer body is the inner FE_S_OMP, inner body the
 *     original body, loop pointers equal, parents and scope depths as
 *     described.
 * 11. parallel, for and sections alone: split_outer is NULL.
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
	status = check_report("test_fe_omp_split");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
