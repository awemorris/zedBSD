/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of IR construction.
 */

#include <stdio.h>
#include <stdint.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"

/* Checks module init free. */
static void
test_module_init_free(void)
{
	CHECK_TODO();
}

/* Checks symbol get find. */
static void
test_symbol_get_find(void)
{
	CHECK_TODO();
}

/* Checks symbol order. */
static void
test_symbol_order(void)
{
	CHECK_TODO();
}

/* Checks data new and reloc. */
static void
test_data_new_and_reloc(void)
{
	CHECK_TODO();
}

/* Checks agg sort and drop large. */
static void
test_agg_sort_and_drop_large(void)
{
	CHECK_TODO();
}

/* Checks func vreg slot param. */
static void
test_func_vreg_slot_param(void)
{
	CHECK_TODO();
}

/* Checks builder emit all ops. */
static void
test_builder_emit_all_ops(void)
{
	CHECK_TODO();
}

/* Checks builder closes block. */
static void
test_builder_closes_block(void)
{
	CHECK_TODO();
}

/* Checks switch sorts cases. */
static void
test_switch_sorts_cases(void)
{
	CHECK_TODO();
}

/* Checks type helpers. */
static void
test_type_helpers(void)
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
	test_module_init_free();
	test_symbol_get_find();
	test_symbol_order();
	test_data_new_and_reloc();
	test_agg_sort_and_drop_large();
	test_func_vreg_slot_param();
	test_builder_emit_all_ops();
	test_builder_closes_block();
	test_switch_sorts_cases();
	test_type_helpers();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ir_core");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
