/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of lines, comments and statements.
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

/* Checks line markers. */
static void
test_line_markers(void)
{
	CHECK_TODO();
}

/* Checks comments per target. */
static void
test_comments_per_target(void)
{
	CHECK_TODO();
}

/* Checks statement separator. */
static void
test_statement_separator(void)
{
	CHECK_TODO();
}

/* Checks multiple labels. */
static void
test_multiple_labels(void)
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
	test_comments_per_target();
	test_statement_separator();
	test_multiple_labels();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_as_line");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
