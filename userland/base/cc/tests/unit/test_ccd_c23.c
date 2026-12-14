/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the c23 utility: its defaults, the standards it
 * accepts, its options, exit status and library names, and cc -std=c23.
 *
 * Every expectation is worked out by hand from the text of the standard
 * (the numbering of N3220), not from another compiler.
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

static void test_c23_defaults(void);
static void test_c23_standard_restriction(void);
static void test_c23_options(void);
static void test_c23_exit_status(void);
static void test_c23_program(void);
static void test_c23_library_names(void);
static void test_cc_std_c23(void);

/* Checks the defaults and predefined macros of the c23 utility. */
static void
test_c23_defaults(void)
{
	CHECK_TODO();
}

/* Checks the -std values c23 accepts. */
static void
test_c23_standard_restriction(void)
{
	CHECK_TODO();
}

/* Checks that c23 takes the options of c17. */
static void
test_c23_options(void)
{
	CHECK_TODO();
}

/* Checks the exit status of c23. */
static void
test_c23_exit_status(void)
{
	CHECK_TODO();
}

/* Checks a source with C23 features compiled by c23. */
static void
test_c23_program(void)
{
	CHECK_TODO();
}

/* Checks the library names c23 accepts. */
static void
test_c23_library_names(void)
{
	CHECK_TODO();
}

/* Checks cc -std=c23 and the default standard of cc. */
static void
test_cc_std_c23(void)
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
	test_c23_defaults();
	test_c23_standard_restriction();
	test_c23_options();
	test_c23_exit_status();
	test_c23_program();
	test_c23_library_names();
	test_cc_std_c23();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ccd_c23");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
