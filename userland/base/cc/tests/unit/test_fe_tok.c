/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the parser's tokens.
 */

#include <stdio.h>
#include <stdint.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"
#include "tests/unit/fe_testlib.h"

/* Checks tok keywords. */
static void
test_tok_keywords(void)
{
	CHECK_TODO();
}

/* Checks tok int decimal. */
static void
test_tok_int_decimal(void)
{
	CHECK_TODO();
}

/* Checks tok int hex octal. */
static void
test_tok_int_hex_octal(void)
{
	CHECK_TODO();
}

/* Checks tok int suffix. */
static void
test_tok_int_suffix(void)
{
	CHECK_TODO();
}

/* Checks tok float. */
static void
test_tok_float(void)
{
	CHECK_TODO();
}

/* Checks tok char. */
static void
test_tok_char(void)
{
	CHECK_TODO();
}

/* Checks tok string. */
static void
test_tok_string(void)
{
	CHECK_TODO();
}

/* Checks tok punct. */
static void
test_tok_punct(void)
{
	CHECK_TODO();
}

/* Checks tok lookahead. */
static void
test_tok_lookahead(void)
{
	CHECK_TODO();
}

/* Checks tok errors. */
static void
test_tok_errors(void)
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
	test_tok_keywords();
	test_tok_int_decimal();
	test_tok_int_hex_octal();
	test_tok_int_suffix();
	test_tok_float();
	test_tok_char();
	test_tok_string();
	test_tok_punct();
	test_tok_lookahead();
	test_tok_errors();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_tok");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
