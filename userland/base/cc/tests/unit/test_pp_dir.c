/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the directives, include search and predefined macros.
 */

#include <stdio.h>
#include <stdint.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"

/* Checks define undef directives. */
static void
test_define_undef_directives(void)
{
	CHECK_TODO();
}

/* Checks conditionals. */
static void
test_conditionals(void)
{
	CHECK_TODO();
}

/* Checks ifdef ifndef. */
static void
test_ifdef_ifndef(void)
{
	CHECK_TODO();
}

/* Checks include search. */
static void
test_include_search(void)
{
	CHECK_TODO();
}

/* Checks include macro form. */
static void
test_include_macro_form(void)
{
	CHECK_TODO();
}

/* Checks include errors. */
static void
test_include_errors(void)
{
	CHECK_TODO();
}

/* Checks pragma once and guard. */
static void
test_pragma_once_and_guard(void)
{
	CHECK_TODO();
}

/* Checks line directive. */
static void
test_line_directive(void)
{
	CHECK_TODO();
}

/* Checks error directive. */
static void
test_error_directive(void)
{
	CHECK_TODO();
}

/* Checks unknown directive. */
static void
test_unknown_directive(void)
{
	CHECK_TODO();
}

/* Checks preprocessed mode. */
static void
test_preprocessed_mode(void)
{
	CHECK_TODO();
}

/* Checks predefines. */
static void
test_predefines(void)
{
	CHECK_TODO();
}

/* Checks directive inside args. */
static void
test_directive_inside_args(void)
{
	CHECK_TODO();
}

/* Checks pragma order after lookahead. */
static void
test_pragma_order_after_lookahead(void)
{
	CHECK_TODO();
}

/* Checks ldbl predefines. */
static void
test_ldbl_predefines(void)
{
	CHECK_TODO();
}

/* Checks system header flag. */
static void
test_system_header_flag(void)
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
	test_define_undef_directives();
	test_conditionals();
	test_ifdef_ifndef();
	test_include_search();
	test_include_macro_form();
	test_include_errors();
	test_pragma_once_and_guard();
	test_line_directive();
	test_error_directive();
	test_unknown_directive();
	test_preprocessed_mode();
	test_predefines();
	test_directive_inside_args();
	test_pragma_order_after_lookahead();
	test_ldbl_predefines();
	test_system_header_flag();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_pp_dir");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
