/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of x86_64 floating point.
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

/* Checks fp const zero and bits. */
static void
test_fp_const_zero_and_bits(void)
{
	CHECK_TODO();
}

/* Checks fp arith ss sd. */
static void
test_fp_arith_ss_sd(void)
{
	CHECK_TODO();
}

/* Checks fp neg sign bit. */
static void
test_fp_neg_sign_bit(void)
{
	CHECK_TODO();
}

/* Checks fp compare all conditions. */
static void
test_fp_compare_all_conditions(void)
{
	CHECK_TODO();
}

/* Checks fp compare fused branch. */
static void
test_fp_compare_fused_branch(void)
{
	CHECK_TODO();
}

/* Checks fp sitofp widths. */
static void
test_fp_sitofp_widths(void)
{
	CHECK_TODO();
}

/* Checks fp uitofp u64 sequence. */
static void
test_fp_uitofp_u64_sequence(void)
{
	CHECK_TODO();
}

/* Checks fp fptoui u64 sequence. */
static void
test_fp_fptoui_u64_sequence(void)
{
	CHECK_TODO();
}

/* Checks fp resize. */
static void
test_fp_resize(void)
{
	CHECK_TODO();
}

/* Checks fp x87 arith order. */
static void
test_fp_x87_arith_order(void)
{
	CHECK_TODO();
}

/* Checks fp x87 compare. */
static void
test_fp_x87_compare(void)
{
	CHECK_TODO();
}

/* Checks fp x87 conversions. */
static void
test_fp_x87_conversions(void)
{
	CHECK_TODO();
}

/* Checks fp x87 truncate control word. */
static void
test_fp_x87_truncate_control_word(void)
{
	CHECK_TODO();
}

/* Checks fp f80 constant store. */
static void
test_fp_f80_constant_store(void)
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
	test_fp_const_zero_and_bits();
	test_fp_arith_ss_sd();
	test_fp_neg_sign_bit();
	test_fp_compare_all_conditions();
	test_fp_compare_fused_branch();
	test_fp_sitofp_widths();
	test_fp_uitofp_u64_sequence();
	test_fp_fptoui_u64_sequence();
	test_fp_resize();
	test_fp_x87_arith_order();
	test_fp_x87_compare();
	test_fp_x87_conversions();
	test_fp_x87_truncate_control_word();
	test_fp_f80_constant_store();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_x64_fp");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
