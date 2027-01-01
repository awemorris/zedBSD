/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of bit rotation recognition (ir_find_rotates) and lowering.
 *
 * Covers constant shifts across I32 and I64, shift amounts 1, 7, 31, 33 and
 * 63, swapped shift and combiner operand orders, OR/ADD/XOR combiners,
 * variable shift patterns (both left and right rotation, NEG and SUB 0,
 * I32/I64 count conversions), all negative guards (mismatched widths,
 * different base values, intermediate redefinition, multiple uses, ASHR,
 * variable ADD/XOR, cross-block shifts, n + (width - n)), interpreter
 * equivalence, and x86_64/arm64 code generation.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"

/* One parsed IR module with its diagnostics sink. */
struct rotl_fixture {
	struct zc_diag diag;
	FILE *log;
	struct ir_module module;
};

static void fixture_open(struct rotl_fixture *fx, const struct zc_target *target, const char *const *lines);
static void fixture_close(struct rotl_fixture *fx);
static unsigned count_op(const struct ir_func *func, enum ir_op op);
static int run_interp(const struct ir_module *module, uint64_t *exit_code);
static void test_constant_rotates(void);
static void test_variable_rotates(void);
static void test_negative_cases(void);
static void test_target_gating(void);
static void test_assembly_lowering(void);

/* Joins lines into a buffer, parses into module, and verifies it. */
static void
fixture_open(
	struct rotl_fixture *fx,
	const struct zc_target *target,
	const char *const *lines)
{
	struct zc_buf text;
	size_t idx;
	int parsed;
	int verified;

	memset(fx, 0, sizeof(*fx));
	fx->log = tmpfile();
	zc_diag_init(&fx->diag, "test_ir_rotl", fx->log);
	ir_module_init(&fx->module, target, &fx->diag);

	zc_buf_init(&text);
	for (idx = 0;
	     lines[idx] != NULL;
	     idx++) {
		zc_buf_puts(&text, lines[idx]);
		zc_buf_putc(&text, '\n');
	}

	parsed = ir_parse((const char *)text.data, text.length, "rotl.ir", &fx->module);
	CHECK_I64(parsed, 0);
	verified = ir_verify(&fx->module, &fx->diag);
	CHECK_I64(verified, 0);
	zc_buf_free(&text);
}

/* Releases fixture resources. */
static void
fixture_close(
	struct rotl_fixture *fx)
{
	ir_module_free(&fx->module);
	fclose(fx->log);
}

/* Counts instructions of opcode op in func. */
static unsigned
count_op(
	const struct ir_func *func,
	enum ir_op op)
{
	const struct ir_block *block;
	const struct ir_inst *inst;
	uint32_t b;
	uint32_t i;
	unsigned count;

	count = 0;
	for (b = 0;
	     b < ir_block_count(func);
	     b++) {
		block = ir_block_at(func, b);
		for (i = 0;
		     i < ir_inst_count(block);
		     i++) {
			inst = ir_inst_at(block, i);
			if (inst->op == op)
				count++;
		}
	}

	return count;
}

/* Runs module's main in the IR interpreter and returns 1 on clean exit. */
static int
run_interp(
	const struct ir_module *module,
	uint64_t *exit_code)
{
	struct ir_interp_options options;
	struct ir_interp_result result;
	int status;

	ir_interp_options_init(&options);
	status = ir_interp_run(module, &options, &result);
	CHECK_I64(status, 0);
	CHECK_I64(result.status, IR_INTERP_EXIT);
	*exit_code = (uint64_t)result.exit_code;
	ir_interp_result_free(&result);
	return status == 0 && result.status == IR_INTERP_EXIT;
}

/* Tests constant shift-and-combine rotation idioms across widths, amounts, orders, and combiners. */
static void
test_constant_rotates(void)
{
	static const unsigned i32_amounts[3] = { 1U, 7U, 31U };
	static const unsigned i64_amounts[5] = { 1U, 7U, 31U, 33U, 63U };
	static const char *const ops[3] = { "or", "add", "xor" };
	struct rotl_fixture fx;
	struct ir_func *func;
	char lines_buf[8][128];
	const char *lines[9];
	unsigned w_idx;
	unsigned n_idx;
	unsigned op_idx;
	unsigned order;
	unsigned width;
	unsigned n;
	unsigned m;
	unsigned changes;
	uint64_t before_code;
	uint64_t after_code;
	const char *ty;

	/* Tests I32 (n in {1,7,31}) and I64 (n in {1,7,31,33,63}) x order (4 ways) x OR/ADD/XOR. */
	for (w_idx = 0;
	     w_idx < 2;
	     w_idx++) {
		unsigned count_n;

		width = (w_idx == 0) ? 32U : 64U;
		ty = (w_idx == 0) ? "i32" : "i64";
		count_n = (w_idx == 0) ? 3U : 5U;

		for (n_idx = 0;
		     n_idx < count_n;
		     n_idx++) {
			n = (w_idx == 0) ? i32_amounts[n_idx] : i64_amounts[n_idx];
			m = width - n;

			for (op_idx = 0;
			     op_idx < 3U;
			     op_idx++) {
				for (order = 0;
				     order < 4U;
				     order++) {
					int shl_first;
					int comb_swap;

					shl_first = ((order & 1U) == 0U);
					comb_swap = ((order & 2U) != 0U);

					sprintf(lines_buf[0], "func $rot global (%s v1) -> %s {", ty, ty);
					strcpy(lines_buf[1], "b0:");
					if (shl_first) {
						sprintf(lines_buf[2], "  v2 = shl.%s v1, %u", ty, n);
						sprintf(lines_buf[3], "  v3 = lshr.%s v1, %u", ty, m);
					} else {
						sprintf(lines_buf[2], "  v3 = lshr.%s v1, %u", ty, m);
						sprintf(lines_buf[3], "  v2 = shl.%s v1, %u", ty, n);
					}
					if (comb_swap)
						sprintf(lines_buf[4], "  v4 = %s.%s v3, v2", ops[op_idx], ty);
					else
						sprintf(lines_buf[4], "  v4 = %s.%s v2, v3", ops[op_idx], ty);
					strcpy(lines_buf[5], "  ret v4");
					strcpy(lines_buf[6], "}");
					if (w_idx == 0)
						sprintf(lines_buf[7],
						        "func $main global () -> i32 {\nb0:\n  v1 = copy.i32 0x12345678\n  v2 = call.i32 $rot(i32 v1)\n  ret v2\n}");
					else
						sprintf(lines_buf[7],
						        "func $main global () -> i32 {\nb0:\n  v1 = copy.i64 0x12345678\n  v2 = call.i64 $rot(i64 v1)\n  v3 = trunc.i32.i64 v2\n  ret v3\n}");

					lines[0] = lines_buf[0];
					lines[1] = lines_buf[1];
					lines[2] = lines_buf[2];
					lines[3] = lines_buf[3];
					lines[4] = lines_buf[4];
					lines[5] = lines_buf[5];
					lines[6] = lines_buf[6];
					lines[7] = lines_buf[7];
					lines[8] = NULL;

					fixture_open(&fx, &zc_target_x86_64, lines);
					CHECK(run_interp(&fx.module, &before_code));
					func = ir_symbol_at(&fx.module, ir_symbol_find(&fx.module, "rot"))->func;
					func->passes = IR_PASS_ROTATE;
					changes = ir_find_rotates(&fx.module, func);
					CHECK_U64(changes, 1);
					CHECK_U64(count_op(func, IR_ROTL), 1);
					CHECK_U64(count_op(func, IR_SHL), 0);
					CHECK_U64(count_op(func, IR_LSHR), 0);
					CHECK_I64(ir_verify(&fx.module, &fx.diag), 0);
					CHECK(run_interp(&fx.module, &after_code));
					CHECK_U64(after_code, before_code);
					fixture_close(&fx);
				}
			}
		}
	}
}

/* Tests variable shift-and-or rotation idioms (left, right, NEG, SUB 0, I32/I64 count conversions). */
static void
test_variable_rotates(void)
{
	static const char *const var_i32_left[] = {
		"func $rotl32 global (i32 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = and.i32 v2, 31",
		"  v4 = shl.i32 v1, v3",
		"  v5 = neg.i32 v2",
		"  v6 = and.i32 v5, 31",
		"  v7 = lshr.i32 v1, v6",
		"  v8 = or.i32 v4, v7",
		"  ret v8",
		"}",
		"func $main global () -> i32 {",
		"b0:",
		"  v1 = call.i32 $rotl32(i32 0x12345678, i32 9)",
		"  v2 = call.i32 $rotl32(i32 0x12345678, i32 0)",
		"  v3 = xor.i32 v1, v2",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const var_i32_right_sub[] = {
		"func $rotr32 global (i32 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = and.i32 v2, 31",
		"  v4 = lshr.i32 v1, v3",
		"  v5 = sub.i32 0, v2",
		"  v6 = and.i32 v5, 31",
		"  v7 = shl.i32 v1, v6",
		"  v8 = or.i32 v4, v7",
		"  ret v8",
		"}",
		"func $main global () -> i32 {",
		"b0:",
		"  v1 = call.i32 $rotr32(i32 0x87654321, i32 13)",
		"  v2 = call.i32 $rotr32(i32 0x87654321, i32 32)",
		"  v3 = xor.i32 v1, v2",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const var_i64_i32count[] = {
		"func $rotl64 global (i64 v1, i32 v2) -> i64 {",
		"b0:",
		"  v3 = and.i32 v2, 63",
		"  v4 = sext.i64.i32 v3",
		"  v5 = shl.i64 v1, v4",
		"  v6 = neg.i32 v2",
		"  v7 = and.i32 v6, 63",
		"  v8 = zext.i64.i32 v7",
		"  v9 = lshr.i64 v1, v8",
		"  v10 = or.i64 v5, v9",
		"  ret v10",
		"}",
		"func $main global () -> i32 {",
		"b0:",
		"  v1 = call.i64 $rotl64(i64 0x0123456789abcdef, i32 41)",
		"  v2 = call.i64 $rotl64(i64 0x0123456789abcdef, i32 0)",
		"  v3 = xor.i64 v1, v2",
		"  v4 = trunc.i32.i64 v3",
		"  ret v4",
		"}",
		NULL
	};
	static const char *const var_i64_nested_neg_and[] = {
		"func $rotr64 global (i64 v1, i32 v2) -> i64 {",
		"b0:",
		"  v3 = sext.i64.i32 v2",
		"  v4 = and.i64 v3, 63",
		"  v5 = neg.i64 v4",
		"  v6 = and.i64 v5, 63",
		"  v7 = lshr.i64 v1, v4",
		"  v8 = shl.i64 v1, v6",
		"  v9 = or.i64 v7, v8",
		"  ret v9",
		"}",
		"func $main global () -> i32 {",
		"b0:",
		"  v1 = call.i64 $rotr64(i64 0xfedcba9876543210, i32 19)",
		"  v2 = trunc.i32.i64 v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const *const cases[4] = {
		var_i32_left,
		var_i32_right_sub,
		var_i64_i32count,
		var_i64_nested_neg_and
	};
	static const char *const names[4] = {
		"rotl32", "rotr32", "rotl64", "rotr64"
	};
	struct rotl_fixture fx;
	struct ir_func *func;
	unsigned idx;
	unsigned changes;
	uint64_t before_code;
	uint64_t after_code;

	for (idx = 0;
	     idx < 4U;
	     idx++) {
		fixture_open(&fx, &zc_target_arm64, cases[idx]);
		CHECK(run_interp(&fx.module, &before_code));
		func = ir_symbol_at(&fx.module, ir_symbol_find(&fx.module, names[idx]))->func;
		func->passes = IR_PASS_ROTATE;
		changes = ir_find_rotates(&fx.module, func);
		CHECK_U64(changes, 1);
		CHECK_U64(count_op(func, IR_ROTL), 1);
		CHECK_I64(ir_verify(&fx.module, &fx.diag), 0);
		CHECK(run_interp(&fx.module, &after_code));
		CHECK_U64(after_code, before_code);
		fixture_close(&fx);
	}
}

/* Tests negative guards where shift-and-combine must not become IR_ROTL. */
static void
test_negative_cases(void)
{
	/* n + m != 32 */
	static const char *const bad_sum[] = {
		"func $f global (i32 v1) -> i32 {\nb0:\n  v2 = shl.i32 v1, 7\n  v3 = lshr.i32 v1, 24\n  v4 = or.i32 v2, v3\n  ret v4\n}",
		NULL
	};
	/* different x */
	static const char *const bad_diff_x[] = {
		"func $f global (i32 v1, i32 v2) -> i32 {\nb0:\n  v3 = shl.i32 v1, 7\n  v4 = lshr.i32 v2, 25\n  v5 = or.i32 v3, v4\n  ret v5\n}",
		NULL
	};
	/* x redefined between shifts */
	static const char *const bad_redef_x[] = {
		"func $f global (i32 v1) -> i32 {\nb0:\n  v2 = shl.i32 v1, 7\n  v1 = add.i32 v1, 1\n  v3 = lshr.i32 v1, 25\n  v4 = or.i32 v2, v3\n  ret v4\n}",
		NULL
	};
	/* x redefined between second shift and OR */
	static const char *const bad_redef_x_late[] = {
		"func $f global (i32 v1) -> i32 {\nb0:\n  v2 = shl.i32 v1, 7\n  v3 = lshr.i32 v1, 25\n  v1 = add.i32 v1, 1\n  v4 = or.i32 v2, v3\n  ret v4\n}",
		NULL
	};
	/* use_count == 2 on shift result */
	static const char *const bad_two_uses[] = {
		"func $f global (i32 v1) -> i32 {\nb0:\n  v2 = shl.i32 v1, 7\n  v3 = lshr.i32 v1, 25\n  v4 = or.i32 v2, v3\n  v5 = add.i32 v4, v2\n  ret v5\n}",
		NULL
	};
	/* ASHR instead of LSHR */
	static const char *const bad_ashr[] = {
		"func $f global (i32 v1) -> i32 {\nb0:\n  v2 = shl.i32 v1, 7\n  v3 = ashr.i32 v1, 25\n  v4 = or.i32 v2, v3\n  ret v4\n}",
		NULL
	};
	/* variable form with XOR */
	static const char *const bad_var_xor[] = {
		"func $f global (i32 v1, i32 v2) -> i32 {\nb0:\n  v3 = and.i32 v2, 31\n  v4 = shl.i32 v1, v3\n  v5 = neg.i32 v2\n  v6 = and.i32 v5, 31\n  v7 = lshr.i32 v1, v6\n  v8 = xor.i32 v4, v7\n  ret v8\n}",
		NULL
	};
	/* variable form with ADD */
	static const char *const bad_var_add[] = {
		"func $f global (i32 v1, i32 v2) -> i32 {\nb0:\n  v3 = and.i32 v2, 31\n  v4 = shl.i32 v1, v3\n  v5 = neg.i32 v2\n  v6 = and.i32 v5, 31\n  v7 = lshr.i32 v1, v6\n  v8 = add.i32 v4, v7\n  ret v8\n}",
		NULL
	};
	/* shifts in different blocks */
	static const char *const bad_cross_block[] = {
		"func $f global (i32 v1) -> i32 {\nb0:\n  v2 = shl.i32 v1, 7\n  br b1\nb1:\n  v3 = lshr.i32 v1, 25\n  v4 = or.i32 v2, v3\n  ret v4\n}",
		NULL
	};
	/* 32 - n form (not handled) */
	static const char *const bad_32_minus_n[] = {
		"func $f global (i32 v1, i32 v2) -> i32 {\nb0:\n  v3 = sub.i32 32, v2\n  v4 = shl.i32 v1, v2\n  v5 = lshr.i32 v1, v3\n  v6 = or.i32 v4, v5\n  ret v6\n}",
		NULL
	};
	/* base count redefined between count expressions */
	static const char *const bad_redef_count[] = {
		"func $f global (i32 v1, i32 v2) -> i32 {\nb0:\n  v3 = and.i32 v2, 31\n  v4 = shl.i32 v1, v3\n  v2 = add.i32 v2, 1\n  v5 = neg.i32 v2\n  v6 = and.i32 v5, 31\n  v7 = lshr.i32 v1, v6\n  v8 = or.i32 v4, v7\n  ret v8\n}",
		NULL
	};
	/* n == 0 constant shift */
	static const char *const bad_zero_n[] = {
		"func $f global (i32 v1) -> i32 {\nb0:\n  v2 = shl.i32 v1, 0\n  v3 = lshr.i32 v1, 32\n  v4 = or.i32 v2, v3\n  ret v4\n}",
		NULL
	};
	/* variable form masked with XOR 31 instead of AND 31 */
	static const char *const bad_var_xor_mask[] = {
		"func $f global (i32 v1, i32 v2) -> i32 {\nb0:\n  v3 = xor.i32 v2, 31\n  v4 = shl.i32 v1, v3\n  v5 = neg.i32 v2\n  v6 = xor.i32 v5, 31\n  v7 = lshr.i32 v1, v6\n  v8 = or.i32 v4, v7\n  ret v8\n}",
		NULL
	};
	static const char *const *const cases[13] = {
		bad_sum, bad_diff_x, bad_redef_x, bad_redef_x_late,
		bad_two_uses, bad_ashr, bad_var_xor, bad_var_add,
		bad_cross_block, bad_32_minus_n, bad_redef_count, bad_zero_n,
		bad_var_xor_mask
	};
	struct rotl_fixture fx;
	struct ir_func *func;
	unsigned idx;
	unsigned changes;

	for (idx = 0;
	     idx < 13U;
	     idx++) {
		fixture_open(&fx, &zc_target_x86_64, cases[idx]);
		func = ir_symbol_at(&fx.module, ir_symbol_find(&fx.module, "f"))->func;
		func->passes = IR_PASS_ROTATE;
		changes = ir_find_rotates(&fx.module, func);
		CHECK_U64(changes, 0);
		CHECK_U64(count_op(func, IR_ROTL), 0);
		fixture_close(&fx);
	}
}

/* Verifies that only x86_64 and arm64 recognize rotates, and only when IR_PASS_ROTATE is set. */
static void
test_target_gating(void)
{
	static const char *const ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = shl.i32 v1, 7",
		"  v3 = lshr.i32 v1, 25",
		"  v4 = or.i32 v2, v3",
		"  ret v4",
		"}",
		NULL
	};
	static const struct zc_target *const without_rotl[] = {
		&zc_target_riscv64, &zc_target_i386, &zc_target_m68k, &zc_target_ppc32, &zc_target_ppc64
	};
	struct rotl_fixture fx;
	struct ir_func *func;
	unsigned target_number;

	/* Without pass bit on x86_64: untouched. */
	fixture_open(&fx, &zc_target_x86_64, ir);
	func = ir_symbol_at(&fx.module, ir_symbol_find(&fx.module, "f"))->func;
	func->passes = 0;
	CHECK_U64(ir_find_rotates(&fx.module, func), 0);
	fixture_close(&fx);

	/* On the targets that have no lowering for rotl, even with IR_PASS_ROTATE: untouched. */
	for (target_number = 0;
	     target_number < sizeof(without_rotl) / sizeof(without_rotl[0]);
	     target_number++) {
		fixture_open(&fx, without_rotl[target_number], ir);
		func = ir_symbol_at(&fx.module, ir_symbol_find(&fx.module, "f"))->func;
		func->passes = IR_PASS_ROTATE;
		CHECK_U64(ir_find_rotates(&fx.module, func), 0);
		CHECK_U64(count_op(func, IR_ROTL), 0);
		fixture_close(&fx);
	}
}

/* Verifies that x<<7|x>>25 lowers to roll $7 on x86_64 and ror #25 on arm64 only when rotate is on. */
static void
test_assembly_lowering(void)
{
	static const char *const ir[] = {
		"func $f global (i32 v1) -> i32 {",
		"b0:",
		"  v2 = shl.i32 v1, 7",
		"  v3 = lshr.i32 v1, 25",
		"  v4 = or.i32 v2, v3",
		"  ret v4",
		"}",
		NULL
	};
	struct rotl_fixture fx;
	struct zc_buf asm_out;
	int status;

	/* x86_64: without rotate pass there is no roll $7; with rotate pass roll $7 is emitted. */
	fixture_open(&fx, &zc_target_x86_64, ir);
	zc_buf_init(&asm_out);
	ir_opt_run(&fx.module, 1);
	status = cg_compile(&fx.module, 1, &asm_out, &fx.diag);
	CHECK_I64(status, 0);
	zc_buf_putc(&asm_out, '\0');
	CHECK(strstr((const char *)asm_out.data, "roll\t$7") == NULL);
	zc_buf_free(&asm_out);
	fixture_close(&fx);

	fixture_open(&fx, &zc_target_x86_64, ir);
	fx.module.passes = IR_PASS_ROTATE;
	ir_opt_run(&fx.module, 1);
	zc_buf_init(&asm_out);
	status = cg_compile(&fx.module, 1, &asm_out, &fx.diag);
	CHECK_I64(status, 0);
	zc_buf_putc(&asm_out, '\0');
	CHECK(strstr((const char *)asm_out.data, "roll\t$7") != NULL);
	zc_buf_free(&asm_out);
	fixture_close(&fx);

	/* arm64: without rotate pass there is no ror #25; with rotate pass ror #25 is emitted. */
	fixture_open(&fx, &zc_target_arm64, ir);
	ir_opt_run(&fx.module, 1);
	zc_buf_init(&asm_out);
	status = cg_compile(&fx.module, 1, &asm_out, &fx.diag);
	CHECK_I64(status, 0);
	zc_buf_putc(&asm_out, '\0');
	CHECK(strstr((const char *)asm_out.data, "ror\t") == NULL);
	zc_buf_free(&asm_out);
	fixture_close(&fx);

	fixture_open(&fx, &zc_target_arm64, ir);
	fx.module.passes = IR_PASS_ROTATE;
	ir_opt_run(&fx.module, 1);
	zc_buf_init(&asm_out);
	status = cg_compile(&fx.module, 1, &asm_out, &fx.diag);
	CHECK_I64(status, 0);
	zc_buf_putc(&asm_out, '\0');
	CHECK(strstr((const char *)asm_out.data, "ror\t") != NULL);
	CHECK(strstr((const char *)asm_out.data, "#25") != NULL);
	zc_buf_free(&asm_out);
	fixture_close(&fx);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	test_constant_rotates();
	test_variable_rotates();
	test_negative_cases();
	test_target_gating();
	test_assembly_lowering();

	status = check_report("test_ir_rotl");
	return status;
}
