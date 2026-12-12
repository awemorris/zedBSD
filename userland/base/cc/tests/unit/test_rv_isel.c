/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of riscv64 instruction selection.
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

/* Checks rv lower add i32 addw. */
static void
test_rv_lower_add_i32_addw(void)
{
	CHECK_TODO();
}

/* Checks rv lower add imm range. */
static void
test_rv_lower_add_imm_range(void)
{
	CHECK_TODO();
}

/* Checks rv lower i8 canonical. */
static void
test_rv_lower_i8_canonical(void)
{
	CHECK_TODO();
}

/* Checks rv lower sdiv rem widths. */
static void
test_rv_lower_sdiv_rem_widths(void)
{
	CHECK_TODO();
}

/* Checks rv lower udiv i8 zext. */
static void
test_rv_lower_udiv_i8_zext(void)
{
	CHECK_TODO();
}

/* Checks rv lower shifts. */
static void
test_rv_lower_shifts(void)
{
	CHECK_TODO();
}

/* Checks rv lower icmp all conditions. */
static void
test_rv_lower_icmp_all_conditions(void)
{
	CHECK_TODO();
}

/* Checks rv lower icmp fused branch. */
static void
test_rv_lower_icmp_fused_branch(void)
{
	CHECK_TODO();
}

/* Checks rv lower sext zext trunc. */
static void
test_rv_lower_sext_zext_trunc(void)
{
	CHECK_TODO();
}

/* Checks rv lower load store sizes. */
static void
test_rv_lower_load_store_sizes(void)
{
	CHECK_TODO();
}

/* Checks rv lower large offset. */
static void
test_rv_lower_large_offset(void)
{
	CHECK_TODO();
}

/* Checks rv lower global local vs got. */
static void
test_rv_lower_global_local_vs_got(void)
{
	CHECK_TODO();
}

/* Checks rv lower call direct. */
static void
test_rv_lower_call_direct(void)
{
	CHECK_TODO();
}

/* Checks rv lower call indirect. */
static void
test_rv_lower_call_indirect(void)
{
	CHECK_TODO();
}

/* Checks rv lower call variadic. */
static void
test_rv_lower_call_variadic(void)
{
	CHECK_TODO();
}

/* Checks rv lower call struct float int. */
static void
test_rv_lower_call_struct_float_int(void)
{
	CHECK_TODO();
}

/* Checks rv lower return struct hidden. */
static void
test_rv_lower_return_struct_hidden(void)
{
	CHECK_TODO();
}

/* Checks rv lower switch table. */
static void
test_rv_lower_switch_table(void)
{
	CHECK_TODO();
}

/* Checks rv lower switch chain. */
static void
test_rv_lower_switch_chain(void)
{
	CHECK_TODO();
}

/* Checks rv lower memcpy inline and call. */
static void
test_rv_lower_memcpy_inline_and_call(void)
{
	CHECK_TODO();
}

/* Checks rv lower alloca. */
static void
test_rv_lower_alloca(void)
{
	CHECK_TODO();
}

/* Checks rv lower vastart vaarg. */
static void
test_rv_lower_vastart_vaarg(void)
{
	CHECK_TODO();
}

/* Checks rv operand info every opcode. */
static void
test_rv_operand_info_every_opcode(void)
{
	CHECK_TODO();
}

/* Checks rv successors. */
static void
test_rv_successors(void)
{
	CHECK_TODO();
}

/* Checks rv constant steps. */
static void
test_rv_constant_steps(void)
{
	CHECK_TODO();
}

/* Checks rv every ir opcode covered. */
static void
test_rv_every_ir_opcode_covered(void)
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
	test_rv_lower_add_i32_addw();
	test_rv_lower_add_imm_range();
	test_rv_lower_i8_canonical();
	test_rv_lower_sdiv_rem_widths();
	test_rv_lower_udiv_i8_zext();
	test_rv_lower_shifts();
	test_rv_lower_icmp_all_conditions();
	test_rv_lower_icmp_fused_branch();
	test_rv_lower_sext_zext_trunc();
	test_rv_lower_load_store_sizes();
	test_rv_lower_large_offset();
	test_rv_lower_global_local_vs_got();
	test_rv_lower_call_direct();
	test_rv_lower_call_indirect();
	test_rv_lower_call_variadic();
	test_rv_lower_call_struct_float_int();
	test_rv_lower_return_struct_hidden();
	test_rv_lower_switch_table();
	test_rv_lower_switch_chain();
	test_rv_lower_memcpy_inline_and_call();
	test_rv_lower_alloca();
	test_rv_lower_vastart_vaarg();
	test_rv_operand_info_every_opcode();
	test_rv_successors();
	test_rv_constant_steps();
	test_rv_every_ir_opcode_covered();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_rv_isel");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
