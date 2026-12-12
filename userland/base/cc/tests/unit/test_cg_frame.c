/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the frame helpers.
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

/* Checks frame assign order. */
static void
test_frame_assign_order(void)
{
	CHECK_TODO();
}

/* Checks frame resolve. */
static void
test_frame_resolve(void)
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
	test_frame_assign_order();
	test_frame_resolve();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_cg_frame");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
