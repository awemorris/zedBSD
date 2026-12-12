/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the riscv64 assembly text.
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
#include "riscv64/rv.h"

/* Checks rv emit registers. */
static void
test_rv_emit_registers(void)
{
	CHECK_TODO();
}

/* Checks rv emit memory forms. */
static void
test_rv_emit_memory_forms(void)
{
	CHECK_TODO();
}

/* Checks rv emit pcrel pair. */
static void
test_rv_emit_pcrel_pair(void)
{
	CHECK_TODO();
}

/* Checks rv emit got pair. */
static void
test_rv_emit_got_pair(void)
{
	CHECK_TODO();
}

/* Checks rv emit call forms. */
static void
test_rv_emit_call_forms(void)
{
	CHECK_TODO();
}

/* Checks rv emit li sequences. */
static void
test_rv_emit_li_sequences(void)
{
	CHECK_TODO();
}

/* Checks rv emit jump table. */
static void
test_rv_emit_jump_table(void)
{
	CHECK_TODO();
}

/* Checks rv emit block labels. */
static void
test_rv_emit_block_labels(void)
{
	CHECK_TODO();
}

/* Checks rv emit fp rounding. */
static void
test_rv_emit_fp_rounding(void)
{
	CHECK_TODO();
}

/* Checks rv emit long branch. */
static void
test_rv_emit_long_branch(void)
{
	CHECK_TODO();
}

/* Checks rv emit c17 forms. */
static void
test_rv_emit_c17_forms(void)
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
	test_rv_emit_registers();
	test_rv_emit_memory_forms();
	test_rv_emit_pcrel_pair();
	test_rv_emit_got_pair();
	test_rv_emit_call_forms();
	test_rv_emit_li_sequences();
	test_rv_emit_jump_table();
	test_rv_emit_block_labels();
	test_rv_emit_fp_rounding();
	test_rv_emit_long_branch();
	test_rv_emit_c17_forms();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_rv_emit");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
