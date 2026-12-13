/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the complex types of the front end (C99 6.2.5, 6.3.1.6
 * to 6.3.1.8, 6.5): their sizes, the usual arithmetic conversions, the
 * operators' constraints, the __zcc_complex builtin, and the arithmetic
 * run in the IR interpreter on values whose results are exact.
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

/* Checks complex types. */
static void
test_complex_types(void)
{
	CHECK_TODO();
}

/* Checks complex usual conversions. */
static void
test_complex_usual_conversions(void)
{
	CHECK_TODO();
}

/* Checks complex constraints. */
static void
test_complex_constraints(void)
{
	CHECK_TODO();
}

/* Checks complex builtin constant. */
static void
test_complex_builtin_constant(void)
{
	CHECK_TODO();
}

/* Checks complex static initializers. */
static void
test_complex_static_initializers(void)
{
	CHECK_TODO();
}

/* Checks complex arith run. */
static void
test_complex_arith_run(void)
{
	CHECK_TODO();
}

/* Checks complex compare run. */
static void
test_complex_compare_run(void)
{
	CHECK_TODO();
}

/* Checks complex convert run. */
static void
test_complex_convert_run(void)
{
	CHECK_TODO();
}

/* Checks complex call run. */
static void
test_complex_call_run(void)
{
	CHECK_TODO();
}

/* Checks complex ir shape. */
static void
test_complex_ir_shape(void)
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
	test_complex_types();
	test_complex_usual_conversions();
	test_complex_constraints();
	test_complex_builtin_constant();
	test_complex_static_initializers();
	test_complex_arith_run();
	test_complex_compare_run();
	test_complex_convert_run();
	test_complex_call_run();
	test_complex_ir_shape();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_complex");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
