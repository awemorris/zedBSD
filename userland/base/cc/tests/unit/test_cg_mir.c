/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the machine representation.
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

/* Checks func init free. */
static void
test_func_init_free(void)
{
	CHECK_TODO();
}

/* Checks vreg class. */
static void
test_vreg_class(void)
{
	CHECK_TODO();
}

/* Checks append insert. */
static void
test_append_insert(void)
{
	CHECK_TODO();
}

/* Checks operand ctors. */
static void
test_operand_ctors(void)
{
	CHECK_TODO();
}

/* Checks compute cfg. */
static void
test_compute_cfg(void)
{
	CHECK_TODO();
}

/* Checks compute cfg two terminators. */
static void
test_compute_cfg_two_terminators(void)
{
	CHECK_TODO();
}

/* Checks verify rules. */
static void
test_verify_rules(void)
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
	test_func_init_free();
	test_vreg_class();
	test_append_insert();
	test_operand_ctors();
	test_compute_cfg();
	test_compute_cfg_two_terminators();
	test_verify_rules();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_cg_mir");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
