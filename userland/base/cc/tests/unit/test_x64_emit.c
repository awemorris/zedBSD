/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the x86_64 assembly text.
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
#include "x86_64/x64.h"

/* Checks emit registers. */
static void
test_emit_registers(void)
{
	CHECK_TODO();
}

/* Checks emit memory forms. */
static void
test_emit_memory_forms(void)
{
	CHECK_TODO();
}

/* Checks emit rip got plt. */
static void
test_emit_rip_got_plt(void)
{
	CHECK_TODO();
}

/* Checks emit mnemonic suffixes. */
static void
test_emit_mnemonic_suffixes(void)
{
	CHECK_TODO();
}

/* Checks emit zext32 and zero. */
static void
test_emit_zext32_and_zero(void)
{
	CHECK_TODO();
}

/* Checks emit jump table. */
static void
test_emit_jump_table(void)
{
	CHECK_TODO();
}

/* Checks emit block labels. */
static void
test_emit_block_labels(void)
{
	CHECK_TODO();
}

/* Checks emit c17 forms. */
static void
test_emit_c17_forms(void)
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
	test_emit_registers();
	test_emit_memory_forms();
	test_emit_rip_got_plt();
	test_emit_mnemonic_suffixes();
	test_emit_zext32_and_zero();
	test_emit_jump_table();
	test_emit_block_labels();
	test_emit_c17_forms();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_x64_emit");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
