/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the -O1 passes.
 */

#include <stdio.h>
#include <stdint.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"

/* Checks simplify unreachable. */
static void
test_simplify_unreachable(void)
{
	CHECK_TODO();
}

/* Checks simplify const branch. */
static void
test_simplify_const_branch(void)
{
	CHECK_TODO();
}

/* Checks simplify thread and merge. */
static void
test_simplify_thread_and_merge(void)
{
	CHECK_TODO();
}

/* Checks promote basic. */
static void
test_promote_basic(void)
{
	CHECK_TODO();
}

/* Checks promote rejects. */
static void
test_promote_rejects(void)
{
	CHECK_TODO();
}

/* Checks fold int. */
static void
test_fold_int(void)
{
	CHECK_TODO();
}

/* Checks fold keeps traps. */
static void
test_fold_keeps_traps(void)
{
	CHECK_TODO();
}

/* Checks fold float. */
static void
test_fold_float(void)
{
	CHECK_TODO();
}

/* Checks identities. */
static void
test_identities(void)
{
	CHECK_TODO();
}

/* Checks copy propagate. */
static void
test_copy_propagate(void)
{
	CHECK_TODO();
}

/* Checks dead code. */
static void
test_dead_code(void)
{
	CHECK_TODO();
}

/* Checks verify after each pass. */
static void
test_verify_after_each_pass(void)
{
	CHECK_TODO();
}

/* Checks side effect ops kept. */
static void
test_side_effect_ops_kept(void)
{
	CHECK_TODO();
}

/* Checks equivalence. */
static void
test_equivalence(void)
{
	CHECK_TODO();
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_simplify_unreachable();
	test_simplify_const_branch();
	test_simplify_thread_and_merge();
	test_promote_basic();
	test_promote_rejects();
	test_fold_int();
	test_fold_keeps_traps();
	test_fold_float();
	test_identities();
	test_copy_propagate();
	test_dead_code();
	test_verify_after_each_pass();
	test_side_effect_ops_kept();
	test_equivalence();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ir_opt");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
