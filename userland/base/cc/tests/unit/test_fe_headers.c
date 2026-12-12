/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Header sweep of the tree's libc headers through the front end.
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

/* Checks headers tier a. */
static void
test_headers_tier_a(void)
{
	CHECK_TODO();
}

/* Checks headers tier b. */
static void
test_headers_tier_b(void)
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
	test_headers_tier_a();
	test_headers_tier_b();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_headers");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
