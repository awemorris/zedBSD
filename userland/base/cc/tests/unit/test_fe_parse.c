/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of expression and statement syntax.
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

/* Checks parse precedence. */
static void
test_parse_precedence(void)
{
	CHECK_TODO();
}

/* Checks parse unary cast sizeof. */
static void
test_parse_unary_cast_sizeof(void)
{
	CHECK_TODO();
}

/* Checks parse postfix. */
static void
test_parse_postfix(void)
{
	CHECK_TODO();
}

/* Checks parse conditional assign. */
static void
test_parse_conditional_assign(void)
{
	CHECK_TODO();
}

/* Checks parse statements. */
static void
test_parse_statements(void)
{
	CHECK_TODO();
}

/* Checks parse switch labels. */
static void
test_parse_switch_labels(void)
{
	CHECK_TODO();
}

/* Checks parse jump checks. */
static void
test_parse_jump_checks(void)
{
	CHECK_TODO();
}

/* Checks parse decl after stmt. */
static void
test_parse_decl_after_stmt(void)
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
	test_parse_precedence();
	test_parse_unary_cast_sizeof();
	test_parse_postfix();
	test_parse_conditional_assign();
	test_parse_statements();
	test_parse_switch_labels();
	test_parse_jump_checks();
	test_parse_decl_after_stmt();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_parse");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
