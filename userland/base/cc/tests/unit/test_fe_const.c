/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of constant expressions.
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

/* Checks const integer. */
static void
test_const_integer(void)
{
	CHECK_TODO();
}

/* Checks const overflow. */
static void
test_const_overflow(void)
{
	CHECK_TODO();
}

/* Checks const enum. */
static void
test_const_enum(void)
{
	CHECK_TODO();
}

/* Checks const static assert. */
static void
test_const_static_assert(void)
{
	CHECK_TODO();
}

/* Checks const array size. */
static void
test_const_array_size(void)
{
	CHECK_TODO();
}

/* Checks const float. */
static void
test_const_float(void)
{
	CHECK_TODO();
}

/* Checks const address. */
static void
test_const_address(void)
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
	test_const_integer();
	test_const_overflow();
	test_const_enum();
	test_const_static_assert();
	test_const_array_size();
	test_const_float();
	test_const_address();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_const");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
