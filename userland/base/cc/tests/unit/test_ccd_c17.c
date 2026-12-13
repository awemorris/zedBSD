/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the c17 utility against the POSIX.1-2024 c17 page: its
 * defaults, options, library names, exit status and the handling of an
 * operand that fails ([POSIX] c17).
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "driver/ccd.h"

/* Checks c17 defaults. */
static void
test_c17_defaults(void)
{
	CHECK_TODO();
}

/* Checks c17 standard restriction. */
static void
test_c17_standard_restriction(void)
{
	CHECK_TODO();
}

/* Checks c17 options. */
static void
test_c17_options(void)
{
	CHECK_TODO();
}

/* Checks c17 library names. */
static void
test_c17_library_names(void)
{
	CHECK_TODO();
}

/* Checks c17 exit status. */
static void
test_c17_exit_status(void)
{
	CHECK_TODO();
}

/* Checks c17 operand error continues. */
static void
test_c17_operand_error_continues(void)
{
	CHECK_TODO();
}

/* Checks c17 program. */
static void
test_c17_program(void)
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
	test_c17_defaults();
	test_c17_standard_restriction();
	test_c17_options();
	test_c17_library_names();
	test_c17_exit_status();
	test_c17_operand_error_continues();
	test_c17_program();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ccd_c17");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
