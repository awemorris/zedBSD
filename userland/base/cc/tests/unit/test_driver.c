/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the driver: option parsing and, once every part works, end to end.
 */

#include <stdio.h>
#include <stdint.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "driver/ccd.h"

/* Checks parse posix options. */
static void
test_parse_posix_options(void)
{
	CHECK_TODO();
}

/* Checks parse operand order. */
static void
test_parse_operand_order(void)
{
	CHECK_TODO();
}

/* Checks parse traditional. */
static void
test_parse_traditional(void)
{
	CHECK_TODO();
}

/* Checks usage errors. */
static void
test_usage_errors(void)
{
	CHECK_TODO();
}

/* Checks c89 defaults. */
static void
test_c89_defaults(void)
{
	CHECK_TODO();
}

/* Checks std c99 reserved. */
static void
test_std_c99_reserved(void)
{
	CHECK_TODO();
}

/* Checks sysroot required. */
static void
test_sysroot_required(void)
{
	CHECK_TODO();
}

/* Checks target paths. */
static void
test_target_paths(void)
{
	CHECK_TODO();
}

/* Checks find library. */
static void
test_find_library(void)
{
	CHECK_TODO();
}

/* Checks output names. */
static void
test_output_names(void)
{
	CHECK_TODO();
}

/* Checks dependency text. */
static void
test_dependency_text(void)
{
	CHECK_TODO();
}

/* Checks end to end. */
static void
test_end_to_end(void)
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
	test_parse_posix_options();
	test_parse_operand_order();
	test_parse_traditional();
	test_usage_errors();
	test_c89_defaults();
	test_std_c99_reserved();
	test_sysroot_required();
	test_target_paths();
	test_find_library();
	test_output_names();
	test_dependency_text();
	test_end_to_end();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_driver");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
