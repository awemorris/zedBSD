/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the C99 statements and function rules of the front end:
 * declarations mixed with statements (C99 6.8.2), the declaration in a for
 * statement (6.8.5), the predefined identifier __func__ (6.4.2.2) and the
 * inline definitions of C99 6.7.4.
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

/* Checks mixed declarations. */
static void
test_mixed_declarations(void)
{
	CHECK_TODO();
}

/* Checks mixed declarations run. */
static void
test_mixed_declarations_run(void)
{
	CHECK_TODO();
}

/* Checks for declaration scope. */
static void
test_for_declaration_scope(void)
{
	CHECK_TODO();
}

/* Checks for declaration storage errors. */
static void
test_for_declaration_storage_errors(void)
{
	CHECK_TODO();
}

/* Checks for declaration run. */
static void
test_for_declaration_run(void)
{
	CHECK_TODO();
}

/* Checks func name type. */
static void
test_func_name_type(void)
{
	CHECK_TODO();
}

/* Checks func name run. */
static void
test_func_name_run(void)
{
	CHECK_TODO();
}

/* Checks inline definition not emitted. */
static void
test_inline_definition_not_emitted(void)
{
	CHECK_TODO();
}

/* Checks inline external definition. */
static void
test_inline_external_definition(void)
{
	CHECK_TODO();
}

/* Checks inline static unchanged. */
static void
test_inline_static_unchanged(void)
{
	CHECK_TODO();
}

/* Checks inline constraints. */
static void
test_inline_constraints(void)
{
	CHECK_TODO();
}

/* Checks return and main constraints. */
static void
test_return_and_main_constraints(void)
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
	test_mixed_declarations();
	test_mixed_declarations_run();
	test_for_declaration_scope();
	test_for_declaration_storage_errors();
	test_for_declaration_run();
	test_func_name_type();
	test_func_name_run();
	test_inline_definition_not_emitted();
	test_inline_external_definition();
	test_inline_static_unchanged();
	test_inline_constraints();
	test_return_and_main_constraints();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_c99_stmt");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
