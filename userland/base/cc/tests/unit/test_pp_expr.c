/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the #if expression.
 */

#include <stdio.h>
#include <stdint.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"

/* Checks arithmetic. */
static void
test_arithmetic(void)
{
	CHECK_TODO();
}

/* Checks defined. */
static void
test_defined(void)
{
	CHECK_TODO();
}

/* Checks short circuit. */
static void
test_short_circuit(void)
{
	CHECK_TODO();
}

/* Checks char constants. */
static void
test_char_constants(void)
{
	CHECK_TODO();
}

/* Checks errors. */
static void
test_errors(void)
{
	CHECK_TODO();
}

/* Checks suffixes. */
static void
test_suffixes(void)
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
	test_arithmetic();
	test_defined();
	test_short_circuit();
	test_char_constants();
	test_errors();
	test_suffixes();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_pp_expr");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
