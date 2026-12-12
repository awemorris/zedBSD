/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the AAPCS64 calling convention.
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
#include "arm64/a64.h"

/* Checks a64 scalar kinds. */
static void
test_a64_scalar_kinds(void)
{
	CHECK_TODO();
}

/* Checks a64 hfa two doubles. */
static void
test_a64_hfa_two_doubles(void)
{
	CHECK_TODO();
}

/* Checks a64 hfa four floats. */
static void
test_a64_hfa_four_floats(void)
{
	CHECK_TODO();
}

/* Checks a64 hfa five floats not. */
static void
test_a64_hfa_five_floats_not(void)
{
	CHECK_TODO();
}

/* Checks a64 hfa mixed not. */
static void
test_a64_hfa_mixed_not(void)
{
	CHECK_TODO();
}

/* Checks a64 hfa long double pair. */
static void
test_a64_hfa_long_double_pair(void)
{
	CHECK_TODO();
}

/* Checks a64 union same type hfa. */
static void
test_a64_union_same_type_hfa(void)
{
	CHECK_TODO();
}

/* Checks a64 union mixed not hfa. */
static void
test_a64_union_mixed_not_hfa(void)
{
	CHECK_TODO();
}

/* Checks a64 composite 12. */
static void
test_a64_composite_12(void)
{
	CHECK_TODO();
}

/* Checks a64 composite 24 indirect. */
static void
test_a64_composite_24_indirect(void)
{
	CHECK_TODO();
}

/* Checks a64 layout nine ints. */
static void
test_a64_layout_nine_ints(void)
{
	CHECK_TODO();
}

/* Checks a64 va start after nine ints. */
static void
test_a64_va_start_after_nine_ints(void)
{
	CHECK_TODO();
}

/* Checks a64 layout nine doubles. */
static void
test_a64_layout_nine_doubles(void)
{
	CHECK_TODO();
}

/* Checks a64 layout hfa no split. */
static void
test_a64_layout_hfa_no_split(void)
{
	CHECK_TODO();
}

/* Checks a64 layout align16 even. */
static void
test_a64_layout_align16_even(void)
{
	CHECK_TODO();
}

/* Checks a64 layout indirect result x8. */
static void
test_a64_layout_indirect_result_x8(void)
{
	CHECK_TODO();
}

/* Checks a64 layout return hfa. */
static void
test_a64_layout_return_hfa(void)
{
	CHECK_TODO();
}

/* Checks a64 layout return pair. */
static void
test_a64_layout_return_pair(void)
{
	CHECK_TODO();
}

/* Checks a64 layout indirect arg. */
static void
test_a64_layout_indirect_arg(void)
{
	CHECK_TODO();
}

/* Checks a64 layout stack alignment. */
static void
test_a64_layout_stack_alignment(void)
{
	CHECK_TODO();
}

/* Checks a64 layout f128. */
static void
test_a64_layout_f128(void)
{
	CHECK_TODO();
}

/* Checks a64 layout variadic same. */
static void
test_a64_layout_variadic_same(void)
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
	test_a64_scalar_kinds();
	test_a64_hfa_two_doubles();
	test_a64_hfa_four_floats();
	test_a64_hfa_five_floats_not();
	test_a64_hfa_mixed_not();
	test_a64_hfa_long_double_pair();
	test_a64_union_same_type_hfa();
	test_a64_union_mixed_not_hfa();
	test_a64_composite_12();
	test_a64_composite_24_indirect();
	test_a64_layout_nine_ints();
	test_a64_va_start_after_nine_ints();
	test_a64_layout_nine_doubles();
	test_a64_layout_hfa_no_split();
	test_a64_layout_align16_even();
	test_a64_layout_indirect_result_x8();
	test_a64_layout_return_hfa();
	test_a64_layout_return_pair();
	test_a64_layout_indirect_arg();
	test_a64_layout_stack_alignment();
	test_a64_layout_f128();
	test_a64_layout_variadic_same();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_a64_abi");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
