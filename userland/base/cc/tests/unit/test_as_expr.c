/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of assembler expressions.
 */

#include <stdio.h>
#include <stdint.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "as/as.h"
#include "tests/unit/as_toy.h"

/* Checks expr precedence. */
static void
test_expr_precedence(void)
{
	CHECK_TODO();
}

/* Checks expr symbol plus const. */
static void
test_expr_symbol_plus_const(void)
{
	CHECK_TODO();
}

/* Checks expr difference same section. */
static void
test_expr_difference_same_section(void)
{
	CHECK_TODO();
}

/* Checks expr difference cross section error. */
static void
test_expr_difference_cross_section_error(void)
{
	CHECK_TODO();
}

/* Checks expr too complex. */
static void
test_expr_too_complex(void)
{
	CHECK_TODO();
}

/* Checks expr dot. */
static void
test_expr_dot(void)
{
	CHECK_TODO();
}

/* Checks expr modifier. */
static void
test_expr_modifier(void)
{
	CHECK_TODO();
}

/* Checks expr divide by zero. */
static void
test_expr_divide_by_zero(void)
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
	test_expr_precedence();
	test_expr_symbol_plus_const();
	test_expr_difference_same_section();
	test_expr_difference_cross_section_error();
	test_expr_too_complex();
	test_expr_dot();
	test_expr_modifier();
	test_expr_divide_by_zero();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_as_expr");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
