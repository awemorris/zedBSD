/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the text output and the cpp program.
 */

#include <stdio.h>
#include <stdint.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"

/* Checks line markers. */
static void
test_line_markers(void)
{
	CHECK_TODO();
}

/* Checks blank lines. */
static void
test_blank_lines(void)
{
	CHECK_TODO();
}

/* Checks separator. */
static void
test_separator(void)
{
	CHECK_TODO();
}

/* Checks pragma passthrough. */
static void
test_pragma_passthrough(void)
{
	CHECK_TODO();
}

/* Checks no markers. */
static void
test_no_markers(void)
{
	CHECK_TODO();
}

/* Checks assembler output. */
static void
test_assembler_output(void)
{
	CHECK_TODO();
}

/* Checks cpp program. */
static void
test_cpp_program(void)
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
	test_line_markers();
	test_blank_lines();
	test_separator();
	test_pragma_passthrough();
	test_no_markers();
	test_assembler_output();
	test_cpp_program();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_pp_out");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
