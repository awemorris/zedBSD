/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of constant integer division and remainder strength reduction.
 *
 * Builds IR functions with division and remainder by constant divisors, runs
 * ir_divide_function or ir_opt_run, verifies the resulting IR, and executes
 * it in the IR interpreter against C's own / and % operators.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "ir/ir.h"

/* Maximum number of test dividends checked for one divisor. */
#define MAX_DIVIDENDS 512

static uint64_t next_rand(uint64_t *state);
static uint64_t c_reference(enum ir_op op, enum ir_type type, uint64_t x, uint64_t d);
static int func_has_divrem(const struct ir_func *func);
static void check_case(const struct zc_target *target, enum ir_op op, enum ir_type type, uint64_t divisor, const uint64_t *dividends, size_t dividend_count, int in_place, uint32_t passes, int expect_rewritten);
static size_t collect_dividends(enum ir_type type, int is_signed, uint64_t divisor, uint64_t *out, size_t capacity, uint64_t *rng);
static void test_pow2_i8(const struct zc_target *target);
static void test_pow2_width(const struct zc_target *target, enum ir_type type, uint64_t *rng);
static void test_in_place_and_loc(const struct zc_target *target);
static void test_preserved_and_levels(const struct zc_target *target);
static void test_all_targets_pow2(void);

/*
 * Runs all constant-division strength-reduction unit tests.
 */
int
main(void)
{
	const struct zc_target *target;
	uint64_t rng;

	/* Uses x86_64 as the primary test target and a fixed PRNG seed. */
	target = zc_target_find("x86_64");
	CHECK(target != NULL);
	if (target == NULL)
		return check_report("test_ir_divide");

	rng = ((uint64_t)0x51a7f3c9UL << 32) | (uint64_t)0xd2e40b17UL;

	/* Exhaustive 8-bit powers of two, then 16/32/64-bit powers of two. */
	test_pow2_i8(target);
	test_pow2_width(target, IR_I16, &rng);
	test_pow2_width(target, IR_I32, &rng);
	test_pow2_width(target, IR_I64, &rng);

	/* Checks non-SSA in-place destination, source locations, preserved traps and pass levels. */
	test_in_place_and_loc(target);
	test_preserved_and_levels(target);
	test_all_targets_pow2();

	/* Reports the overall test result. */
	return check_report("test_ir_divide");
}

/* Advances a deterministic 64-bit xorshift generator. */
static uint64_t
next_rand(
	uint64_t *state)
{
	uint64_t x;
	uint64_t mult;

	/* Applies xorshift64* mixing. */
	x = *state;
	x ^= x >> 12;
	x ^= x << 25;
	x ^= x >> 27;
	*state = x;
	mult = ((uint64_t)0x2545f491UL << 32) | (uint64_t)0x4f6cdd1dUL;

	/* Succeeded: returns the mixed 64-bit value. */
	return x * mult;
}

/* Computes the reference quotient or remainder using C's own / and % operators. */
static uint64_t
c_reference(
	enum ir_op op,
	enum ir_type type,
	uint64_t x,
	uint64_t d)
{
	int8_t sx8;
	int8_t sd8;
	uint8_t ux8;
	uint8_t ud8;
	int16_t sx16;
	int16_t sd16;
	uint16_t ux16;
	uint16_t ud16;
	int32_t sx32;
	int32_t sd32;
	uint32_t ux32;
	uint32_t ud32;
	int64_t sx64;
	int64_t sd64;

	/* Dispatches by IR integer width and signedness. */
	switch (type) {
	case IR_I8:
		if (op == IR_SDIV || op == IR_SREM) {
			sx8 = (int8_t)(uint8_t)x;
			sd8 = (int8_t)(uint8_t)d;
			if (op == IR_SDIV)
				return (uint64_t)(uint8_t)(int8_t)(sx8 / sd8);

			return (uint64_t)(uint8_t)(int8_t)(sx8 % sd8);
		}

		ux8 = (uint8_t)x;
		ud8 = (uint8_t)d;
		if (op == IR_UDIV)
			return (uint64_t)(uint8_t)(ux8 / ud8);

		return (uint64_t)(uint8_t)(ux8 % ud8);

	case IR_I16:
		if (op == IR_SDIV || op == IR_SREM) {
			sx16 = (int16_t)(uint16_t)x;
			sd16 = (int16_t)(uint16_t)d;
			if (op == IR_SDIV)
				return (uint64_t)(uint16_t)(int16_t)(sx16 / sd16);

			return (uint64_t)(uint16_t)(int16_t)(sx16 % sd16);
		}

		ux16 = (uint16_t)x;
		ud16 = (uint16_t)d;
		if (op == IR_UDIV)
			return (uint64_t)(uint16_t)(ux16 / ud16);

		return (uint64_t)(uint16_t)(ux16 % ud16);

	case IR_I32:
		if (op == IR_SDIV || op == IR_SREM) {
			sx32 = (int32_t)(uint32_t)x;
			sd32 = (int32_t)(uint32_t)d;
			if (op == IR_SDIV)
				return (uint64_t)(uint32_t)(sx32 / sd32);

			return (uint64_t)(uint32_t)(sx32 % sd32);
		}

		ux32 = (uint32_t)x;
		ud32 = (uint32_t)d;
		if (op == IR_UDIV)
			return (uint64_t)(ux32 / ud32);

		return (uint64_t)(ux32 % ud32);

	case IR_I64:
		if (op == IR_SDIV || op == IR_SREM) {
			sx64 = (int64_t)x;
			sd64 = (int64_t)d;
			if (op == IR_SDIV)
				return (uint64_t)(sx64 / sd64);

			return (uint64_t)(sx64 % sd64);
		}

		if (op == IR_UDIV)
			return x / d;

		return x % d;

	default:
		break;
	}

	/* Unreachable for I8..I64. */
	return 0;
}

/* Reports whether any block of func still contains a division or remainder op. */
static int
func_has_divrem(
	const struct ir_func *func)
{
	uint32_t block_count;
	uint32_t block_number;
	uint32_t inst_count;
	uint32_t inst_number;
	const struct ir_block *block;
	const struct ir_inst *inst;

	/* Scans every instruction of every block. */
	block_count = ir_block_count(func);
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		inst_count = ir_inst_count(block);
		for (inst_number = 0;
		     inst_number < inst_count;
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);
			if (inst->op == IR_SDIV ||
			    inst->op == IR_UDIV ||
			    inst->op == IR_SREM ||
			    inst->op == IR_UREM)
				return 1;
		}
	}

	/* Succeeded: no division or remainder instruction remains. */
	return 0;
}

/* Builds a module for (op, type, divisor), runs ir_divide_function, verifies and interprets it. */
static void
check_case(
	const struct zc_target *target,
	enum ir_op op,
	enum ir_type type,
	uint64_t divisor,
	const uint64_t *dividends,
	size_t dividend_count,
	int in_place,
	uint32_t passes,
	int expect_rewritten)
{
	struct zc_diag diag;
	struct ir_module module;
	struct ir_builder builder;
	struct ir_func *callee;
	struct ir_func *entry;
	struct ir_block *block;
	struct ir_block *fail_block;
	struct ir_block *next_block;
	struct ir_inst *div_inst;
	struct ir_call *call;
	struct ir_interp_options options;
	struct ir_interp_result result;
	uint32_t callee_sym;
	uint32_t main_sym;
	ir_vreg param_vreg;
	ir_vreg res_vreg;
	ir_vreg got_vreg;
	ir_vreg cmp_vreg;
	unsigned changed;
	unsigned width;
	int verify_status;
	int run_status;
	int has_divrem;
	size_t index;
	uint64_t expected;

	/* Initializes the module and diagnostic sink. */
	zc_diag_init(&diag, "test_ir_divide", stderr);
	ir_module_init(&module, target, &diag);

	/* Builds f(x): returns x op divisor. */
	callee_sym = ir_symbol_get(&module, "f", IR_SYM_FUNCTION);
	callee = ir_func_new(&module, callee_sym, type, NULL, 0);
	callee->passes = passes;
	(void)ir_param_add(callee, type, NULL);
	param_vreg = ir_param_at(callee, 0)->vreg;
	block = ir_block_new(callee);

	ir_builder_init(&builder, &module, callee);
	ir_builder_set_block(&builder, block);
	builder.loc.file = "div_test.c";
	builder.loc.line = 42;
	builder.loc.column = 7;

	width = ir_type_size(type) * 8U;
	div_inst = ir_emit(&builder, op, type);
	if (in_place != 0)
		res_vreg = param_vreg;
	else
		res_vreg = ir_vreg_new(callee, type);

	div_inst->result = res_vreg;
	div_inst->a[0] = ir_opd_vreg(param_vreg);
	div_inst->a[1] = ir_opd_imm(zc_int_wrap(divisor, width, 0));
	ir_emit_ret(&builder, ir_opd_vreg(res_vreg));

	/* Builds main(): calls f(dividend) for each dividend and checks against C / and %. */
	main_sym = ir_symbol_get(&module, "main", IR_SYM_FUNCTION);
	entry = ir_func_new(&module, main_sym, IR_I32, NULL, 0);
	block = ir_block_new(entry);
	fail_block = ir_block_new(entry);

	ir_builder_init(&builder, &module, entry);
	ir_builder_set_block(&builder, fail_block);
	ir_emit_ret(&builder, ir_opd_imm(1U));

	ir_builder_set_block(&builder, block);
	for (index = 0;
	     index < dividend_count;
	     index++) {
		expected = c_reference(op, type, dividends[index], divisor);
		call = ir_call_new(&module, 1U);
		call->callee = ir_opd_global(callee_sym, 0);
		call->arg_count = 1U;
		call->fixed_count = 1U;
		call->ret_type = type;
		call->args[0].value = ir_opd_imm(zc_int_wrap(dividends[index], width, 0));
		call->args[0].type = type;

		got_vreg = ir_emit_call(&builder, call);
		cmp_vreg = ir_emit_compare(&builder,
					   IR_ICMP,
					   IR_EQ,
					   type,
					   ir_opd_vreg(got_vreg),
					   ir_opd_imm(zc_int_wrap(expected, width, 0)));
		next_block = ir_block_new(entry);
		ir_emit_cbr(&builder, ir_opd_vreg(cmp_vreg), next_block, fail_block);
		ir_builder_set_block(&builder, next_block);
	}

	ir_emit_ret(&builder, ir_opd_imm(0U));

	/* Runs the divide pass and checks whether the instruction was rewritten as expected. */
	changed = ir_divide_function(&module, callee);
	has_divrem = func_has_divrem(callee);
	if (expect_rewritten != 0) {
		CHECK_U64(changed, 1U);
		CHECK_I64(has_divrem, 0);
	} else {
		CHECK_U64(changed, 0U);
		CHECK_I64(has_divrem, 1);
	}

	/* Verifies the transformed module. */
	verify_status = ir_verify(&module, &diag);
	CHECK_I64(verify_status, 0);

	/* Runs the transformed module in the IR interpreter when dividends are supplied. */
	if (dividend_count != 0 && verify_status == 0) {
		ir_interp_options_init(&options);
		run_status = ir_interp_run(&module, &options, &result);
		CHECK_I64(run_status, 0);
		CHECK_I64((int64_t)result.status, (int64_t)IR_INTERP_EXIT);
		CHECK_I64(result.exit_code, 0);
		ir_interp_result_free(&result);
	}

	ir_module_free(&module);
}

/* Collects boundary, multiple-adjacent and random dividends for one divisor. */
static size_t
collect_dividends(
	enum ir_type type,
	int is_signed,
	uint64_t divisor,
	uint64_t *out,
	size_t capacity,
	uint64_t *rng)
{
	unsigned width;
	uint64_t min_val;
	uint64_t max_val;
	uint64_t mult;
	uint64_t max_quot;
	size_t count;
	size_t idx;

	/* Computes width limits. */
	width = ir_type_size(type) * 8U;
	if (is_signed != 0) {
		min_val = zc_int_wrap((uint64_t)1U << (width - 1U), width, 0);
		max_val = zc_int_wrap(min_val - 1U, width, 0);
	} else {
		min_val = 0;
		max_val = zc_int_wrap(~(uint64_t)0, width, 0);
	}

	/* Adds canonical boundary values. */
	count = 0;
	out[count++] = 0;
	out[count++] = 1U;
	out[count++] = zc_int_wrap(~(uint64_t)0, width, 0);
	out[count++] = min_val;
	out[count++] = zc_int_wrap(min_val + 1U, width, 0);
	out[count++] = max_val;
	out[count++] = zc_int_wrap(max_val - 1U, width, 0);

	/* Adds multiples of the divisor and neighbors j*d +/- 1. */
	for (idx = 1; idx <= 2; idx++) {
		mult = zc_int_wrap(divisor * (uint64_t)idx, width, 0);
		out[count++] = mult;
		out[count++] = zc_int_wrap(mult + 1U, width, 0);
		out[count++] = zc_int_wrap(mult - 1U, width, 0);
		if (is_signed != 0) {
			mult = zc_int_wrap((uint64_t)0 - mult, width, 0);
			out[count++] = mult;
			out[count++] = zc_int_wrap(mult + 1U, width, 0);
			out[count++] = zc_int_wrap(mult - 1U, width, 0);
		}
	}

	/* Adds values around the maximum quotient times the divisor. */
	max_quot = c_reference(is_signed != 0 ? IR_SDIV : IR_UDIV, type, max_val, divisor);
	if (max_quot != 0) {
		mult = zc_int_wrap(max_quot * divisor, width, 0);
		out[count++] = mult;
		out[count++] = zc_int_wrap(mult - 1U, width, 0);
		if (max_quot > 1U) {
			mult = zc_int_wrap((max_quot - 1U) * divisor, width, 0);
			out[count++] = mult;
			out[count++] = zc_int_wrap(mult + 1U, width, 0);
			out[count++] = zc_int_wrap(mult - 1U, width, 0);
		}
	}

	/* Adds deterministic pseudo-random dividends. */
	for (idx = 0; idx < 32 && count < capacity; idx++)
		out[count++] = zc_int_wrap(next_rand(rng), width, 0);

	/* Succeeded: reports how many dividends were placed in out. */
	return count;
}

/* Tests all 8-bit powers of two exhaustively across all 256 dividends. */
static void
test_pow2_i8(
	const struct zc_target *target)
{
	uint64_t all_dividends[256];
	unsigned shift;
	uint64_t val;
	uint64_t divisor;

	/* Populates all 256 8-bit dividend bit patterns. */
	for (val = 0; val < 256U; val++)
		all_dividends[val] = val;

	/* Tests unsigned 2^0 .. 2^7 for both UDIV and UREM. */
	for (shift = 0; shift < 8U; shift++) {
		divisor = (uint64_t)1U << shift;
		check_case(target, IR_UDIV, IR_I8, divisor, all_dividends, 256U, 0, IR_PASS_CONST_ARITH, 1);
		check_case(target, IR_UREM, IR_I8, divisor, all_dividends, 256U, 0, IR_PASS_CONST_ARITH, 1);
	}

	/* Tests signed +2^0 .. +2^6 and -2^1 .. -2^7 for both SDIV and SREM. */
	for (shift = 0; shift < 7U; shift++) {
		divisor = (uint64_t)1U << shift;
		check_case(target, IR_SDIV, IR_I8, divisor, all_dividends, 256U, 0, IR_PASS_CONST_ARITH, 1);
		check_case(target, IR_SREM, IR_I8, divisor, all_dividends, 256U, 0, IR_PASS_CONST_ARITH, 1);
	}

	for (shift = 1; shift < 8U; shift++) {
		divisor = zc_int_wrap((uint64_t)0 - ((uint64_t)1U << shift), 8U, 0);
		check_case(target, IR_SDIV, IR_I8, divisor, all_dividends, 256U, 0, IR_PASS_CONST_ARITH, 1);
		check_case(target, IR_SREM, IR_I8, divisor, all_dividends, 256U, 0, IR_PASS_CONST_ARITH, 1);
	}
}

/* Tests all powers of two for a given integer width (I16, I32 or I64). */
static void
test_pow2_width(
	const struct zc_target *target,
	enum ir_type type,
	uint64_t *rng)
{
	uint64_t dividends[MAX_DIVIDENDS];
	unsigned width;
	unsigned shift;
	uint64_t divisor;
	size_t count;

	/* Iterates over every power of two representable at width bits. */
	width = ir_type_size(type) * 8U;
	for (shift = 0; shift < width; shift++) {
		divisor = (uint64_t)1U << shift;
		count = collect_dividends(type, 0, divisor, dividends, MAX_DIVIDENDS, rng);
		check_case(target, IR_UDIV, type, divisor, dividends, count, 0, IR_PASS_CONST_ARITH, 1);
		check_case(target, IR_UREM, type, divisor, dividends, count, 0, IR_PASS_CONST_ARITH, 1);
	}

	/* Positive signed powers of two: +1 .. +2^(width-2). */
	for (shift = 0; shift + 1U < width; shift++) {
		divisor = (uint64_t)1U << shift;
		count = collect_dividends(type, 1, divisor, dividends, MAX_DIVIDENDS, rng);
		check_case(target, IR_SDIV, type, divisor, dividends, count, 0, IR_PASS_CONST_ARITH, 1);
		check_case(target, IR_SREM, type, divisor, dividends, count, 0, IR_PASS_CONST_ARITH, 1);
	}

	/* Negative signed powers of two: -2 .. -2^(width-1). */
	for (shift = 1; shift < width; shift++) {
		divisor = zc_int_wrap((uint64_t)0 - ((uint64_t)1U << shift), width, 0);
		count = collect_dividends(type, 1, divisor, dividends, MAX_DIVIDENDS, rng);
		check_case(target, IR_SDIV, type, divisor, dividends, count, 0, IR_PASS_CONST_ARITH, 1);
		check_case(target, IR_SREM, type, divisor, dividends, count, 0, IR_PASS_CONST_ARITH, 1);
	}
}

/* Verifies non-SSA in-place rewrites (result == a[0]) and source location preservation. */
static void
test_in_place_and_loc(
	const struct zc_target *target)
{
	static const uint64_t sample[] = {
		0U, 1U, 7U, 8U, 9U, 0x7fffffffU, 0x80000000U, 0xffffffffU
	};
	struct zc_diag diag;
	struct ir_module module;
	struct ir_builder builder;
	struct ir_func *func;
	struct ir_block *block;
	struct ir_inst *inst;
	uint32_t sym;
	uint32_t inst_count;
	uint32_t idx;
	ir_vreg param;
	unsigned changed;

	/* Checks x = x op d where result and a[0] are the same vreg. */
	check_case(target, IR_SDIV, IR_I32, 8U, sample, ZC_COUNTOF(sample), 1, IR_PASS_CONST_ARITH, 1);
	check_case(target, IR_SREM, IR_I32, 8U, sample, ZC_COUNTOF(sample), 1, IR_PASS_CONST_ARITH, 1);
	check_case(target, IR_SDIV, IR_I32, zc_int_wrap((uint64_t)0 - 8U, 32U, 0), sample, ZC_COUNTOF(sample), 1, IR_PASS_CONST_ARITH, 1);
	check_case(target, IR_SDIV, IR_I32, 0x80000000U, sample, ZC_COUNTOF(sample), 1, IR_PASS_CONST_ARITH, 1);
	check_case(target, IR_SREM, IR_I32, 0x80000000U, sample, ZC_COUNTOF(sample), 1, IR_PASS_CONST_ARITH, 1);
	check_case(target, IR_UDIV, IR_I32, 8U, sample, ZC_COUNTOF(sample), 1, IR_PASS_CONST_ARITH, 1);
	check_case(target, IR_UREM, IR_I32, 8U, sample, ZC_COUNTOF(sample), 1, IR_PASS_CONST_ARITH, 1);
	check_case(target, IR_SDIV, IR_I32, 1U, sample, ZC_COUNTOF(sample), 1, IR_PASS_CONST_ARITH, 1);
	check_case(target, IR_SREM, IR_I32, 1U, sample, ZC_COUNTOF(sample), 1, IR_PASS_CONST_ARITH, 1);

	/* Verifies that every emitted instruction preserves the original instruction's loc. */
	zc_diag_init(&diag, "test_ir_divide", stderr);
	ir_module_init(&module, target, &diag);
	sym = ir_symbol_get(&module, "loc_check", IR_SYM_FUNCTION);
	func = ir_func_new(&module, sym, IR_I32, NULL, 0);
	func->passes = IR_PASS_CONST_ARITH;
	(void)ir_param_add(func, IR_I32, NULL);
	param = ir_param_at(func, 0)->vreg;
	block = ir_block_new(func);

	ir_builder_init(&builder, &module, func);
	ir_builder_set_block(&builder, block);
	builder.loc.file = "origin.c";
	builder.loc.line = 123;
	builder.loc.column = 9;
	inst = ir_emit(&builder, IR_SDIV, IR_I32);
	inst->result = param;
	inst->a[0] = ir_opd_vreg(param);
	inst->a[1] = ir_opd_imm(zc_int_wrap((uint64_t)0 - 16U, 32U, 0));

	builder.loc.line = 124;
	ir_emit_ret(&builder, ir_opd_vreg(param));

	changed = ir_divide_function(&module, func);
	CHECK_U64(changed, 1U);
	inst_count = ir_inst_count(block);
	CHECK(inst_count > 2U);
	for (idx = 0; idx + 1U < inst_count; idx++) {
		inst = ir_inst_at(block, idx);
		CHECK_STR(inst->loc.file, "origin.c");
		CHECK_U64(inst->loc.line, 123U);
		CHECK_U64(inst->loc.column, 9U);
	}

	ir_module_free(&module);
}

/* Verifies that divisor 0, signed -1, -O1 and -Os behave according to the rules. */
static void
test_preserved_and_levels(
	const struct zc_target *target)
{
	static const enum ir_type types[] = { IR_I8, IR_I16, IR_I32, IR_I64 };
	struct zc_diag diag;
	struct ir_module module;
	struct ir_builder builder;
	struct ir_func *func;
	struct ir_block *block;
	struct ir_inst *inst;
	uint32_t sym;
	ir_vreg param;
	ir_vreg res;
	size_t idx;
	unsigned width;
	uint64_t neg_one;

	/* Divisor 0 and signed -1 must always remain untouched. */
	for (idx = 0; idx < ZC_COUNTOF(types); idx++) {
		width = ir_type_size(types[idx]) * 8U;
		neg_one = zc_int_wrap(~(uint64_t)0, width, 0);
		check_case(target, IR_SDIV, types[idx], 0U, NULL, 0U, 0, IR_PASS_CONST_ARITH, 0);
		check_case(target, IR_UDIV, types[idx], 0U, NULL, 0U, 0, IR_PASS_CONST_ARITH, 0);
		check_case(target, IR_SREM, types[idx], 0U, NULL, 0U, 0, IR_PASS_CONST_ARITH, 0);
		check_case(target, IR_UREM, types[idx], 0U, NULL, 0U, 0, IR_PASS_CONST_ARITH, 0);
		check_case(target, IR_SDIV, types[idx], neg_one, NULL, 0U, 0, IR_PASS_CONST_ARITH, 0);
		check_case(target, IR_SREM, types[idx], neg_one, NULL, 0U, 0, IR_PASS_CONST_ARITH, 0);
	}

	/* Without IR_PASS_CONST_ARITH (-O1), ir_opt_run must leave x / 8 untouched. */
	zc_diag_init(&diag, "test_ir_divide", stderr);
	ir_module_init(&module, target, &diag);
	module.passes = ir_passes_for(1, 0);
	sym = ir_symbol_get(&module, "o1_div", IR_SYM_FUNCTION);
	func = ir_func_new(&module, sym, IR_I32, NULL, 0);
	(void)ir_param_add(func, IR_I32, NULL);
	param = ir_param_at(func, 0)->vreg;
	block = ir_block_new(func);
	ir_builder_init(&builder, &module, func);
	ir_builder_set_block(&builder, block);
	res = ir_emit_binary(&builder, IR_SDIV, IR_I32, ir_opd_vreg(param), ir_opd_imm(8U));
	ir_emit_ret(&builder, ir_opd_vreg(res));
	ir_opt_run(&module, 1);
	CHECK_I64(func_has_divrem(func), 1);
	ir_module_free(&module);

	/* With -Os (IR_PASS_CONST_ARITH | IR_PASS_SIZE_INLINE), powers of two are rewritten. */
	zc_diag_init(&diag, "test_ir_divide", stderr);
	ir_module_init(&module, target, &diag);
	module.passes = ir_passes_for(2, 1);
	sym = ir_symbol_get(&module, "os_div", IR_SYM_FUNCTION);
	func = ir_func_new(&module, sym, IR_I32, NULL, 0);
	(void)ir_param_add(func, IR_I32, NULL);
	param = ir_param_at(func, 0)->vreg;
	block = ir_block_new(func);
	ir_builder_init(&builder, &module, func);
	ir_builder_set_block(&builder, block);
	inst = ir_emit(&builder, IR_SDIV, IR_I32);
	res = ir_vreg_new(func, IR_I32);
	inst->result = res;
	inst->a[0] = ir_opd_vreg(param);
	inst->a[1] = ir_opd_imm(8U);
	ir_emit_ret(&builder, ir_opd_vreg(res));
	ir_opt_run(&module, 2);
	CHECK_I64(func_has_divrem(func), 0);
	CHECK_I64(ir_verify(&module, &diag), 0);
	ir_module_free(&module);
}

/* Verifies power-of-two lowering works on every supported target architecture. */
static void
test_all_targets_pow2(void)
{
	static const char *const names[] = {
		"x86_64", "arm64", "riscv64", "i386", "ppc32", "ppc64", "m68k"
	};
	static const uint64_t sample[] = {
		0U, 1U, 15U, 16U, 0x80000000U, 0xffffffffU
	};
	const struct zc_target *target;
	size_t idx;

	/* Checks both 32-bit and 64-bit targets rewrite powers of two. */
	for (idx = 0; idx < ZC_COUNTOF(names); idx++) {
		target = zc_target_find(names[idx]);
		CHECK(target != NULL);
		if (target == NULL)
			continue;

		check_case(target, IR_SDIV, IR_I32, 16U, sample, ZC_COUNTOF(sample), 0, IR_PASS_CONST_ARITH, 1);
		check_case(target, IR_SREM, IR_I32, 16U, sample, ZC_COUNTOF(sample), 0, IR_PASS_CONST_ARITH, 1);
		check_case(target, IR_UDIV, IR_I32, 16U, sample, ZC_COUNTOF(sample), 0, IR_PASS_CONST_ARITH, 1);
		check_case(target, IR_UREM, IR_I32, 16U, sample, ZC_COUNTOF(sample), 0, IR_PASS_CONST_ARITH, 1);
	}
}
