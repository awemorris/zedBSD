/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the IR text form.
 */

#include <stdio.h>
#include <stdint.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"

/* Checks print example. */
static void
test_print_example(void)
{
	CHECK_TODO();
}

/* Checks roundtrip files. */
static void
test_roundtrip_files(void)
{
	CHECK_TODO();
}

/* Checks parse errors. */
static void
test_parse_errors(void)
{
	CHECK_TODO();
}

/* Checks parse fuzz. */
static void
test_parse_fuzz(void)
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
	test_print_example();
	test_roundtrip_files();
	test_parse_errors();
	test_parse_fuzz();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ir_text");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
