/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of whole-module code generation with the test machine.
 */

#include <stdio.h>
#include <stdint.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "tests/unit/cg_fake.h"

/* Checks discardable only when referenced. */
static void
test_discardable_only_when_referenced(void)
{
	CHECK_TODO();
}

/* Checks discardable ignored for external. */
static void
test_discardable_ignored_for_external(void)
{
	CHECK_TODO();
}

/* Checks compile with fake. */
static void
test_compile_with_fake(void)
{
	CHECK_TODO();
}

/* Checks compile reports errors. */
static void
test_compile_reports_errors(void)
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
	test_discardable_only_when_referenced();
	test_discardable_ignored_for_external();
	test_compile_with_fake();
	test_compile_reports_errors();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_cg_main");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
