/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of linear scan register allocation.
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

/* Checks ra no pressure. */
static void
test_ra_no_pressure(void)
{
	CHECK_TODO();
}

/* Checks ra pressure spill. */
static void
test_ra_pressure_spill(void)
{
	CHECK_TODO();
}

/* Checks ra call crossing. */
static void
test_ra_call_crossing(void)
{
	CHECK_TODO();
}

/* Checks ra fixed conflict. */
static void
test_ra_fixed_conflict(void)
{
	CHECK_TODO();
}

/* Checks ra hint. */
static void
test_ra_hint(void)
{
	CHECK_TODO();
}

/* Checks ra tied spill. */
static void
test_ra_tied_spill(void)
{
	CHECK_TODO();
}

/* Checks ra spill three address. */
static void
test_ra_spill_three_address(void)
{
	CHECK_TODO();
}

/* Checks ra scratch limit. */
static void
test_ra_scratch_limit(void)
{
	CHECK_TODO();
}

/* Checks ra spill before first terminator. */
static void
test_ra_spill_before_first_terminator(void)
{
	CHECK_TODO();
}

/* Checks ra identity copy only is copy. */
static void
test_ra_identity_copy_only_is_copy(void)
{
	CHECK_TODO();
}

/* Checks ra callee saved recorded. */
static void
test_ra_callee_saved_recorded(void)
{
	CHECK_TODO();
}

/* Checks ra deterministic. */
static void
test_ra_deterministic(void)
{
	CHECK_TODO();
}

/* Checks ra random equivalence. */
static void
test_ra_random_equivalence(void)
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
	test_ra_no_pressure();
	test_ra_pressure_spill();
	test_ra_call_crossing();
	test_ra_fixed_conflict();
	test_ra_hint();
	test_ra_tied_spill();
	test_ra_spill_three_address();
	test_ra_scratch_limit();
	test_ra_spill_before_first_terminator();
	test_ra_identity_copy_only_is_copy();
	test_ra_callee_saved_recorded();
	test_ra_deterministic();
	test_ra_random_equivalence();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_cg_ra");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
