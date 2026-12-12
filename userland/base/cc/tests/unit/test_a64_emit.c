/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the arm64 assembly text.
 */

#include <stdio.h>
#include <stdint.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ld/ld.h"
#include "arm64/a64.h"

/* Checks a64 emit registers. */
static void
test_a64_emit_registers(void)
{
	CHECK_TODO();
}

/* Checks a64 emit memory forms. */
static void
test_a64_emit_memory_forms(void)
{
	CHECK_TODO();
}

/* Checks a64 emit adrp lo12 got. */
static void
test_a64_emit_adrp_lo12_got(void)
{
	CHECK_TODO();
}

/* Checks a64 emit cmn for negative compare. */
static void
test_a64_emit_cmn_for_negative_compare(void)
{
	CHECK_TODO();
}

/* Checks a64 emit jump table. */
static void
test_a64_emit_jump_table(void)
{
	CHECK_TODO();
}

/* Checks a64 emit far branches. */
static void
test_a64_emit_far_branches(void)
{
	CHECK_TODO();
}

/* Checks a64 emit block labels. */
static void
test_a64_emit_block_labels(void)
{
	CHECK_TODO();
}

/* Checks a64 emit c17 forms. */
static void
test_a64_emit_c17_forms(void)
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
	test_a64_emit_registers();
	test_a64_emit_memory_forms();
	test_a64_emit_adrp_lo12_got();
	test_a64_emit_cmn_for_negative_compare();
	test_a64_emit_jump_table();
	test_a64_emit_far_branches();
	test_a64_emit_block_labels();
	test_a64_emit_c17_forms();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_a64_emit");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
