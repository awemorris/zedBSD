/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of constant integer division, remainder and multiplication
 * strength reduction.
 *
 * Builds IR functions with division and remainder by constant divisors, runs
 * ir_divide_function or ir_opt_run, verifies the resulting IR, and executes
 * it in the IR interpreter against C's own / and % operators.  A product
 * with a power of two is checked by the shift it becomes.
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

/* Number of divisor functions combined into one module batch. */
#define BATCH_SIZE 256

/*
 * One (op, type, divisor) entry queued into a batched interpreter module.
 */
struct div_case {
	enum ir_op op;
	enum ir_type type;
	uint64_t divisor;
	int in_place;
	int expect_rewritten;
};

static uint64_t next_rand(uint64_t *state);
static uint64_t c_reference(enum ir_op op, enum ir_type type, uint64_t x, uint64_t d);
static int func_has_divrem(const struct ir_func *func);
static unsigned count_op_type(const struct ir_func *func, enum ir_op op, enum ir_type type);
static size_t collect_dividends(enum ir_type type, int is_signed, uint64_t divisor, uint64_t *out, size_t capacity, uint64_t *rng, size_t rand_count);
static void run_batch(const struct zc_target *target, const struct div_case *cases, size_t case_count, uint32_t passes, int exhaustive_i8, uint64_t *rng);
static void test_all_i8(const struct zc_target *target, uint64_t *rng);
static void test_all_i16(const struct zc_target *target, uint64_t *rng);
static void test_divisors_i32(const struct zc_target *target, uint64_t *rng);
static void test_divisors_i64(const struct zc_target *target, uint64_t *rng);
static void test_in_place_and_loc(const struct zc_target *target, uint64_t *rng);
static void test_cse_div_rem(const struct zc_target *target);
static void test_mulh_roundtrip_and_verify(const struct zc_target *target);
static void test_mulh64_edges(const struct zc_target *target);
static void test_preserved_and_levels(const struct zc_target *target, uint64_t *rng);
static void test_targets(uint64_t *rng);
static void test_multiply_pow2(const struct zc_target *target);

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

	/* Exhaustive 8-bit, all 16-bit divisors, boundary+random 32-bit and 64-bit divisors. */
	test_all_i8(target, &rng);
	test_all_i16(target, &rng);
	test_divisors_i32(target, &rng);
	test_divisors_i64(target, &rng);

	/* Checks non-SSA in-place destination, source locations, CSE sharing, mulhu/mulhs, traps, levels and targets. */
	test_in_place_and_loc(target, &rng);
	test_cse_div_rem(target);
	test_mulh_roundtrip_and_verify(target);
	test_mulh64_edges(target);
	test_preserved_and_levels(target, &rng);
	test_targets(&rng);
	test_multiply_pow2(target);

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

/* Counts instructions in func matching op and type. */
static unsigned
count_op_type(
	const struct ir_func *func,
	enum ir_op op,
	enum ir_type type)
{
	uint32_t block_count;
	uint32_t block_number;
	uint32_t inst_count;
	uint32_t inst_number;
	const struct ir_block *block;
	const struct ir_inst *inst;
	unsigned count;

	/* Tallies matching instructions across every block. */
	count = 0;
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
			if (inst->op == op && inst->type == type)
				count++;
		}
	}

	/* Succeeded: reports the count of matching instructions. */
	return count;
}

/* Collects boundary, multiple-adjacent and random dividends for one divisor. */
static size_t
collect_dividends(
	enum ir_type type,
	int is_signed,
	uint64_t divisor,
	uint64_t *out,
	size_t capacity,
	uint64_t *rng,
	size_t rand_count)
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
	for (idx = 0; idx < rand_count && count < capacity; idx++)
		out[count++] = zc_int_wrap(next_rand(rng), width, 0);

	/* Succeeded: reports how many dividends were placed in out. */
	return count;
}

/* Builds one module for a batch of cases, rewrites, verifies, and interprets it. */
static void
run_batch(
	const struct zc_target *target,
	const struct div_case *cases,
	size_t case_count,
	uint32_t passes,
	int exhaustive_i8,
	uint64_t *rng)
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
	uint64_t dividends[MAX_DIVIDENDS];
	uint32_t callee_syms[BATCH_SIZE];
	char name[32];
	uint32_t main_sym;
	ir_vreg param_vreg;
	ir_vreg res_vreg;
	ir_vreg got_vreg;
	ir_vreg cmp_vreg;
	unsigned changed;
	unsigned width;
	int is_signed;
	int verify_status;
	int run_status;
	int has_divrem;
	int all_ok;
	size_t ci;
	size_t di;
	size_t div_count;
	uint64_t expected;

	/* Initializes the module for the batch. */
	zc_diag_init(&diag, "test_ir_divide", stderr);
	ir_module_init(&module, target, &diag);

	/* Emits one helper function per case and runs ir_divide_function on it. */
	all_ok = 1;
	for (ci = 0; ci < case_count; ci++) {
		sprintf(name, "f_%lu", (unsigned long)ci);
		callee_syms[ci] = ir_symbol_get(&module, name, IR_SYM_FUNCTION);
		callee = ir_func_new(&module, callee_syms[ci], cases[ci].type, NULL, 0);
		callee->passes = passes;
		(void)ir_param_add(callee, cases[ci].type, NULL);
		param_vreg = ir_param_at(callee, 0)->vreg;
		block = ir_block_new(callee);

		ir_builder_init(&builder, &module, callee);
		ir_builder_set_block(&builder, block);
		builder.loc.file = "div_test.c";
		builder.loc.line = 42;
		builder.loc.column = 7;

		width = ir_type_size(cases[ci].type) * 8U;
		div_inst = ir_emit(&builder, cases[ci].op, cases[ci].type);
		if (cases[ci].in_place != 0)
			res_vreg = param_vreg;
		else
			res_vreg = ir_vreg_new(callee, cases[ci].type);

		div_inst->result = res_vreg;
		div_inst->a[0] = ir_opd_vreg(param_vreg);
		div_inst->a[1] = ir_opd_imm(zc_int_wrap(cases[ci].divisor, width, 0));
		ir_emit_ret(&builder, ir_opd_vreg(res_vreg));

		changed = ir_divide_function(&module, callee);
		has_divrem = func_has_divrem(callee);
		if (cases[ci].expect_rewritten != 0) {
			if (changed != 1U || has_divrem != 0) {
				CHECK_U64(changed, 1U);
				CHECK_I64(has_divrem, 0);
				all_ok = 0;
			}
		} else {
			if (changed != 0U || has_divrem != 1) {
				CHECK_U64(changed, 0U);
				CHECK_I64(has_divrem, 1);
				all_ok = 0;
			}
		}
	}

	CHECK_I64(all_ok, 1);

	/* Builds main() calling every case function across its test dividends. */
	main_sym = ir_symbol_get(&module, "main", IR_SYM_FUNCTION);
	entry = ir_func_new(&module, main_sym, IR_I32, NULL, 0);
	block = ir_block_new(entry);
	fail_block = ir_block_new(entry);

	ir_builder_init(&builder, &module, entry);
	ir_builder_set_block(&builder, fail_block);
	ir_emit_ret(&builder, ir_opd_imm(1U));

	ir_builder_set_block(&builder, block);
	for (ci = 0; ci < case_count; ci++) {
		width = ir_type_size(cases[ci].type) * 8U;
		is_signed = 0;
		if (cases[ci].op == IR_SDIV || cases[ci].op == IR_SREM)
			is_signed = 1;

		/* Skips interpreting cases whose divisor would trap (0 or signed -1). */
		if (zc_int_wrap(cases[ci].divisor, width, 0) == 0)
			continue;

		if (is_signed != 0 && zc_int_wrap(cases[ci].divisor, width, 1) == ~(uint64_t)0)
			continue;

		if (exhaustive_i8 != 0 && cases[ci].type == IR_I8) {
			div_count = 256U;
			for (di = 0; di < 256U; di++)
				dividends[di] = (uint64_t)di;
		} else {
			div_count = collect_dividends(cases[ci].type,
						      is_signed,
						      cases[ci].divisor,
						      dividends,
						      MAX_DIVIDENDS,
						      rng,
						      8U);
		}

		for (di = 0; di < div_count; di++) {
			expected = c_reference(cases[ci].op, cases[ci].type, dividends[di], cases[ci].divisor);
			call = ir_call_new(&module, 1U);
			call->callee = ir_opd_global(callee_syms[ci], 0);
			call->arg_count = 1U;
			call->fixed_count = 1U;
			call->ret_type = cases[ci].type;
			call->args[0].value = ir_opd_imm(zc_int_wrap(dividends[di], width, 0));
			call->args[0].type = cases[ci].type;

			got_vreg = ir_emit_call(&builder, call);
			cmp_vreg = ir_emit_compare(&builder,
						   IR_ICMP,
						   IR_EQ,
						   cases[ci].type,
						   ir_opd_vreg(got_vreg),
						   ir_opd_imm(zc_int_wrap(expected, width, 0)));
			next_block = ir_block_new(entry);
			ir_emit_cbr(&builder, ir_opd_vreg(cmp_vreg), next_block, fail_block);
			ir_builder_set_block(&builder, next_block);
		}
	}

	ir_emit_ret(&builder, ir_opd_imm(0U));

	/* Verifies and interprets the batch module. */
	verify_status = ir_verify(&module, &diag);
	CHECK_I64(verify_status, 0);

	if (verify_status == 0) {
		ir_interp_options_init(&options);
		run_status = ir_interp_run(&module, &options, &result);
		CHECK_I64(run_status, 0);
		CHECK_I64((int64_t)result.status, (int64_t)IR_INTERP_EXIT);
		CHECK_I64(result.exit_code, 0);
		ir_interp_result_free(&result);
	}

	ir_module_free(&module);
}

/* Tests all 8-bit divisors exhaustively across all 256 dividends. */
static void
test_all_i8(
	const struct zc_target *target,
	uint64_t *rng)
{
	struct div_case batch[BATCH_SIZE];
	size_t count;
	unsigned divisor;

	/* Runs all 255 unsigned and 254 signed 8-bit divisors for both div and rem. */
	count = 0;
	for (divisor = 1U; divisor < 256U; divisor++) {
		batch[count].op = IR_UDIV;
		batch[count].type = IR_I8;
		batch[count].divisor = (uint64_t)divisor;
		batch[count].in_place = 0;
		batch[count].expect_rewritten = 1;
		count++;

		batch[count].op = IR_UREM;
		batch[count].type = IR_I8;
		batch[count].divisor = (uint64_t)divisor;
		batch[count].in_place = 0;
		batch[count].expect_rewritten = 1;
		count++;

		if (divisor != 255U) {
			batch[count].op = IR_SDIV;
			batch[count].type = IR_I8;
			batch[count].divisor = (uint64_t)divisor;
			batch[count].in_place = 0;
			batch[count].expect_rewritten = 1;
			count++;

			batch[count].op = IR_SREM;
			batch[count].type = IR_I8;
			batch[count].divisor = (uint64_t)divisor;
			batch[count].in_place = 0;
			batch[count].expect_rewritten = 1;
			count++;
		}

		if (count + 4U > BATCH_SIZE) {
			run_batch(target, batch, count, IR_PASS_CONST_ARITH, 1, rng);
			count = 0;
		}
	}

	if (count != 0)
		run_batch(target, batch, count, IR_PASS_CONST_ARITH, 1, rng);
}

/* Tests all 16-bit divisors (1..65535 unsigned, excluding -1 for signed). */
static void
test_all_i16(
	const struct zc_target *target,
	uint64_t *rng)
{
	struct div_case batch[BATCH_SIZE];
	size_t count;
	unsigned divisor;

	/* Batches every 16-bit divisor across UDIV, UREM, SDIV and SREM. */
	count = 0;
	for (divisor = 1U; divisor < 65536U; divisor++) {
		batch[count].op = IR_UDIV;
		batch[count].type = IR_I16;
		batch[count].divisor = (uint64_t)divisor;
		batch[count].in_place = 0;
		batch[count].expect_rewritten = 1;
		count++;

		batch[count].op = IR_UREM;
		batch[count].type = IR_I16;
		batch[count].divisor = (uint64_t)divisor;
		batch[count].in_place = 0;
		batch[count].expect_rewritten = 1;
		count++;

		if (divisor != 65535U) {
			batch[count].op = IR_SDIV;
			batch[count].type = IR_I16;
			batch[count].divisor = (uint64_t)divisor;
			batch[count].in_place = 0;
			batch[count].expect_rewritten = 1;
			count++;

			batch[count].op = IR_SREM;
			batch[count].type = IR_I16;
			batch[count].divisor = (uint64_t)divisor;
			batch[count].in_place = 0;
			batch[count].expect_rewritten = 1;
			count++;
		}

		if (count + 4U > BATCH_SIZE) {
			run_batch(target, batch, count, IR_PASS_CONST_ARITH, 0, rng);
			count = 0;
		}
	}

	if (count != 0)
		run_batch(target, batch, count, IR_PASS_CONST_ARITH, 0, rng);
}

/* Tests 32-bit boundary, structured and 10,000 random divisors. */
static void
test_divisors_i32(
	const struct zc_target *target,
	uint64_t *rng)
{
	struct div_case batch[BATCH_SIZE];
	size_t count;
	uint64_t divisor;
	uint64_t base;
	unsigned idx;
	unsigned shift;
	int delta;

	count = 0;

	/* Small divisors 1..400 and their negatives. */
	for (idx = 1U; idx <= 400U; idx++) {
		divisor = (uint64_t)idx;
		batch[count].op = IR_UDIV;
		batch[count].type = IR_I32;
		batch[count].divisor = divisor;
		batch[count].in_place = 0;
		batch[count].expect_rewritten = 1;
		count++;

		batch[count].op = IR_UREM;
		batch[count].type = IR_I32;
		batch[count].divisor = divisor;
		batch[count].in_place = 0;
		batch[count].expect_rewritten = 1;
		count++;

		batch[count].op = IR_SDIV;
		batch[count].type = IR_I32;
		batch[count].divisor = divisor;
		batch[count].in_place = 0;
		batch[count].expect_rewritten = 1;
		count++;

		batch[count].op = IR_SREM;
		batch[count].type = IR_I32;
		batch[count].divisor = divisor;
		batch[count].in_place = 0;
		batch[count].expect_rewritten = 1;
		count++;

		if (idx > 1U) {
			divisor = zc_int_wrap((uint64_t)0 - (uint64_t)idx, 32U, 0);
			batch[count].op = IR_SDIV;
			batch[count].type = IR_I32;
			batch[count].divisor = divisor;
			batch[count].in_place = 0;
			batch[count].expect_rewritten = 1;
			count++;

			batch[count].op = IR_SREM;
			batch[count].type = IR_I32;
			batch[count].divisor = divisor;
			batch[count].in_place = 0;
			batch[count].expect_rewritten = 1;
			count++;
		}

		if (count + 6U > BATCH_SIZE) {
			run_batch(target, batch, count, IR_PASS_CONST_ARITH, 0, rng);
			count = 0;
		}
	}

	/* 2^k, 2^k +/- 1..3, 3*2^k, 10*2^k for all k < 32. */
	for (shift = 0; shift < 32U; shift++) {
		base = (uint64_t)1U << shift;
		for (delta = -3; delta <= 3; delta++) {
			divisor = zc_int_wrap(base + (uint64_t)(int64_t)delta, 32U, 0);
			if (divisor == 0)
				continue;

			batch[count].op = IR_UDIV;
			batch[count].type = IR_I32;
			batch[count].divisor = divisor;
			batch[count].in_place = 0;
			batch[count].expect_rewritten = 1;
			count++;

			batch[count].op = IR_UREM;
			batch[count].type = IR_I32;
			batch[count].divisor = divisor;
			batch[count].in_place = 0;
			batch[count].expect_rewritten = 1;
			count++;

			if (divisor != 0xffffffffUL) {
				batch[count].op = IR_SDIV;
				batch[count].type = IR_I32;
				batch[count].divisor = divisor;
				batch[count].in_place = 0;
				batch[count].expect_rewritten = 1;
				count++;

				batch[count].op = IR_SREM;
				batch[count].type = IR_I32;
				batch[count].divisor = divisor;
				batch[count].in_place = 0;
				batch[count].expect_rewritten = 1;
				count++;
			}

			if (count + 4U > BATCH_SIZE) {
				run_batch(target, batch, count, IR_PASS_CONST_ARITH, 0, rng);
				count = 0;
			}
		}

		/* 3 * 2^k and 10 * 2^k (when nonzero in 32 bits). */
		divisor = zc_int_wrap(base * 3U, 32U, 0);
		if (divisor != 0 && divisor != 0xffffffffUL) {
			batch[count].op = IR_UDIV;
			batch[count].type = IR_I32;
			batch[count].divisor = divisor;
			batch[count].in_place = 0;
			batch[count].expect_rewritten = 1;
			count++;

			batch[count].op = IR_SDIV;
			batch[count].type = IR_I32;
			batch[count].divisor = divisor;
			batch[count].in_place = 0;
			batch[count].expect_rewritten = 1;
			count++;
		}

		divisor = zc_int_wrap(base * 10U, 32U, 0);
		if (divisor != 0 && divisor != 0xffffffffUL) {
			batch[count].op = IR_UDIV;
			batch[count].type = IR_I32;
			batch[count].divisor = divisor;
			batch[count].in_place = 0;
			batch[count].expect_rewritten = 1;
			count++;

			batch[count].op = IR_SDIV;
			batch[count].type = IR_I32;
			batch[count].divisor = divisor;
			batch[count].in_place = 0;
			batch[count].expect_rewritten = 1;
			count++;
		}

		if (count + 4U > BATCH_SIZE) {
			run_batch(target, batch, count, IR_PASS_CONST_ARITH, 0, rng);
			count = 0;
		}
	}

	/* 400 divisors near UINT32_MAX and INT32_MAX. */
	for (idx = 0; idx < 400U; idx++) {
		divisor = 0xffffffffUL - (uint64_t)idx;
		batch[count].op = IR_UDIV;
		batch[count].type = IR_I32;
		batch[count].divisor = divisor;
		batch[count].in_place = 0;
		batch[count].expect_rewritten = 1;
		count++;

		batch[count].op = IR_UREM;
		batch[count].type = IR_I32;
		batch[count].divisor = divisor;
		batch[count].in_place = 0;
		batch[count].expect_rewritten = 1;
		count++;

		divisor = 0x7fffffffUL - (uint64_t)idx;
		batch[count].op = IR_SDIV;
		batch[count].type = IR_I32;
		batch[count].divisor = divisor;
		batch[count].in_place = 0;
		batch[count].expect_rewritten = 1;
		count++;

		batch[count].op = IR_SREM;
		batch[count].type = IR_I32;
		batch[count].divisor = divisor;
		batch[count].in_place = 0;
		batch[count].expect_rewritten = 1;
		count++;

		if (count + 4U > BATCH_SIZE) {
			run_batch(target, batch, count, IR_PASS_CONST_ARITH, 0, rng);
			count = 0;
		}
	}

	/* 10,000 deterministic random 32-bit divisors. */
	for (idx = 0; idx < 10000U; idx++) {
		divisor = zc_int_wrap(next_rand(rng), 32U, 0);
		if (divisor == 0)
			divisor = 3U;

		batch[count].op = IR_UDIV;
		batch[count].type = IR_I32;
		batch[count].divisor = divisor;
		batch[count].in_place = 0;
		batch[count].expect_rewritten = 1;
		count++;

		batch[count].op = IR_UREM;
		batch[count].type = IR_I32;
		batch[count].divisor = divisor;
		batch[count].in_place = 0;
		batch[count].expect_rewritten = 1;
		count++;

		if (divisor != 0xffffffffUL) {
			batch[count].op = IR_SDIV;
			batch[count].type = IR_I32;
			batch[count].divisor = divisor;
			batch[count].in_place = 0;
			batch[count].expect_rewritten = 1;
			count++;

			batch[count].op = IR_SREM;
			batch[count].type = IR_I32;
			batch[count].divisor = divisor;
			batch[count].in_place = 0;
			batch[count].expect_rewritten = 1;
			count++;
		}

		if (count + 4U > BATCH_SIZE) {
			run_batch(target, batch, count, IR_PASS_CONST_ARITH, 0, rng);
			count = 0;
		}
	}

	if (count != 0)
		run_batch(target, batch, count, IR_PASS_CONST_ARITH, 0, rng);
}

/* Tests 64-bit boundary, structured and 10,000 random divisors. */
static void
test_divisors_i64(
	const struct zc_target *target,
	uint64_t *rng)
{
	struct div_case batch[BATCH_SIZE];
	size_t count;
	uint64_t divisor;
	uint64_t base;
	uint64_t max_u64;
	uint64_t max_s64;
	unsigned idx;
	unsigned shift;
	int delta;

	count = 0;
	max_u64 = ~(uint64_t)0;
	max_s64 = max_u64 >> 1;

	/* Small divisors 1..400 and their negatives, plus 641 and 274177 (shift == 0 cases). */
	for (idx = 1U; idx <= 400U; idx++) {
		divisor = (uint64_t)idx;
		batch[count].op = IR_UDIV;
		batch[count].type = IR_I64;
		batch[count].divisor = divisor;
		batch[count].in_place = 0;
		batch[count].expect_rewritten = 1;
		count++;

		batch[count].op = IR_UREM;
		batch[count].type = IR_I64;
		batch[count].divisor = divisor;
		batch[count].in_place = 0;
		batch[count].expect_rewritten = 1;
		count++;

		batch[count].op = IR_SDIV;
		batch[count].type = IR_I64;
		batch[count].divisor = divisor;
		batch[count].in_place = 0;
		batch[count].expect_rewritten = 1;
		count++;

		batch[count].op = IR_SREM;
		batch[count].type = IR_I64;
		batch[count].divisor = divisor;
		batch[count].in_place = 0;
		batch[count].expect_rewritten = 1;
		count++;

		if (idx > 1U) {
			divisor = (uint64_t)0 - (uint64_t)idx;
			batch[count].op = IR_SDIV;
			batch[count].type = IR_I64;
			batch[count].divisor = divisor;
			batch[count].in_place = 0;
			batch[count].expect_rewritten = 1;
			count++;

			batch[count].op = IR_SREM;
			batch[count].type = IR_I64;
			batch[count].divisor = divisor;
			batch[count].in_place = 0;
			batch[count].expect_rewritten = 1;
			count++;
		}

		if (count + 6U > BATCH_SIZE) {
			run_batch(target, batch, count, IR_PASS_CONST_ARITH, 0, rng);
			count = 0;
		}
	}

	/* Divisors of 2^64 + 1 (641 and 274177) exercise the s == 0 unsigned path. */
	batch[count].op = IR_UDIV; batch[count].type = IR_I64; batch[count].divisor = 641U; batch[count].in_place = 0; batch[count].expect_rewritten = 1; count++;
	batch[count].op = IR_UREM; batch[count].type = IR_I64; batch[count].divisor = 641U; batch[count].in_place = 0; batch[count].expect_rewritten = 1; count++;
	batch[count].op = IR_UDIV; batch[count].type = IR_I64; batch[count].divisor = 274177UL; batch[count].in_place = 0; batch[count].expect_rewritten = 1; count++;
	batch[count].op = IR_UREM; batch[count].type = IR_I64; batch[count].divisor = 274177UL; batch[count].in_place = 0; batch[count].expect_rewritten = 1; count++;

	if (count + 4U > BATCH_SIZE) {
		run_batch(target, batch, count, IR_PASS_CONST_ARITH, 0, rng);
		count = 0;
	}

	/* 2^k, 2^k +/- 1..3, 3*2^k, 10*2^k for all k < 64. */
	for (shift = 0; shift < 64U; shift++) {
		base = (uint64_t)1U << shift;
		for (delta = -3; delta <= 3; delta++) {
			divisor = base + (uint64_t)(int64_t)delta;
			if (divisor == 0)
				continue;

			batch[count].op = IR_UDIV;
			batch[count].type = IR_I64;
			batch[count].divisor = divisor;
			batch[count].in_place = 0;
			batch[count].expect_rewritten = 1;
			count++;

			batch[count].op = IR_UREM;
			batch[count].type = IR_I64;
			batch[count].divisor = divisor;
			batch[count].in_place = 0;
			batch[count].expect_rewritten = 1;
			count++;

			if (divisor != max_u64) {
				batch[count].op = IR_SDIV;
				batch[count].type = IR_I64;
				batch[count].divisor = divisor;
				batch[count].in_place = 0;
				batch[count].expect_rewritten = 1;
				count++;

				batch[count].op = IR_SREM;
				batch[count].type = IR_I64;
				batch[count].divisor = divisor;
				batch[count].in_place = 0;
				batch[count].expect_rewritten = 1;
				count++;
			}

			if (count + 4U > BATCH_SIZE) {
				run_batch(target, batch, count, IR_PASS_CONST_ARITH, 0, rng);
				count = 0;
			}
		}

		/* 3 * 2^k and 10 * 2^k when nonzero in 64 bits. */
		divisor = base * 3U;
		if (divisor != 0 && divisor != max_u64) {
			batch[count].op = IR_UDIV; batch[count].type = IR_I64; batch[count].divisor = divisor; batch[count].in_place = 0; batch[count].expect_rewritten = 1; count++;
			batch[count].op = IR_SDIV; batch[count].type = IR_I64; batch[count].divisor = divisor; batch[count].in_place = 0; batch[count].expect_rewritten = 1; count++;
		}

		divisor = base * 10U;
		if (divisor != 0 && divisor != max_u64) {
			batch[count].op = IR_UDIV; batch[count].type = IR_I64; batch[count].divisor = divisor; batch[count].in_place = 0; batch[count].expect_rewritten = 1; count++;
			batch[count].op = IR_SDIV; batch[count].type = IR_I64; batch[count].divisor = divisor; batch[count].in_place = 0; batch[count].expect_rewritten = 1; count++;
		}

		if (count + 4U > BATCH_SIZE) {
			run_batch(target, batch, count, IR_PASS_CONST_ARITH, 0, rng);
			count = 0;
		}
	}

	/* 400 divisors near UINT64_MAX and INT64_MAX. */
	for (idx = 0; idx < 400U; idx++) {
		divisor = max_u64 - (uint64_t)idx;
		batch[count].op = IR_UDIV; batch[count].type = IR_I64; batch[count].divisor = divisor; batch[count].in_place = 0; batch[count].expect_rewritten = 1; count++;
		batch[count].op = IR_UREM; batch[count].type = IR_I64; batch[count].divisor = divisor; batch[count].in_place = 0; batch[count].expect_rewritten = 1; count++;

		divisor = max_s64 - (uint64_t)idx;
		batch[count].op = IR_SDIV; batch[count].type = IR_I64; batch[count].divisor = divisor; batch[count].in_place = 0; batch[count].expect_rewritten = 1; count++;
		batch[count].op = IR_SREM; batch[count].type = IR_I64; batch[count].divisor = divisor; batch[count].in_place = 0; batch[count].expect_rewritten = 1; count++;

		if (count + 4U > BATCH_SIZE) {
			run_batch(target, batch, count, IR_PASS_CONST_ARITH, 0, rng);
			count = 0;
		}
	}

	/* 10,000 deterministic random 64-bit divisors. */
	for (idx = 0; idx < 10000U; idx++) {
		divisor = next_rand(rng);
		if (divisor == 0)
			divisor = 3U;

		batch[count].op = IR_UDIV; batch[count].type = IR_I64; batch[count].divisor = divisor; batch[count].in_place = 0; batch[count].expect_rewritten = 1; count++;
		batch[count].op = IR_UREM; batch[count].type = IR_I64; batch[count].divisor = divisor; batch[count].in_place = 0; batch[count].expect_rewritten = 1; count++;

		if (divisor != max_u64) {
			batch[count].op = IR_SDIV; batch[count].type = IR_I64; batch[count].divisor = divisor; batch[count].in_place = 0; batch[count].expect_rewritten = 1; count++;
			batch[count].op = IR_SREM; batch[count].type = IR_I64; batch[count].divisor = divisor; batch[count].in_place = 0; batch[count].expect_rewritten = 1; count++;
		}

		if (count + 4U > BATCH_SIZE) {
			run_batch(target, batch, count, IR_PASS_CONST_ARITH, 0, rng);
			count = 0;
		}
	}

	if (count != 0)
		run_batch(target, batch, count, IR_PASS_CONST_ARITH, 0, rng);
}

/* Verifies non-SSA in-place rewrites (result == a[0]) and source location preservation. */
static void
test_in_place_and_loc(
	const struct zc_target *target,
	uint64_t *rng)
{
	struct div_case cases[20];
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

	/* Checks x = x op d where result and a[0] are the same vreg (powers of two and non-powers). */
	cases[0].op = IR_SDIV; cases[0].type = IR_I32; cases[0].divisor = 8U; cases[0].in_place = 1; cases[0].expect_rewritten = 1;
	cases[1].op = IR_SREM; cases[1].type = IR_I32; cases[1].divisor = 8U; cases[1].in_place = 1; cases[1].expect_rewritten = 1;
	cases[2].op = IR_SDIV; cases[2].type = IR_I32; cases[2].divisor = zc_int_wrap((uint64_t)0 - 8U, 32U, 0); cases[2].in_place = 1; cases[2].expect_rewritten = 1;
	cases[3].op = IR_SDIV; cases[3].type = IR_I32; cases[3].divisor = 0x80000000UL; cases[3].in_place = 1; cases[3].expect_rewritten = 1;
	cases[4].op = IR_SREM; cases[4].type = IR_I32; cases[4].divisor = 0x80000000UL; cases[4].in_place = 1; cases[4].expect_rewritten = 1;
	cases[5].op = IR_UDIV; cases[5].type = IR_I32; cases[5].divisor = 8U; cases[5].in_place = 1; cases[5].expect_rewritten = 1;
	cases[6].op = IR_UREM; cases[6].type = IR_I32; cases[6].divisor = 8U; cases[6].in_place = 1; cases[6].expect_rewritten = 1;
	cases[7].op = IR_SDIV; cases[7].type = IR_I32; cases[7].divisor = 10U; cases[7].in_place = 1; cases[7].expect_rewritten = 1;
	cases[8].op = IR_SREM; cases[8].type = IR_I32; cases[8].divisor = 10U; cases[8].in_place = 1; cases[8].expect_rewritten = 1;
	cases[9].op = IR_SDIV; cases[9].type = IR_I32; cases[9].divisor = zc_int_wrap((uint64_t)0 - 10U, 32U, 0); cases[9].in_place = 1; cases[9].expect_rewritten = 1;
	cases[10].op = IR_UDIV; cases[10].type = IR_I32; cases[10].divisor = 10U; cases[10].in_place = 1; cases[10].expect_rewritten = 1;
	cases[11].op = IR_UREM; cases[11].type = IR_I32; cases[11].divisor = 10U; cases[11].in_place = 1; cases[11].expect_rewritten = 1;
	cases[12].op = IR_UDIV; cases[12].type = IR_I32; cases[12].divisor = 7U; cases[12].in_place = 1; cases[12].expect_rewritten = 1;
	cases[13].op = IR_UREM; cases[13].type = IR_I32; cases[13].divisor = 7U; cases[13].in_place = 1; cases[13].expect_rewritten = 1;
	cases[14].op = IR_SDIV; cases[14].type = IR_I64; cases[14].divisor = 10U; cases[14].in_place = 1; cases[14].expect_rewritten = 1;
	cases[15].op = IR_SREM; cases[15].type = IR_I64; cases[15].divisor = 10U; cases[15].in_place = 1; cases[15].expect_rewritten = 1;
	cases[16].op = IR_SDIV; cases[16].type = IR_I64; cases[16].divisor = (uint64_t)0 - 10U; cases[16].in_place = 1; cases[16].expect_rewritten = 1;
	cases[17].op = IR_UDIV; cases[17].type = IR_I64; cases[17].divisor = 7U; cases[17].in_place = 1; cases[17].expect_rewritten = 1;
	cases[18].op = IR_UREM; cases[18].type = IR_I64; cases[18].divisor = 7U; cases[18].in_place = 1; cases[18].expect_rewritten = 1;
	cases[19].op = IR_UDIV; cases[19].type = IR_I64; cases[19].divisor = 641U; cases[19].in_place = 1; cases[19].expect_rewritten = 1;
	run_batch(target, cases, ZC_COUNTOF(cases), IR_PASS_CONST_ARITH, 0, rng);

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
	inst->a[1] = ir_opd_imm(10U);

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

/* Verifies that x / 10 and x % 10 share one I64 magic multiplication after post-pass CSE. */
static void
test_cse_div_rem(
	const struct zc_target *target)
{
	struct zc_diag diag;
	struct ir_module module;
	struct ir_builder builder;
	struct ir_func *func;
	struct ir_block *block;
	uint32_t sym;
	ir_vreg param;
	ir_vreg quot;
	ir_vreg rem;
	ir_vreg sum;
	unsigned mul64_count;

	/* Builds f(x) = (x / 10) + (x % 10) and optimizes at -O2. */
	zc_diag_init(&diag, "test_ir_divide", stderr);
	ir_module_init(&module, target, &diag);
	module.passes = ir_passes_for(2, 0);
	sym = ir_symbol_get(&module, "divrem10", IR_SYM_FUNCTION);
	func = ir_func_new(&module, sym, IR_I32, NULL, 0);
	(void)ir_param_add(func, IR_I32, NULL);
	param = ir_param_at(func, 0)->vreg;
	block = ir_block_new(func);

	ir_builder_init(&builder, &module, func);
	ir_builder_set_block(&builder, block);
	quot = ir_emit_binary(&builder, IR_SDIV, IR_I32, ir_opd_vreg(param), ir_opd_imm(10U));
	rem = ir_emit_binary(&builder, IR_SREM, IR_I32, ir_opd_vreg(param), ir_opd_imm(10U));
	sum = ir_emit_binary(&builder, IR_ADD, IR_I32, ir_opd_vreg(quot), ir_opd_vreg(rem));
	ir_emit_ret(&builder, ir_opd_vreg(sum));

	ir_opt_run(&module, 2);
	CHECK_I64(func_has_divrem(func), 0);
	mul64_count = count_op_type(func, IR_MUL, IR_I64);
	CHECK_U64(mul64_count, 1U);
	CHECK_I64(ir_verify(&module, &diag), 0);
	ir_module_free(&module);

	/* Builds I64 f(x) = (x / 10) + (x % 10) and checks that only one IR_MULHS remains. */
	zc_diag_init(&diag, "test_ir_divide", stderr);
	ir_module_init(&module, target, &diag);
	module.passes = ir_passes_for(2, 0);
	sym = ir_symbol_get(&module, "divrem10_64", IR_SYM_FUNCTION);
	func = ir_func_new(&module, sym, IR_I64, NULL, 0);
	(void)ir_param_add(func, IR_I64, NULL);
	param = ir_param_at(func, 0)->vreg;
	block = ir_block_new(func);

	ir_builder_init(&builder, &module, func);
	ir_builder_set_block(&builder, block);
	quot = ir_emit_binary(&builder, IR_SDIV, IR_I64, ir_opd_vreg(param), ir_opd_imm(10U));
	rem = ir_emit_binary(&builder, IR_SREM, IR_I64, ir_opd_vreg(param), ir_opd_imm(10U));
	sum = ir_emit_binary(&builder, IR_ADD, IR_I64, ir_opd_vreg(quot), ir_opd_vreg(rem));
	ir_emit_ret(&builder, ir_opd_vreg(sum));

	ir_opt_run(&module, 2);
	CHECK_I64(func_has_divrem(func), 0);
	mul64_count = count_op_type(func, IR_MULHS, IR_I64);
	CHECK_U64(mul64_count, 1U);
	CHECK_I64(ir_verify(&module, &diag), 0);
	ir_module_free(&module);
}

/* Verifies IR text print/parse round-trip and verifier type rules for mulhu/mulhs. */
static void
test_mulh_roundtrip_and_verify(
	const struct zc_target *target)
{
	struct zc_diag diag;
	struct zc_diag quiet_diag;
	struct ir_module module;
	struct ir_module parsed;
	struct ir_builder builder;
	struct ir_func *func;
	struct ir_block *block;
	struct zc_buf text;
	FILE *sink;
	uint32_t sym;
	ir_vreg a;
	ir_vreg b;
	ir_vreg hu;
	ir_vreg hs;
	ir_vreg sum;
	int status;

	/* Builds a module using both mulhu.i64 and mulhs.i64, prints it, and re-parses it. */
	zc_diag_init(&diag, "test_ir_divide", stderr);
	ir_module_init(&module, target, &diag);
	sym = ir_symbol_get(&module, "mulh_rt", IR_SYM_FUNCTION);
	func = ir_func_new(&module, sym, IR_I64, NULL, 0);
	(void)ir_param_add(func, IR_I64, NULL);
	(void)ir_param_add(func, IR_I64, NULL);
	a = ir_param_at(func, 0)->vreg;
	b = ir_param_at(func, 1)->vreg;
	block = ir_block_new(func);

	ir_builder_init(&builder, &module, func);
	ir_builder_set_block(&builder, block);
	hu = ir_emit_binary(&builder, IR_MULHU, IR_I64, ir_opd_vreg(a), ir_opd_vreg(b));
	hs = ir_emit_binary(&builder, IR_MULHS, IR_I64, ir_opd_vreg(a), ir_opd_vreg(b));
	sum = ir_emit_binary(&builder, IR_ADD, IR_I64, ir_opd_vreg(hu), ir_opd_vreg(hs));
	ir_emit_ret(&builder, ir_opd_vreg(sum));

	CHECK_I64(ir_verify(&module, &diag), 0);
	zc_buf_init(&text);
	ir_print(&module, &text);
	CHECK(strstr((const char *)text.data, "mulhu.i64") != NULL);
	CHECK(strstr((const char *)text.data, "mulhs.i64") != NULL);

	ir_module_init(&parsed, target, &diag);
	status = ir_parse((const char *)text.data, text.length, "mulh_rt.ir", &parsed);
	CHECK_I64(status, 0);
	CHECK_I64(ir_verify(&parsed, &diag), 0);
	zc_buf_free(&text);
	ir_module_free(&parsed);
	ir_module_free(&module);

	/* Verifies that mulhu on I32 is rejected by ir_verify. */
	sink = fopen("/dev/null", "w");
	zc_diag_init(&quiet_diag, "test_ir_divide", sink != NULL ? sink : stderr);
	ir_module_init(&module, target, &quiet_diag);
	sym = ir_symbol_get(&module, "bad_mulhu", IR_SYM_FUNCTION);
	func = ir_func_new(&module, sym, IR_I32, NULL, 0);
	(void)ir_param_add(func, IR_I32, NULL);
	a = ir_param_at(func, 0)->vreg;
	block = ir_block_new(func);
	ir_builder_init(&builder, &module, func);
	ir_builder_set_block(&builder, block);
	hu = ir_emit_binary(&builder, IR_MULHU, IR_I32, ir_opd_vreg(a), ir_opd_imm(10U));
	ir_emit_ret(&builder, ir_opd_vreg(hu));
	CHECK_I64(ir_verify(&module, &quiet_diag), -1);
	ir_module_free(&module);
	if (sink != NULL)
		fclose(sink);
}

/* Verifies ir_mulh64, interpreter execution, and constant folding on edge values. */
static void
test_mulh64_edges(
	const struct zc_target *target)
{
	/*
	 * Each entry stores (left, right, expected_mulhu, expected_mulhs) as
	 * 32-bit (high, low) pairs so the table stays portable ANSI C89.
	 */
	static const struct {
		uint32_t a_hi;
		uint32_t a_lo;
		uint32_t b_hi;
		uint32_t b_lo;
		uint32_t u_hi;
		uint32_t u_lo;
		uint32_t s_hi;
		uint32_t s_lo;
	} cases[] = {
		/* Zeros and ones. */
		{ 0x00000000UL, 0x00000000UL, 0x00000000UL, 0x00000000UL, 0x00000000UL, 0x00000000UL, 0x00000000UL, 0x00000000UL },
		{ 0x00000000UL, 0x00000000UL, 0xffffffffUL, 0xffffffffUL, 0x00000000UL, 0x00000000UL, 0x00000000UL, 0x00000000UL },
		{ 0x80000000UL, 0x00000000UL, 0x00000000UL, 0x00000000UL, 0x00000000UL, 0x00000000UL, 0x00000000UL, 0x00000000UL },
		{ 0x00000000UL, 0x00000001UL, 0x00000000UL, 0x00000001UL, 0x00000000UL, 0x00000000UL, 0x00000000UL, 0x00000000UL },
		{ 0x00000000UL, 0x00000001UL, 0x7fffffffUL, 0xffffffffUL, 0x00000000UL, 0x00000000UL, 0x00000000UL, 0x00000000UL },
		{ 0x00000000UL, 0x00000001UL, 0x80000000UL, 0x00000000UL, 0x00000000UL, 0x00000000UL, 0xffffffffUL, 0xffffffffUL },
		{ 0x00000000UL, 0x00000001UL, 0xffffffffUL, 0xffffffffUL, 0x00000000UL, 0x00000000UL, 0xffffffffUL, 0xffffffffUL },
		{ 0xffffffffUL, 0xffffffffUL, 0x00000000UL, 0x00000001UL, 0x00000000UL, 0x00000000UL, 0xffffffffUL, 0xffffffffUL },
		/* Signed and unsigned maxima and minima. */
		{ 0x7fffffffUL, 0xffffffffUL, 0x00000000UL, 0x00000002UL, 0x00000000UL, 0x00000000UL, 0x00000000UL, 0x00000000UL },
		{ 0x7fffffffUL, 0xffffffffUL, 0x7fffffffUL, 0xffffffffUL, 0x3fffffffUL, 0xffffffffUL, 0x3fffffffUL, 0xffffffffUL },
		{ 0x7fffffffUL, 0xffffffffUL, 0x80000000UL, 0x00000000UL, 0x3fffffffUL, 0xffffffffUL, 0xc0000000UL, 0x00000000UL },
		{ 0x80000000UL, 0x00000000UL, 0x7fffffffUL, 0xffffffffUL, 0x3fffffffUL, 0xffffffffUL, 0xc0000000UL, 0x00000000UL },
		{ 0x80000000UL, 0x00000000UL, 0x80000000UL, 0x00000000UL, 0x40000000UL, 0x00000000UL, 0x40000000UL, 0x00000000UL },
		{ 0x80000000UL, 0x00000000UL, 0xffffffffUL, 0xffffffffUL, 0x7fffffffUL, 0xffffffffUL, 0x00000000UL, 0x00000000UL },
		{ 0xffffffffUL, 0xffffffffUL, 0x80000000UL, 0x00000000UL, 0x7fffffffUL, 0xffffffffUL, 0x00000000UL, 0x00000000UL },
		{ 0x80000000UL, 0x00000001UL, 0xffffffffUL, 0xffffffffUL, 0x80000000UL, 0x00000000UL, 0x00000000UL, 0x00000000UL },
		{ 0xffffffffUL, 0xffffffffUL, 0xffffffffUL, 0xffffffffUL, 0xffffffffUL, 0xfffffffeUL, 0x00000000UL, 0x00000000UL },
		{ 0xffffffffUL, 0xfffffffeUL, 0xffffffffUL, 0xfffffffeUL, 0xffffffffUL, 0xfffffffcUL, 0x00000000UL, 0x00000000UL },
		{ 0xffffffffUL, 0xfffffffeUL, 0x00000000UL, 0x00000003UL, 0x00000000UL, 0x00000002UL, 0xffffffffUL, 0xffffffffUL },
		/* 32-bit half carry boundaries and sign combinations. */
		{ 0x00000000UL, 0xffffffffUL, 0x00000000UL, 0xffffffffUL, 0x00000000UL, 0x00000000UL, 0x00000000UL, 0x00000000UL },
		{ 0x00000001UL, 0x00000000UL, 0x00000001UL, 0x00000000UL, 0x00000000UL, 0x00000001UL, 0x00000000UL, 0x00000001UL },
		{ 0x00000001UL, 0xffffffffUL, 0x00000001UL, 0xffffffffUL, 0x00000000UL, 0x00000003UL, 0x00000000UL, 0x00000003UL },
		{ 0x80000000UL, 0x00000000UL, 0x00000000UL, 0x00000002UL, 0x00000000UL, 0x00000001UL, 0xffffffffUL, 0xffffffffUL },
		{ 0x00000000UL, 0x00000002UL, 0x80000000UL, 0x00000000UL, 0x00000000UL, 0x00000001UL, 0xffffffffUL, 0xffffffffUL }
	};
	struct zc_diag diag;
	struct ir_module module;
	struct ir_builder builder;
	struct ir_func *func_u;
	struct ir_func *func_s;
	struct ir_func *entry;
	struct ir_func *fold_u;
	struct ir_func *fold_s;
	struct ir_block *block;
	struct ir_block *fail_block;
	struct ir_block *next_block;
	struct ir_call *call;
	struct ir_interp_options options;
	struct ir_interp_result result;
	uint64_t left;
	uint64_t right;
	uint64_t expect_u;
	uint64_t expect_s;
	uint64_t direct_u;
	uint64_t direct_s;
	ir_vreg va;
	ir_vreg vb;
	ir_vreg vr;
	ir_vreg got_vreg;
	ir_vreg cmp_vreg;
	uint32_t sym_u;
	uint32_t sym_s;
	uint32_t sym_main;
	uint32_t sym_fu;
	uint32_t sym_fs;
	unsigned folded;
	unsigned mulh_left;
	int verify_status;
	int run_status;
	char name_buf[32];
	size_t idx;

	/* Builds one module with runtime mulhu/mulhs functions and a main() checking all edge pairs. */
	zc_diag_init(&diag, "test_ir_divide", stderr);
	ir_module_init(&module, target, &diag);

	sym_u = ir_symbol_get(&module, "mulhu_rt", IR_SYM_FUNCTION);
	func_u = ir_func_new(&module, sym_u, IR_I64, NULL, 0);
	(void)ir_param_add(func_u, IR_I64, NULL);
	(void)ir_param_add(func_u, IR_I64, NULL);
	va = ir_param_at(func_u, 0)->vreg;
	vb = ir_param_at(func_u, 1)->vreg;
	block = ir_block_new(func_u);
	ir_builder_init(&builder, &module, func_u);
	ir_builder_set_block(&builder, block);
	vr = ir_emit_binary(&builder, IR_MULHU, IR_I64, ir_opd_vreg(va), ir_opd_vreg(vb));
	ir_emit_ret(&builder, ir_opd_vreg(vr));

	sym_s = ir_symbol_get(&module, "mulhs_rt", IR_SYM_FUNCTION);
	func_s = ir_func_new(&module, sym_s, IR_I64, NULL, 0);
	(void)ir_param_add(func_s, IR_I64, NULL);
	(void)ir_param_add(func_s, IR_I64, NULL);
	va = ir_param_at(func_s, 0)->vreg;
	vb = ir_param_at(func_s, 1)->vreg;
	block = ir_block_new(func_s);
	ir_builder_init(&builder, &module, func_s);
	ir_builder_set_block(&builder, block);
	vr = ir_emit_binary(&builder, IR_MULHS, IR_I64, ir_opd_vreg(va), ir_opd_vreg(vb));
	ir_emit_ret(&builder, ir_opd_vreg(vr));

	sym_main = ir_symbol_get(&module, "main", IR_SYM_FUNCTION);
	entry = ir_func_new(&module, sym_main, IR_I32, NULL, 0);
	block = ir_block_new(entry);
	fail_block = ir_block_new(entry);
	ir_builder_init(&builder, &module, entry);
	ir_builder_set_block(&builder, fail_block);
	ir_emit_ret(&builder, ir_opd_imm(1U));
	ir_builder_set_block(&builder, block);

	/* Checks direct helper, emits interpreter calls, and folds constant-operand functions. */
	for (idx = 0; idx < ZC_COUNTOF(cases); idx++) {
		left = ((uint64_t)cases[idx].a_hi << 32) | (uint64_t)cases[idx].a_lo;
		right = ((uint64_t)cases[idx].b_hi << 32) | (uint64_t)cases[idx].b_lo;
		expect_u = ((uint64_t)cases[idx].u_hi << 32) | (uint64_t)cases[idx].u_lo;
		expect_s = ((uint64_t)cases[idx].s_hi << 32) | (uint64_t)cases[idx].s_lo;

		direct_u = ir_mulh64(left, right, 0);
		direct_s = ir_mulh64(left, right, 1);
		CHECK_U64(direct_u, expect_u);
		CHECK_U64(direct_s, expect_s);

		/* Builds constant-operand functions and verifies ir_opt_fold eliminates mulhu/mulhs. */
		sprintf(name_buf, "mulhu_fold_%u", (unsigned)idx);
		sym_fu = ir_symbol_get(&module, name_buf, IR_SYM_FUNCTION);
		fold_u = ir_func_new(&module, sym_fu, IR_I64, NULL, 0);
		next_block = ir_block_new(fold_u);
		ir_builder_init(&builder, &module, fold_u);
		ir_builder_set_block(&builder, next_block);
		vr = ir_emit_binary(&builder, IR_MULHU, IR_I64, ir_opd_imm(left), ir_opd_imm(right));
		ir_emit_ret(&builder, ir_opd_vreg(vr));
		folded = ir_opt_fold(&module, fold_u);
		CHECK(folded > 0);
		mulh_left = count_op_type(fold_u, IR_MULHU, IR_I64);
		CHECK_U64(mulh_left, 0U);

		sprintf(name_buf, "mulhs_fold_%u", (unsigned)idx);
		sym_fs = ir_symbol_get(&module, name_buf, IR_SYM_FUNCTION);
		fold_s = ir_func_new(&module, sym_fs, IR_I64, NULL, 0);
		next_block = ir_block_new(fold_s);
		ir_builder_init(&builder, &module, fold_s);
		ir_builder_set_block(&builder, next_block);
		vr = ir_emit_binary(&builder, IR_MULHS, IR_I64, ir_opd_imm(left), ir_opd_imm(right));
		ir_emit_ret(&builder, ir_opd_vreg(vr));
		folded = ir_opt_fold(&module, fold_s);
		CHECK(folded > 0);
		mulh_left = count_op_type(fold_s, IR_MULHS, IR_I64);
		CHECK_U64(mulh_left, 0U);

		/* Appends calls to runtime and folded functions in main() and compares against expected results. */
		ir_builder_init(&builder, &module, entry);
		ir_builder_set_block(&builder, block);

		call = ir_call_new(&module, 2U);
		call->callee = ir_opd_global(sym_u, 0);
		call->arg_count = 2U;
		call->fixed_count = 2U;
		call->ret_type = IR_I64;
		call->args[0].value = ir_opd_imm(left);
		call->args[0].type = IR_I64;
		call->args[1].value = ir_opd_imm(right);
		call->args[1].type = IR_I64;
		got_vreg = ir_emit_call(&builder, call);
		cmp_vreg = ir_emit_compare(&builder, IR_ICMP, IR_EQ, IR_I64, ir_opd_vreg(got_vreg), ir_opd_imm(expect_u));
		next_block = ir_block_new(entry);
		ir_emit_cbr(&builder, ir_opd_vreg(cmp_vreg), next_block, fail_block);
		block = next_block;
		ir_builder_set_block(&builder, block);

		call = ir_call_new(&module, 2U);
		call->callee = ir_opd_global(sym_s, 0);
		call->arg_count = 2U;
		call->fixed_count = 2U;
		call->ret_type = IR_I64;
		call->args[0].value = ir_opd_imm(left);
		call->args[0].type = IR_I64;
		call->args[1].value = ir_opd_imm(right);
		call->args[1].type = IR_I64;
		got_vreg = ir_emit_call(&builder, call);
		cmp_vreg = ir_emit_compare(&builder, IR_ICMP, IR_EQ, IR_I64, ir_opd_vreg(got_vreg), ir_opd_imm(expect_s));
		next_block = ir_block_new(entry);
		ir_emit_cbr(&builder, ir_opd_vreg(cmp_vreg), next_block, fail_block);
		block = next_block;
		ir_builder_set_block(&builder, block);

		call = ir_call_new(&module, 0U);
		call->callee = ir_opd_global(sym_fu, 0);
		call->arg_count = 0U;
		call->fixed_count = 0U;
		call->ret_type = IR_I64;
		got_vreg = ir_emit_call(&builder, call);
		cmp_vreg = ir_emit_compare(&builder, IR_ICMP, IR_EQ, IR_I64, ir_opd_vreg(got_vreg), ir_opd_imm(expect_u));
		next_block = ir_block_new(entry);
		ir_emit_cbr(&builder, ir_opd_vreg(cmp_vreg), next_block, fail_block);
		block = next_block;
		ir_builder_set_block(&builder, block);

		call = ir_call_new(&module, 0U);
		call->callee = ir_opd_global(sym_fs, 0);
		call->arg_count = 0U;
		call->fixed_count = 0U;
		call->ret_type = IR_I64;
		got_vreg = ir_emit_call(&builder, call);
		cmp_vreg = ir_emit_compare(&builder, IR_ICMP, IR_EQ, IR_I64, ir_opd_vreg(got_vreg), ir_opd_imm(expect_s));
		next_block = ir_block_new(entry);
		ir_emit_cbr(&builder, ir_opd_vreg(cmp_vreg), next_block, fail_block);
		block = next_block;
		ir_builder_set_block(&builder, block);
	}

	ir_emit_ret(&builder, ir_opd_imm(0U));

	/* Verifies and executes main() in the IR interpreter. */
	verify_status = ir_verify(&module, &diag);
	CHECK_I64(verify_status, 0);
	if (verify_status == 0) {
		ir_interp_options_init(&options);
		run_status = ir_interp_run(&module, &options, &result);
		CHECK_I64(run_status, 0);
		CHECK_I64((int64_t)result.status, (int64_t)IR_INTERP_EXIT);
		CHECK_I64(result.exit_code, 0);
		ir_interp_result_free(&result);
	}

	ir_module_free(&module);
}

/* Verifies that divisor 0, signed -1, -O1 and -Os behave according to the rules. */
static void
test_preserved_and_levels(
	const struct zc_target *target,
	uint64_t *rng)
{
	static const enum ir_type types[] = { IR_I8, IR_I16, IR_I32, IR_I64 };
	struct div_case cases[24];
	struct zc_diag diag;
	struct ir_module module;
	struct ir_builder builder;
	struct ir_func *func;
	struct ir_block *block;
	uint32_t sym;
	ir_vreg param;
	ir_vreg res;
	size_t idx;
	size_t count;
	unsigned width;
	uint64_t neg_one;

	/* Divisor 0 and signed -1 must always remain untouched. */
	count = 0;
	for (idx = 0; idx < ZC_COUNTOF(types); idx++) {
		width = ir_type_size(types[idx]) * 8U;
		neg_one = zc_int_wrap(~(uint64_t)0, width, 0);
		cases[count].op = IR_SDIV; cases[count].type = types[idx]; cases[count].divisor = 0U; cases[count].in_place = 0; cases[count].expect_rewritten = 0; count++;
		cases[count].op = IR_UDIV; cases[count].type = types[idx]; cases[count].divisor = 0U; cases[count].in_place = 0; cases[count].expect_rewritten = 0; count++;
		cases[count].op = IR_SREM; cases[count].type = types[idx]; cases[count].divisor = 0U; cases[count].in_place = 0; cases[count].expect_rewritten = 0; count++;
		cases[count].op = IR_UREM; cases[count].type = types[idx]; cases[count].divisor = 0U; cases[count].in_place = 0; cases[count].expect_rewritten = 0; count++;
		cases[count].op = IR_SDIV; cases[count].type = types[idx]; cases[count].divisor = neg_one; cases[count].in_place = 0; cases[count].expect_rewritten = 0; count++;
		cases[count].op = IR_SREM; cases[count].type = types[idx]; cases[count].divisor = neg_one; cases[count].in_place = 0; cases[count].expect_rewritten = 0; count++;
	}

	run_batch(target, cases, count, IR_PASS_CONST_ARITH, 0, rng);

	/* Without IR_PASS_CONST_ARITH (-O1), ir_opt_run must leave x / 8 and x / 10 untouched. */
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
	res = ir_emit_binary(&builder, IR_SDIV, IR_I32, ir_opd_vreg(res), ir_opd_imm(10U));
	ir_emit_ret(&builder, ir_opd_vreg(res));
	ir_opt_run(&module, 1);
	CHECK_U64(count_op_type(func, IR_SDIV, IR_I32), 2U);
	ir_module_free(&module);

	/* With -Os (IR_PASS_CONST_ARITH | IR_PASS_SIZE_INLINE), powers of two are rewritten and / 10 stays. */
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
	res = ir_emit_binary(&builder, IR_SDIV, IR_I32, ir_opd_vreg(param), ir_opd_imm(8U));
	res = ir_emit_binary(&builder, IR_SDIV, IR_I32, ir_opd_vreg(res), ir_opd_imm(10U));
	ir_emit_ret(&builder, ir_opd_vreg(res));
	ir_opt_run(&module, 2);
	CHECK_U64(count_op_type(func, IR_SDIV, IR_I32), 1U);
	CHECK_I64(ir_verify(&module, &diag), 0);
	ir_module_free(&module);

	/* Verifies that signed division by -2^(N-1) uses the dedicated IR_ICMP path. */
	zc_diag_init(&diag, "test_ir_divide", stderr);
	ir_module_init(&module, target, &diag);
	module.passes = ir_passes_for(2, 0);
	sym = ir_symbol_get(&module, "smin_div", IR_SYM_FUNCTION);
	func = ir_func_new(&module, sym, IR_I32, NULL, 0);
	(void)ir_param_add(func, IR_I32, NULL);
	param = ir_param_at(func, 0)->vreg;
	block = ir_block_new(func);
	ir_builder_init(&builder, &module, func);
	ir_builder_set_block(&builder, block);
	res = ir_emit_binary(&builder, IR_SDIV, IR_I32, ir_opd_vreg(param), ir_opd_imm(0x80000000UL));
	ir_emit_ret(&builder, ir_opd_vreg(res));
	ir_opt_run(&module, 2);
	CHECK_U64(count_op_type(func, IR_ICMP, IR_I32), 1U);
	CHECK_I64(ir_verify(&module, &diag), 0);
	ir_module_free(&module);
}

/* Verifies target gating: 64-bit targets rewrite narrow non-powers, 32-bit targets do powers of two only. */
static void
test_targets(
	uint64_t *rng)
{
	static const struct {
		const char *name;
		int is_64bit;
		int has_mulh;
	} rows[] = {
		{ "x86_64", 1, 1 },
		{ "arm64", 1, 1 },
		{ "riscv64", 1, 1 },
		{ "ppc64", 1, 0 },
		{ "i386", 0, 0 },
		{ "ppc32", 0, 0 },
		{ "m68k", 0, 0 }
	};
	struct div_case cases[12];
	const struct zc_target *target;
	size_t idx;

	/* Checks power-of-two (always), I32/10 (64-bit targets), and I64/10 (has_int128 targets). */
	for (idx = 0; idx < ZC_COUNTOF(rows); idx++) {
		target = zc_target_find(rows[idx].name);
		CHECK(target != NULL);
		if (target == NULL)
			continue;

		cases[0].op = IR_SDIV; cases[0].type = IR_I32; cases[0].divisor = 16U; cases[0].in_place = 0; cases[0].expect_rewritten = 1;
		cases[1].op = IR_SREM; cases[1].type = IR_I32; cases[1].divisor = 16U; cases[1].in_place = 0; cases[1].expect_rewritten = 1;
		cases[2].op = IR_UDIV; cases[2].type = IR_I32; cases[2].divisor = 16U; cases[2].in_place = 0; cases[2].expect_rewritten = 1;
		cases[3].op = IR_UREM; cases[3].type = IR_I32; cases[3].divisor = 16U; cases[3].in_place = 0; cases[3].expect_rewritten = 1;
		cases[4].op = IR_SDIV; cases[4].type = IR_I32; cases[4].divisor = 10U; cases[4].in_place = 0; cases[4].expect_rewritten = rows[idx].is_64bit;
		cases[5].op = IR_SREM; cases[5].type = IR_I32; cases[5].divisor = 10U; cases[5].in_place = 0; cases[5].expect_rewritten = rows[idx].is_64bit;
		cases[6].op = IR_UDIV; cases[6].type = IR_I32; cases[6].divisor = 10U; cases[6].in_place = 0; cases[6].expect_rewritten = rows[idx].is_64bit;
		cases[7].op = IR_UREM; cases[7].type = IR_I32; cases[7].divisor = 10U; cases[7].in_place = 0; cases[7].expect_rewritten = rows[idx].is_64bit;
		cases[8].op = IR_SDIV; cases[8].type = IR_I64; cases[8].divisor = 10U; cases[8].in_place = 0; cases[8].expect_rewritten = rows[idx].has_mulh;
		cases[9].op = IR_SREM; cases[9].type = IR_I64; cases[9].divisor = 10U; cases[9].in_place = 0; cases[9].expect_rewritten = rows[idx].has_mulh;
		cases[10].op = IR_UDIV; cases[10].type = IR_I64; cases[10].divisor = 10U; cases[10].in_place = 0; cases[10].expect_rewritten = rows[idx].has_mulh;
		cases[11].op = IR_UREM; cases[11].type = IR_I64; cases[11].divisor = 10U; cases[11].in_place = 0; cases[11].expect_rewritten = rows[idx].has_mulh;
		run_batch(target, cases, 12U, IR_PASS_CONST_ARITH, 0, rng);
	}
}

/* Verifies that a product with every power of two becomes one shift by its exponent, and that no other factor is touched. */
static void
test_multiply_pow2(
	const struct zc_target *target)
{
	static const enum ir_type types[] = { IR_I8, IR_I16, IR_I32, IR_I64 };
	struct zc_diag diag;
	struct ir_module module;
	struct ir_builder builder;
	struct ir_func *func;
	struct ir_block *block;
	struct ir_inst *inst;
	uint64_t factor;
	uint64_t exponent;
	uint32_t sym;
	ir_vreg param;
	ir_vreg res;
	size_t idx;
	unsigned width;
	unsigned shift;
	unsigned changed;
	int offset;

	/* Tries 2^shift - 1, 2^shift and 2^shift + 1 for every shift below the width of every type. */
	for (idx = 0; idx < ZC_COUNTOF(types); idx++) {
		width = ir_type_size(types[idx]) * 8U;
		for (shift = 2; shift < width; shift++) {
			for (offset = -1; offset <= 1; offset++) {
				factor = ((uint64_t)1 << shift) + (uint64_t)(int64_t)offset;
				zc_diag_init(&diag, "test_ir_divide", stderr);
				ir_module_init(&module, target, &diag);
				sym = ir_symbol_get(&module, "product", IR_SYM_FUNCTION);
				func = ir_func_new(&module, sym, types[idx], NULL, 0);
				func->passes = IR_PASS_CONST_ARITH;
				(void)ir_param_add(func, types[idx], NULL);
				param = ir_param_at(func, 0)->vreg;
				block = ir_block_new(func);
				ir_builder_init(&builder, &module, func);
				ir_builder_set_block(&builder, block);
				res = ir_emit_binary(&builder, IR_MUL, types[idx], ir_opd_vreg(param), ir_opd_imm(factor));
				ir_emit_ret(&builder, ir_opd_vreg(res));

				changed = ir_divide_function(&module, func);
				inst = ir_inst_at(block, 0);
				CHECK_U64(ir_inst_count(block), 2U);
				CHECK_U64(inst->result, res);
				CHECK_I64(ir_verify(&module, &diag), 0);
				if (offset == 0) {
					exponent = inst->a[1].u.imm;
					CHECK_U64(changed, 1U);
					CHECK_I64((int64_t)inst->op, (int64_t)IR_SHL);
					CHECK_U64(exponent, shift);
				} else {
					CHECK_U64(changed, 0U);
					CHECK_I64((int64_t)inst->op, (int64_t)IR_MUL);
				}

				ir_module_free(&module);
			}
		}
	}

	/* The smallest signed value, sign-extended into the immediate, is a power of two at the width; without the pass the product stays. */
	for (shift = 0; shift < 2U; shift++) {
		zc_diag_init(&diag, "test_ir_divide", stderr);
		ir_module_init(&module, target, &diag);
		module.passes = ir_passes_for((int)shift + 1, 0);
		sym = ir_symbol_get(&module, "smallest", IR_SYM_FUNCTION);
		func = ir_func_new(&module, sym, IR_I32, NULL, 0);
		(void)ir_param_add(func, IR_I32, NULL);
		param = ir_param_at(func, 0)->vreg;
		block = ir_block_new(func);
		ir_builder_init(&builder, &module, func);
		ir_builder_set_block(&builder, block);
		res = ir_emit_binary(&builder, IR_MUL, IR_I32, ir_opd_imm((uint64_t)0 - ((uint64_t)1 << 31)), ir_opd_vreg(param));
		ir_emit_ret(&builder, ir_opd_vreg(res));
		ir_opt_run(&module, (int)shift + 1);
		CHECK_U64(count_op_type(func, IR_SHL, IR_I32), shift);
		CHECK_U64(count_op_type(func, IR_MUL, IR_I32), 1U - shift);
		CHECK_I64(ir_verify(&module, &diag), 0);
		ir_module_free(&module);
	}
}
