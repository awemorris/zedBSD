/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of arm64 floating point.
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

/* Checks a64 fp const zero and bits. */
static void
test_a64_fp_const_zero_and_bits(void)
{
	CHECK_TODO();
}

/* Checks a64 fp arith. */
static void
test_a64_fp_arith(void)
{
	CHECK_TODO();
}

/* Checks a64 fp neg. */
static void
test_a64_fp_neg(void)
{
	CHECK_TODO();
}

/* Checks a64 fp compare conditions. */
static void
test_a64_fp_compare_conditions(void)
{
	CHECK_TODO();
}

/* Checks a64 fp compare fused branch. */
static void
test_a64_fp_compare_fused_branch(void)
{
	CHECK_TODO();
}

/* Checks a64 fp int conversions. */
static void
test_a64_fp_int_conversions(void)
{
	CHECK_TODO();
}

/* Checks a64 fp resize. */
static void
test_a64_fp_resize(void)
{
	CHECK_TODO();
}

/* Checks a64 f128 arith calls. */
static void
test_a64_f128_arith_calls(void)
{
	CHECK_TODO();
}

/* Checks a64 f128 compare helpers. */
static void
test_a64_f128_compare_helpers(void)
{
	CHECK_TODO();
}

/* Checks a64 f128 negate sign bit. */
static void
test_a64_f128_negate_sign_bit(void)
{
	CHECK_TODO();
}

/* Checks a64 f128 conversions. */
static void
test_a64_f128_conversions(void)
{
	CHECK_TODO();
}

/* Checks a64 f128 constant store. */
static void
test_a64_f128_constant_store(void)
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
	test_a64_fp_const_zero_and_bits();
	test_a64_fp_arith();
	test_a64_fp_neg();
	test_a64_fp_compare_conditions();
	test_a64_fp_compare_fused_branch();
	test_a64_fp_int_conversions();
	test_a64_fp_resize();
	test_a64_f128_arith_calls();
	test_a64_f128_compare_helpers();
	test_a64_f128_negate_sign_bit();
	test_a64_f128_conversions();
	test_a64_f128_constant_store();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_a64_fp");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
