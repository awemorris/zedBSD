/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Strength reduction of integer division and remainder by constants.
 *
 * Rewrites integer SDIV, UDIV, SREM and UREM instructions whose right
 * operand is a constant immediate into shifts, masks and arithmetic.
 * Division by zero and signed division by -1 are left untouched so their
 * traps remain.  Because the IR is not in SSA form, intermediate values are
 * written to fresh registers and the original result register is written
 * only by the last instruction of the replacement sequence.
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "lib/zc.h"
#include "lib/zc_num.h"
#include "ir/ir.h"

static unsigned rewrite_block(const struct ir_module *module, struct ir_func *func, uint32_t block_number);
static int rewrite_inst(const struct ir_module *module, struct ir_func *func, struct zc_vec *out, const struct ir_inst *inst);
static int rewrite_unsigned_pow2(struct ir_func *func, struct zc_vec *out, const struct ir_inst *inst, uint64_t divisor);
static int rewrite_signed_pow2(struct ir_func *func, struct zc_vec *out, const struct ir_inst *inst, uint64_t abs_divisor, int is_neg);
static void emit_signed_min_divisor(struct ir_func *func, struct zc_vec *out, const struct ir_inst *inst, unsigned width);
static unsigned log2_u64(uint64_t value);
static struct ir_inst *push_inst(struct zc_vec *out, enum ir_op op, enum ir_type type, const struct zc_loc *loc);
static ir_vreg emit_binary(struct ir_func *func, struct zc_vec *out, enum ir_op op, enum ir_type type, ir_vreg result, struct ir_operand left, struct ir_operand right, const struct zc_loc *loc);
static ir_vreg emit_unary(struct ir_func *func, struct zc_vec *out, enum ir_op op, enum ir_type type, ir_vreg result, struct ir_operand value, const struct zc_loc *loc);
static ir_vreg emit_compare(struct ir_func *func, struct zc_vec *out, enum ir_cond cond, enum ir_type type, ir_vreg result, struct ir_operand left, struct ir_operand right, const struct zc_loc *loc);
static ir_vreg emit_convert(struct ir_func *func, struct zc_vec *out, enum ir_op op, enum ir_type to, enum ir_type from, ir_vreg result, struct ir_operand value, const struct zc_loc *loc);

/*
 * Rewrites constant integer divisions and remainders in func and returns how
 * many instructions were replaced.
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

/* Rebuilds one block with constant divisions and remainders replaced. */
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
	int rewritten;

	ZC_UNUSED_PARAMETER(module);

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

	is_signed = 0;
	if (inst->op == IR_SDIV || inst->op == IR_SREM)
		is_signed = 1;

	/* Unsigned division and remainder by powers of two. */
	if (is_signed == 0) {
		if ((divisor & (divisor - 1U)) == 0) {
			rewritten = rewrite_unsigned_pow2(func, out, inst, divisor);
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

	/* Non-power-of-two divisors are left unchanged at this stage. */
	return 0;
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
