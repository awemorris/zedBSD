/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the AMD64 calling convention.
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
#include "x86_64/x64.h"

/* Checks scalar classes. */
static void
test_scalar_classes(void)
{
	CHECK_TODO();
}

/* Checks agg two ints. */
static void
test_agg_two_ints(void)
{
	CHECK_TODO();
}

/* Checks agg int float same eightbyte. */
static void
test_agg_int_float_same_eightbyte(void)
{
	CHECK_TODO();
}

/* Checks agg double long. */
static void
test_agg_double_long(void)
{
	CHECK_TODO();
}

/* Checks agg three floats. */
static void
test_agg_three_floats(void)
{
	CHECK_TODO();
}

/* Checks agg char array 20. */
static void
test_agg_char_array_20(void)
{
	CHECK_TODO();
}

/* Checks agg long double. */
static void
test_agg_long_double(void)
{
	CHECK_TODO();
}

/* Checks agg union double long. */
static void
test_agg_union_double_long(void)
{
	CHECK_TODO();
}

/* Checks agg packed misaligned. */
static void
test_agg_packed_misaligned(void)
{
	CHECK_TODO();
}

/* Checks agg size 9 to 16. */
static void
test_agg_size_9_to_16(void)
{
	CHECK_TODO();
}

/* Checks layout seven ints. */
static void
test_layout_seven_ints(void)
{
	CHECK_TODO();
}

/* Checks layout nine doubles. */
static void
test_layout_nine_doubles(void)
{
	CHECK_TODO();
}

/* Checks layout struct all or nothing. */
static void
test_layout_struct_all_or_nothing(void)
{
	CHECK_TODO();
}

/* Checks layout hidden return. */
static void
test_layout_hidden_return(void)
{
	CHECK_TODO();
}

/* Checks layout mixed return. */
static void
test_layout_mixed_return(void)
{
	CHECK_TODO();
}

/* Checks layout long double arg alignment. */
static void
test_layout_long_double_arg_alignment(void)
{
	CHECK_TODO();
}

/* Checks layout stack alignment. */
static void
test_layout_stack_alignment(void)
{
	CHECK_TODO();
}

/* Checks layout counts. */
static void
test_layout_counts(void)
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
	test_scalar_classes();
	test_agg_two_ints();
	test_agg_int_float_same_eightbyte();
	test_agg_double_long();
	test_agg_three_floats();
	test_agg_char_array_20();
	test_agg_long_double();
	test_agg_union_double_long();
	test_agg_packed_misaligned();
	test_agg_size_9_to_16();
	test_layout_seven_ints();
	test_layout_nine_doubles();
	test_layout_struct_all_or_nothing();
	test_layout_hidden_return();
	test_layout_mixed_return();
	test_layout_long_double_arg_alignment();
	test_layout_stack_alignment();
	test_layout_counts();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_x64_abi");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
