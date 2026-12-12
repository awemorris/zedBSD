/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the IR interpreter.
 */

#include <stdio.h>
#include <stdint.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"

/* Checks int ops. */
static void
test_int_ops(void)
{
	CHECK_TODO();
}

/* Checks div traps. */
static void
test_div_traps(void)
{
	CHECK_TODO();
}

/* Checks float ops. */
static void
test_float_ops(void)
{
	CHECK_TODO();
}

/* Checks f80 f128. */
static void
test_f80_f128(void)
{
	CHECK_TODO();
}

/* Checks memory bounds. */
static void
test_memory_bounds(void)
{
	CHECK_TODO();
}

/* Checks calls and blk. */
static void
test_calls_and_blk(void)
{
	CHECK_TODO();
}

/* Checks varargs. */
static void
test_varargs(void)
{
	CHECK_TODO();
}

/* Checks builtins printf. */
static void
test_builtins_printf(void)
{
	CHECK_TODO();
}

/* Checks limits. */
static void
test_limits(void)
{
	CHECK_TODO();
}

/* Checks argv. */
static void
test_argv(void)
{
	CHECK_TODO();
}

/* Checks thread local as global. */
static void
test_thread_local_as_global(void)
{
	CHECK_TODO();
}

/* Checks stack save restore. */
static void
test_stack_save_restore(void)
{
	CHECK_TODO();
}

/* Checks atomics sequential. */
static void
test_atomics_sequential(void)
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
	test_int_ops();
	test_div_traps();
	test_float_ops();
	test_f80_f128();
	test_memory_bounds();
	test_calls_and_blk();
	test_varargs();
	test_builtins_printf();
	test_limits();
	test_argv();
	test_thread_local_as_global();
	test_stack_save_restore();
	test_atomics_sequential();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ir_interp");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
