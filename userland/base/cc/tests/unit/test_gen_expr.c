/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the random program generator.
 */

#include <stdio.h>
#include <stdint.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"

/* Checks gen expr deterministic. */
static void
test_gen_expr_deterministic(void)
{
	CHECK_TODO();
}

/* Checks gen expr balanced. */
static void
test_gen_expr_balanced(void)
{
	CHECK_TODO();
}

/* Checks gen expr declared before use. */
static void
test_gen_expr_declared_before_use(void)
{
	CHECK_TODO();
}

/* Checks gen expr no zero divisor. */
static void
test_gen_expr_no_zero_divisor(void)
{
	CHECK_TODO();
}

/* Checks gen expr shift counts. */
static void
test_gen_expr_shift_counts(void)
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
	test_gen_expr_deterministic();
	test_gen_expr_balanced();
	test_gen_expr_declared_before_use();
	test_gen_expr_no_zero_divisor();
	test_gen_expr_shift_counts();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_gen_expr");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
