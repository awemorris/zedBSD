/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the lp64d calling convention.
 */

#include <stdio.h>
#include <stdint.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ld/ld.h"
#include "riscv64/rv.h"

/* Checks rv scalar ints. */
static void
test_rv_scalar_ints(void)
{
	CHECK_TODO();
}

/* Checks rv scalar doubles. */
static void
test_rv_scalar_doubles(void)
{
	CHECK_TODO();
}

/* Checks rv long double pair. */
static void
test_rv_long_double_pair(void)
{
	CHECK_TODO();
}

/* Checks rv long double split. */
static void
test_rv_long_double_split(void)
{
	CHECK_TODO();
}

/* Checks rv flatten one double. */
static void
test_rv_flatten_one_double(void)
{
	CHECK_TODO();
}

/* Checks rv flatten two floats. */
static void
test_rv_flatten_two_floats(void)
{
	CHECK_TODO();
}

/* Checks rv flatten float int. */
static void
test_rv_flatten_float_int(void)
{
	CHECK_TODO();
}

/* Checks rv flatten no fpr left. */
static void
test_rv_flatten_no_fpr_left(void)
{
	CHECK_TODO();
}

/* Checks rv flatten union not. */
static void
test_rv_flatten_union_not(void)
{
	CHECK_TODO();
}

/* Checks rv flatten three floats. */
static void
test_rv_flatten_three_floats(void)
{
	CHECK_TODO();
}

/* Checks rv struct by reference. */
static void
test_rv_struct_by_reference(void)
{
	CHECK_TODO();
}

/* Checks rv hidden result. */
static void
test_rv_hidden_result(void)
{
	CHECK_TODO();
}

/* Checks rv return float int. */
static void
test_rv_return_float_int(void)
{
	CHECK_TODO();
}

/* Checks rv variadic double in gpr. */
static void
test_rv_variadic_double_in_gpr(void)
{
	CHECK_TODO();
}

/* Checks rv variadic long double even. */
static void
test_rv_variadic_long_double_even(void)
{
	CHECK_TODO();
}

/* Checks rv variadic after stack. */
static void
test_rv_variadic_after_stack(void)
{
	CHECK_TODO();
}

/* Checks rv stack alignment. */
static void
test_rv_stack_alignment(void)
{
	CHECK_TODO();
}

/* Checks rv counts. */
static void
test_rv_counts(void)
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
	test_rv_scalar_ints();
	test_rv_scalar_doubles();
	test_rv_long_double_pair();
	test_rv_long_double_split();
	test_rv_flatten_one_double();
	test_rv_flatten_two_floats();
	test_rv_flatten_float_int();
	test_rv_flatten_no_fpr_left();
	test_rv_flatten_union_not();
	test_rv_flatten_three_floats();
	test_rv_struct_by_reference();
	test_rv_hidden_result();
	test_rv_return_float_int();
	test_rv_variadic_double_in_gpr();
	test_rv_variadic_long_double_even();
	test_rv_variadic_after_stack();
	test_rv_stack_alignment();
	test_rv_counts();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_rv_abi");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
