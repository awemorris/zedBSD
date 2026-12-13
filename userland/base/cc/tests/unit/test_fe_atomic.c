/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the atomic types of the front end (C17 6.7.2.4, 6.7.3,
 * 6.5.16.2, 7.17): the type rules, the atomic loads and stores of an
 * lvalue, the compound assignments, the __zcc_atomic builtins, the calls
 * for the sizes without lock-free instructions, and the results in the IR
 * interpreter.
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

/* Checks atomic types. */
static void
test_atomic_types(void)
{
	CHECK_TODO();
}

/* Checks atomic type errors. */
static void
test_atomic_type_errors(void)
{
	CHECK_TODO();
}

/* Checks atomic lvalue ir. */
static void
test_atomic_lvalue_ir(void)
{
	CHECK_TODO();
}

/* Checks atomic compound ir. */
static void
test_atomic_compound_ir(void)
{
	CHECK_TODO();
}

/* Checks atomic float compound ir. */
static void
test_atomic_float_compound_ir(void)
{
	CHECK_TODO();
}

/* Checks atomic builtins sema. */
static void
test_atomic_builtins_sema(void)
{
	CHECK_TODO();
}

/* Checks atomic builtins ir. */
static void
test_atomic_builtins_ir(void)
{
	CHECK_TODO();
}

/* Checks atomic large calls. */
static void
test_atomic_large_calls(void)
{
	CHECK_TODO();
}

/* Checks atomic member access error. */
static void
test_atomic_member_access_error(void)
{
	CHECK_TODO();
}

/* Checks atomic run. */
static void
test_atomic_run(void)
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
	test_atomic_types();
	test_atomic_type_errors();
	test_atomic_lvalue_ir();
	test_atomic_compound_ir();
	test_atomic_float_compound_ir();
	test_atomic_builtins_sema();
	test_atomic_builtins_ir();
	test_atomic_large_calls();
	test_atomic_member_access_error();
	test_atomic_run();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_atomic");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
