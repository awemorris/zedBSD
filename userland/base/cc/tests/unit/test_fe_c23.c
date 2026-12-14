/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the C23 front end, part one: the translation of C23,
 * the C23 keywords, true and false, binary constants, digit separators,
 * u8 character constants and strings, static assertions without a
 * message, the refusal of decimal floating types and :: ([C23] 6.4,
 * 6.7.12).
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
#include "ir/ir.h"
#include "fe/fe.h"
#include "tests/unit/fe_testlib.h"

static void test_c23_translate_gate(void);
static void test_c23_keywords(void);
static void test_true_false_type(void);
static void test_binary_constants(void);
static void test_digit_separators(void);
static void test_u8_char_constants(void);
static void test_u8_string_type(void);
static void test_utf16_char_constraint(void);
static void test_static_assert_one_arg(void);
static void test_decimal_float_rejected(void);
static void test_typeof_spelling_ext(void);
static void test_coloncolon_token(void);
static void test_c23_extension_table(void);

/* Checks that C23 is translated. */
static void
test_c23_translate_gate(void)
{
	CHECK_TODO();
}

/* Checks the C23 keyword spellings. */
static void
test_c23_keywords(void)
{
	CHECK_TODO();
}

/* Checks the type of true and false. */
static void
test_true_false_type(void)
{
	CHECK_TODO();
}

/* Checks binary integer constants. */
static void
test_binary_constants(void)
{
	CHECK_TODO();
}

/* Checks digit separators in constants. */
static void
test_digit_separators(void)
{
	CHECK_TODO();
}

/* Checks u8 character constants. */
static void
test_u8_char_constants(void)
{
	CHECK_TODO();
}

/* Checks the element type of u8 strings. */
static void
test_u8_string_type(void)
{
	CHECK_TODO();
}

/* Checks the u character constant that needs two code units. */
static void
test_utf16_char_constraint(void)
{
	CHECK_TODO();
}

/* Checks static assertions without a message. */
static void
test_static_assert_one_arg(void)
{
	CHECK_TODO();
}

/* Checks the refusal of decimal floating types. */
static void
test_decimal_float_rejected(void)
{
	CHECK_TODO();
}

/* Checks the typeof keyword spellings. */
static void
test_typeof_spelling_ext(void)
{
	CHECK_TODO();
}

/* Checks the :: token. */
static void
test_coloncolon_token(void)
{
	CHECK_TODO();
}

/* Checks the extension diagnostics of C23. */
static void
test_c23_extension_table(void)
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
	test_c23_translate_gate();
	test_c23_keywords();
	test_true_false_type();
	test_binary_constants();
	test_digit_separators();
	test_u8_char_constants();
	test_u8_string_type();
	test_utf16_char_constraint();
	test_static_assert_one_arg();
	test_decimal_float_rejected();
	test_typeof_spelling_ext();
	test_coloncolon_token();
	test_c23_extension_table();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_c23");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
