/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the c99 utility: its defaults, the standards it
 * accepts, its predefined macros and its library names ([POSIX7] c99).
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

/* Checks c99 defaults. */
static void
test_c99_defaults(void)
{
	CHECK_TODO();
}

/* Checks c99 standard restriction. */
static void
test_c99_standard_restriction(void)
{
	CHECK_TODO();
}

/* Checks c99 strict ansi. */
static void
test_c99_strict_ansi(void)
{
	CHECK_TODO();
}

/* Checks c99 library names. */
static void
test_c99_library_names(void)
{
	CHECK_TODO();
}

/* Checks c99 program. */
static void
test_c99_program(void)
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
	test_c99_defaults();
	test_c99_standard_restriction();
	test_c99_strict_ansi();
	test_c99_library_names();
	test_c99_program();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ccd_c99");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
