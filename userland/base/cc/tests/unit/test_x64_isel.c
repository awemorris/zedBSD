/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of x86_64 instruction selection.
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

/* Checks lower add i32. */
static void
test_lower_add_i32(void)
{
	CHECK_TODO();
}

/* Checks lower mul i8. */
static void
test_lower_mul_i8(void)
{
	CHECK_TODO();
}

/* Checks lower sdiv i64. */
static void
test_lower_sdiv_i64(void)
{
	CHECK_TODO();
}

/* Checks lower udiv i16. */
static void
test_lower_udiv_i16(void)
{
	CHECK_TODO();
}

/* Checks lower shift variable. */
static void
test_lower_shift_variable(void)
{
	CHECK_TODO();
}

/* Checks lower icmp fused branch. */
static void
test_lower_icmp_fused_branch(void)
{
	CHECK_TODO();
}

/* Checks lower icmp value. */
static void
test_lower_icmp_value(void)
{
	CHECK_TODO();
}

/* Checks lower icmp immediate left. */
static void
test_lower_icmp_immediate_left(void)
{
	CHECK_TODO();
}

/* Checks lower const zero def only. */
static void
test_lower_const_zero_def_only(void)
{
	CHECK_TODO();
}

/* Checks lower immediate widths. */
static void
test_lower_immediate_widths(void)
{
	CHECK_TODO();
}

/* Checks lower sext zext trunc. */
static void
test_lower_sext_zext_trunc(void)
{
	CHECK_TODO();
}

/* Checks lower load store sizes. */
static void
test_lower_load_store_sizes(void)
{
	CHECK_TODO();
}

/* Checks lower global local vs got. */
static void
test_lower_global_local_vs_got(void)
{
	CHECK_TODO();
}

/* Checks lower call direct plt. */
static void
test_lower_call_direct_plt(void)
{
	CHECK_TODO();
}

/* Checks lower call indirect. */
static void
test_lower_call_indirect(void)
{
	CHECK_TODO();
}

/* Checks lower call varargs al. */
static void
test_lower_call_varargs_al(void)
{
	CHECK_TODO();
}

/* Checks lower call narrow ext. */
static void
test_lower_call_narrow_ext(void)
{
	CHECK_TODO();
}

/* Checks lower return narrow ext. */
static void
test_lower_return_narrow_ext(void)
{
	CHECK_TODO();
}

/* Checks lower call struct args. */
static void
test_lower_call_struct_args(void)
{
	CHECK_TODO();
}

/* Checks lower return struct memory. */
static void
test_lower_return_struct_memory(void)
{
	CHECK_TODO();
}

/* Checks lower return struct regs. */
static void
test_lower_return_struct_regs(void)
{
	CHECK_TODO();
}

/* Checks lower return struct long double. */
static void
test_lower_return_struct_long_double(void)
{
	CHECK_TODO();
}

/* Checks lower call unused f80 result. */
static void
test_lower_call_unused_f80_result(void)
{
	CHECK_TODO();
}

/* Checks lower varargs entry no branch. */
static void
test_lower_varargs_entry_no_branch(void)
{
	CHECK_TODO();
}

/* Checks lower switch table. */
static void
test_lower_switch_table(void)
{
	CHECK_TODO();
}

/* Checks lower switch chain. */
static void
test_lower_switch_chain(void)
{
	CHECK_TODO();
}

/* Checks lower memcpy inline and call. */
static void
test_lower_memcpy_inline_and_call(void)
{
	CHECK_TODO();
}

/* Checks lower alloca. */
static void
test_lower_alloca(void)
{
	CHECK_TODO();
}

/* Checks lower vastart vaarg int. */
static void
test_lower_vastart_vaarg_int(void)
{
	CHECK_TODO();
}

/* Checks operand info every opcode. */
static void
test_operand_info_every_opcode(void)
{
	CHECK_TODO();
}

/* Checks operand info before lower. */
static void
test_operand_info_before_lower(void)
{
	CHECK_TODO();
}

/* Checks successors. */
static void
test_successors(void)
{
	CHECK_TODO();
}

/* Checks every ir opcode covered. */
static void
test_every_ir_opcode_covered(void)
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
	test_lower_add_i32();
	test_lower_mul_i8();
	test_lower_sdiv_i64();
	test_lower_udiv_i16();
	test_lower_shift_variable();
	test_lower_icmp_fused_branch();
	test_lower_icmp_value();
	test_lower_icmp_immediate_left();
	test_lower_const_zero_def_only();
	test_lower_immediate_widths();
	test_lower_sext_zext_trunc();
	test_lower_load_store_sizes();
	test_lower_global_local_vs_got();
	test_lower_call_direct_plt();
	test_lower_call_indirect();
	test_lower_call_varargs_al();
	test_lower_call_narrow_ext();
	test_lower_return_narrow_ext();
	test_lower_call_struct_args();
	test_lower_return_struct_memory();
	test_lower_return_struct_regs();
	test_lower_return_struct_long_double();
	test_lower_call_unused_f80_result();
	test_lower_varargs_entry_no_branch();
	test_lower_switch_table();
	test_lower_switch_chain();
	test_lower_memcpy_inline_and_call();
	test_lower_alloca();
	test_lower_vastart_vaarg_int();
	test_operand_info_every_opcode();
	test_operand_info_before_lower();
	test_successors();
	test_every_ir_opcode_covered();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_x64_isel");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
