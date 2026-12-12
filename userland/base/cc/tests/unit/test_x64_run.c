/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Generated x86_64 code run on the host and compared with the IR interpreter.
 */

#include <stdio.h>
#include <stdint.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "x86_64/x64.h"
#include "lib/zc_obj.h"
#include "tests/x64run.h"

/* Checks run integer ops. */
static void
test_run_integer_ops(void)
{
	CHECK_TODO();
}

/* Checks run division signs. */
static void
test_run_division_signs(void)
{
	CHECK_TODO();
}

/* Checks run shifts. */
static void
test_run_shifts(void)
{
	CHECK_TODO();
}

/* Checks run compares. */
static void
test_run_compares(void)
{
	CHECK_TODO();
}

/* Checks run conversions. */
static void
test_run_conversions(void)
{
	CHECK_TODO();
}

/* Checks run narrow args returns. */
static void
test_run_narrow_args_returns(void)
{
	CHECK_TODO();
}

/* Checks run memory. */
static void
test_run_memory(void)
{
	CHECK_TODO();
}

/* Checks run calls many args. */
static void
test_run_calls_many_args(void)
{
	CHECK_TODO();
}

/* Checks run struct by value. */
static void
test_run_struct_by_value(void)
{
	CHECK_TODO();
}

/* Checks run struct return. */
static void
test_run_struct_return(void)
{
	CHECK_TODO();
}

/* Checks run varargs callee. */
static void
test_run_varargs_callee(void)
{
	CHECK_TODO();
}

/* Checks run call snprintf. */
static void
test_run_call_snprintf(void)
{
	CHECK_TODO();
}

/* Checks run import far. */
static void
test_run_import_far(void)
{
	CHECK_TODO();
}

/* Checks run switch. */
static void
test_run_switch(void)
{
	CHECK_TODO();
}

/* Checks run float sse. */
static void
test_run_float_sse(void)
{
	CHECK_TODO();
}

/* Checks run long double. */
static void
test_run_long_double(void)
{
	CHECK_TODO();
}

/* Checks run alloca. */
static void
test_run_alloca(void)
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
	test_run_integer_ops();
	test_run_division_signs();
	test_run_shifts();
	test_run_compares();
	test_run_conversions();
	test_run_narrow_args_returns();
	test_run_memory();
	test_run_calls_many_args();
	test_run_struct_by_value();
	test_run_struct_return();
	test_run_varargs_callee();
	test_run_call_snprintf();
	test_run_import_far();
	test_run_switch();
	test_run_float_sse();
	test_run_long_double();
	test_run_alloca();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_x64_run");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
