/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of liveness.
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

/* Checks live straight. */
static void
test_live_straight(void)
{
	CHECK_TODO();
}

/* Checks live branch. */
static void
test_live_branch(void)
{
	CHECK_TODO();
}

/* Checks live loop. */
static void
test_live_loop(void)
{
	CHECK_TODO();
}

/* Checks live physical entry. */
static void
test_live_physical_entry(void)
{
	CHECK_TODO();
}

/* Checks live call clobber. */
static void
test_live_call_clobber(void)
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
	test_live_straight();
	test_live_branch();
	test_live_loop();
	test_live_physical_entry();
	test_live_call_clobber();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_cg_live");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
