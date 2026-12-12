/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the builtins and attributes.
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

/* Checks builtin attributes. */
static void
test_builtin_attributes(void)
{
	CHECK_TODO();
}

/* Checks builtin functions. */
static void
test_builtin_functions(void)
{
	CHECK_TODO();
}

/* Checks builtin offsetof. */
static void
test_builtin_offsetof(void)
{
	CHECK_TODO();
}

/* Checks builtin extensions pedantic. */
static void
test_builtin_extensions_pedantic(void)
{
	CHECK_TODO();
}

/* Checks builtin system header. */
static void
test_builtin_system_header(void)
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
	test_builtin_attributes();
	test_builtin_functions();
	test_builtin_offsetof();
	test_builtin_extensions_pedantic();
	test_builtin_system_header();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_builtin");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
