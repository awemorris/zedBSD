/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the as program.
 */

#include <stdio.h>
#include <stdint.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "as/as.h"
#include "tests/unit/as_toy.h"

/* Checks main output default aout. */
static void
test_main_output_default_aout(void)
{
	CHECK_TODO();
}

/* Checks main output option. */
static void
test_main_output_option(void)
{
	CHECK_TODO();
}

/* Checks main stdin. */
static void
test_main_stdin(void)
{
	CHECK_TODO();
}

/* Checks main multiple inputs line markers. */
static void
test_main_multiple_inputs_line_markers(void)
{
	CHECK_TODO();
}

/* Checks main bad option status 2. */
static void
test_main_bad_option_status_2(void)
{
	CHECK_TODO();
}

/* Checks main error status 1 no output. */
static void
test_main_error_status_1_no_output(void)
{
	CHECK_TODO();
}

/* Checks main target option. */
static void
test_main_target_option(void)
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
	test_main_output_default_aout();
	test_main_output_option();
	test_main_stdin();
	test_main_multiple_inputs_line_markers();
	test_main_bad_option_status_2();
	test_main_error_status_1_no_output();
	test_main_target_option();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_as_main");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
