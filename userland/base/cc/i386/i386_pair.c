/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The 64-bit integer operations of i386, written as instructions on the two
 * halves of a register pair: the carry and borrow chains of addition and
 * subtraction, the shifts by a constant count, the comparisons, and the
 * extensions from and truncations to 32 bits.  The operations that need a
 * helper call have been replaced by calls before selection starts.
 *
 * A carry or borrow chain is a flag-writing instruction on the low halves
 * followed by one that reads the flag on the high halves.  Only moves lie
 * between the two, since a move leaves the flags alone and so survives the
 * reloads that register allocation may insert there.  A constant is moved
 * into a register with a move, never with an exclusive or, for the same
 * reason.
 */

#include <stdint.h>

#include "lib/zc.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "i386/i386.h"

static cg_reg i386_pair_new_register(struct i386_isel *isel);
static void i386_pair_emit1(struct i386_isel *isel, uint32_t opcode, struct cg_operand first);
static void i386_pair_emit2(struct i386_isel *isel, uint32_t opcode, struct cg_operand first, struct cg_operand second);
static void i386_pair_emit3(struct i386_isel *isel, uint32_t opcode, struct cg_operand first, struct cg_operand second, struct cg_operand third);
static int64_t i386_pair_sign_extend(uint64_t value, unsigned size);
static struct cg_operand i386_pair_word(const struct i386_isel *isel, const struct ir_operand *operand, unsigned word);
static cg_reg i386_pair_half(const struct i386_isel *isel, ir_vreg vreg, unsigned word);
static void i386_pair_put(struct i386_isel *isel, cg_reg dst, struct cg_operand source);
static void i386_pair_chain(struct i386_isel *isel, uint32_t opcode, cg_reg result, struct cg_operand first, struct cg_operand second);
static cg_reg i386_pair_widen(struct i386_isel *isel, const struct ir_operand *operand, enum ir_type type, int is_signed);
static void i386_pair_finish_compare(struct i386_isel *isel, const struct ir_inst *inst, const struct ir_inst *branch, unsigned condition);

/*
 * Lowers a 64-bit ADD, SUB or NEG.
 *
 * The low halves are added or subtracted first, which leaves the carry or
 * the borrow in the flags; the high halves are then combined with it.  A
 * negation is the complement of the whole value plus one, which is a
 * negation of the low half, a carry into the high half and a negation of it.
 */
void
i386_pair_add(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand first_low;
	struct cg_operand first_high;
	struct cg_operand second_low;
	struct cg_operand second_high;
	cg_reg result_low;
	cg_reg result_high;
	uint32_t low_opcode;
	uint32_t high_opcode;

	result_low = i386_pair_half(isel, inst->result, 0);
	result_high = i386_pair_half(isel, inst->result, 1);
	first_low = i386_pair_word(isel, &inst->a[0], 0);
	first_high = i386_pair_word(isel, &inst->a[0], 1);

	/* A negation: the low half is negated, which sets the carry when it was not zero, and the carry is taken out of the high half. */
	if (inst->op == IR_NEG) {
		i386_pair_put(isel, result_low, first_low);
		i386_pair_put(isel, result_high, first_high);
		i386_pair_emit1(isel, I386_NEG, cg_opd_reg(result_low, 4));
		i386_pair_emit2(isel, I386_ADC, cg_opd_reg(result_high, 4), cg_opd_imm(0, 4));
		i386_pair_emit1(isel, I386_NEG, cg_opd_reg(result_high, 4));
		return;
	}

	/* The low halves use the plain instruction and the high halves the one that reads the carry or the borrow. */
	second_low = i386_pair_word(isel, &inst->a[1], 0);
	second_high = i386_pair_word(isel, &inst->a[1], 1);
	low_opcode = I386_ADD;
	high_opcode = I386_ADC;
	if (inst->op == IR_SUB) {
		low_opcode = I386_SUB;
		high_opcode = I386_SBB;
	}

	i386_pair_chain(isel, low_opcode, result_low, first_low, second_low);
	i386_pair_chain(isel, high_opcode, result_high, first_high, second_high);
}

/*
 * Lowers a 64-bit SHL, LSHR or ASHR by a constant count.
 *
 * A count below 32 moves bits across the halves with a double shift; a count
 * of 32 or more moves one half into the other and shifts what is left, and
 * the vacated half is zero (or the sign for an arithmetic right shift).
 */
void
i386_pair_shift_imm(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand first_low;
	struct cg_operand first_high;
	cg_reg result_low;
	cg_reg result_high;
	unsigned count;

	result_low = i386_pair_half(isel, inst->result, 0);
	result_high = i386_pair_half(isel, inst->result, 1);
	first_low = i386_pair_word(isel, &inst->a[0], 0);
	first_high = i386_pair_word(isel, &inst->a[0], 1);
	count = (unsigned)(inst->a[1].u.imm & 63U);

	/* A count below 32 keeps both halves and moves bits from one to the other. */
	if (count < 32) {
		i386_pair_put(isel, result_low, first_low);
		i386_pair_put(isel, result_high, first_high);

		/* A shift by nothing is the copy. */
		if (count == 0)
			return;

		if (inst->op == IR_SHL) {
			i386_pair_emit3(isel, I386_SHLD, cg_opd_reg(result_high, 4), cg_opd_reg(result_low, 4), cg_opd_imm((int64_t)count, 1));
			i386_pair_emit2(isel, I386_SHL, cg_opd_reg(result_low, 4), cg_opd_imm((int64_t)count, 1));
		} else {
			i386_pair_emit3(isel, I386_SHRD, cg_opd_reg(result_low, 4), cg_opd_reg(result_high, 4), cg_opd_imm((int64_t)count, 1));
			if (inst->op == IR_LSHR)
				i386_pair_emit2(isel, I386_SHR, cg_opd_reg(result_high, 4), cg_opd_imm((int64_t)count, 1));
			else
				i386_pair_emit2(isel, I386_SAR, cg_opd_reg(result_high, 4), cg_opd_imm((int64_t)count, 1));
		}

		return;
	}

	/* A left shift of 32 or more: the low half becomes the high half, shifted by the rest, and the low half is zero. */
	if (inst->op == IR_SHL) {
		i386_pair_put(isel, result_high, first_low);
		if (count > 32)
			i386_pair_emit2(isel, I386_SHL, cg_opd_reg(result_high, 4), cg_opd_imm((int64_t)(count - 32), 1));

		i386_pair_emit2(isel, I386_MOV, cg_opd_reg(result_low, 4), cg_opd_imm(0, 4));
		return;
	}

	/* A right shift of 32 or more: the high half becomes the low half, shifted by the rest. */
	i386_pair_put(isel, result_low, first_high);
	if (count > 32) {
		if (inst->op == IR_LSHR)
			i386_pair_emit2(isel, I386_SHR, cg_opd_reg(result_low, 4), cg_opd_imm((int64_t)(count - 32), 1));
		else
			i386_pair_emit2(isel, I386_SAR, cg_opd_reg(result_low, 4), cg_opd_imm((int64_t)(count - 32), 1));
	}

	/* The high half is zero, or the sign of the old high half for an arithmetic shift. */
	if (inst->op == IR_LSHR) {
		i386_pair_emit2(isel, I386_MOV, cg_opd_reg(result_high, 4), cg_opd_imm(0, 4));
		return;
	}

	i386_pair_put(isel, result_high, first_high);
	i386_pair_emit2(isel, I386_SAR, cg_opd_reg(result_high, 4), cg_opd_imm(31, 1));
}

/*
 * Lowers a 64-bit comparison, fused with the branch that follows it when there is one.
 *
 * Equality is the exclusive or of each pair of halves, or-ed together: zero
 * when the values are equal.  An order is the borrow out of the subtraction
 * of the whole values, which a compare of the low halves followed by a
 * subtract-with-borrow of the high halves leaves in the flags; a
 * "greater" condition is the "less" one with the operands exchanged.
 */
void
i386_pair_compare(
	struct i386_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *next)
{
	struct cg_operand first_low;
	struct cg_operand first_high;
	struct cg_operand second_low;
	struct cg_operand second_high;
	struct cg_operand swap;
	cg_reg low_work;
	cg_reg high_work;
	unsigned condition;
	int exchange;

	first_low = i386_pair_word(isel, &inst->a[0], 0);
	first_high = i386_pair_word(isel, &inst->a[0], 1);
	second_low = i386_pair_word(isel, &inst->a[1], 0);
	second_high = i386_pair_word(isel, &inst->a[1], 1);

	/* Picks the condition the flags will be read with, and whether the operands are exchanged to reach it. */
	exchange = 0;
	switch (inst->cond) {
	case IR_EQ:
		condition = I386_CC_E;
		break;

	case IR_NE:
		condition = I386_CC_NE;
		break;

	case IR_SLT:
		condition = I386_CC_L;
		break;

	case IR_SGT:
		condition = I386_CC_L;
		exchange = 1;
		break;

	case IR_SGE:
		condition = I386_CC_GE;
		break;

	case IR_SLE:
		condition = I386_CC_GE;
		exchange = 1;
		break;

	case IR_ULT:
		condition = I386_CC_B;
		break;

	case IR_UGT:
		condition = I386_CC_B;
		exchange = 1;
		break;

	case IR_UGE:
		condition = I386_CC_AE;
		break;

	case IR_ULE:
		condition = I386_CC_AE;
		exchange = 1;
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "64-bit comparison with a floating condition");
		condition = I386_CC_E;
		break;
	}

	/* Equality is symmetric, so a constant goes second where the instructions take it. */
	if ((inst->cond == IR_EQ || inst->cond == IR_NE) && first_low.kind == CG_OPD_IMM && second_low.kind != CG_OPD_IMM)
		exchange = 1;

	if (exchange) {
		swap = first_low;
		first_low = second_low;
		second_low = swap;
		swap = first_high;
		first_high = second_high;
		second_high = swap;
	}

	if (inst->cond == IR_EQ || inst->cond == IR_NE) {
		/* The halves differ in the bits where their exclusive or is set; the or of the two is zero when none differs. */
		low_work = i386_pair_new_register(isel);
		high_work = i386_pair_new_register(isel);
		i386_pair_put(isel, low_work, first_low);
		i386_pair_emit2(isel, I386_XOR, cg_opd_reg(low_work, 4), second_low);
		i386_pair_put(isel, high_work, first_high);
		i386_pair_emit2(isel, I386_XOR, cg_opd_reg(high_work, 4), second_high);
		i386_pair_emit2(isel, I386_OR, cg_opd_reg(low_work, 4), cg_opd_reg(high_work, 4));
	} else {
		/* The first operand of a compare is a register, so a constant low half goes to one. */
		if (first_low.kind == CG_OPD_IMM) {
			low_work = i386_pair_new_register(isel);
			i386_pair_put(isel, low_work, first_low);
			first_low = cg_opd_reg(low_work, 4);
		}

		/* Compares the low halves, then subtracts the high halves with the borrow; only the flags are kept. */
		high_work = i386_pair_new_register(isel);
		i386_pair_emit2(isel, I386_CMP, first_low, second_low);
		i386_pair_put(isel, high_work, first_high);
		i386_pair_emit2(isel, I386_SBB, cg_opd_reg(high_work, 4), second_high);
	}

	i386_pair_finish_compare(isel, inst, next, condition);
}

/*
 * Lowers a 64-bit SEXT, ZEXT or TRUNC.
 *
 * A source narrower than 32 bits is extended to 32 first; the high half of a
 * sign extension is the sign of the low half spread by an arithmetic shift,
 * and that of a zero extension is zero.
 */
void
i386_pair_extend(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand source;
	cg_reg result;
	cg_reg result_low;
	cg_reg result_high;
	cg_reg wide;
	unsigned from_size;
	uint64_t bits;
	int is_signed;

	/* A truncation keeps the low half. */
	if (inst->op == IR_TRUNC) {
		result = isel->vreg_map[inst->result];
		source = i386_pair_word(isel, &inst->a[0], 0);
		i386_pair_put(isel, result, source);
		return;
	}

	result_low = i386_pair_half(isel, inst->result, 0);
	result_high = i386_pair_half(isel, inst->result, 1);
	from_size = ir_type_size(inst->from_type);
	is_signed = 0;
	if (inst->op == IR_SEXT)
		is_signed = 1;

	/* A constant is extended here, and moved into the two halves. */
	if (inst->a[0].kind == IR_OPD_IMM) {
		bits = inst->a[0].u.imm;
		if (is_signed)
			bits = (uint64_t)i386_pair_sign_extend(bits, from_size);
		else
			bits &= ((uint64_t)1 << (from_size * 8)) - 1;

		i386_pair_emit2(isel, I386_MOV, cg_opd_reg(result_low, 4), cg_opd_imm(i386_pair_sign_extend(bits & 0xffffffffU, 4), 4));
		i386_pair_emit2(isel, I386_MOV, cg_opd_reg(result_high, 4), cg_opd_imm(i386_pair_sign_extend((bits >> 32) & 0xffffffffU, 4), 4));
		return;
	}

	/* A source narrower than a word is extended to one in a register of its own. */
	if (from_size < 4) {
		wide = i386_pair_widen(isel, &inst->a[0], inst->from_type, is_signed);
		source = cg_opd_reg(wide, 4);
	} else {
		source = cg_opd_reg(isel->vreg_map[inst->a[0].u.vreg], 4);
	}

	/* The low half is the source; the high half is its sign or zero. */
	i386_pair_put(isel, result_low, source);
	if (is_signed) {
		i386_pair_put(isel, result_high, source);
		i386_pair_emit2(isel, I386_SAR, cg_opd_reg(result_high, 4), cg_opd_imm(31, 1));
	} else {
		i386_pair_emit2(isel, I386_MOV, cg_opd_reg(result_high, 4), cg_opd_imm(0, 4));
	}
}

/* Returns a new virtual register of the general class. */
static cg_reg
i386_pair_new_register(
	struct i386_isel *isel)
{
	cg_reg reg;

	/* Asks the function for the register. */
	reg = cg_vreg_new(isel->out, I386_CLASS_GPR);

	/* Succeeded: the new register. */
	return reg;
}

/* Appends an instruction of one operand to the block being lowered. */
static void
i386_pair_emit1(
	struct i386_isel *isel,
	uint32_t opcode,
	struct cg_operand first)
{
	struct cg_block *block;
	struct cg_inst *inst;

	/* Finds the machine block and adds the instruction to it. */
	block = cg_block_at(isel->out, isel->current);
	inst = cg_append(block, opcode, 1, NULL);
	inst->op[0] = first;
}

/* Appends an instruction of two operands to the block being lowered. */
static void
i386_pair_emit2(
	struct i386_isel *isel,
	uint32_t opcode,
	struct cg_operand first,
	struct cg_operand second)
{
	struct cg_block *block;
	struct cg_inst *inst;

	/* Finds the machine block and adds the instruction to it. */
	block = cg_block_at(isel->out, isel->current);
	inst = cg_append(block, opcode, 2, NULL);
	inst->op[0] = first;
	inst->op[1] = second;
}

/* Appends an instruction of three operands to the block being lowered. */
static void
i386_pair_emit3(
	struct i386_isel *isel,
	uint32_t opcode,
	struct cg_operand first,
	struct cg_operand second,
	struct cg_operand third)
{
	struct cg_block *block;
	struct cg_inst *inst;

	/* Finds the machine block and adds the instruction to it. */
	block = cg_block_at(isel->out, isel->current);
	inst = cg_append(block, opcode, 3, NULL);
	inst->op[0] = first;
	inst->op[1] = second;
	inst->op[2] = third;
}

/* Extends the low size bytes of value to a signed 64-bit value. */
static int64_t
i386_pair_sign_extend(
	uint64_t value,
	unsigned size)
{
	uint64_t mask;
	uint64_t sign;
	unsigned bits;

	/* A full-width value is its own signed form. */
	if (size >= 8)
		return (int64_t)value;

	/* Keeps the low bits and extends the top one of them. */
	bits = size * 8;
	mask = ((uint64_t)1 << bits) - 1;
	sign = (uint64_t)1 << (bits - 1);
	value &= mask;
	if ((value & sign) != 0)
		return -(int64_t)((mask + 1) - value);

	/* Succeeded: the value is non-negative in its width. */
	return (int64_t)value;
}

/* Returns half number word (0 is the low one) of a 64-bit IR value as a register or a constant. */
static struct cg_operand
i386_pair_word(
	const struct i386_isel *isel,
	const struct ir_operand *operand,
	unsigned word)
{
	struct cg_operand value;
	uint64_t bits;

	/* A register of the function is its pair. */
	if (operand->kind == IR_OPD_VREG) {
		value = cg_opd_reg(i386_pair_half(isel, operand->u.vreg, word), 4);
		return value;
	}

	/* A constant is cut in two words, each a signed 32-bit value. */
	if (operand->kind != IR_OPD_IMM)
		zc_internal_error(__FILE__, __LINE__, "64-bit operand that is neither a register nor a constant");

	bits = operand->u.imm;
	if (word != 0)
		bits >>= 32;

	value = cg_opd_imm(i386_pair_sign_extend(bits & 0xffffffffU, 4), 4);

	/* Succeeded: the word of the constant. */
	return value;
}

/* Returns the register of half number word (0 is the low one) of a 64-bit IR register. */
static cg_reg
i386_pair_half(
	const struct i386_isel *isel,
	ir_vreg vreg,
	unsigned word)
{
	struct cg_pair pair;

	/* Looks the halves up in the map made for the function. */
	pair = cg_pair_of(&isel->pairs, vreg);
	if (word == 0)
		return pair.low;

	/* Succeeded: the high half. */
	return pair.high;
}

/* Puts a register or a constant into a register unless it is there already; a move leaves the flags alone. */
static void
i386_pair_put(
	struct i386_isel *isel,
	cg_reg dst,
	struct cg_operand source)
{
	/* A constant is moved in as an immediate. */
	if (source.kind == CG_OPD_IMM) {
		i386_pair_emit2(isel, I386_MOV, cg_opd_reg(dst, 4), source);
		return;
	}

	/* A register is moved unless it is the destination itself. */
	if (source.u.reg != dst)
		i386_pair_emit2(isel, I386_MOV, cg_opd_reg(dst, 4), cg_opd_reg(source.u.reg, 4));
}

/*
 * Lowers one half of a carry chain: copies the first operand into the result
 * and operates on it with the second.  When the second operand is the result
 * register itself, the operation is done in a new register and moved after.
 * Only moves are added, so the flags of the other half survive.
 */
static void
i386_pair_chain(
	struct i386_isel *isel,
	uint32_t opcode,
	cg_reg result,
	struct cg_operand first,
	struct cg_operand second)
{
	cg_reg target;
	int first_is_target;

	target = result;
	first_is_target = 0;
	if (first.kind == CG_OPD_REG && first.u.reg == result)
		first_is_target = 1;

	/* The copy of the first operand into the result would destroy a second operand that lives there. */
	if (second.kind == CG_OPD_REG && second.u.reg == result && !first_is_target)
		target = i386_pair_new_register(isel);

	/* Puts the first operand in the target unless it is there already, then operates on it. */
	i386_pair_put(isel, target, first);
	i386_pair_emit2(isel, opcode, cg_opd_reg(target, 4), second);

	/* Moves the answer to the result when it was made elsewhere. */
	if (target != result)
		i386_pair_emit2(isel, I386_MOV, cg_opd_reg(result, 4), cg_opd_reg(target, 4));
}

/* Widens a narrow integer to 32 bits in a new register, by sign or zero extension. */
static cg_reg
i386_pair_widen(
	struct i386_isel *isel,
	const struct ir_operand *operand,
	enum ir_type type,
	int is_signed)
{
	cg_reg wide;
	cg_reg source;
	unsigned size;

	size = ir_type_size(type);
	wide = i386_pair_new_register(isel);
	source = isel->vreg_map[operand->u.vreg];

	/* A half has a 16-bit register to extend from. */
	if (is_signed && size == 2) {
		i386_pair_emit2(isel, I386_MOVSX, cg_opd_reg(wide, 4), cg_opd_reg(source, 2));
		return wide;
	}

	/* A byte is extended by shifting it to the top and back or by clearing the bits above it, since a byte register is not always at hand. */
	i386_pair_emit2(isel, I386_MOV, cg_opd_reg(wide, 4), cg_opd_reg(source, 4));
	if (is_signed) {
		i386_pair_emit2(isel, I386_SHL, cg_opd_reg(wide, 4), cg_opd_imm((int64_t)(32 - size * 8), 1));
		i386_pair_emit2(isel, I386_SAR, cg_opd_reg(wide, 4), cg_opd_imm((int64_t)(32 - size * 8), 1));
	} else {
		i386_pair_emit2(isel, I386_AND, cg_opd_reg(wide, 4), cg_opd_imm((int64_t)(((uint64_t)1 << (size * 8)) - 1), 4));
	}

	/* Succeeded: the 32-bit register. */
	return wide;
}

/* Ends a comparison: a conditional jump pair when a branch is fused, else the 0 or 1 made from the flags. */
static void
i386_pair_finish_compare(
	struct i386_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *branch,
	unsigned condition)
{
	/* A fused branch jumps on the flags; the blocks follow the entry block. */
	if (branch != NULL) {
		i386_pair_emit2(isel, I386_JCC, cg_opd_imm((int64_t)condition, 4), cg_opd_block(branch->a[1].u.block + isel->block_base));
		i386_pair_emit1(isel, I386_JMP, cg_opd_block(branch->a[2].u.block + isel->block_base));
		return;
	}

	/* Any other comparison makes its 0 or 1 from the flags, through the byte of eax that every register file has. */
	i386_pair_emit2(isel, I386_SETCC, cg_opd_reg(I386_EAX, 1), cg_opd_imm((int64_t)condition, 4));
	i386_pair_emit2(isel, I386_MOVZX, cg_opd_reg(isel->vreg_map[inst->result], 4), cg_opd_reg(I386_EAX, 1));
}
