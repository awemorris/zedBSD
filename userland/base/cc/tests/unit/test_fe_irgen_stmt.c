/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of IR generation for statements, functions and globals, run in the interpreter.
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

/* Checks irgen if. */
static void
test_irgen_if(void)
{
	CHECK_TODO();
}

/* Checks irgen loops. */
static void
test_irgen_loops(void)
{
	CHECK_TODO();
}

/* Checks irgen switch. */
static void
test_irgen_switch(void)
{
	CHECK_TODO();
}

/* Checks irgen goto. */
static void
test_irgen_goto(void)
{
	CHECK_TODO();
}

/* Checks irgen statics. */
static void
test_irgen_statics(void)
{
	CHECK_TODO();
}

/* Checks irgen tentative. */
static void
test_irgen_tentative(void)
{
	CHECK_TODO();
}

/* Checks irgen unused static. */
static void
test_irgen_unused_static(void)
{
	CHECK_TODO();
}

/* Checks irgen old style. */
static void
test_irgen_old_style(void)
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
	test_irgen_if();
	test_irgen_loops();
	test_irgen_switch();
	test_irgen_goto();
	test_irgen_statics();
	test_irgen_tentative();
	test_irgen_unused_static();
	test_irgen_old_style();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_irgen_stmt");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
