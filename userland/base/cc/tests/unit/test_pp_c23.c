/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the C23 preprocessor features: #elifdef, #elifndef,
 * #warning, __has_include, __has_c_attribute, true and false in #if,
 * binary constants, digit separators, bit-precise suffixes, u8 character
 * constants, ::, UTF-8 identifiers and the predefined macros ([C23]
 * 6.4, 6.10).
 *
 * Every expectation is worked out by hand from the text of the standard
 * (the numbering of N3220), not from another compiler.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"

static void test_elifdef(void);
static void test_warning_directive(void);
static void test_has_include(void);
static void test_has_c_attribute(void);
static void test_if_true_false(void);
static void test_binary_constants(void);
static void test_digit_separators(void);
static void test_bitint_suffix_in_if(void);
static void test_u8_char_prefix(void);
static void test_coloncolon(void);
static void test_utf8_identifiers(void);
static void test_c23_predefines(void);
static void test_has_operators_in_ifdef(void);
static void test_separator_output(void);
static void test_c23_regression(void);
static void test_line_limit_c23(void);

/* Checks #elifdef and #elifndef. */
static void
test_elifdef(void)
{
	CHECK_TODO();
}

/* Checks #warning. */
static void
test_warning_directive(void)
{
	CHECK_TODO();
}

/* Checks __has_include. */
static void
test_has_include(void)
{
	CHECK_TODO();
}

/* Checks __has_c_attribute. */
static void
test_has_c_attribute(void)
{
	CHECK_TODO();
}

/* Checks true and false in #if. */
static void
test_if_true_false(void)
{
	CHECK_TODO();
}

/* Checks binary constants in #if. */
static void
test_binary_constants(void)
{
	CHECK_TODO();
}

/* Checks digit separators in pp-numbers and #if. */
static void
test_digit_separators(void)
{
	CHECK_TODO();
}

/* Checks the wb and uwb suffixes in #if. */
static void
test_bitint_suffix_in_if(void)
{
	CHECK_TODO();
}

/* Checks u8 character constants. */
static void
test_u8_char_prefix(void)
{
	CHECK_TODO();
}

/* Checks the :: punctuator. */
static void
test_coloncolon(void)
{
	CHECK_TODO();
}

/* Checks UTF-8 characters in identifiers. */
static void
test_utf8_identifiers(void)
{
	CHECK_TODO();
}

/* Checks the predefined macros of C23. */
static void
test_c23_predefines(void)
{
	CHECK_TODO();
}

/* Checks the __has operators as defined names. */
static void
test_has_operators_in_ifdef(void)
{
	CHECK_TODO();
}

/* Checks the -E text of :: and digit separators. */
static void
test_separator_output(void)
{
	CHECK_TODO();
}

/* Checks that the C17 lexing results hold in C23. */
static void
test_c23_regression(void)
{
	CHECK_TODO();
}

/* Checks the #line limit in C23. */
static void
test_line_limit_c23(void)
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
	test_elifdef();
	test_warning_directive();
	test_has_include();
	test_has_c_attribute();
	test_if_true_false();
	test_binary_constants();
	test_digit_separators();
	test_bitint_suffix_in_if();
	test_u8_char_prefix();
	test_coloncolon();
	test_utf8_identifiers();
	test_c23_predefines();
	test_has_operators_in_ifdef();
	test_separator_output();
	test_c23_regression();
	test_line_limit_c23();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_pp_c23");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
