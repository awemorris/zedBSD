/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the IR rules V1 to V24, each with a passing and a breaking example.
 */

#include <stdio.h>
#include <stdint.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"

/* Checks v01 names. */
static void
test_v01_names(void)
{
	CHECK_TODO();
}

/* Checks v02 symbol kinds. */
static void
test_v02_symbol_kinds(void)
{
	CHECK_TODO();
}

/* Checks v03 data. */
static void
test_v03_data(void)
{
	CHECK_TODO();
}

/* Checks v04 align. */
static void
test_v04_align(void)
{
	CHECK_TODO();
}

/* Checks v05 terminators. */
static void
test_v05_terminators(void)
{
	CHECK_TODO();
}

/* Checks v06 ranges. */
static void
test_v06_ranges(void)
{
	CHECK_TODO();
}

/* Checks v07 results. */
static void
test_v07_results(void)
{
	CHECK_TODO();
}

/* Checks v08 operand types. */
static void
test_v08_operand_types(void)
{
	CHECK_TODO();
}

/* Checks v09 immediates. */
static void
test_v09_immediates(void)
{
	CHECK_TODO();
}

/* Checks v10 conversions. */
static void
test_v10_conversions(void)
{
	CHECK_TODO();
}

/* Checks v11 calls. */
static void
test_v11_calls(void)
{
	CHECK_TODO();
}

/* Checks v12 return. */
static void
test_v12_return(void)
{
	CHECK_TODO();
}

/* Checks v13 vastart. */
static void
test_v13_vastart(void)
{
	CHECK_TODO();
}

/* Checks v14 switch. */
static void
test_v14_switch(void)
{
	CHECK_TODO();
}

/* Checks v15 defined. */
static void
test_v15_defined(void)
{
	CHECK_TODO();
}

/* Checks v16 slot uses. */
static void
test_v16_slot_uses(void)
{
	CHECK_TODO();
}

/* Checks v17 load store type. */
static void
test_v17_load_store_type(void)
{
	CHECK_TODO();
}

/* Checks v18 memsize. */
static void
test_v18_memsize(void)
{
	CHECK_TODO();
}

/* Checks v19 stack. */
static void
test_v19_stack(void)
{
	CHECK_TODO();
}

/* Checks v20 atomic types. */
static void
test_v20_atomic_types(void)
{
	CHECK_TODO();
}

/* Checks v21 memory order. */
static void
test_v21_memory_order(void)
{
	CHECK_TODO();
}

/* Checks v22 rmw op. */
static void
test_v22_rmw_op(void)
{
	CHECK_TODO();
}

/* Checks v23 thread local. */
static void
test_v23_thread_local(void)
{
	CHECK_TODO();
}

/* Checks v24 discardable. */
static void
test_v24_discardable(void)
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
	test_v01_names();
	test_v02_symbol_kinds();
	test_v03_data();
	test_v04_align();
	test_v05_terminators();
	test_v06_ranges();
	test_v07_results();
	test_v08_operand_types();
	test_v09_immediates();
	test_v10_conversions();
	test_v11_calls();
	test_v12_return();
	test_v13_vastart();
	test_v14_switch();
	test_v15_defined();
	test_v16_slot_uses();
	test_v17_load_store_type();
	test_v18_memsize();
	test_v19_stack();
	test_v20_atomic_types();
	test_v21_memory_order();
	test_v22_rmw_op();
	test_v23_thread_local();
	test_v24_discardable();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ir_verify");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
