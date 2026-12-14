/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of typeof, nullptr, auto and unreachable ([C23] 6.7.3.6,
 * 6.4.4.6, 6.3.2.4, 6.7.10, 7.21).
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

static void test_typeof_basic(void);
static void test_typeof_no_conversion(void);
static void test_typeof_not_evaluated(void);
static void test_typeof_errors(void);
static void test_nullptr_basic(void);
static void test_nullptr_errors(void);
static void test_nullptr_conditional(void);
static void test_nullptr_static_init(void);
static void test_auto_inference(void);
static void test_auto_scope(void);
static void test_auto_errors(void);
static void test_unreachable_builtin(void);

/* Checks the types typeof gives. */
static void
test_typeof_basic(void)
{
	CHECK_TODO();
}

/* Checks that typeof keeps the operand's type. */
static void
test_typeof_no_conversion(void)
{
	CHECK_TODO();
}

/* Checks when the operand of typeof is evaluated. */
static void
test_typeof_not_evaluated(void)
{
	CHECK_TODO();
}

/* Checks the errors of typeof. */
static void
test_typeof_errors(void)
{
	CHECK_TODO();
}

/* Checks nullptr and its conversions. */
static void
test_nullptr_basic(void)
{
	CHECK_TODO();
}

/* Checks the errors of nullptr. */
static void
test_nullptr_errors(void)
{
	CHECK_TODO();
}

/* Checks nullptr in a conditional expression. */
static void
test_nullptr_conditional(void)
{
	CHECK_TODO();
}

/* Checks nullptr in static initializers. */
static void
test_nullptr_static_init(void)
{
	CHECK_TODO();
}

/* Checks type inference with auto. */
static void
test_auto_inference(void)
{
	CHECK_TODO();
}

/* Checks the scope of an inferred identifier. */
static void
test_auto_scope(void)
{
	CHECK_TODO();
}

/* Checks the errors of type inference. */
static void
test_auto_errors(void)
{
	CHECK_TODO();
}

/* Checks the unreachable builtin. */
static void
test_unreachable_builtin(void)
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
	test_typeof_basic();
	test_typeof_no_conversion();
	test_typeof_not_evaluated();
	test_typeof_errors();
	test_nullptr_basic();
	test_nullptr_errors();
	test_nullptr_conditional();
	test_nullptr_static_init();
	test_auto_inference();
	test_auto_scope();
	test_auto_errors();
	test_unreachable_builtin();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_typeof");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
