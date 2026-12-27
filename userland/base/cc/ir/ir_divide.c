/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Strength reduction of integer multiplication, division and remainder by
 * constants.
 *
 * Rewrites integer SDIV, UDIV, SREM and UREM instructions whose right
 * operand is a constant immediate into shifts, masks and arithmetic, and a
 * MUL by a constant power of two, such as the scaling of an array index,
 * into one shift.  A product of any other constant stays a multiplication.
 * Division by zero and signed division by -1 are left untouched so their
 * traps remain.  Because the IR is not in SSA form, intermediate values are
 * written to fresh registers and the original result register is written
 * only by the last instruction of the replacement sequence.
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_num.h"
#include "ir/ir.h"

static unsigned rewrite_block(const struct ir_module *module, struct ir_func *func, uint32_t block_number);
static int rewrite_inst(const struct ir_module *module, struct ir_func *func, struct zc_vec *out, const struct ir_inst *inst);
static int rewrite_multiply_pow2(struct ir_func *func, struct zc_vec *out, const struct ir_inst *inst);
static int rewrite_unsigned_pow2(struct ir_func *func, struct zc_vec *out, const struct ir_inst *inst, uint64_t divisor);
static int rewrite_signed_pow2(struct ir_func *func, struct zc_vec *out, const struct ir_inst *inst, uint64_t abs_divisor, int is_neg);
static int rewrite_unsigned_narrow(struct ir_func *func, struct zc_vec *out, const struct ir_inst *inst, unsigned width, uint64_t divisor);
static int rewrite_signed_narrow(struct ir_func *func, struct zc_vec *out, const struct ir_inst *inst, unsigned width, uint64_t abs_divisor, uint64_t raw_divisor, int is_neg);
static int rewrite_unsigned_i64(struct ir_func *func, struct zc_vec *out, const struct ir_inst *inst, uint64_t divisor);
static int rewrite_signed_i64(struct ir_func *func, struct zc_vec *out, const struct ir_inst *inst, uint64_t abs_divisor, uint64_t raw_divisor, int is_neg);
static void emit_signed_min_divisor(struct ir_func *func, struct zc_vec *out, const struct ir_inst *inst, unsigned width);
static void divide_power(unsigned exponent, uint64_t divisor, uint64_t *high, uint64_t *low, uint64_t *rest);
static unsigned log2_u64(uint64_t value);
static unsigned ceil_log2_u64(uint64_t value);
static struct ir_inst *push_inst(struct zc_vec *out, enum ir_op op, enum ir_type type, const struct zc_loc *loc);
static ir_vreg emit_binary(struct ir_func *func, struct zc_vec *out, enum ir_op op, enum ir_type type, ir_vreg result, struct ir_operand left, struct ir_operand right, const struct zc_loc *loc);
static ir_vreg emit_unary(struct ir_func *func, struct zc_vec *out, enum ir_op op, enum ir_type type, ir_vreg result, struct ir_operand value, const struct zc_loc *loc);
static ir_vreg emit_compare(struct ir_func *func, struct zc_vec *out, enum ir_cond cond, enum ir_type type, ir_vreg result, struct ir_operand left, struct ir_operand right, const struct zc_loc *loc);
static ir_vreg emit_convert(struct ir_func *func, struct zc_vec *out, enum ir_op op, enum ir_type to, enum ir_type from, ir_vreg result, struct ir_operand value, const struct zc_loc *loc);

/*
 * Rewrites constant integer divisions and remainders, and products with a
 * power of two, in func and returns how many instructions were replaced.
 *
 * Only runs when func->passes includes IR_PASS_CONST_ARITH.  Leaves zero
 * divisors, signed -1 divisors, constant dividends and non-integer types
 * untouched.
 */
unsigned
ir_divide_function(
	const struct ir_module *module,
	struct ir_func *func)
{
	uint32_t block_count;
	uint32_t block_number;
	unsigned changed;

	/* Skips functions that do not enable constant-arithmetic lowering. */
	if ((func->passes & IR_PASS_CONST_ARITH) == 0)
		return 0;

	/* Rewrites each block of the function in order. */
	changed = 0;
	block_count = ir_block_count(func);
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		changed += rewrite_block(module, func, block_number);
	}

	/* Succeeded: reports the number of instructions rewritten. */
	return changed;
}

/* Rebuilds one block with its products, divisions and remainders by constants replaced. */
static unsigned
rewrite_block(
	const struct ir_module *module,
	struct ir_func *func,
	uint32_t block_number)
{
	struct ir_block *block;
	struct zc_vec out;
	struct ir_inst *copy;
	const struct ir_inst *inst;
	uint32_t index;
	uint32_t count;
	unsigned changed;
	int rewritten;

	/* Prepares a fresh instruction list while scanning the existing one. */
	block = ir_block_at(func, block_number);
	zc_vec_init(&out, sizeof(struct ir_inst));

	/* Replaces eligible instructions and copies the rest unchanged. */
	changed = 0;
	count = ir_inst_count(block);
	for (index = 0;
	     index < count;
	     index++) {
		inst = ir_inst_at(block, index);
		rewritten = rewrite_inst(module, func, &out, inst);
		if (rewritten != 0) {
			changed++;
			continue;
		}

		/* Keeps instructions that were not rewritten as they are. */
		copy = zc_vec_push(&out);
		*copy = *inst;
	}

	/* Keeps the original vector when nothing in the block changed. */
	if (changed == 0) {
		zc_vec_free(&out);
		return 0;
	}

	/* Installs the rewritten instruction list on the block. */
	zc_vec_free(&block->insts);
	block->insts = out;

	/* Succeeded: reports how many instructions in this block changed. */
	return changed;
}

/* Rewrites one instruction into out; returns 1 when rewritten, 0 otherwise. */
static int
rewrite_inst(
	const struct ir_module *module,
	struct ir_func *func,
	struct zc_vec *out,
	const struct ir_inst *inst)
{
	unsigned width;
	uint64_t divisor;
	uint64_t signed_divisor;
	uint64_t abs_divisor;
	int is_signed;
	int is_neg;
	int is_int;
	int size_only;
	int is_64bit;
	int has_mulh;
	int rewritten;

	/* A product has one rule of its own. */
	if (inst->op == IR_MUL) {
		rewritten = rewrite_multiply_pow2(func, out, inst);
		return rewritten;
	}

	/* Selects only integer division and remainder operations. */
	if (inst->op != IR_SDIV &&
	    inst->op != IR_UDIV &&
	    inst->op != IR_SREM &&
	    inst->op != IR_UREM)
		return 0;

	/* Requires a register dividend, an immediate divisor and an I8..I64 type. */
	if (inst->a[0].kind != IR_OPD_VREG || inst->a[1].kind != IR_OPD_IMM)
		return 0;

	is_int = ir_type_is_int(inst->type);
	if (is_int == 0 || inst->result == 0)
		return 0;

	/* Reads the divisor at the instruction's bit width and skips zero. */
	width = ir_type_size(inst->type) * 8U;
	divisor = zc_int_wrap(inst->a[1].u.imm, width, 0);
	if (divisor == 0)
		return 0;

	size_only = 0;
	if ((func->passes & IR_PASS_SIZE_INLINE) != 0)
		size_only = 1;

	is_64bit = 0;
	has_mulh = 0;
	if (module != NULL && module->target != NULL) {
		if (module->target->elf_class == ZC_ELFCLASS64)
			is_64bit = 1;

		if (module->target->has_int128 != 0)
			has_mulh = 1;
	}

	is_signed = 0;
	if (inst->op == IR_SDIV || inst->op == IR_SREM)
		is_signed = 1;

	/* Unsigned division and remainder: powers of two everywhere, non-powers on 64-bit targets. */
	if (is_signed == 0) {
		if ((divisor & (divisor - 1U)) == 0) {
			rewritten = rewrite_unsigned_pow2(func, out, inst, divisor);
			return rewritten;
		}

		if (size_only == 0 && is_64bit != 0 && width < 64U) {
			rewritten = rewrite_unsigned_narrow(func, out, inst, width, divisor);
			return rewritten;
		}

		if (size_only == 0 && has_mulh != 0 && width == 64U) {
			rewritten = rewrite_unsigned_i64(func, out, inst, divisor);
			return rewritten;
		}

		return 0;
	}

	/* Reads the signed divisor and leaves -1 untouched to preserve MIN / -1 traps. */
	signed_divisor = zc_int_wrap(inst->a[1].u.imm, width, 1);
	if (signed_divisor == ~(uint64_t)0)
		return 0;

	/* Computes the unsigned magnitude and sign of the divisor. */
	is_neg = 0;
	abs_divisor = signed_divisor;
	if ((signed_divisor >> 63) != 0) {
		is_neg = 1;
		abs_divisor = (uint64_t)0 - signed_divisor;
	}

	/* Signed division and remainder by powers of two (including the minimum value). */
	if ((abs_divisor & (abs_divisor - 1U)) == 0) {
		rewritten = rewrite_signed_pow2(func, out, inst, abs_divisor, is_neg);
		return rewritten;
	}

	/* Non-power-of-two narrow signed division and remainder on 64-bit targets. */
	if (size_only == 0 && is_64bit != 0 && width < 64U) {
		rewritten = rewrite_signed_narrow(func, out, inst, width, abs_divisor, divisor, is_neg);
		return rewritten;
	}

	/* Non-power-of-two 64-bit signed division and remainder on targets with high-half multiply. */
	if (size_only == 0 && has_mulh != 0 && width == 64U) {
		rewritten = rewrite_signed_i64(func, out, inst, abs_divisor, divisor, is_neg);
		return rewritten;
	}

	/* Remaining divisors are left unchanged. */
	return 0;
}

/*
 * Rewrites a product with a constant power of two as a left shift; returns 1
 * when rewritten, 0 otherwise.
 *
 * Both keep the low bits of the result at the width of the type, so the
 * shift is the product for signed and unsigned values alike, also where the
 * product wraps and for the factor that is the smallest signed value.
 */
static int
rewrite_multiply_pow2(
	struct ir_func *func,
	struct zc_vec *out,
	const struct ir_inst *inst)
{
	uint64_t factor;
	unsigned width;
	int is_int;

	/* Requires a register, an immediate factor (folding keeps it on the right) and an I8..I64 type. */
	if (inst->a[0].kind != IR_OPD_VREG || inst->a[1].kind != IR_OPD_IMM)
		return 0;

	is_int = ir_type_is_int(inst->type);
	if (is_int == 0 || inst->result == 0)
		return 0;

	/* Reads the factor at the width; 0 and 1 are the business of constant folding. */
	width = ir_type_size(inst->type) * 8U;
	factor = zc_int_wrap(inst->a[1].u.imm, width, 0);
	if (factor < 2U || (factor & (factor - 1U)) != 0)
		return 0;

	/* Succeeded: the shift count is below the width because the factor is. */
	emit_binary(func,
		    out,
		    IR_SHL,
		    inst->type,
		    inst->result,
		    inst->a[0],
		    ir_opd_imm((uint64_t)log2_u64(factor)),
		    &inst->loc);
	return 1;
}

/* Rewrites unsigned division or remainder by a power of two. */
static int
rewrite_unsigned_pow2(
	struct ir_func *func,
	struct zc_vec *out,
	const struct ir_inst *inst,
	uint64_t divisor)
{
	struct ir_inst *emitted;
	unsigned shift;

	/* Division by 1 is a copy; remainder by 1 is 0. */
	if (divisor == 1U) {
		if (inst->op == IR_UDIV) {
			emitted = push_inst(out, IR_COPY, inst->type, &inst->loc);
			emitted->result = inst->result;
			emitted->a[0] = inst->a[0];
			return 1;
		}

		emitted = push_inst(out, IR_CONST, inst->type, &inst->loc);
		emitted->result = inst->result;
		emitted->imm_low = 0;
		return 1;
	}

	/* Quotient shifts right logically; remainder masks the low bits. */
	if (inst->op == IR_UDIV) {
		shift = log2_u64(divisor);
		emit_binary(func,
			    out,
			    IR_LSHR,
			    inst->type,
			    inst->result,
			    inst->a[0],
			    ir_opd_imm((uint64_t)shift),
			    &inst->loc);
		return 1;
	}

	emit_binary(func,
		    out,
		    IR_AND,
		    inst->type,
		    inst->result,
		    inst->a[0],
		    ir_opd_imm(divisor - 1U),
		    &inst->loc);

	/* Succeeded: replaced the unsigned power-of-two operation. */
	return 1;
}

/* Rewrites signed division or remainder by a power of two. */
static int
rewrite_signed_pow2(
	struct ir_func *func,
	struct zc_vec *out,
	const struct ir_inst *inst,
	uint64_t abs_divisor,
	int is_neg)
{
	struct ir_inst *emitted;
	unsigned width;
	unsigned shift;
	uint64_t mask;
	ir_vreg sign;
	ir_vreg bias;
	ir_vreg sum;
	ir_vreg quot;
	ir_vreg masked;

	/* Division by +1 is a copy; remainder by +1 is 0. */
	if (abs_divisor == 1U) {
		if (inst->op == IR_SDIV) {
			emitted = push_inst(out, IR_COPY, inst->type, &inst->loc);
			emitted->result = inst->result;
			emitted->a[0] = inst->a[0];
			return 1;
		}

		emitted = push_inst(out, IR_CONST, inst->type, &inst->loc);
		emitted->result = inst->result;
		emitted->imm_low = 0;
		return 1;
	}

	/* Handles the minimum signed divisor -2^(N-1) separately. */
	width = ir_type_size(inst->type) * 8U;
	shift = log2_u64(abs_divisor);
	if (shift == width - 1U) {
		emit_signed_min_divisor(func, out, inst, width);
		return 1;
	}

	/* Adds the truncation-toward-zero bias (a - 1 when x < 0, 0 otherwise). */
	if (shift == 1U) {
		bias = emit_binary(func,
				   out,
				   IR_LSHR,
				   inst->type,
				   0,
				   inst->a[0],
				   ir_opd_imm((uint64_t)(width - 1U)),
				   &inst->loc);
	} else {
		sign = emit_binary(func,
				   out,
				   IR_ASHR,
				   inst->type,
				   0,
				   inst->a[0],
				   ir_opd_imm((uint64_t)(width - 1U)),
				   &inst->loc);
		bias = emit_binary(func,
				   out,
				   IR_LSHR,
				   inst->type,
				   0,
				   ir_opd_vreg(sign),
				   ir_opd_imm((uint64_t)(width - shift)),
				   &inst->loc);
	}

	sum = emit_binary(func,
			  out,
			  IR_ADD,
			  inst->type,
			  0,
			  inst->a[0],
			  ir_opd_vreg(bias),
			  &inst->loc);

	/* Remainder clears the low k bits of the biased dividend and subtracts from x. */
	if (inst->op == IR_SREM) {
		mask = zc_int_wrap((uint64_t)0 - abs_divisor, width, 0);
		masked = emit_binary(func,
				     out,
				     IR_AND,
				     inst->type,
				     0,
				     ir_opd_vreg(sum),
				     ir_opd_imm(mask),
				     &inst->loc);
		emit_binary(func,
			    out,
			    IR_SUB,
			    inst->type,
			    inst->result,
			    inst->a[0],
			    ir_opd_vreg(masked),
			    &inst->loc);
		return 1;
	}

	/* Quotient shifts the biased dividend right arithmetically, negating for a negative divisor. */
	if (is_neg != 0) {
		quot = emit_binary(func,
				   out,
				   IR_ASHR,
				   inst->type,
				   0,
				   ir_opd_vreg(sum),
				   ir_opd_imm((uint64_t)shift),
				   &inst->loc);
		emit_unary(func,
			   out,
			   IR_NEG,
			   inst->type,
			   inst->result,
			   ir_opd_vreg(quot),
			   &inst->loc);
	} else {
		emit_binary(func,
			    out,
			    IR_ASHR,
			    inst->type,
			    inst->result,
			    ir_opd_vreg(sum),
			    ir_opd_imm((uint64_t)shift),
			    &inst->loc);
	}

	/* Succeeded: replaced the signed power-of-two operation. */
	return 1;
}

/* Rewrites narrow unsigned division or remainder (I8..I32) in I64 arithmetic. */
static int
rewrite_unsigned_narrow(
	struct ir_func *func,
	struct zc_vec *out,
	const struct ir_inst *inst,
	unsigned width,
	uint64_t divisor)
{
	unsigned max_shift;
	unsigned shift;
	unsigned chosen_shift;
	uint64_t limit;
	uint64_t q_high;
	uint64_t q_low;
	uint64_t rest;
	uint64_t mult_high;
	uint64_t mult_low;
	uint64_t error;
	uint64_t chosen_mult;
	int found_small;
	ir_vreg wide;
	ir_vreg prod;
	ir_vreg high_part;
	ir_vreg sum;
	ir_vreg quot64;
	ir_vreg quot;
	ir_vreg mul_back;

	/* Searches for the smallest shift s <= ceil(log2(d)) with an N-bit multiplier. */
	max_shift = ceil_log2_u64(divisor);
	limit = (uint64_t)1U << width;
	found_small = 0;
	chosen_shift = max_shift;
	chosen_mult = 0;

	for (shift = 0; shift <= max_shift; shift++) {
		divide_power(width + shift, divisor, &q_high, &q_low, &rest);
		mult_low = q_low + 1U;
		mult_high = q_high;
		if (mult_low == 0)
			mult_high++;

		error = divisor - rest;
		if (mult_high == 0 && mult_low < limit) {
			if (shift == 64U || error <= ((uint64_t)1U << shift)) {
				found_small = 1;
				chosen_shift = shift;
				chosen_mult = mult_low;
				break;
			}
		}
	}

	/* Zero-extends the narrow dividend into I64. */
	wide = emit_convert(func,
			    out,
			    IR_ZEXT,
			    IR_I64,
			    inst->type,
			    0,
			    inst->a[0],
			    &inst->loc);

	/* Computes the I64 quotient via a single multiply-shift or the N+1-bit fallback. */
	if (found_small != 0) {
		prod = emit_binary(func,
				   out,
				   IR_MUL,
				   IR_I64,
				   0,
				   ir_opd_vreg(wide),
				   ir_opd_imm(chosen_mult),
				   &inst->loc);
		quot64 = emit_binary(func,
				     out,
				     IR_LSHR,
				     IR_I64,
				     0,
				     ir_opd_vreg(prod),
				     ir_opd_imm((uint64_t)(width + chosen_shift)),
				     &inst->loc);
	} else {
		divide_power(width + max_shift, divisor, &q_high, &q_low, &rest);
		mult_low = q_low + 1U;
		chosen_mult = mult_low - limit;
		prod = emit_binary(func,
				   out,
				   IR_MUL,
				   IR_I64,
				   0,
				   ir_opd_vreg(wide),
				   ir_opd_imm(chosen_mult),
				   &inst->loc);
		high_part = emit_binary(func,
					out,
					IR_LSHR,
					IR_I64,
					0,
					ir_opd_vreg(prod),
					ir_opd_imm((uint64_t)width),
					&inst->loc);
		sum = emit_binary(func,
				  out,
				  IR_ADD,
				  IR_I64,
				  0,
				  ir_opd_vreg(high_part),
				  ir_opd_vreg(wide),
				  &inst->loc);
		quot64 = emit_binary(func,
				     out,
				     IR_LSHR,
				     IR_I64,
				     0,
				     ir_opd_vreg(sum),
				     ir_opd_imm((uint64_t)max_shift),
				     &inst->loc);
	}

	/* Truncates the quotient directly into result for UDIV. */
	if (inst->op == IR_UDIV) {
		emit_convert(func,
			     out,
			     IR_TRUNC,
			     inst->type,
			     IR_I64,
			     inst->result,
			     ir_opd_vreg(quot64),
			     &inst->loc);
		return 1;
	}

	/* Computes UREM as x - quot * d at the original width. */
	quot = emit_convert(func,
			    out,
			    IR_TRUNC,
			    inst->type,
			    IR_I64,
			    0,
			    ir_opd_vreg(quot64),
			    &inst->loc);
	mul_back = emit_binary(func,
			       out,
			       IR_MUL,
			       inst->type,
			       0,
			       ir_opd_vreg(quot),
			       ir_opd_imm(divisor),
			       &inst->loc);
	emit_binary(func,
		    out,
		    IR_SUB,
		    inst->type,
		    inst->result,
		    inst->a[0],
		    ir_opd_vreg(mul_back),
		    &inst->loc);

	/* Succeeded: replaced the narrow unsigned operation. */
	return 1;
}

/* Rewrites narrow signed division or remainder (I8..I32) in I64 arithmetic. */
static int
rewrite_signed_narrow(
	struct ir_func *func,
	struct zc_vec *out,
	const struct ir_inst *inst,
	unsigned width,
	uint64_t abs_divisor,
	uint64_t raw_divisor,
	int is_neg)
{
	unsigned ceil_log;
	unsigned shift;
	uint64_t q_high;
	uint64_t q_low;
	uint64_t rest;
	uint64_t mult;
	ir_vreg wide;
	ir_vreg prod;
	ir_vreg shifted;
	ir_vreg sign_fix;
	ir_vreg quot64;
	ir_vreg quot;
	ir_vreg mul_back;

	/* Computes M = floor(2^(N + ceil(log2(a)) - 1) / a) + 1 (always < 2^N). */
	ceil_log = ceil_log2_u64(abs_divisor);
	shift = width + ceil_log - 1U;
	divide_power(shift, abs_divisor, &q_high, &q_low, &rest);
	mult = q_low + 1U;

	/* Sign-extends the dividend to I64, multiplies by M, shifts and adjusts for negative x. */
	wide = emit_convert(func,
			    out,
			    IR_SEXT,
			    IR_I64,
			    inst->type,
			    0,
			    inst->a[0],
			    &inst->loc);
	prod = emit_binary(func,
			   out,
			   IR_MUL,
			   IR_I64,
			   0,
			   ir_opd_vreg(wide),
			   ir_opd_imm(mult),
			   &inst->loc);
	shifted = emit_binary(func,
			      out,
			      IR_ASHR,
			      IR_I64,
			      0,
			      ir_opd_vreg(prod),
			      ir_opd_imm((uint64_t)shift),
			      &inst->loc);
	sign_fix = emit_binary(func,
			       out,
			       IR_ASHR,
			       IR_I64,
			       0,
			       ir_opd_vreg(wide),
			       ir_opd_imm(63U),
			       &inst->loc);
	quot64 = emit_binary(func,
			     out,
			     IR_SUB,
			     IR_I64,
			     0,
			     ir_opd_vreg(shifted),
			     ir_opd_vreg(sign_fix),
			     &inst->loc);

	if (is_neg != 0) {
		quot64 = emit_unary(func,
				    out,
				    IR_NEG,
				    IR_I64,
				    0,
				    ir_opd_vreg(quot64),
				    &inst->loc);
	}

	/* Truncates the quotient directly into result for SDIV. */
	if (inst->op == IR_SDIV) {
		emit_convert(func,
			     out,
			     IR_TRUNC,
			     inst->type,
			     IR_I64,
			     inst->result,
			     ir_opd_vreg(quot64),
			     &inst->loc);
		return 1;
	}

	/* Computes SREM as x - quot * d at the original width. */
	quot = emit_convert(func,
			    out,
			    IR_TRUNC,
			    inst->type,
			    IR_I64,
			    0,
			    ir_opd_vreg(quot64),
			    &inst->loc);
	mul_back = emit_binary(func,
			       out,
			       IR_MUL,
			       inst->type,
			       0,
			       ir_opd_vreg(quot),
			       ir_opd_imm(raw_divisor),
			       &inst->loc);
	emit_binary(func,
		    out,
		    IR_SUB,
		    inst->type,
		    inst->result,
		    inst->a[0],
		    ir_opd_vreg(mul_back),
		    &inst->loc);

	/* Succeeded: replaced the narrow signed operation. */
	return 1;
}

/* Rewrites 64-bit unsigned division or remainder using IR_MULHU. */
static int
rewrite_unsigned_i64(
	struct ir_func *func,
	struct zc_vec *out,
	const struct ir_inst *inst,
	uint64_t divisor)
{
	unsigned max_shift;
	unsigned shift;
	unsigned chosen_shift;
	uint64_t q_high;
	uint64_t q_low;
	uint64_t rest;
	uint64_t mult_high;
	uint64_t mult_low;
	uint64_t error;
	uint64_t chosen_mult;
	int found_small;
	ir_vreg high_part;
	ir_vreg diff;
	ir_vreg half;
	ir_vreg sum;
	ir_vreg quot;
	ir_vreg mul_back;

	/* Searches for the smallest shift s <= ceil(log2(d)) with a 64-bit multiplier. */
	max_shift = ceil_log2_u64(divisor);
	found_small = 0;
	chosen_shift = max_shift;
	chosen_mult = 0;

	for (shift = 0; shift <= max_shift; shift++) {
		divide_power(64U + shift, divisor, &q_high, &q_low, &rest);
		mult_low = q_low + 1U;
		mult_high = q_high;
		if (mult_low == 0)
			mult_high++;

		error = divisor - rest;
		if (mult_high == 0) {
			if (shift == 64U || error <= ((uint64_t)1U << shift)) {
				found_small = 1;
				chosen_shift = shift;
				chosen_mult = mult_low;
				break;
			}
		}
	}

	/* Emits the 64-bit multiplier sequence or the 65-bit overflow-free fallback. */
	if (found_small != 0) {
		if (inst->op == IR_UDIV && chosen_shift == 0) {
			emit_binary(func,
				    out,
				    IR_MULHU,
				    IR_I64,
				    inst->result,
				    inst->a[0],
				    ir_opd_imm(chosen_mult),
				    &inst->loc);
			return 1;
		}

		high_part = emit_binary(func,
					out,
					IR_MULHU,
					IR_I64,
					0,
					inst->a[0],
					ir_opd_imm(chosen_mult),
					&inst->loc);
		if (chosen_shift == 0) {
			quot = high_part;
		} else if (inst->op == IR_UDIV) {
			emit_binary(func,
				    out,
				    IR_LSHR,
				    IR_I64,
				    inst->result,
				    ir_opd_vreg(high_part),
				    ir_opd_imm((uint64_t)chosen_shift),
				    &inst->loc);
			return 1;
		} else {
			quot = emit_binary(func,
					   out,
					   IR_LSHR,
					   IR_I64,
					   0,
					   ir_opd_vreg(high_part),
					   ir_opd_imm((uint64_t)chosen_shift),
					   &inst->loc);
		}
	} else {
		divide_power(64U + max_shift, divisor, &q_high, &q_low, &rest);
		chosen_mult = q_low + 1U;
		high_part = emit_binary(func,
					out,
					IR_MULHU,
					IR_I64,
					0,
					inst->a[0],
					ir_opd_imm(chosen_mult),
					&inst->loc);
		diff = emit_binary(func,
				   out,
				   IR_SUB,
				   IR_I64,
				   0,
				   inst->a[0],
				   ir_opd_vreg(high_part),
				   &inst->loc);
		half = emit_binary(func,
				   out,
				   IR_LSHR,
				   IR_I64,
				   0,
				   ir_opd_vreg(diff),
				   ir_opd_imm(1U),
				   &inst->loc);
		sum = emit_binary(func,
				  out,
				  IR_ADD,
				  IR_I64,
				  0,
				  ir_opd_vreg(half),
				  ir_opd_vreg(high_part),
				  &inst->loc);
		if (inst->op == IR_UDIV) {
			emit_binary(func,
				    out,
				    IR_LSHR,
				    IR_I64,
				    inst->result,
				    ir_opd_vreg(sum),
				    ir_opd_imm((uint64_t)(max_shift - 1U)),
				    &inst->loc);
			return 1;
		}

		quot = emit_binary(func,
				   out,
				   IR_LSHR,
				   IR_I64,
				   0,
				   ir_opd_vreg(sum),
				   ir_opd_imm((uint64_t)(max_shift - 1U)),
				   &inst->loc);
	}

	/* Computes UREM as x - quot * d. */
	mul_back = emit_binary(func,
			       out,
			       IR_MUL,
			       IR_I64,
			       0,
			       ir_opd_vreg(quot),
			       ir_opd_imm(divisor),
			       &inst->loc);
	emit_binary(func,
		    out,
		    IR_SUB,
		    IR_I64,
		    inst->result,
		    inst->a[0],
		    ir_opd_vreg(mul_back),
		    &inst->loc);

	/* Succeeded: replaced the 64-bit unsigned operation. */
	return 1;
}

/* Rewrites 64-bit signed division or remainder using IR_MULHS. */
static int
rewrite_signed_i64(
	struct ir_func *func,
	struct zc_vec *out,
	const struct ir_inst *inst,
	uint64_t abs_divisor,
	uint64_t raw_divisor,
	int is_neg)
{
	unsigned ceil_log;
	uint64_t q_high;
	uint64_t q_low;
	uint64_t rest;
	uint64_t mult;
	ir_vreg high_part;
	ir_vreg shifted;
	ir_vreg sign_fix;
	ir_vreg quot;
	ir_vreg mul_back;

	/* Computes M = floor(2^(64 + l - 1) / a) + 1 (always < 2^64). */
	ceil_log = ceil_log2_u64(abs_divisor);
	divide_power(64U + ceil_log - 1U, abs_divisor, &q_high, &q_low, &rest);
	mult = q_low + 1U;

	/* Multiplies signed high; adds x when M >= 2^63 to compensate for signed M. */
	high_part = emit_binary(func,
				out,
				IR_MULHS,
				IR_I64,
				0,
				inst->a[0],
				ir_opd_imm(mult),
				&inst->loc);
	if ((mult >> 63) != 0) {
		high_part = emit_binary(func,
					out,
					IR_ADD,
					IR_I64,
					0,
					ir_opd_vreg(high_part),
					inst->a[0],
					&inst->loc);
	}

	/* Shifts right arithmetically by l - 1 and corrects toward zero for negative x. */
	shifted = emit_binary(func,
			      out,
			      IR_ASHR,
			      IR_I64,
			      0,
			      ir_opd_vreg(high_part),
			      ir_opd_imm((uint64_t)(ceil_log - 1U)),
			      &inst->loc);
	sign_fix = emit_binary(func,
			       out,
			       IR_ASHR,
			       IR_I64,
			       0,
			       inst->a[0],
			       ir_opd_imm(63U),
			       &inst->loc);

	if (inst->op == IR_SDIV && is_neg == 0) {
		emit_binary(func,
			    out,
			    IR_SUB,
			    IR_I64,
			    inst->result,
			    ir_opd_vreg(shifted),
			    ir_opd_vreg(sign_fix),
			    &inst->loc);
		return 1;
	}

	quot = emit_binary(func,
			   out,
			   IR_SUB,
			   IR_I64,
			   0,
			   ir_opd_vreg(shifted),
			   ir_opd_vreg(sign_fix),
			   &inst->loc);
	if (is_neg != 0) {
		if (inst->op == IR_SDIV) {
			emit_unary(func,
				   out,
				   IR_NEG,
				   IR_I64,
				   inst->result,
				   ir_opd_vreg(quot),
				   &inst->loc);
			return 1;
		}

		quot = emit_unary(func,
				  out,
				  IR_NEG,
				  IR_I64,
				  0,
				  ir_opd_vreg(quot),
				  &inst->loc);
	}

	/* Computes SREM as x - quot * d. */
	mul_back = emit_binary(func,
			       out,
			       IR_MUL,
			       IR_I64,
			       0,
			       ir_opd_vreg(quot),
			       ir_opd_imm(raw_divisor),
			       &inst->loc);
	emit_binary(func,
		    out,
		    IR_SUB,
		    IR_I64,
		    inst->result,
		    inst->a[0],
		    ir_opd_vreg(mul_back),
		    &inst->loc);

	/* Succeeded: replaced the 64-bit signed operation. */
	return 1;
}

/* Rewrites signed division or remainder by the minimum value -2^(N-1). */
static void
emit_signed_min_divisor(
	struct ir_func *func,
	struct zc_vec *out,
	const struct ir_inst *inst,
	unsigned width)
{
	uint64_t min_value;
	ir_vreg cmp;
	ir_vreg quot;
	ir_vreg shifted;

	/* Computes the bit pattern of -2^(N-1) at width bits. */
	min_value = zc_int_wrap((uint64_t)1U << (width - 1U), width, 0);

	/* For I32 quotient, the I32 equality result is already the final answer. */
	if (inst->op == IR_SDIV && inst->type == IR_I32) {
		emit_compare(func,
			     out,
			     IR_EQ,
			     inst->type,
			     inst->result,
			     inst->a[0],
			     ir_opd_imm(min_value),
			     &inst->loc);
		return;
	}

	/* Compares x against the minimum value; the result is 1 iff x == -2^(N-1). */
	cmp = emit_compare(func,
			   out,
			   IR_EQ,
			   inst->type,
			   0,
			   inst->a[0],
			   ir_opd_imm(min_value),
			   &inst->loc);

	/* Converts the I32 comparison result to the instruction's width. */
	if (inst->op == IR_SDIV) {
		if (inst->type == IR_I64) {
			emit_convert(func,
				     out,
				     IR_ZEXT,
				     IR_I64,
				     IR_I32,
				     inst->result,
				     ir_opd_vreg(cmp),
				     &inst->loc);
		} else {
			emit_convert(func,
				     out,
				     IR_TRUNC,
				     inst->type,
				     IR_I32,
				     inst->result,
				     ir_opd_vreg(cmp),
				     &inst->loc);
		}

		return;
	}

	/* Computes the quotient in type, shifts it to -2^(N-1), and subtracts from x for remainder. */
	if (inst->type == IR_I32) {
		quot = cmp;
	} else if (inst->type == IR_I64) {
		quot = emit_convert(func,
				    out,
				    IR_ZEXT,
				    IR_I64,
				    IR_I32,
				    0,
				    ir_opd_vreg(cmp),
				    &inst->loc);
	} else {
		quot = emit_convert(func,
				    out,
				    IR_TRUNC,
				    inst->type,
				    IR_I32,
				    0,
				    ir_opd_vreg(cmp),
				    &inst->loc);
	}

	shifted = emit_binary(func,
			      out,
			      IR_SHL,
			      inst->type,
			      0,
			      ir_opd_vreg(quot),
			      ir_opd_imm((uint64_t)(width - 1U)),
			      &inst->loc);
	emit_binary(func,
		    out,
		    IR_SUB,
		    inst->type,
		    inst->result,
		    inst->a[0],
		    ir_opd_vreg(shifted),
		    &inst->loc);
}

/* Computes 2^exponent / divisor one bit at a time without 128-bit or floating-point arithmetic. */
static void
divide_power(
	unsigned exponent,
	uint64_t divisor,
	uint64_t *high,
	uint64_t *low,
	uint64_t *rest)
{
	uint64_t q_high;
	uint64_t q_low;
	uint64_t rem;
	uint64_t bit;
	uint64_t carry;
	unsigned step;

	/* Shifts the dividend bits (1 followed by exponent zeros) into rem from the top. */
	q_high = 0;
	q_low = 0;
	rem = 0;
	for (step = 0; step <= exponent; step++) {
		bit = 0;
		if (step == 0)
			bit = 1U;

		carry = rem >> 63;
		rem = (rem << 1) | bit;

		q_high = (q_high << 1) | (q_low >> 63);
		q_low <<= 1;

		if (carry != 0 || rem >= divisor) {
			rem -= divisor;
			q_low |= 1U;
		}
	}

	/* Stores the 65-bit quotient and 64-bit remainder. */
	*high = q_high;
	*low = q_low;
	*rest = rem;
}

/* Returns floor(log2(value)) for a nonzero power of two. */
static unsigned
log2_u64(
	uint64_t value)
{
	unsigned bit;

	/* Shifts right until only the leading bit remains. */
	bit = 0;
	while (value > 1U) {
		value >>= 1;
		bit++;
	}

	/* Succeeded: reports the bit position of the single set bit. */
	return bit;
}

/* Returns ceil(log2(value)) for a value >= 2 that is not a power of two. */
static unsigned
ceil_log2_u64(
	uint64_t value)
{
	unsigned bit;

	/* Finds floor(log2(value)) and adds 1 since value is strictly above that power of two. */
	bit = 0;
	while (value > 1U) {
		value >>= 1;
		bit++;
	}

	/* Succeeded: reports ceil(log2(value)). */
	return bit + 1U;
}

/* Appends a zeroed instruction with op, type and loc to out. */
static struct ir_inst *
push_inst(
	struct zc_vec *out,
	enum ir_op op,
	enum ir_type type,
	const struct zc_loc *loc)
{
	struct ir_inst *inst;

	/* Allocates and clears the instruction slot. */
	inst = zc_vec_push(out);
	memset(inst, 0, sizeof(*inst));
	inst->op = op;
	inst->type = type;
	inst->loc = *loc;

	/* Succeeded: returns the new instruction for the caller to fill. */
	return inst;
}

/* Appends a binary instruction, allocating a fresh result register when result is 0. */
static ir_vreg
emit_binary(
	struct ir_func *func,
	struct zc_vec *out,
	enum ir_op op,
	enum ir_type type,
	ir_vreg result,
	struct ir_operand left,
	struct ir_operand right,
	const struct zc_loc *loc)
{
	struct ir_inst *inst;

	/* Allocates a temporary register when the caller did not supply the final destination. */
	if (result == 0)
		result = ir_vreg_new(func, type);

	/* Appends the binary instruction. */
	inst = push_inst(out, op, type, loc);
	inst->result = result;
	inst->a[0] = left;
	inst->a[1] = right;

	/* Succeeded: returns the register written by the instruction. */
	return result;
}

/* Appends a unary instruction, allocating a fresh result register when result is 0. */
static ir_vreg
emit_unary(
	struct ir_func *func,
	struct zc_vec *out,
	enum ir_op op,
	enum ir_type type,
	ir_vreg result,
	struct ir_operand value,
	const struct zc_loc *loc)
{
	struct ir_inst *inst;

	/* Allocates a temporary register when the caller did not supply the final destination. */
	if (result == 0)
		result = ir_vreg_new(func, type);

	/* Appends the unary instruction. */
	inst = push_inst(out, op, type, loc);
	inst->result = result;
	inst->a[0] = value;

	/* Succeeded: returns the register written by the instruction. */
	return result;
}

/* Appends an integer comparison, allocating an I32 result register when result is 0. */
static ir_vreg
emit_compare(
	struct ir_func *func,
	struct zc_vec *out,
	enum ir_cond cond,
	enum ir_type type,
	ir_vreg result,
	struct ir_operand left,
	struct ir_operand right,
	const struct zc_loc *loc)
{
	struct ir_inst *inst;

	/* Allocates a temporary I32 register when the caller did not supply the final destination. */
	if (result == 0)
		result = ir_vreg_new(func, IR_I32);

	/* Appends the comparison instruction. */
	inst = push_inst(out, IR_ICMP, type, loc);
	inst->cond = cond;
	inst->result = result;
	inst->a[0] = left;
	inst->a[1] = right;

	/* Succeeded: returns the register written by the comparison. */
	return result;
}

/* Appends a conversion instruction, allocating a fresh result register when result is 0. */
static ir_vreg
emit_convert(
	struct ir_func *func,
	struct zc_vec *out,
	enum ir_op op,
	enum ir_type to,
	enum ir_type from,
	ir_vreg result,
	struct ir_operand value,
	const struct zc_loc *loc)
{
	struct ir_inst *inst;

	/* Allocates a temporary register of the destination type when result is 0. */
	if (result == 0)
		result = ir_vreg_new(func, to);

	/* Appends the conversion instruction. */
	inst = push_inst(out, op, to, loc);
	inst->from_type = from;
	inst->result = result;
	inst->a[0] = value;

	/* Succeeded: returns the register written by the conversion. */
	return result;
}
