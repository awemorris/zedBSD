/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the semantic checks.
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

/* Checks sema constant types. */
static void
test_sema_constant_types(void)
{
	CHECK_TODO();
}

/* Checks sema arith types. */
static void
test_sema_arith_types(void)
{
	CHECK_TODO();
}

/* Checks sema pointer ops. */
static void
test_sema_pointer_ops(void)
{
	CHECK_TODO();
}

/* Checks sema lvalues. */
static void
test_sema_lvalues(void)
{
	CHECK_TODO();
}

/* Checks sema calls. */
static void
test_sema_calls(void)
{
	CHECK_TODO();
}

/* Checks sema conditional. */
static void
test_sema_conditional(void)
{
	CHECK_TODO();
}

/* Checks sema assign rules. */
static void
test_sema_assign_rules(void)
{
	CHECK_TODO();
}

/* Checks sema null pointer. */
static void
test_sema_null_pointer(void)
{
	CHECK_TODO();
}

/* Checks sema implicit decl. */
static void
test_sema_implicit_decl(void)
{
	CHECK_TODO();
}

/* Checks sema va. */
static void
test_sema_va(void)
{
	CHECK_TODO();
}

/* Checks sema errors. */
static void
test_sema_errors(void)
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
	test_sema_constant_types();
	test_sema_arith_types();
	test_sema_pointer_ops();
	test_sema_lvalues();
	test_sema_calls();
	test_sema_conditional();
	test_sema_assign_rules();
	test_sema_null_pointer();
	test_sema_implicit_decl();
	test_sema_va();
	test_sema_errors();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_sema");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
