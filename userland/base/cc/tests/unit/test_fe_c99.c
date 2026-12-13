/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the C99 lexical and declaration rules of the front end:
 * the keywords of C99, the types of integer constants (C99 6.4.4.1), the
 * hexadecimal floating constants (C99 6.4.4.2), universal character names
 * in identifiers and literals (C99 6.4.3), and the diagnostics that change
 * with the standard (implicit int, implicit function declarations, the
 * extensions C99 makes standard).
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

/* Checks c99 keywords. */
static void
test_c99_keywords(void)
{
	CHECK_TODO();
}

/* Checks c99 integer constant types. */
static void
test_c99_integer_constant_types(void)
{
	CHECK_TODO();
}

/* Checks c99 unrepresentable decimal. */
static void
test_c99_unrepresentable_decimal(void)
{
	CHECK_TODO();
}

/* Checks c99 hex float constants. */
static void
test_c99_hex_float_constants(void)
{
	CHECK_TODO();
}

/* Checks c99 hex float errors. */
static void
test_c99_hex_float_errors(void)
{
	CHECK_TODO();
}

/* Checks c99 ucn identifiers. */
static void
test_c99_ucn_identifiers(void)
{
	CHECK_TODO();
}

/* Checks c99 ucn identifier errors. */
static void
test_c99_ucn_identifier_errors(void)
{
	CHECK_TODO();
}

/* Checks c99 ucn literals. */
static void
test_c99_ucn_literals(void)
{
	CHECK_TODO();
}

/* Checks c99 extension table. */
static void
test_c99_extension_table(void)
{
	CHECK_TODO();
}

/* Checks c99 implicit int error. */
static void
test_c99_implicit_int_error(void)
{
	CHECK_TODO();
}

/* Checks c99 implicit function error. */
static void
test_c99_implicit_function_error(void)
{
	CHECK_TODO();
}

/* Checks c99 translate gate. */
static void
test_c99_translate_gate(void)
{
	CHECK_TODO();
}

/* Checks c99 qualifiers. */
static void
test_c99_qualifiers(void)
{
	CHECK_TODO();
}

/* Checks c99 block items. */
static void
test_c99_block_items(void)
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
	test_c99_keywords();
	test_c99_integer_constant_types();
	test_c99_unrepresentable_decimal();
	test_c99_hex_float_constants();
	test_c99_hex_float_errors();
	test_c99_ucn_identifiers();
	test_c99_ucn_identifier_errors();
	test_c99_ucn_literals();
	test_c99_extension_table();
	test_c99_implicit_int_error();
	test_c99_implicit_function_error();
	test_c99_translate_gate();
	test_c99_qualifiers();
	test_c99_block_items();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_c99");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
