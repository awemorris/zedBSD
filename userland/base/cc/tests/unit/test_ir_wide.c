/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the rewrite of 128-bit integers into 64-bit halves.
 *
 * Each program is written with the IR builder (the text form has no 128-bit
 * type), as a main that computes with 128-bit values and compares each
 * result with a constant, and returns 0 when every comparison held or the
 * number of the first one that did not.  Each program is built for x86_64,
 * arm64 and riscv64, must fail the verifier before the rewrite (the type is
 * the front end's alone), must pass it after, and is then run in the
 * interpreter.  The expected values are worked out by hand from
 * two's-complement arithmetic, or come from the library's 128-bit integer
 * functions (tested on their own against hand-worked values) for the grids
 * of operand values, so a wrong expansion and a wrong expectation would not
 * agree by accident.  A check that must fail proves the comparison harness
 * itself is not vacuous.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "ir/ir.h"

/* A 64-bit constant written from its two 32-bit halves (ISO C90 has no 64-bit constants). */
#define BITS64(high, low) ((((uint64_t)(high)) << 32) | (uint64_t)(low))

/* All 64 bits set. */
#define ALL_ONES (~(uint64_t)0)

/* The number of targets every program is built for. */
#define TARGET_COUNT 3

/*
 * One program under construction and test: its module, its diagnostics, and
 * the function being written with the number of the next comparison.
 */
struct harness {
	struct ir_module module;
	struct zc_diag diag;
	FILE *log;
	struct ir_func *func;
	struct ir_builder builder;
	unsigned next_code;
};

/* The builder of one program's main: writes the body of main with the harness. */
typedef void (*build_function)(struct harness *h);

/*
 * The targets every program is built for: the three that have 128-bit
 * integers.
 */
static const struct zc_target *const targets[TARGET_COUNT] = {
	&zc_target_x86_64,
	&zc_target_arm64,
	&zc_target_riscv64
};

/*
 * Operand values of the grids: zero, one, minus one, the edges of each half
 * and of the sign, and patterns that differ in every byte.  Each pair is
 * (high half, low half).
 */
static const uint64_t samples[12][2] = {
	{ 0, 0 },
	{ 0, 1 },
	{ ALL_ONES, ALL_ONES },
	{ 1, 0 },
	{ 0, ALL_ONES },
	{ (uint64_t)1 << 63, 0 },
	{ ((uint64_t)1 << 63) - 1, ALL_ONES },
	{ 0, (uint64_t)1 << 63 },
	{ BITS64(0x01234567UL, 0x89abcdefUL), BITS64(0xfedcba98UL, 0x76543211UL) },
	{ BITS64(0xdeadbeefUL, 0xcafebabeUL), BITS64(0x0f1e2d3cUL, 0x4b5a6978UL) },
	{ BITS64(0x00000000UL, 0xffffffffUL), BITS64(0xffffffffUL, 0x00000000UL) },
	{ 2, 3 }
};

/* The constant counts of the shift grids, below, at and above the half boundary. */
static const unsigned shift_counts[10] = { 0, 1, 5, 31, 32, 63, 64, 65, 100, 127 };

static void show_log(FILE *log);
static void harness_begin(struct harness *h, const struct zc_target *target);
static void harness_end(struct harness *h);
static void run_program(const char *name, build_function build, int expect_failure);
static ir_vreg wide_const(struct harness *h, uint64_t high, uint64_t low);
static ir_vreg wide_binary(struct harness *h, enum ir_op op, ir_vreg left, ir_vreg right);
static ir_vreg wide_unary(struct harness *h, enum ir_op op, ir_vreg value);
static void wide_binary_into(struct harness *h, enum ir_op op, ir_vreg result, struct ir_operand left, struct ir_operand right);
static void expect_wide(struct harness *h, ir_vreg value, uint64_t high, uint64_t low);
static void expect_int(struct harness *h, ir_vreg value, enum ir_type type, uint64_t expected);
static void expect_condition(struct harness *h, ir_vreg value, int expected);
static struct ir_func *begin_function(struct harness *h, const char *name, enum ir_type result, int variadic);
static struct zc_int128 make_wide(uint64_t high, uint64_t low);
static struct zc_int128 reference(enum zc_int_op op, struct zc_int128 left, struct zc_int128 right, int is_signed);
static int reference_compare(enum ir_cond cond, struct zc_int128 left, struct zc_int128 right);

/* Copies what the diagnostic file holds to the test's output, so that a program that does not verify says why. */
static void
show_log(
	FILE *log)
{
	char line[256];

	fflush(log);
	rewind(log);
	while (fgets(line, sizeof(line), log) != NULL)
		printf("  %s", line);
}

/* Starts a program for a target: a module with a main that returns i32 and the builder at its entry. */
static void
harness_begin(
	struct harness *h,
	const struct zc_target *target)
{
	struct ir_block *entry;
	uint32_t symbol;

	/* The diagnostics go to a file the test can read back. */
	memset(h, 0, sizeof(*h));
	h->log = tmpfile();
	zc_diag_init(&h->diag, "test_ir_wide", h->log);
	ir_module_init(&h->module, target, &h->diag);

	/* main takes no arguments and returns an int. */
	symbol = ir_symbol_get(&h->module, "main", IR_SYM_FUNCTION);
	h->func = ir_func_new(&h->module, symbol, IR_I32, NULL, 0);
	entry = ir_block_new(h->func);
	ir_builder_init(&h->builder, &h->module, h->func);
	ir_builder_set_block(&h->builder, entry);
	h->next_code = 0;
}

/* Releases a program. */
static void
harness_end(
	struct harness *h)
{
	ir_module_free(&h->module);
	fclose(h->log);
}

/*
 * Builds one program for each target, checks the rewrite and runs it.
 *
 * A program that is expected to fail ends with a nonzero code; every other
 * one ends with 0.
 */
static void
run_program(
	const char *name,
	build_function build,
	int expect_failure)
{
	struct harness h;
	struct ir_interp_options options;
	struct ir_interp_result result;
	unsigned index;
	int status;

	/* Each target gets its own module. */
	for (index = 0; index < TARGET_COUNT; index++) {
		harness_begin(&h, targets[index]);
		build(&h);

		/* The program ends by returning 0 after its last comparison. */
		ir_emit_ret(&h.builder, ir_opd_imm(0));

		/* Before the rewrite the verifier refuses the 128-bit type. */
		status = ir_verify(&h.module, &h.diag);
		CHECK_I64(status, -1);

		/* The rewrite succeeds and leaves a module that verifies. */
		status = ir_wide_run(&h.module);
		CHECK_I64(status, 0);
		if (status != 0) {
			printf("  %s on %s: the rewrite failed\n", name, targets[index]->name);
			harness_end(&h);
			continue;
		}

		rewind(h.log);
		status = ir_verify(&h.module, &h.diag);
		CHECK_I64(status, 0);
		if (status != 0) {
			show_log(h.log);
			printf("  %s on %s: the rewritten module does not verify\n", name, targets[index]->name);
			harness_end(&h);
			continue;
		}

		/* Runs it. */
		memset(&result, 0, sizeof(result));
		ir_interp_options_init(&options);
		status = ir_interp_run(&h.module, &options, &result);
		CHECK_I64(status, 0);
		if (status == 0) {
			if (expect_failure) {
				CHECK(result.status == IR_INTERP_EXIT && result.exit_code != 0);
			} else {
				CHECK(result.status == IR_INTERP_EXIT);
				CHECK_I64(result.exit_code, 0);
				if (result.status != IR_INTERP_EXIT || result.exit_code != 0)
					printf("  %s on %s: status %d, exit %d, %s\n", name, targets[index]->name, (int)result.status, result.exit_code, result.message);
			}
		}

		ir_interp_result_free(&result);
		harness_end(&h);
	}
}

/* Emits a 128-bit constant and returns its register. */
static ir_vreg
wide_const(
	struct harness *h,
	uint64_t high,
	uint64_t low)
{
	return ir_emit_const(&h->builder, IR_I128, low, high);
}

/* Emits a 128-bit binary operation on two registers into a new register. */
static ir_vreg
wide_binary(
	struct harness *h,
	enum ir_op op,
	ir_vreg left,
	ir_vreg right)
{
	return ir_emit_binary(&h->builder, op, IR_I128, ir_opd_vreg(left), ir_opd_vreg(right));
}

/* Emits a 128-bit unary operation into a new register. */
static ir_vreg
wide_unary(
	struct harness *h,
	enum ir_op op,
	ir_vreg value)
{
	return ir_emit_unary(&h->builder, op, IR_I128, ir_opd_vreg(value));
}

/* Emits a 128-bit binary operation into a given register, which may be an operand (the IR is not SSA). */
static void
wide_binary_into(
	struct harness *h,
	enum ir_op op,
	ir_vreg result,
	struct ir_operand left,
	struct ir_operand right)
{
	struct ir_inst *inst;

	inst = ir_emit(&h->builder, op, IR_I128);
	inst->result = result;
	inst->a[0] = left;
	inst->a[1] = right;
}

/* Compares a 128-bit register with a constant and returns from main with the comparison's number when they differ. */
static void
expect_wide(
	struct harness *h,
	ir_vreg value,
	uint64_t high,
	uint64_t low)
{
	struct ir_block *good;
	struct ir_block *bad;
	ir_vreg expected;
	ir_vreg same;

	/* Compares through the 128-bit equality, which the other tests check on its own. */
	expected = wide_const(h, high, low);
	same = ir_emit_compare(&h->builder, IR_ICMP, IR_EQ, IR_I128, ir_opd_vreg(value), ir_opd_vreg(expected));
	h->next_code++;

	/* A difference leaves main with the number of this comparison. */
	good = ir_block_new(h->func);
	bad = ir_block_new(h->func);
	ir_emit_cbr(&h->builder, ir_opd_vreg(same), good, bad);
	ir_builder_set_block(&h->builder, bad);
	ir_emit_ret(&h->builder, ir_opd_imm(h->next_code));
	ir_builder_set_block(&h->builder, good);
}

/* Compares a register of an integer type with a constant and returns from main with the comparison's number when they differ. */
static void
expect_int(
	struct harness *h,
	ir_vreg value,
	enum ir_type type,
	uint64_t expected)
{
	struct ir_block *good;
	struct ir_block *bad;
	ir_vreg same;

	same = ir_emit_compare(&h->builder, IR_ICMP, IR_EQ, type, ir_opd_vreg(value), ir_opd_imm(expected));
	h->next_code++;

	good = ir_block_new(h->func);
	bad = ir_block_new(h->func);
	ir_emit_cbr(&h->builder, ir_opd_vreg(same), good, bad);
	ir_builder_set_block(&h->builder, bad);
	ir_emit_ret(&h->builder, ir_opd_imm(h->next_code));
	ir_builder_set_block(&h->builder, good);
}

/* Checks that a comparison result (an I32 0 or 1) is the expected truth value. */
static void
expect_condition(
	struct harness *h,
	ir_vreg value,
	int expected)
{
	expect_int(h, value, IR_I32, (uint64_t)(expected != 0));
}

/* Starts a function of the module with no parameters yet and the builder at its entry; the caller restores main's builder. */
static struct ir_func *
begin_function(
	struct harness *h,
	const char *name,
	enum ir_type result,
	int variadic)
{
	struct ir_func *func;
	uint32_t symbol;

	symbol = ir_symbol_get(&h->module, name, IR_SYM_FUNCTION);
	func = ir_func_new(&h->module, symbol, result, NULL, variadic);
	ir_block_new(func);

	return func;
}

/* Builds a 128-bit library value. */
static struct zc_int128
make_wide(
	uint64_t high,
	uint64_t low)
{
	struct zc_int128 value;

	value.high = high;
	value.low = low;

	return value;
}

/* The library's 128-bit result for a grid cell (at the full width; a shift count is below 128 in every cell). */
static struct zc_int128
reference(
	enum zc_int_op op,
	struct zc_int128 left,
	struct zc_int128 right,
	int is_signed)
{
	struct zc_int128 result;

	zc_int128_binary(op, left, right, 128, is_signed, &result);

	return result;
}

/* The library's truth value of a comparison condition. */
static int
reference_compare(
	enum ir_cond cond,
	struct zc_int128 left,
	struct zc_int128 right)
{
	int signed_order;
	int unsigned_order;

	signed_order = zc_int128_compare(left, right, 1);
	unsigned_order = zc_int128_compare(left, right, 0);

	switch (cond) {
	case IR_EQ:
		return unsigned_order == 0;
	case IR_NE:
		return unsigned_order != 0;
	case IR_SLT:
		return signed_order < 0;
	case IR_SLE:
		return signed_order <= 0;
	case IR_SGT:
		return signed_order > 0;
	case IR_SGE:
		return signed_order >= 0;
	case IR_ULT:
		return unsigned_order < 0;
	case IR_ULE:
		return unsigned_order <= 0;
	case IR_UGT:
		return unsigned_order > 0;
	default:
		return unsigned_order >= 0;
	}
}

/* Hand-worked additions, subtractions, negations and complements. */
static void
build_arithmetic(
	struct harness *h)
{
	ir_vreg a;
	ir_vreg b;
	ir_vreg r;

	/* (2^64 - 1) + 1 carries into the high half: 2^64. */
	a = wide_const(h, 0, ALL_ONES);
	b = wide_const(h, 0, 1);
	r = wide_binary(h, IR_ADD, a, b);
	expect_wide(h, r, 1, 0);

	/* (5, 7) + (3, 2^64 - 1): the low sum is 6 with a carry, the high sum 5 + 3 + 1. */
	a = wide_const(h, 5, 7);
	b = wide_const(h, 3, ALL_ONES);
	r = wide_binary(h, IR_ADD, a, b);
	expect_wide(h, r, 9, 6);

	/* 2^128 - 1 plus 1 wraps to 0. */
	a = wide_const(h, ALL_ONES, ALL_ONES);
	b = wide_const(h, 0, 1);
	r = wide_binary(h, IR_ADD, a, b);
	expect_wide(h, r, 0, 0);

	/* 2^64 - 1 borrows from the high half: 0 - 1 low half, so (1, 0) - 1 = (0, 2^64 - 1). */
	a = wide_const(h, 1, 0);
	b = wide_const(h, 0, 1);
	r = wide_binary(h, IR_SUB, a, b);
	expect_wide(h, r, 0, ALL_ONES);

	/* (5, 3) - (2, 7): the low difference is 2^64 - 4 with a borrow, the high one 5 - 2 - 1. */
	a = wide_const(h, 5, 3);
	b = wide_const(h, 2, 7);
	r = wide_binary(h, IR_SUB, a, b);
	expect_wide(h, r, 2, ALL_ONES - 3);

	/* Negations: -1 is all ones, -2^64 is (2^64 - 1, 0), -0 is 0. */
	a = wide_const(h, 0, 1);
	r = wide_unary(h, IR_NEG, a);
	expect_wide(h, r, ALL_ONES, ALL_ONES);
	a = wide_const(h, 1, 0);
	r = wide_unary(h, IR_NEG, a);
	expect_wide(h, r, ALL_ONES, 0);
	a = wide_const(h, 0, 0);
	r = wide_unary(h, IR_NEG, a);
	expect_wide(h, r, 0, 0);

	/* The complement flips every bit of both halves. */
	a = wide_const(h, 0xf0, 0x0f);
	r = wide_unary(h, IR_NOT, a);
	expect_wide(h, r, ~(uint64_t)0xf0, ~(uint64_t)0x0f);

	/* The bit operations work on each half alone. */
	a = wide_const(h, 0xf0f0, 0xff00);
	b = wide_const(h, 0x0ff0, 0x0ff0);
	r = wide_binary(h, IR_AND, a, b);
	expect_wide(h, r, 0x00f0, 0x0f00);
	r = wide_binary(h, IR_OR, a, b);
	expect_wide(h, r, 0xfff0, 0xfff0);
	r = wide_binary(h, IR_XOR, a, b);
	expect_wide(h, r, 0xff00, 0xf0f0);
}

/* Hand-worked multiplications, including the carries between the 32-bit pieces. */
static void
build_multiply(
	struct harness *h)
{
	ir_vreg a;
	ir_vreg b;
	ir_vreg r;

	/* (2^64 - 1)^2 = 2^128 - 2^65 + 1: high 2^64 - 2, low 1. */
	a = wide_const(h, 0, ALL_ONES);
	b = wide_const(h, 0, ALL_ONES);
	r = wide_binary(h, IR_MUL, a, b);
	expect_wide(h, r, ALL_ONES - 1, 1);

	/* (2^32 - 1)^2 = 2^64 - 2^33 + 1: no high half. */
	a = wide_const(h, 0, 0xffffffffUL);
	b = wide_const(h, 0, 0xffffffffUL);
	r = wide_binary(h, IR_MUL, a, b);
	expect_wide(h, r, 0, BITS64(0xfffffffeUL, 0x00000001UL));

	/* (2^32 + 1)^2 = 2^64 + 2^33 + 1: the middle column carries into bit 64. */
	a = wide_const(h, 0, BITS64(1, 1));
	b = wide_const(h, 0, BITS64(1, 1));
	r = wide_binary(h, IR_MUL, a, b);
	expect_wide(h, r, 1, BITS64(2, 1));

	/* (2^64 - 1)(2^32 + 1) = 2^96 + 2^64 - 2^32 - 1: high 2^32, low 2^64 - 2^32 - 1. */
	a = wide_const(h, 0, ALL_ONES);
	b = wide_const(h, 0, BITS64(1, 1));
	r = wide_binary(h, IR_MUL, a, b);
	expect_wide(h, r, BITS64(1, 0), BITS64(0xfffffffeUL, 0xffffffffUL));

	/* The cross products land in the high half: (3, 5)(0, 7) = (21, 35); (1, 2)(3, 4) = (10, 8). */
	a = wide_const(h, 3, 5);
	b = wide_const(h, 0, 7);
	r = wide_binary(h, IR_MUL, a, b);
	expect_wide(h, r, 21, 35);
	a = wide_const(h, 1, 2);
	b = wide_const(h, 3, 4);
	r = wide_binary(h, IR_MUL, a, b);
	expect_wide(h, r, 10, 8);

	/* 2^64 * 2^64 = 2^128 wraps to 0. */
	a = wide_const(h, 1, 0);
	b = wide_const(h, 1, 0);
	r = wide_binary(h, IR_MUL, a, b);
	expect_wide(h, r, 0, 0);
}

/* The grid of the six simple operations over every pair of samples, against the library's 128-bit integers. */
static void
build_grid(
	struct harness *h)
{
	static const enum ir_op ops[6] = { IR_ADD, IR_SUB, IR_MUL, IR_AND, IR_OR, IR_XOR };
	static const enum zc_int_op library_ops[6] = { ZC_INT_ADD, ZC_INT_SUB, ZC_INT_MUL, ZC_INT_AND, ZC_INT_OR, ZC_INT_XOR };
	ir_vreg values[12];
	ir_vreg r;
	struct zc_int128 expected;
	unsigned left;
	unsigned right;
	unsigned op;

	/* Makes the sample registers once. */
	for (left = 0; left < 12; left++)
		values[left] = wide_const(h, samples[left][0], samples[left][1]);

	/* Every pair under every operation. */
	for (left = 0; left < 12; left++) {
		for (right = 0; right < 12; right++) {
			for (op = 0; op < 6; op++) {
				expected = reference(library_ops[op], make_wide(samples[left][0], samples[left][1]), make_wide(samples[right][0], samples[right][1]), 0);
				r = wide_binary(h, ops[op], values[left], values[right]);
				expect_wide(h, r, expected.high, expected.low);
			}
		}
	}

	/* Negation and complement of every sample. */
	for (left = 0; left < 12; left++) {
		expected = reference(ZC_INT_SUB, make_wide(0, 0), make_wide(samples[left][0], samples[left][1]), 0);
		r = wide_unary(h, IR_NEG, values[left]);
		expect_wide(h, r, expected.high, expected.low);

		r = wide_unary(h, IR_NOT, values[left]);
		expect_wide(h, r, ~samples[left][0], ~samples[left][1]);
	}
}

/* The operations whose result register is one of their operands (the IR is not SSA). */
static void
build_alias(
	struct harness *h)
{
	static const enum ir_op ops[3] = { IR_ADD, IR_SUB, IR_MUL };
	static const enum zc_int_op library_ops[3] = { ZC_INT_ADD, ZC_INT_SUB, ZC_INT_MUL };
	ir_vreg b;
	ir_vreg r;
	struct zc_int128 expected;
	struct zc_int128 left_value;
	struct zc_int128 right_value;
	unsigned left;
	unsigned right;
	unsigned op;

	/* r = r op b and r = b op r for every pair. */
	for (left = 0; left < 12; left++) {
		for (right = 0; right < 12; right++) {
			left_value = make_wide(samples[left][0], samples[left][1]);
			right_value = make_wide(samples[right][0], samples[right][1]);
			b = wide_const(h, samples[right][0], samples[right][1]);
			for (op = 0; op < 3; op++) {
				r = ir_emit_copy(&h->builder, IR_I128, ir_opd_imm(0));
				wide_binary_into(h, IR_ADD, r, ir_opd_vreg(wide_const(h, samples[left][0], samples[left][1])), ir_opd_imm(0));
				wide_binary_into(h, ops[op], r, ir_opd_vreg(r), ir_opd_vreg(b));
				expected = reference(library_ops[op], left_value, right_value, 0);
				expect_wide(h, r, expected.high, expected.low);

				wide_binary_into(h, IR_ADD, r, ir_opd_vreg(wide_const(h, samples[left][0], samples[left][1])), ir_opd_imm(0));
				wide_binary_into(h, ops[op], r, ir_opd_vreg(b), ir_opd_vreg(r));
				expected = reference(library_ops[op], right_value, left_value, 0);
				expect_wide(h, r, expected.high, expected.low);
			}
		}
	}

	/* r = r + r doubles. */
	for (left = 0; left < 12; left++) {
		left_value = make_wide(samples[left][0], samples[left][1]);
		r = wide_const(h, samples[left][0], samples[left][1]);
		wide_binary_into(h, IR_ADD, r, ir_opd_vreg(r), ir_opd_vreg(r));
		expected = reference(ZC_INT_ADD, left_value, left_value, 0);
		expect_wide(h, r, expected.high, expected.low);
	}
}

/* Shifts by constant and by variable counts, against the library's 128-bit integers. */
static void
build_shift(
	struct harness *h)
{
	static const enum ir_op ops[3] = { IR_SHL, IR_LSHR, IR_ASHR };
	static const enum zc_int_op library_ops[3] = { ZC_INT_SHL, ZC_INT_SHR, ZC_INT_SHR };
	ir_vreg value;
	ir_vreg count;
	ir_vreg r;
	struct ir_inst *inst;
	struct zc_int128 expected;
	unsigned sample;
	unsigned which;
	unsigned op;

	/* Every sample under every shift and every constant count; ASHR is the signed library shift. */
	for (sample = 0; sample < 12; sample++) {
		value = wide_const(h, samples[sample][0], samples[sample][1]);
		for (which = 0; which < 10; which++) {
			for (op = 0; op < 3; op++) {
				expected = reference(library_ops[op], make_wide(samples[sample][0], samples[sample][1]), make_wide(0, shift_counts[which]), op == 2);

				/* A constant count is an immediate operand. */
				r = ir_emit_binary(&h->builder, ops[op], IR_I128, ir_opd_vreg(value), ir_opd_imm(shift_counts[which]));
				expect_wide(h, r, expected.high, expected.low);

				/* The same count in a register takes the variable path. */
				count = wide_const(h, 0, shift_counts[which]);
				r = wide_binary(h, ops[op], value, count);
				expect_wide(h, r, expected.high, expected.low);

				/* The result register is the operand: r = r shift count. */
				r = wide_const(h, samples[sample][0], samples[sample][1]);
				inst = ir_emit(&h->builder, ops[op], IR_I128);
				inst->result = r;
				inst->a[0] = ir_opd_vreg(r);
				inst->a[1] = ir_opd_imm(shift_counts[which]);
				expect_wide(h, r, expected.high, expected.low);

				r = wide_const(h, samples[sample][0], samples[sample][1]);
				inst = ir_emit(&h->builder, ops[op], IR_I128);
				inst->result = r;
				inst->a[0] = ir_opd_vreg(r);
				inst->a[1] = ir_opd_vreg(count);
				expect_wide(h, r, expected.high, expected.low);
			}
		}
	}

	/* Hand-worked shifts of 1: into bit 127, into bit 64, and the smallest value arithmetically by 127 is -1. */
	value = wide_const(h, 0, 1);
	r = ir_emit_binary(&h->builder, IR_SHL, IR_I128, ir_opd_vreg(value), ir_opd_imm(127));
	expect_wide(h, r, (uint64_t)1 << 63, 0);
	r = ir_emit_binary(&h->builder, IR_SHL, IR_I128, ir_opd_vreg(value), ir_opd_imm(64));
	expect_wide(h, r, 1, 0);
	value = wide_const(h, (uint64_t)1 << 63, 0);
	r = ir_emit_binary(&h->builder, IR_ASHR, IR_I128, ir_opd_vreg(value), ir_opd_imm(127));
	expect_wide(h, r, ALL_ONES, ALL_ONES);
	r = ir_emit_binary(&h->builder, IR_LSHR, IR_I128, ir_opd_vreg(value), ir_opd_imm(127));
	expect_wide(h, r, 0, 1);
}

/* All ten comparison conditions over every pair of samples, against the library's comparison. */
static void
build_compare(
	struct harness *h)
{
	static const enum ir_cond conds[10] = { IR_EQ, IR_NE, IR_SLT, IR_SLE, IR_SGT, IR_SGE, IR_ULT, IR_ULE, IR_UGT, IR_UGE };
	ir_vreg values[12];
	ir_vreg r;
	unsigned left;
	unsigned right;
	unsigned cond;

	for (left = 0; left < 12; left++)
		values[left] = wide_const(h, samples[left][0], samples[left][1]);

	/* Every pair under every condition, with register operands. */
	for (left = 0; left < 12; left++) {
		for (right = 0; right < 12; right++) {
			for (cond = 0; cond < 10; cond++) {
				r = ir_emit_compare(&h->builder, IR_ICMP, conds[cond], IR_I128, ir_opd_vreg(values[left]), ir_opd_vreg(values[right]));
				expect_condition(h, r, reference_compare(conds[cond], make_wide(samples[left][0], samples[left][1]), make_wide(samples[right][0], samples[right][1])));
			}
		}
	}

	/* An immediate operand stands for its 64 bits zero-extended: (0, 2^64 - 1) against 5 is above it, -1 is not below it unsigned-wise. */
	r = ir_emit_compare(&h->builder, IR_ICMP, IR_UGT, IR_I128, ir_opd_vreg(values[4]), ir_opd_imm(5));
	expect_condition(h, r, 1);
	r = ir_emit_compare(&h->builder, IR_ICMP, IR_SLT, IR_I128, ir_opd_vreg(values[2]), ir_opd_imm(5));
	expect_condition(h, r, 1);
	r = ir_emit_compare(&h->builder, IR_ICMP, IR_EQ, IR_I128, ir_opd_vreg(values[1]), ir_opd_imm(1));
	expect_condition(h, r, 1);
	r = ir_emit_compare(&h->builder, IR_ICMP, IR_NE, IR_I128, ir_opd_vreg(values[3]), ir_opd_imm(0));
	expect_condition(h, r, 1);
}

/* Conversions between 128-bit and narrower integers, with register and immediate operands. */
static void
build_convert(
	struct harness *h)
{
	ir_vreg narrow;
	ir_vreg r;
	ir_vreg wide;

	/* Sign extension fills the high half with the sign, from every width. */
	narrow = ir_emit_const(&h->builder, IR_I8, 0x80, 0);
	r = ir_emit_convert(&h->builder, IR_SEXT, IR_I128, IR_I8, ir_opd_vreg(narrow));
	expect_wide(h, r, ALL_ONES, ALL_ONES - 0x7f);
	narrow = ir_emit_const(&h->builder, IR_I16, 0x7fff, 0);
	r = ir_emit_convert(&h->builder, IR_SEXT, IR_I128, IR_I16, ir_opd_vreg(narrow));
	expect_wide(h, r, 0, 0x7fff);
	narrow = ir_emit_const(&h->builder, IR_I32, 0x80000000UL, 0);
	r = ir_emit_convert(&h->builder, IR_SEXT, IR_I128, IR_I32, ir_opd_vreg(narrow));
	expect_wide(h, r, ALL_ONES, BITS64(0xffffffffUL, 0x80000000UL));
	narrow = ir_emit_const(&h->builder, IR_I64, (uint64_t)1 << 63, 0);
	r = ir_emit_convert(&h->builder, IR_SEXT, IR_I128, IR_I64, ir_opd_vreg(narrow));
	expect_wide(h, r, ALL_ONES, (uint64_t)1 << 63);
	narrow = ir_emit_const(&h->builder, IR_I64, 12345, 0);
	r = ir_emit_convert(&h->builder, IR_SEXT, IR_I128, IR_I64, ir_opd_vreg(narrow));
	expect_wide(h, r, 0, 12345);

	/* Zero extension fills the high half with zeros. */
	narrow = ir_emit_const(&h->builder, IR_I8, 0x80, 0);
	r = ir_emit_convert(&h->builder, IR_ZEXT, IR_I128, IR_I8, ir_opd_vreg(narrow));
	expect_wide(h, r, 0, 0x80);
	narrow = ir_emit_const(&h->builder, IR_I32, 0x80000000UL, 0);
	r = ir_emit_convert(&h->builder, IR_ZEXT, IR_I128, IR_I32, ir_opd_vreg(narrow));
	expect_wide(h, r, 0, 0x80000000UL);
	narrow = ir_emit_const(&h->builder, IR_I64, ALL_ONES, 0);
	r = ir_emit_convert(&h->builder, IR_ZEXT, IR_I128, IR_I64, ir_opd_vreg(narrow));
	expect_wide(h, r, 0, ALL_ONES);

	/* An immediate operand is converted the same way. */
	r = ir_emit_convert(&h->builder, IR_SEXT, IR_I128, IR_I32, ir_opd_imm(0xfffffffeUL));
	expect_wide(h, r, ALL_ONES, ALL_ONES - 1);
	r = ir_emit_convert(&h->builder, IR_ZEXT, IR_I128, IR_I32, ir_opd_imm(0xfffffffeUL));
	expect_wide(h, r, 0, 0xfffffffeUL);
	r = ir_emit_convert(&h->builder, IR_SEXT, IR_I128, IR_I64, ir_opd_imm(ALL_ONES));
	expect_wide(h, r, ALL_ONES, ALL_ONES);

	/* A copy of an immediate is zero-extended. */
	r = ir_emit_copy(&h->builder, IR_I128, ir_opd_imm(ALL_ONES));
	expect_wide(h, r, 0, ALL_ONES);

	/* Truncation keeps the low bits of the low half. */
	wide = wide_const(h, BITS64(0x01234567UL, 0x89abcdefUL), BITS64(0xfedcba98UL, 0x76543211UL));
	r = ir_emit_convert(&h->builder, IR_TRUNC, IR_I64, IR_I128, ir_opd_vreg(wide));
	expect_int(h, r, IR_I64, BITS64(0xfedcba98UL, 0x76543211UL));
	r = ir_emit_convert(&h->builder, IR_TRUNC, IR_I32, IR_I128, ir_opd_vreg(wide));
	expect_int(h, r, IR_I32, 0x76543211UL);
	r = ir_emit_convert(&h->builder, IR_TRUNC, IR_I16, IR_I128, ir_opd_vreg(wide));
	expect_int(h, r, IR_I16, 0x3211);
	r = ir_emit_convert(&h->builder, IR_TRUNC, IR_I8, IR_I128, ir_opd_vreg(wide));
	expect_int(h, r, IR_I8, 0x11);
	r = ir_emit_convert(&h->builder, IR_TRUNC, IR_I8, IR_I128, ir_opd_imm(0x1ff));
	expect_int(h, r, IR_I8, 0xff);
	r = ir_emit_convert(&h->builder, IR_TRUNC, IR_I64, IR_I128, ir_opd_imm(ALL_ONES));
	expect_int(h, r, IR_I64, ALL_ONES);
}

/* Loads and stores of 128-bit values, and the layout in memory: low half at offset 0, high half at offset 8. */
static void
build_memory(
	struct harness *h)
{
	struct ir_inst *inst;
	uint32_t slot;
	ir_vreg address;
	ir_vreg value;
	ir_vreg r;
	ir_vreg half;

	slot = ir_slot_new(h->func, 32, 16, NULL);
	address = ir_emit_slotaddr(&h->builder, slot);

	/* A stored 128-bit value loads back whole. */
	value = wide_const(h, BITS64(0x01234567UL, 0x89abcdefUL), BITS64(0xfedcba98UL, 0x76543211UL));
	ir_emit_store(&h->builder, IR_I128, ir_opd_vreg(address), 0, ir_opd_vreg(value), 16, 0);
	r = ir_emit_load(&h->builder, IR_I128, ir_opd_vreg(address), 0, 16, 0);
	expect_wide(h, r, BITS64(0x01234567UL, 0x89abcdefUL), BITS64(0xfedcba98UL, 0x76543211UL));

	/* The low half is at offset 0 and the high half at offset 8, on these little-endian targets. */
	half = ir_emit_load(&h->builder, IR_I64, ir_opd_vreg(address), 0, 8, 0);
	expect_int(h, half, IR_I64, BITS64(0xfedcba98UL, 0x76543211UL));
	half = ir_emit_load(&h->builder, IR_I64, ir_opd_vreg(address), 8, 8, 0);
	expect_int(h, half, IR_I64, BITS64(0x01234567UL, 0x89abcdefUL));

	/* Two 64-bit stores load back as one 128-bit value; the offset moves both accesses. */
	ir_emit_store(&h->builder, IR_I64, ir_opd_vreg(address), 16, ir_opd_imm(0x1111), 8, 0);
	ir_emit_store(&h->builder, IR_I64, ir_opd_vreg(address), 24, ir_opd_imm(0x2222), 8, 0);
	r = ir_emit_load(&h->builder, IR_I128, ir_opd_vreg(address), 16, 8, IR_FLAG_VOLATILE);
	expect_wide(h, r, 0x2222, 0x1111);

	/* An immediate stored as 128 bits is zero-extended. */
	inst = ir_emit(&h->builder, IR_STORE, IR_I128);
	inst->a[0] = ir_opd_vreg(address);
	inst->a[1] = ir_opd_imm(ALL_ONES);
	inst->offset = 0;
	inst->align = 16;
	r = ir_emit_load(&h->builder, IR_I128, ir_opd_vreg(address), 0, 16, 0);
	expect_wide(h, r, 0, ALL_ONES);
}

/* A comparison the program gets wrong on purpose: main must return nonzero. */
static void
build_wrong_expectation(
	struct harness *h)
{
	ir_vreg a;
	ir_vreg b;
	ir_vreg r;

	/* 1 + 1 is 2, and the program insists it is (0, 3); the high half alone also differs in the second check. */
	a = wide_const(h, 0, 1);
	b = wide_const(h, 0, 1);
	r = wide_binary(h, IR_ADD, a, b);
	expect_wide(h, r, 0, 3);
}

/* The same, differing only in the high half. */
static void
build_wrong_high_half(
	struct harness *h)
{
	ir_vreg a;

	a = wide_const(h, 5, 6);
	expect_wide(h, a, 4, 6);
}

/* Division, remainder and floating-point conversions are calls of runtime functions; the test module defines them with 128-bit parameters of its own. */
static void
build_runtime_calls(
	struct harness *h)
{
	struct ir_builder main_builder;
	struct ir_block *main_block;
	struct ir_func *main_func;
	struct ir_func *helper;
	ir_vreg a;
	ir_vreg b;
	ir_vreg r;
	ir_vreg value;
	ir_vreg real;
	ir_vreg lo;
	ir_vreg bit;
	unsigned index;
	static const char *const names[4] = { "__divti3", "__udivti3", "__modti3", "__umodti3" };
	static const enum ir_op ops[4] = { IR_SDIV, IR_UDIV, IR_SREM, IR_UREM };

	/* Remembers main's builder; the helpers are written with their own. */
	main_builder = h->builder;
	main_func = h->func;
	main_block = h->builder.block;

	/* The four helpers compute different things of their two operands, so that the operand order and the choice of function show: a - b, a + b, a - 2b, a ^ b. */
	for (index = 0; index < 4; index++) {
		helper = begin_function(h, names[index], IR_I128, 0);
		ir_param_add(helper, IR_I128, NULL);
		ir_param_add(helper, IR_I128, NULL);
		ir_builder_init(&h->builder, &h->module, helper);
		ir_builder_set_block(&h->builder, ir_block_at(helper, 0));
		a = ir_param_at(helper, 0)->vreg;
		b = ir_param_at(helper, 1)->vreg;
		if (index == 0)
			r = wide_binary(h, IR_SUB, a, b);
		else if (index == 1)
			r = wide_binary(h, IR_ADD, a, b);
		else if (index == 2)
			r = wide_binary(h, IR_SUB, a, wide_binary(h, IR_ADD, b, b));
		else
			r = wide_binary(h, IR_XOR, a, b);

		ir_emit_ret(&h->builder, ir_opd_vreg(r));
	}

	/* Float helpers: the low half converted as a 64-bit integer (and back, sign- or zero-extended). */
	helper = begin_function(h, "__floattidf", IR_F64, 0);
	ir_param_add(helper, IR_I128, NULL);
	ir_builder_init(&h->builder, &h->module, helper);
	ir_builder_set_block(&h->builder, ir_block_at(helper, 0));
	a = ir_param_at(helper, 0)->vreg;
	lo = ir_emit_convert(&h->builder, IR_TRUNC, IR_I64, IR_I128, ir_opd_vreg(a));
	real = ir_emit_convert(&h->builder, IR_SITOFP, IR_F64, IR_I64, ir_opd_vreg(lo));
	ir_emit_ret(&h->builder, ir_opd_vreg(real));

	helper = begin_function(h, "__floatuntidf", IR_F64, 0);
	ir_param_add(helper, IR_I128, NULL);
	ir_builder_init(&h->builder, &h->module, helper);
	ir_builder_set_block(&h->builder, ir_block_at(helper, 0));
	a = ir_param_at(helper, 0)->vreg;
	lo = ir_emit_convert(&h->builder, IR_TRUNC, IR_I64, IR_I128, ir_opd_vreg(a));
	real = ir_emit_convert(&h->builder, IR_UITOFP, IR_F64, IR_I64, ir_opd_vreg(lo));
	ir_emit_ret(&h->builder, ir_opd_vreg(real));

	helper = begin_function(h, "__fixdfti", IR_I128, 0);
	ir_param_add(helper, IR_F64, NULL);
	ir_builder_init(&h->builder, &h->module, helper);
	ir_builder_set_block(&h->builder, ir_block_at(helper, 0));
	real = ir_param_at(helper, 0)->vreg;
	lo = ir_emit_convert(&h->builder, IR_FPTOSI, IR_I64, IR_F64, ir_opd_vreg(real));
	r = ir_emit_convert(&h->builder, IR_SEXT, IR_I128, IR_I64, ir_opd_vreg(lo));
	ir_emit_ret(&h->builder, ir_opd_vreg(r));

	helper = begin_function(h, "__fixunsdfti", IR_I128, 0);
	ir_param_add(helper, IR_F64, NULL);
	ir_builder_init(&h->builder, &h->module, helper);
	ir_builder_set_block(&h->builder, ir_block_at(helper, 0));
	real = ir_param_at(helper, 0)->vreg;
	lo = ir_emit_convert(&h->builder, IR_FPTOUI, IR_I64, IR_F64, ir_opd_vreg(real));
	r = ir_emit_convert(&h->builder, IR_ZEXT, IR_I128, IR_I64, ir_opd_vreg(lo));
	ir_emit_ret(&h->builder, ir_opd_vreg(r));

	/* Back to main. */
	h->builder = main_builder;
	h->func = main_func;
	ir_builder_set_block(&h->builder, main_block);

	/* Each operation reaches its function with the operands in order: a = (0x30, 100), b = (0x10, 7). */
	a = wide_const(h, 0x30, 100);
	b = wide_const(h, 0x10, 7);
	r = wide_binary(h, ops[0], a, b);
	expect_wide(h, r, 0x20, 93);
	r = wide_binary(h, ops[1], a, b);
	expect_wide(h, r, 0x40, 107);
	r = wide_binary(h, ops[2], a, b);
	expect_wide(h, r, 0x10, 86);
	r = wide_binary(h, ops[3], a, b);
	expect_wide(h, r, 0x20, 100 ^ 7);

	/* The result register may also be an operand. */
	r = wide_const(h, 0x30, 100);
	wide_binary_into(h, IR_SDIV, r, ir_opd_vreg(b), ir_opd_vreg(r));
	expect_wide(h, r, ALL_ONES - 0x20, ALL_ONES - 92);

	/* A signed integer to double: -5 (low half 2^64 - 5) is -5.0, 0xC014000000000000. */
	value = wide_const(h, ALL_ONES, ALL_ONES - 4);
	real = ir_emit_convert(&h->builder, IR_SITOFP, IR_F64, IR_I128, ir_opd_vreg(value));
	bit = ir_emit_const(&h->builder, IR_F64, BITS64(0xc0140000UL, 0x00000000UL), 0);
	r = ir_emit_compare(&h->builder, IR_FCMP, IR_FEQ, IR_F64, ir_opd_vreg(real), ir_opd_vreg(bit));
	expect_condition(h, r, 1);

	/* An unsigned one: low half 2^63 is 2^63 = 0x43E0000000000000. */
	value = wide_const(h, 0, (uint64_t)1 << 63);
	real = ir_emit_convert(&h->builder, IR_UITOFP, IR_F64, IR_I128, ir_opd_vreg(value));
	bit = ir_emit_const(&h->builder, IR_F64, BITS64(0x43e00000UL, 0x00000000UL), 0);
	r = ir_emit_compare(&h->builder, IR_FCMP, IR_FEQ, IR_F64, ir_opd_vreg(real), ir_opd_vreg(bit));
	expect_condition(h, r, 1);

	/* A double to a signed 128-bit integer: -2.0 is 0xC000000000000000. */
	bit = ir_emit_const(&h->builder, IR_F64, BITS64(0xc0000000UL, 0x00000000UL), 0);
	r = ir_emit_convert(&h->builder, IR_FPTOSI, IR_I128, IR_F64, ir_opd_vreg(bit));
	expect_wide(h, r, ALL_ONES, ALL_ONES - 1);

	/* And to an unsigned one: 2^63. */
	bit = ir_emit_const(&h->builder, IR_F64, BITS64(0x43e00000UL, 0x00000000UL), 0);
	r = ir_emit_convert(&h->builder, IR_FPTOUI, IR_I128, IR_F64, ir_opd_vreg(bit));
	expect_wide(h, r, 0, (uint64_t)1 << 63);
}

/* Parameters, results and arguments of 128-bit type cross calls as 16-byte aggregates. */
static void
build_calls(
	struct harness *h)
{
	struct ir_builder main_builder;
	struct ir_block *main_block;
	struct ir_func *main_func;
	struct ir_func *callee;
	struct ir_call *call;
	struct ir_inst *inst;
	uint32_t symbol;
	uint32_t va_slot;
	ir_vreg a;
	ir_vreg b;
	ir_vreg c;
	ir_vreg d;
	ir_vreg x;
	ir_vreg r;
	ir_vreg list;
	ir_vreg first;
	ir_vreg second;

	main_builder = h->builder;
	main_func = h->func;
	main_block = h->builder.block;

	/* mix(a, x, b) = a + b - sign-extended x: two 128-bit parameters around a 64-bit one. */
	callee = begin_function(h, "mix", IR_I128, 0);
	ir_param_add(callee, IR_I128, NULL);
	ir_param_add(callee, IR_I64, NULL);
	ir_param_add(callee, IR_I128, NULL);
	ir_builder_init(&h->builder, &h->module, callee);
	ir_builder_set_block(&h->builder, ir_block_at(callee, 0));
	a = ir_param_at(callee, 0)->vreg;
	x = ir_param_at(callee, 1)->vreg;
	b = ir_param_at(callee, 2)->vreg;
	r = wide_binary(h, IR_ADD, a, b);
	c = ir_emit_convert(&h->builder, IR_SEXT, IR_I128, IR_I64, ir_opd_vreg(x));
	r = wide_binary(h, IR_SUB, r, c);
	ir_emit_ret(&h->builder, ir_opd_vreg(r));

	/* sum4(a, b, c, d) = a + b + c + d, and the parameter a is changed in place. */
	callee = begin_function(h, "sum4", IR_I128, 0);
	ir_param_add(callee, IR_I128, NULL);
	ir_param_add(callee, IR_I128, NULL);
	ir_param_add(callee, IR_I128, NULL);
	ir_param_add(callee, IR_I128, NULL);
	ir_builder_init(&h->builder, &h->module, callee);
	ir_builder_set_block(&h->builder, ir_block_at(callee, 0));
	a = ir_param_at(callee, 0)->vreg;
	b = ir_param_at(callee, 1)->vreg;
	c = ir_param_at(callee, 2)->vreg;
	d = ir_param_at(callee, 3)->vreg;
	wide_binary_into(h, IR_ADD, a, ir_opd_vreg(a), ir_opd_vreg(b));
	wide_binary_into(h, IR_ADD, a, ir_opd_vreg(a), ir_opd_vreg(c));
	wide_binary_into(h, IR_ADD, a, ir_opd_vreg(a), ir_opd_vreg(d));
	ir_emit_ret(&h->builder, ir_opd_vreg(a));

	/* vsum(n, ...) = the first two variable arguments of 128 bits added. */
	callee = begin_function(h, "vsum", IR_I128, 1);
	ir_param_add(callee, IR_I32, NULL);
	ir_builder_init(&h->builder, &h->module, callee);
	ir_builder_set_block(&h->builder, ir_block_at(callee, 0));
	va_slot = ir_slot_new(callee, 24, 8, NULL);
	list = ir_emit_slotaddr(&h->builder, va_slot);
	ir_emit_vastart(&h->builder, ir_opd_vreg(list));
	first = ir_emit_vaarg(&h->builder, IR_I128, ir_opd_vreg(list), ir_opd_none(), NULL);
	second = ir_emit_vaarg(&h->builder, IR_I128, ir_opd_vreg(list), ir_opd_none(), NULL);
	ir_emit_vaend(&h->builder, ir_opd_vreg(list));
	r = wide_binary(h, IR_ADD, first, second);
	ir_emit_ret(&h->builder, ir_opd_vreg(r));

	/* Back to main. */
	h->builder = main_builder;
	h->func = main_func;
	ir_builder_set_block(&h->builder, main_block);

	/* mix((0x10, 2^64 - 1), -1, (0x20, 5)): the sum is (0x31, 4), and minus -1 is (0x31, 5). */
	a = wide_const(h, 0x10, ALL_ONES);
	b = wide_const(h, 0x20, 5);
	call = ir_call_new(&h->module, 3);
	symbol = ir_symbol_get(&h->module, "mix", IR_SYM_FUNCTION);
	call->callee = ir_opd_global(symbol, 0);
	call->fixed_count = 3;
	call->ret_type = IR_I128;
	call->args[0].value = ir_opd_vreg(a);
	call->args[0].type = IR_I128;
	call->args[1].value = ir_opd_imm(ALL_ONES);
	call->args[1].type = IR_I64;
	call->args[2].value = ir_opd_vreg(b);
	call->args[2].type = IR_I128;
	r = ir_emit_call(&h->builder, call);
	expect_wide(h, r, 0x31, 5);

	/* sum4 of four different values: every argument has its own place. */
	a = wide_const(h, 1, 0x10);
	b = wide_const(h, 2, 0x20);
	c = wide_const(h, 4, 0x40);
	d = wide_const(h, 8, 0x80);
	call = ir_call_new(&h->module, 4);
	symbol = ir_symbol_get(&h->module, "sum4", IR_SYM_FUNCTION);
	call->callee = ir_opd_global(symbol, 0);
	call->fixed_count = 4;
	call->ret_type = IR_I128;
	call->args[0].value = ir_opd_vreg(a);
	call->args[0].type = IR_I128;
	call->args[1].value = ir_opd_vreg(b);
	call->args[1].type = IR_I128;
	call->args[2].value = ir_opd_vreg(c);
	call->args[2].type = IR_I128;
	call->args[3].value = ir_opd_vreg(d);
	call->args[3].type = IR_I128;
	r = ir_emit_call(&h->builder, call);
	expect_wide(h, r, 15, 0xf0);

	/* The result register of the call is also an argument: r = sum4(r, r, r, r). */
	r = wide_const(h, 0, 3);
	call = ir_call_new(&h->module, 4);
	symbol = ir_symbol_get(&h->module, "sum4", IR_SYM_FUNCTION);
	call->callee = ir_opd_global(symbol, 0);
	call->fixed_count = 4;
	call->ret_type = IR_I128;
	call->args[0].value = ir_opd_vreg(r);
	call->args[0].type = IR_I128;
	call->args[1].value = ir_opd_vreg(r);
	call->args[1].type = IR_I128;
	call->args[2].value = ir_opd_vreg(r);
	call->args[2].type = IR_I128;
	call->args[3].value = ir_opd_imm(1);
	call->args[3].type = IR_I128;
	inst = ir_emit(&h->builder, IR_CALL, IR_I128);
	inst->result = r;
	inst->call = call;
	expect_wide(h, r, 0, 10);

	/* A variable argument of 128 bits: vsum(2, (1, 2^64 - 1), (0, 1)) = (2, 0). */
	a = wide_const(h, 1, ALL_ONES);
	b = wide_const(h, 0, 1);
	call = ir_call_new(&h->module, 3);
	symbol = ir_symbol_get(&h->module, "vsum", IR_SYM_FUNCTION);
	call->callee = ir_opd_global(symbol, 0);
	call->fixed_count = 1;
	call->variadic = 1;
	call->ret_type = IR_I128;
	call->args[0].value = ir_opd_imm(2);
	call->args[0].type = IR_I32;
	call->args[1].value = ir_opd_vreg(a);
	call->args[1].type = IR_I128;
	call->args[2].value = ir_opd_vreg(b);
	call->args[2].type = IR_I128;
	r = ir_emit_call(&h->builder, call);
	expect_wide(h, r, 2, 0);
}

/* A function that uses OpenMP regions and 128-bit integers is refused with a diagnostic. */
static void
test_openmp_refused(void)
{
	struct harness h;
	char line[256];
	int found;
	int status;

	harness_begin(&h, &zc_target_x86_64);
	wide_const(&h, 0, 1);
	ir_emit_ret(&h.builder, ir_opd_imm(0));

	/* One region, as far as the check goes; the pass looks only at whether there is one. */
	zc_vec_push(&h.func->omp_regions);

	status = ir_wide_run(&h.module);
	CHECK_I64(status, -1);

	/* The diagnostic names the construct. */
	fflush(h.log);
	rewind(h.log);
	found = 0;
	while (fgets(line, sizeof(line), h.log) != NULL) {
		if (strstr(line, "OpenMP") != NULL)
			found = 1;
	}

	CHECK(found);
	zc_vec_truncate(&h.func->omp_regions, 0);
	harness_end(&h);
}

/* A function that uses no 128-bit value is left untouched. */
static void
test_untouched(void)
{
	struct harness h;
	struct zc_buf before;
	struct zc_buf after;
	ir_vreg a;
	ir_vreg b;
	ir_vreg r;
	int status;

	harness_begin(&h, &zc_target_x86_64);
	a = ir_emit_const(&h.builder, IR_I64, 5, 0);
	b = ir_emit_const(&h.builder, IR_I64, 7, 0);
	r = ir_emit_binary(&h.builder, IR_ADD, IR_I64, ir_opd_vreg(a), ir_opd_vreg(b));
	(void)r;
	ir_emit_ret(&h.builder, ir_opd_imm(0));

	zc_buf_init(&before);
	zc_buf_init(&after);
	ir_print(&h.module, &before);
	status = ir_wide_run(&h.module);
	CHECK_I64(status, 0);
	ir_print(&h.module, &after);
	CHECK(before.length == after.length);
	CHECK(memcmp(before.data, after.data, before.length) == 0);
	zc_buf_free(&before);
	zc_buf_free(&after);
	harness_end(&h);
}

/*
 * The names of the conversion helpers for the floating formats of a target:
 * every conversion between a 128-bit integer and each format is emitted and
 * the module must then refer to a helper of the format's letter.
 */
static void
check_float_names(
	const struct zc_target *target,
	const enum ir_type *floats,
	const char *const *letters,
	unsigned count)
{
	static const char *const prefixes[4] = { "__floatti", "__floatunti", "__fix", "__fixuns" };
	static const char *const suffixes[4] = { "", "", "ti", "ti" };
	struct harness h;
	char name[32];
	ir_vreg value;
	ir_vreg real;
	ir_vreg r;
	unsigned index;
	unsigned kind;
	int status;

	harness_begin(&h, target);

	/* Each conversion is emitted once. */
	value = wide_const(&h, 0, 1);
	for (index = 0; index < count; index++) {
		real = ir_emit_convert(&h.builder, IR_SITOFP, floats[index], IR_I128, ir_opd_vreg(value));
		real = ir_emit_convert(&h.builder, IR_UITOFP, floats[index], IR_I128, ir_opd_vreg(value));
		real = ir_emit_const(&h.builder, floats[index], 0, 0);
		r = ir_emit_convert(&h.builder, IR_FPTOSI, IR_I128, floats[index], ir_opd_vreg(real));
		r = ir_emit_convert(&h.builder, IR_FPTOUI, IR_I128, floats[index], ir_opd_vreg(real));
	}

	(void)r;
	ir_emit_ret(&h.builder, ir_opd_imm(0));
	status = ir_wide_run(&h.module);
	CHECK_I64(status, 0);
	rewind(h.log);
	status = ir_verify(&h.module, &h.diag);
	CHECK_I64(status, 0);
	if (status != 0)
		show_log(h.log);

	/* The module now refers to every helper by name: __floattiXf, __floatuntiXf, __fixXfti and __fixunsXfti. */
	for (index = 0; index < count; index++) {
		for (kind = 0; kind < 4; kind++) {
			strcpy(name, prefixes[kind]);
			strcat(name, letters[index]);
			strcat(name, suffixes[kind]);
			if (ir_symbol_find(&h.module, name) == IR_NONE)
				printf("  missing helper %s\n", name);

			CHECK(ir_symbol_find(&h.module, name) != IR_NONE);
		}
	}

	harness_end(&h);
}

/* The conversion helper names on x86_64 (binary32, binary64, x87) and arm64 (binary32, binary64, binary128). */
static void
test_float_names(void)
{
	static const enum ir_type x86_floats[3] = { IR_F32, IR_F64, IR_F80 };
	static const char *const x86_letters[3] = { "sf", "df", "xf" };
	static const enum ir_type arm_floats[3] = { IR_F32, IR_F64, IR_F128 };
	static const char *const arm_letters[3] = { "sf", "df", "tf" };

	check_float_names(&zc_target_x86_64, x86_floats, x86_letters, 3);
	check_float_names(&zc_target_arm64, arm_floats, arm_letters, 3);
}

/* The shape of the rewritten calls: a 128-bit argument is a 16-byte aggregate of two 64-bit leaves aligned to 16. */
static void
test_call_shape(void)
{
	struct harness h;
	struct ir_call *call;
	struct ir_inst *inst;
	const struct ir_block *block;
	const struct ir_agg *agg;
	uint32_t symbol;
	uint32_t index;
	ir_vreg a;
	ir_vreg r;
	int found;
	int status;

	harness_begin(&h, &zc_target_arm64);
	a = wide_const(&h, 1, 2);
	call = ir_call_new(&h.module, 1);
	symbol = ir_symbol_get(&h.module, "callee", IR_SYM_FUNCTION);
	call->callee = ir_opd_global(symbol, 0);
	call->fixed_count = 1;
	call->ret_type = IR_I128;
	call->args[0].value = ir_opd_vreg(a);
	call->args[0].type = IR_I128;
	r = ir_emit_call(&h.builder, call);
	(void)r;
	ir_emit_ret(&h.builder, ir_opd_imm(0));

	status = ir_wide_run(&h.module);
	CHECK_I64(status, 0);

	/* Finds the call and reads its description. */
	block = ir_block_at(h.func, 0);
	found = 0;
	for (index = 0; index < ir_inst_count(block); index++) {
		inst = ir_inst_at(block, index);
		if (inst->op != IR_CALL)
			continue;

		found = 1;
		CHECK(inst->type == IR_BLK);
		CHECK(inst->result == 0);
		CHECK(inst->call->args[0].type == IR_BLK);
		CHECK(inst->call->ret_type == IR_BLK);
		agg = inst->call->args[0].agg;
		CHECK(agg != NULL);
		if (agg != NULL) {
			CHECK_U64(agg->size, 16);
			CHECK_U64(agg->align, 16);
			CHECK_U64(agg->leaf_count, 2);
			CHECK(agg->leaves[0].type == IR_I64);
			CHECK_U64(agg->leaves[0].offset, 0);
			CHECK(agg->leaves[1].type == IR_I64);
			CHECK_U64(agg->leaves[1].offset, 8);
		}

		CHECK(inst->call->ret_agg == inst->call->args[0].agg);
	}

	CHECK(found);
	harness_end(&h);
}

/* Counts instructions of opcode op in func. */
static unsigned
count_wide_op(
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

/* Verifies IR_PASS_WIDE_MUL lowering for SEXT, ZEXT, mixed, and general 128-bit multiplies. */
static void
test_wide_mul_shapes(void)
{
	static const uint64_t edges[6] = {
		0UL,
		1UL,
		(uint64_t)1 << 31,
		0xffffffffUL,
		(uint64_t)1 << 63,
		ALL_ONES
	};
	struct harness h;
	struct ir_interp_options options;
	struct ir_interp_result result;
	struct ir_func *helper;
	struct ir_builder helper_builder;
	struct ir_block *helper_entry;
	struct ir_call *call;
	struct zc_int128 lhs;
	struct zc_int128 rhs;
	struct zc_int128 prod;
	uint32_t sym;
	ir_vreg a;
	ir_vreg b;
	ir_vreg wa;
	ir_vreg wb;
	ir_vreg wp;
	ir_vreg res;
	unsigned t;
	unsigned i;
	unsigned j;
	unsigned mode;
	int status;

	/* Checks op counts for each mode on x86_64, arm64, and riscv64. */
	for (t = 0;
	     t < TARGET_COUNT;
	     t++) {
		for (mode = 0;
		     mode < 6U;
		     mode++) {
			harness_begin(&h, targets[t]);
			if (mode != 5U)
				h.func->passes = IR_PASS_WIDE_MUL;

			a = ir_emit_copy(&h.builder, IR_I64, ir_opd_imm(BITS64(0x12345678UL, 0x9abcdef0UL)));
			b = ir_emit_copy(&h.builder, IR_I64, ir_opd_imm(BITS64(0xfedcba98UL, 0x76543210UL)));

			if (mode == 0U || mode == 5U) {
				/* SEXT x SEXT */
				wa = ir_emit_convert(&h.builder, IR_SEXT, IR_I128, IR_I64, ir_opd_vreg(a));
				wb = ir_emit_convert(&h.builder, IR_SEXT, IR_I128, IR_I64, ir_opd_vreg(b));
			} else if (mode == 1U) {
				/* ZEXT x ZEXT */
				wa = ir_emit_convert(&h.builder, IR_ZEXT, IR_I128, IR_I64, ir_opd_vreg(a));
				wb = ir_emit_convert(&h.builder, IR_ZEXT, IR_I128, IR_I64, ir_opd_vreg(b));
			} else if (mode == 2U) {
				/* ZEXT x general */
				wa = ir_emit_convert(&h.builder, IR_ZEXT, IR_I128, IR_I64, ir_opd_vreg(a));
				wb = wide_const(&h, 3UL, 7UL);
			} else if (mode == 3U) {
				/* general x general */
				wa = wide_const(&h, 2UL, 5UL);
				wb = wide_const(&h, 3UL, 7UL);
			} else {
				/* SEXT x ZEXT(I64): mixed signedness must use MULHU + cross, not MULHS. */
				wa = ir_emit_convert(&h.builder, IR_SEXT, IR_I128, IR_I64, ir_opd_vreg(a));
				wb = ir_emit_convert(&h.builder, IR_ZEXT, IR_I128, IR_I64, ir_opd_vreg(b));
			}

			wp = wide_binary(&h, IR_MUL, wa, wb);
			(void)wp;
			ir_emit_ret(&h.builder, ir_opd_imm(0));

			status = ir_wide_run(&h.module);
			CHECK_I64(status, 0);
			CHECK_I64(ir_verify(&h.module, &h.diag), 0);

			if (mode == 0U) {
				CHECK_U64(count_wide_op(h.func, IR_MULHS), 1);
				CHECK_U64(count_wide_op(h.func, IR_MULHU), 0);
				CHECK_U64(count_wide_op(h.func, IR_MUL), 1);
			} else if (mode == 1U) {
				CHECK_U64(count_wide_op(h.func, IR_MULHU), 1);
				CHECK_U64(count_wide_op(h.func, IR_MULHS), 0);
				CHECK_U64(count_wide_op(h.func, IR_MUL), 1);
			} else if (mode == 2U || mode == 4U) {
				CHECK_U64(count_wide_op(h.func, IR_MULHU), 1);
				CHECK_U64(count_wide_op(h.func, IR_MULHS), 0);
				CHECK_U64(count_wide_op(h.func, IR_MUL), 2);
			} else if (mode == 3U) {
				CHECK_U64(count_wide_op(h.func, IR_MULHU), 1);
				CHECK_U64(count_wide_op(h.func, IR_MULHS), 0);
				CHECK_U64(count_wide_op(h.func, IR_MUL), 3);
			} else {
				CHECK_U64(count_wide_op(h.func, IR_MULHU), 0);
				CHECK_U64(count_wide_op(h.func, IR_MULHS), 0);
				CHECK_U64(count_wide_op(h.func, IR_MUL), 7);
			}

			harness_end(&h);
		}
	}

	/* Checks runtime values across all 6x6 edge pairs for SEXT, ZEXT, and SEXT*ZEXT. */
	for (mode = 0;
	     mode < 3U;
	     mode++) {
		harness_begin(&h, &zc_target_x86_64);
		h.func->passes = IR_PASS_WIDE_MUL;

		sym = ir_symbol_get(&h.module, "mul_helper", IR_SYM_FUNCTION);
		helper = ir_func_new(&h.module, sym, IR_I128, NULL, 0);
		helper->passes = IR_PASS_WIDE_MUL;
		ir_param_add(helper, IR_I64, NULL);
		ir_param_add(helper, IR_I64, NULL);
		helper_entry = ir_block_new(helper);
		ir_builder_init(&helper_builder, &h.module, helper);
		ir_builder_set_block(&helper_builder, helper_entry);

		wa = ir_emit_convert(&helper_builder, (mode == 1U) ? IR_ZEXT : IR_SEXT, IR_I128, IR_I64, ir_opd_vreg(1));
		wb = ir_emit_convert(&helper_builder, (mode == 0U) ? IR_SEXT : IR_ZEXT, IR_I128, IR_I64, ir_opd_vreg(2));
		wp = ir_emit_binary(&helper_builder, IR_MUL, IR_I128, ir_opd_vreg(wa), ir_opd_vreg(wb));
		ir_emit_ret(&helper_builder, ir_opd_vreg(wp));

		for (i = 0;
		     i < 6U;
		     i++) {
			for (j = 0;
			     j < 6U;
			     j++) {
				call = ir_call_new(&h.module, 2);
				call->callee = ir_opd_global(sym, 0);
				call->fixed_count = 2;
				call->ret_type = IR_I128;
				call->args[0].value = ir_opd_imm(edges[i]);
				call->args[0].type = IR_I64;
				call->args[1].value = ir_opd_imm(edges[j]);
				call->args[1].type = IR_I64;
				res = ir_emit_call(&h.builder, call);

				lhs = make_wide((mode != 1U && (edges[i] >> 63) != 0) ? ALL_ONES : 0UL, edges[i]);
				rhs = make_wide((mode == 0U && (edges[j] >> 63) != 0) ? ALL_ONES : 0UL, edges[j]);
				prod = reference(ZC_INT_MUL, lhs, rhs, 0);
				expect_wide(&h, res, prod.high, prod.low);
			}
		}

		ir_emit_ret(&h.builder, ir_opd_imm(0));
		CHECK_I64(ir_wide_run(&h.module), 0);
		CHECK_I64(ir_verify(&h.module, &h.diag), 0);
		ir_interp_options_init(&options);
		CHECK_I64(ir_interp_run(&h.module, &options, &result), 0);
		CHECK_I64(result.status, IR_INTERP_EXIT);
		CHECK_I64(result.exit_code, 0);
		ir_interp_result_free(&result);
		harness_end(&h);
	}
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the programs in the order they are written. */
	run_program("arithmetic", build_arithmetic, 0);
	run_program("multiply", build_multiply, 0);
	run_program("grid", build_grid, 0);
	run_program("alias", build_alias, 0);
	run_program("shift", build_shift, 0);
	run_program("compare", build_compare, 0);
	run_program("convert", build_convert, 0);
	run_program("memory", build_memory, 0);
	run_program("runtime calls", build_runtime_calls, 0);
	run_program("calls", build_calls, 0);
	run_program("wrong expectation", build_wrong_expectation, 1);
	run_program("wrong high half", build_wrong_high_half, 1);
	test_openmp_refused();
	test_untouched();
	test_float_names();
	test_call_shape();
	test_wide_mul_shapes();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ir_wide");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
