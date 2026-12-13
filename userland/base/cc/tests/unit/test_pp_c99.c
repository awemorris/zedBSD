/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the C99 and C17 preprocessor features (run once those standards are supported).
 */

#include <stdio.h>
#include <stdint.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"

/* Checks line comments. */
static void
test_line_comments(void)
{
	CHECK_TODO();
}

/* Checks digraphs. */
static void
test_digraphs(void)
{
	CHECK_TODO();
}

/* Checks ucn. */
static void
test_ucn(void)
{
	CHECK_TODO();
}

/* Checks variadic macros. */
static void
test_variadic_macros(void)
{
	CHECK_TODO();
}

/* Checks pragma operator. */
static void
test_pragma_operator(void)
{
	CHECK_TODO();
}

/* Checks c99 predefines. */
static void
test_c99_predefines(void)
{
	CHECK_TODO();
}

/* Checks c17 prefixes. */
static void
test_c17_prefixes(void)
{
	CHECK_TODO();
}

/* Checks pp numbers. */
static void
test_pp_numbers(void)
{
	CHECK_TODO();
}

/* Checks va args misuse. */
static void
test_va_args_misuse(void)
{
	CHECK_TODO();
}

/* Checks c99 macro examples. */
static void
test_c99_macro_examples(void)
{
	CHECK_TODO();
}

/* Checks digraph directives. */
static void
test_digraph_directives(void)
{
	CHECK_TODO();
}

/* Checks line limit. */
static void
test_line_limit(void)
{
	CHECK_TODO();
}

/* Checks pragma operator output. */
static void
test_pragma_operator_output(void)
{
	CHECK_TODO();
}

/* Checks zedbsd cc predefine. */
static void
test_zedbsd_cc_predefine(void)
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
	test_line_comments();
	test_digraphs();
	test_ucn();
	test_variadic_macros();
	test_pragma_operator();
	test_c99_predefines();
	test_c17_prefixes();
	test_pp_numbers();
	test_va_args_misuse();
	test_c99_macro_examples();
	test_digraph_directives();
	test_line_limit();
	test_pragma_operator_output();
	test_zedbsd_cc_predefine();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_pp_c99");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
