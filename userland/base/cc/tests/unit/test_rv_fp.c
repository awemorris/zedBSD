/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of riscv64 floating point.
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

/* Checks rv fp const zero and bits. */
static void
test_rv_fp_const_zero_and_bits(void)
{
	CHECK_TODO();
}

/* Checks rv fp arith s d. */
static void
test_rv_fp_arith_s_d(void)
{
	CHECK_TODO();
}

/* Checks rv fp neg. */
static void
test_rv_fp_neg(void)
{
	CHECK_TODO();
}

/* Checks rv fp compare all conditions. */
static void
test_rv_fp_compare_all_conditions(void)
{
	CHECK_TODO();
}

/* Checks rv fp compare fused branch. */
static void
test_rv_fp_compare_fused_branch(void)
{
	CHECK_TODO();
}

/* Checks rv fp int to fp widths. */
static void
test_rv_fp_int_to_fp_widths(void)
{
	CHECK_TODO();
}

/* Checks rv fp fp to int rtz. */
static void
test_rv_fp_fp_to_int_rtz(void)
{
	CHECK_TODO();
}

/* Checks rv fp resize. */
static void
test_rv_fp_resize(void)
{
	CHECK_TODO();
}

/* Checks rv f128 arith calls. */
static void
test_rv_f128_arith_calls(void)
{
	CHECK_TODO();
}

/* Checks rv f128 compare each. */
static void
test_rv_f128_compare_each(void)
{
	CHECK_TODO();
}

/* Checks rv f128 conversions. */
static void
test_rv_f128_conversions(void)
{
	CHECK_TODO();
}

/* Checks rv f128 neg sign bit. */
static void
test_rv_f128_neg_sign_bit(void)
{
	CHECK_TODO();
}

/* Checks rv f128 const store. */
static void
test_rv_f128_const_store(void)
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
	test_rv_fp_const_zero_and_bits();
	test_rv_fp_arith_s_d();
	test_rv_fp_neg();
	test_rv_fp_compare_all_conditions();
	test_rv_fp_compare_fused_branch();
	test_rv_fp_int_to_fp_widths();
	test_rv_fp_fp_to_int_rtz();
	test_rv_fp_resize();
	test_rv_f128_arith_calls();
	test_rv_f128_compare_each();
	test_rv_f128_conversions();
	test_rv_f128_neg_sign_bit();
	test_rv_f128_const_store();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_rv_fp");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
