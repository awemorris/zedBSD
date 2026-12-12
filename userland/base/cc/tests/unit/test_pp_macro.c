/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of macro definition and expansion.
 */

#include <stdio.h>
#include <stdint.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"

/* Checks object like. */
static void
test_object_like(void)
{
	CHECK_TODO();
}

/* Checks function like. */
static void
test_function_like(void)
{
	CHECK_TODO();
}

/* Checks not invocation. */
static void
test_not_invocation(void)
{
	CHECK_TODO();
}

/* Checks recursion stops. */
static void
test_recursion_stops(void)
{
	CHECK_TODO();
}

/* Checks c90 examples. */
static void
test_c90_examples(void)
{
	CHECK_TODO();
}

/* Checks stringize. */
static void
test_stringize(void)
{
	CHECK_TODO();
}

/* Checks paste. */
static void
test_paste(void)
{
	CHECK_TODO();
}

/* Checks paste no expand operands. */
static void
test_paste_no_expand_operands(void)
{
	CHECK_TODO();
}

/* Checks argument preexpansion. */
static void
test_argument_preexpansion(void)
{
	CHECK_TODO();
}

/* Checks hide set rparen. */
static void
test_hide_set_rparen(void)
{
	CHECK_TODO();
}

/* Checks arg count errors. */
static void
test_arg_count_errors(void)
{
	CHECK_TODO();
}

/* Checks redefinition. */
static void
test_redefinition(void)
{
	CHECK_TODO();
}

/* Checks builtins. */
static void
test_builtins(void)
{
	CHECK_TODO();
}

/* Checks deep nesting. */
static void
test_deep_nesting(void)
{
	CHECK_TODO();
}

/* Checks random macros. */
static void
test_random_macros(void)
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
	test_object_like();
	test_function_like();
	test_not_invocation();
	test_recursion_stops();
	test_c90_examples();
	test_stringize();
	test_paste();
	test_paste_no_expand_operands();
	test_argument_preexpansion();
	test_hide_set_rparen();
	test_arg_count_errors();
	test_redefinition();
	test_builtins();
	test_deep_nesting();
	test_random_macros();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_pp_macro");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
