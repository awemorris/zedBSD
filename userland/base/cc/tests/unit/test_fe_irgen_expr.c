/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of IR generation for expressions, run in the interpreter.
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

/* Checks irgen arith. */
static void
test_irgen_arith(void)
{
	CHECK_TODO();
}

/* Checks irgen conversions. */
static void
test_irgen_conversions(void)
{
	CHECK_TODO();
}

/* Checks irgen pointers. */
static void
test_irgen_pointers(void)
{
	CHECK_TODO();
}

/* Checks irgen logical. */
static void
test_irgen_logical(void)
{
	CHECK_TODO();
}

/* Checks irgen assign. */
static void
test_irgen_assign(void)
{
	CHECK_TODO();
}

/* Checks irgen bitfields. */
static void
test_irgen_bitfields(void)
{
	CHECK_TODO();
}

/* Checks irgen structs. */
static void
test_irgen_structs(void)
{
	CHECK_TODO();
}

/* Checks irgen calls. */
static void
test_irgen_calls(void)
{
	CHECK_TODO();
}

/* Checks irgen varargs. */
static void
test_irgen_varargs(void)
{
	CHECK_TODO();
}

/* Checks irgen floats. */
static void
test_irgen_floats(void)
{
	CHECK_TODO();
}

/* Checks irgen locals init. */
static void
test_irgen_locals_init(void)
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
	test_irgen_arith();
	test_irgen_conversions();
	test_irgen_pointers();
	test_irgen_logical();
	test_irgen_assign();
	test_irgen_bitfields();
	test_irgen_structs();
	test_irgen_calls();
	test_irgen_varargs();
	test_irgen_floats();
	test_irgen_locals_init();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_irgen_expr");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
