/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of arm64 instruction selection.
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

/* Checks a64 lower add imm and reg. */
static void
test_a64_lower_add_imm_and_reg(void)
{
	CHECK_TODO();
}

/* Checks a64 lower sub negative imm. */
static void
test_a64_lower_sub_negative_imm(void)
{
	CHECK_TODO();
}

/* Checks a64 lower logical imm. */
static void
test_a64_lower_logical_imm(void)
{
	CHECK_TODO();
}

/* Checks a64 move constant rules. */
static void
test_a64_move_constant_rules(void)
{
	CHECK_TODO();
}

/* Checks a64 lower mul div rem. */
static void
test_a64_lower_mul_div_rem(void)
{
	CHECK_TODO();
}

/* Checks a64 lower div i8 extends. */
static void
test_a64_lower_div_i8_extends(void)
{
	CHECK_TODO();
}

/* Checks a64 lower shift i8 extends. */
static void
test_a64_lower_shift_i8_extends(void)
{
	CHECK_TODO();
}

/* Checks a64 lower icmp value. */
static void
test_a64_lower_icmp_value(void)
{
	CHECK_TODO();
}

/* Checks a64 lower icmp fused branch. */
static void
test_a64_lower_icmp_fused_branch(void)
{
	CHECK_TODO();
}

/* Checks a64 lower icmp i16 extends. */
static void
test_a64_lower_icmp_i16_extends(void)
{
	CHECK_TODO();
}

/* Checks a64 lower sext zext trunc. */
static void
test_a64_lower_sext_zext_trunc(void)
{
	CHECK_TODO();
}

/* Checks a64 lower load store sizes. */
static void
test_a64_lower_load_store_sizes(void)
{
	CHECK_TODO();
}

/* Checks a64 lower large offset. */
static void
test_a64_lower_large_offset(void)
{
	CHECK_TODO();
}

/* Checks a64 lower global local vs got. */
static void
test_a64_lower_global_local_vs_got(void)
{
	CHECK_TODO();
}

/* Checks a64 lower call direct. */
static void
test_a64_lower_call_direct(void)
{
	CHECK_TODO();
}

/* Checks a64 lower call indirect. */
static void
test_a64_lower_call_indirect(void)
{
	CHECK_TODO();
}

/* Checks a64 lower call struct args. */
static void
test_a64_lower_call_struct_args(void)
{
	CHECK_TODO();
}

/* Checks a64 lower call hfa. */
static void
test_a64_lower_call_hfa(void)
{
	CHECK_TODO();
}

/* Checks a64 lower call indirect arg copy. */
static void
test_a64_lower_call_indirect_arg_copy(void)
{
	CHECK_TODO();
}

/* Checks a64 lower return indirect x8. */
static void
test_a64_lower_return_indirect_x8(void)
{
	CHECK_TODO();
}

/* Checks a64 lower switch table. */
static void
test_a64_lower_switch_table(void)
{
	CHECK_TODO();
}

/* Checks a64 lower switch chain. */
static void
test_a64_lower_switch_chain(void)
{
	CHECK_TODO();
}

/* Checks a64 lower memcpy inline and call. */
static void
test_a64_lower_memcpy_inline_and_call(void)
{
	CHECK_TODO();
}

/* Checks a64 lower alloca. */
static void
test_a64_lower_alloca(void)
{
	CHECK_TODO();
}

/* Checks a64 lower vastart vaarg int. */
static void
test_a64_lower_vastart_vaarg_int(void)
{
	CHECK_TODO();
}

/* Checks a64 lower vaarg hfa. */
static void
test_a64_lower_vaarg_hfa(void)
{
	CHECK_TODO();
}

/* Checks a64 uses per class limit. */
static void
test_a64_uses_per_class_limit(void)
{
	CHECK_TODO();
}

/* Checks a64 operand info every opcode. */
static void
test_a64_operand_info_every_opcode(void)
{
	CHECK_TODO();
}

/* Checks a64 successors. */
static void
test_a64_successors(void)
{
	CHECK_TODO();
}

/* Checks a64 every ir opcode covered. */
static void
test_a64_every_ir_opcode_covered(void)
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
	test_a64_lower_add_imm_and_reg();
	test_a64_lower_sub_negative_imm();
	test_a64_lower_logical_imm();
	test_a64_move_constant_rules();
	test_a64_lower_mul_div_rem();
	test_a64_lower_div_i8_extends();
	test_a64_lower_shift_i8_extends();
	test_a64_lower_icmp_value();
	test_a64_lower_icmp_fused_branch();
	test_a64_lower_icmp_i16_extends();
	test_a64_lower_sext_zext_trunc();
	test_a64_lower_load_store_sizes();
	test_a64_lower_large_offset();
	test_a64_lower_global_local_vs_got();
	test_a64_lower_call_direct();
	test_a64_lower_call_indirect();
	test_a64_lower_call_struct_args();
	test_a64_lower_call_hfa();
	test_a64_lower_call_indirect_arg_copy();
	test_a64_lower_return_indirect_x8();
	test_a64_lower_switch_table();
	test_a64_lower_switch_chain();
	test_a64_lower_memcpy_inline_and_call();
	test_a64_lower_alloca();
	test_a64_lower_vastart_vaarg_int();
	test_a64_lower_vaarg_hfa();
	test_a64_uses_per_class_limit();
	test_a64_operand_info_every_opcode();
	test_a64_successors();
	test_a64_every_ir_opcode_covered();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_a64_isel");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
