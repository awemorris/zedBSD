/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Floating point for i386.
 *
 * Hardware floating point uses the x87 stack, which is empty between IR
 * instructions: each instruction loads its operands from their frame slots,
 * computes, and stores the result into the slot of its register, rounding to
 * the type's precision.  Software floating point has no x87 instruction; the
 * arithmetic has become calls before selection starts, and what is left to
 * the code generator is the negation, which flips a sign bit of an integer
 * register.
 *
 * A comparison leaves the x87 condition codes in the flags of the processor,
 * with the instruction that the CPU level allows: the Pentium Pro and later
 * compare into the flags directly, and the older processors store the x87
 * status word and load its condition bits with sahf.  Either way an
 * unordered pair sets the zero, parity and carry flags, so the conditions
 * that must be false for a NaN read the carry flag, and equality and
 * inequality also read the parity flag.
 *
 * A conversion to an integer truncates, which the default rounding mode of
 * the x87 does not: the control word is saved, set to round toward zero for
 * the one store, and restored.  A conversion between an integer and a float
 * goes through a slot, since the x87 loads an integer only from memory.
 */

#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "i386/i386.h"

/* The top bit of a word, which is the sign of a binary32 value and of the high word of a binary64 value, as the signed immediate an exclusive or takes. */
#define I386_X87_SIGN_WORD	(-2147483647L - 1L)

/* The alignment of a word, which a slot of this file has at least. */
#define I386_WORD			4U

/* The rounding-control bits of the x87 control word; both set means round toward zero. */
#define I386_X87_ROUND_TOWARD_ZERO	0x0c00

/* The layout of the scratch slot of a conversion to an integer: the saved control word, the one that truncates, and the stored integer. */
#define I386_X87_SAVED_CONTROL		0
#define I386_X87_TRUNCATING_CONTROL	2
#define I386_X87_STORED_INTEGER		8
#define I386_X87_CONVERT_SLOT_SIZE	16

static cg_reg i386_x87_new_register(struct i386_isel *isel);
static void i386_x87_emit0(struct i386_isel *isel, uint32_t opcode);
static void i386_x87_emit1(struct i386_isel *isel, uint32_t opcode, struct cg_operand first);
static void i386_x87_emit2(struct i386_isel *isel, uint32_t opcode, struct cg_operand first, struct cg_operand second);
static void i386_x87_emit3(struct i386_isel *isel, uint32_t opcode, struct cg_operand first, struct cg_operand second, struct cg_operand third);
static int64_t i386_x87_sign_extend(uint64_t value, unsigned size);
static int64_t i386_x87_word(uint64_t bits, unsigned size, unsigned word);
static struct cg_operand i386_x87_slot(const struct i386_isel *isel, ir_vreg vreg, unsigned size);
static struct cg_operand i386_x87_memory(struct i386_isel *isel, const struct ir_operand *operand, enum ir_type type);
static struct cg_operand i386_x87_integer_word(struct i386_isel *isel, const struct ir_operand *operand, enum ir_type type, unsigned word, int is_signed);
static cg_reg i386_x87_widen(struct i386_isel *isel, cg_reg source, unsigned size, int is_signed);
static void i386_x87_convert_to_float(struct i386_isel *isel, const struct ir_inst *inst);
static void i386_x87_convert_to_integer(struct i386_isel *isel, const struct ir_inst *inst);
static void i386_x87_convert_float(struct i386_isel *isel, const struct ir_inst *inst);
static void i386_x87_flags_from_compare(struct i386_isel *isel);
static void i386_x87_set_from_flags(struct i386_isel *isel, unsigned condition, cg_reg result);

/*
 * Lowers a floating-point arithmetic or negation instruction.
 *
 * The first operand is loaded onto the x87 stack, the arithmetic instruction
 * combines it with the second one in memory, and the result is stored with
 * the width of the type, which rounds it.  The instruction leaves the stack
 * empty.
 */
void
i386_x87_arith(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand first;
	struct cg_operand second;
	struct cg_operand result;
	unsigned size;
	int operation;

	size = ir_type_size(inst->type);
	first = i386_x87_memory(isel, &inst->a[0], inst->type);
	result = i386_x87_slot(isel, inst->result, size);

	/* A negation flips the sign of the value on the stack. */
	if (inst->op == IR_FNEG) {
		i386_x87_emit2(isel, I386_FLD, first, cg_opd_imm((int64_t)size, 4));
		i386_x87_emit0(isel, I386_FCHS);
		i386_x87_emit2(isel, I386_FSTP, result, cg_opd_imm((int64_t)size, 4));
		return;
	}

	/* The operation the arithmetic instruction performs: the stack top is its left side. */
	switch (inst->op) {
	case IR_FADD:
		operation = I386_FARITH_ADD;
		break;

	case IR_FSUB:
		operation = I386_FARITH_SUB;
		break;

	case IR_FMUL:
		operation = I386_FARITH_MUL;
		break;

	default:
		operation = I386_FARITH_DIV;
		break;
	}

	second = i386_x87_memory(isel, &inst->a[1], inst->type);
	i386_x87_emit2(isel, I386_FLD, first, cg_opd_imm((int64_t)size, 4));
	i386_x87_emit3(isel, I386_FARITH, cg_opd_imm((int64_t)operation, 4), second, cg_opd_imm((int64_t)size, 4));
	i386_x87_emit2(isel, I386_FSTP, result, cg_opd_imm((int64_t)size, 4));
}

/*
 * Lowers a floating-point comparison, fused with the branch that follows it when there is one.
 *
 * The two values are put on the x87 stack so that the compare instruction
 * sees the left side of the condition on top, and the flags then say "above"
 * when the left side is greater, "below" when it is less, "equal" when the two
 * are equal and all three when they are unordered.  A "less" condition is
 * the "greater" one with the operands exchanged, so that both are tested with
 * a condition that is false when the carry flag is set.  Equality needs the
 * parity flag too, as an unordered pair also sets the zero flag.
 */
void
i386_x87_compare(
	struct i386_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *next)
{
	struct cg_operand left;
	struct cg_operand right;
	struct cg_operand swap;
	struct cg_operand size_operand;
	cg_reg result;
	cg_reg second;
	unsigned condition;
	unsigned size;
	uint32_t true_block;
	uint32_t false_block;

	size = ir_type_size(inst->type);
	size_operand = cg_opd_imm((int64_t)size, 4);
	left = i386_x87_memory(isel, &inst->a[0], inst->type);
	right = i386_x87_memory(isel, &inst->a[1], inst->type);

	/* Picks the condition the flags are read with, and whether the operands are exchanged to reach it. */
	condition = I386_CC_A;
	switch (inst->cond) {
	case IR_FGT:
		condition = I386_CC_A;
		break;

	case IR_FGE:
		condition = I386_CC_AE;
		break;

	case IR_FLT:
		condition = I386_CC_A;
		swap = left;
		left = right;
		right = swap;
		break;

	case IR_FLE:
		condition = I386_CC_AE;
		swap = left;
		left = right;
		right = swap;
		break;

	case IR_FEQ:
		condition = I386_CC_E;
		break;

	case IR_FNE:
		condition = I386_CC_NE;
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "floating comparison with an integer condition");
		break;
	}

	/* The right side is loaded first so that the left side is on top of the stack. */
	i386_x87_emit2(isel, I386_FLD, right, size_operand);
	i386_x87_emit2(isel, I386_FLD, left, size_operand);
	i386_x87_flags_from_compare(isel);

	/* A fused branch jumps on the flags; the blocks follow the entry block. */
	if (next != NULL) {
		true_block = next->a[1].u.block + isel->block_base;
		false_block = next->a[2].u.block + isel->block_base;

		/* Equal and not unordered: an unordered pair is not equal, which the parity flag tells. */
		if (inst->cond == IR_FEQ) {
			i386_x87_emit2(isel, I386_JCC, cg_opd_imm(I386_CC_P, 4), cg_opd_block(false_block));
			i386_x87_emit2(isel, I386_JCC, cg_opd_imm(I386_CC_E, 4), cg_opd_block(true_block));
			i386_x87_emit1(isel, I386_JMP, cg_opd_block(false_block));
			return;
		}

		/* Not equal, or unordered. */
		if (inst->cond == IR_FNE) {
			i386_x87_emit2(isel, I386_JCC, cg_opd_imm(I386_CC_P, 4), cg_opd_block(true_block));
			i386_x87_emit2(isel, I386_JCC, cg_opd_imm(I386_CC_NE, 4), cg_opd_block(true_block));
			i386_x87_emit1(isel, I386_JMP, cg_opd_block(false_block));
			return;
		}

		i386_x87_emit2(isel, I386_JCC, cg_opd_imm((int64_t)condition, 4), cg_opd_block(true_block));
		i386_x87_emit1(isel, I386_JMP, cg_opd_block(false_block));
		return;
	}

	/* Any other comparison makes its 0 or 1 from the flags; the moves in between leave the flags alone. */
	result = isel->vreg_map[inst->result];
	i386_x87_set_from_flags(isel, condition, result);

	/* Equality also asks that the pair be ordered. */
	if (inst->cond == IR_FEQ) {
		second = i386_x87_new_register(isel);
		i386_x87_set_from_flags(isel, I386_CC_NP, second);
		i386_x87_emit2(isel, I386_AND, cg_opd_reg(result, 4), cg_opd_reg(second, 4));
	}

	/* Inequality also holds for an unordered pair. */
	if (inst->cond == IR_FNE) {
		second = i386_x87_new_register(isel);
		i386_x87_set_from_flags(isel, I386_CC_P, second);
		i386_x87_emit2(isel, I386_OR, cg_opd_reg(result, 4), cg_opd_reg(second, 4));
	}
}

/*
 * Lowers a conversion between integer and floating point, or between float and double.
 */
void
i386_x87_convert(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	/* An integer becomes a float through a slot and the integer load. */
	if (inst->op == IR_SITOFP || inst->op == IR_UITOFP) {
		i386_x87_convert_to_float(isel, inst);
		return;
	}

	/* A float becomes an integer through the truncating store and a slot. */
	if (inst->op == IR_FPTOSI || inst->op == IR_FPTOUI) {
		i386_x87_convert_to_integer(isel, inst);
		return;
	}

	/* The rest changes the width of a float. */
	i386_x87_convert_float(isel, inst);
}

/*
 * Lowers the negation of a software-floating value.
 *
 * A binary32 value is one register and a binary64 value is a pair of them;
 * the sign is the top bit of the only word or of the high word, and is
 * flipped with an exclusive or.
 */
void
i386_soft_fneg(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_pair source;
	struct cg_pair result;
	cg_reg source_register;
	cg_reg result_register;

	/* A binary32 value is one register. */
	if (inst->type == IR_F32) {
		result_register = isel->vreg_map[inst->result];

		/* A constant is negated here and moved in. */
		if (inst->a[0].kind == IR_OPD_IMM) {
			i386_x87_emit2(isel, I386_MOV, cg_opd_reg(result_register, 4), cg_opd_imm(i386_x87_sign_extend(inst->a[0].u.imm ^ 0x80000000UL, 4), 4));
			return;
		}

		source_register = isel->vreg_map[inst->a[0].u.vreg];
		if (source_register != result_register)
			i386_x87_emit2(isel, I386_MOV, cg_opd_reg(result_register, 4), cg_opd_reg(source_register, 4));

		i386_x87_emit2(isel, I386_XOR, cg_opd_reg(result_register, 4), cg_opd_imm(I386_X87_SIGN_WORD, 4));
		return;
	}

	/* A binary64 value is a pair: the low word is copied and the sign is in the high one. */
	result = cg_pair_of(&isel->pairs, inst->result);
	if (inst->a[0].kind == IR_OPD_IMM) {
		i386_x87_emit2(isel, I386_MOV, cg_opd_reg(result.low, 4), cg_opd_imm(i386_x87_word(inst->a[0].u.imm, 8, 0), 4));
		i386_x87_emit2(isel, I386_MOV, cg_opd_reg(result.high, 4), cg_opd_imm(i386_x87_sign_extend((inst->a[0].u.imm >> 32) ^ 0x80000000UL, 4), 4));
		return;
	}

	source = cg_pair_of(&isel->pairs, inst->a[0].u.vreg);
	if (source.low != result.low)
		i386_x87_emit2(isel, I386_MOV, cg_opd_reg(result.low, 4), cg_opd_reg(source.low, 4));

	if (source.high != result.high)
		i386_x87_emit2(isel, I386_MOV, cg_opd_reg(result.high, 4), cg_opd_reg(source.high, 4));

	i386_x87_emit2(isel, I386_XOR, cg_opd_reg(result.high, 4), cg_opd_imm(I386_X87_SIGN_WORD, 4));
}

/* Returns a new virtual register of the general class. */
static cg_reg
i386_x87_new_register(
	struct i386_isel *isel)
{
	cg_reg reg;

	/* Asks the function for the register. */
	reg = cg_vreg_new(isel->out, I386_CLASS_GPR);

	/* Succeeded: the new register. */
	return reg;
}

/* Appends an instruction without operands to the block being lowered. */
static void
i386_x87_emit0(
	struct i386_isel *isel,
	uint32_t opcode)
{
	struct cg_block *block;

	/* Finds the machine block and adds the instruction to it. */
	block = cg_block_at(isel->out, isel->current);
	cg_append(block, opcode, 0, NULL);
}

/* Appends an instruction of one operand to the block being lowered. */
static void
i386_x87_emit1(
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
i386_x87_emit2(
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
i386_x87_emit3(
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
i386_x87_sign_extend(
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

/* Returns word number word (0 is the low one) of a constant of size bytes as a signed 32-bit value. */
static int64_t
i386_x87_word(
	uint64_t bits,
	unsigned size,
	unsigned word)
{
	/* A value that fits one word is its sign extension. */
	if (size < 8)
		return i386_x87_sign_extend(bits, size);

	/* The two halves of a 64-bit value are the two words. */
	if (word == 0)
		return i386_x87_sign_extend(bits & 0xffffffffU, 4);

	return i386_x87_sign_extend((bits >> 32) & 0xffffffffU, 4);
}

/* Returns the slot a hardware-floating register lives in, accessed with the width of its type. */
static struct cg_operand
i386_x87_slot(
	const struct i386_isel *isel,
	ir_vreg vreg,
	unsigned size)
{
	/* A register of a floating type always has its slot. */
	if (isel->fp_slot[vreg] < 0)
		zc_internal_error(__FILE__, __LINE__, "floating register that has no slot");

	return cg_opd_slot((uint32_t)isel->fp_slot[vreg], 0, size);
}

/*
 * Returns the memory a floating operand is read from by an x87 instruction:
 * the slot of its register, or for a constant a slot of its own that the
 * constant is moved into.
 */
static struct cg_operand
i386_x87_memory(
	struct i386_isel *isel,
	const struct ir_operand *operand,
	enum ir_type type)
{
	struct cg_operand memory;
	uint32_t slot;
	unsigned size;
	unsigned word;

	size = ir_type_size(type);

	/* A register is in its slot. */
	if (operand->kind == IR_OPD_VREG)
		return i386_x87_slot(isel, operand->u.vreg, size);

	/* Anything else must be a constant: the instructions load only from memory. */
	if (operand->kind != IR_OPD_IMM)
		zc_internal_error(__FILE__, __LINE__, "floating operand that is neither a register nor a constant");

	slot = cg_slot_new(isel->out, 8, I386_WORD);
	for (word = 0;
	     word * 4 < size;
	     word++)
		i386_x87_emit2(isel, I386_MOV, cg_opd_slot(slot, 4 * (int64_t)word, 4), cg_opd_imm(i386_x87_word(operand->u.imm, size, word), 4));

	memory = cg_opd_slot(slot, 0, size);

	/* Succeeded: the slot that holds the constant. */
	return memory;
}

/*
 * Returns word number word of an integer operand as a register or a
 * constant, a narrow value extended to 32 bits by its signedness.
 */
static struct cg_operand
i386_x87_integer_word(
	struct i386_isel *isel,
	const struct ir_operand *operand,
	enum ir_type type,
	unsigned word,
	int is_signed)
{
	struct cg_pair pair;
	uint64_t bits;
	unsigned size;
	cg_reg wide;

	size = ir_type_size(type);

	/* A constant of 64 bits is cut in words. */
	if (operand->kind == IR_OPD_IMM && size == 8)
		return cg_opd_imm(i386_x87_word(operand->u.imm, 8, word), 4);

	/* A narrower constant is extended from its width: by its sign for a signed value, by zeros for an unsigned one. */
	if (operand->kind == IR_OPD_IMM) {
		bits = operand->u.imm;
		if (is_signed || size == 4)
			return cg_opd_imm(i386_x87_sign_extend(bits, size), 4);

		bits &= ((uint64_t)1 << (size * 8)) - 1;
		return cg_opd_imm((int64_t)bits, 4);
	}

	/* A 64-bit register is its pair. */
	if (size == 8) {
		pair = cg_pair_of(&isel->pairs, operand->u.vreg);
		if (word == 0)
			return cg_opd_reg(pair.low, 4);

		return cg_opd_reg(pair.high, 4);
	}

	/* A narrow register has undefined upper bits and is extended first. */
	if (size < 4) {
		wide = i386_x87_widen(isel, isel->vreg_map[operand->u.vreg], size, is_signed);
		return cg_opd_reg(wide, 4);
	}

	return cg_opd_reg(isel->vreg_map[operand->u.vreg], 4);
}

/* Widens a narrow integer register to 32 bits in a new register, by sign or zero extension. */
static cg_reg
i386_x87_widen(
	struct i386_isel *isel,
	cg_reg source,
	unsigned size,
	int is_signed)
{
	cg_reg wide;

	wide = i386_x87_new_register(isel);

	/* A half has a 16-bit register to extend from. */
	if (is_signed && size == 2) {
		i386_x87_emit2(isel, I386_MOVSX, cg_opd_reg(wide, 4), cg_opd_reg(source, 2));
		return wide;
	}

	/* A byte is extended by shifting it to the top and back or by clearing the bits above it, since a byte register is not always at hand. */
	i386_x87_emit2(isel, I386_MOV, cg_opd_reg(wide, 4), cg_opd_reg(source, 4));
	if (is_signed) {
		i386_x87_emit2(isel, I386_SHL, cg_opd_reg(wide, 4), cg_opd_imm((int64_t)(32 - size * 8), 1));
		i386_x87_emit2(isel, I386_SAR, cg_opd_reg(wide, 4), cg_opd_imm((int64_t)(32 - size * 8), 1));
	} else {
		i386_x87_emit2(isel, I386_AND, cg_opd_reg(wide, 4), cg_opd_imm((int64_t)(((uint64_t)1 << (size * 8)) - 1), 4));
	}

	/* Succeeded: the 32-bit register. */
	return wide;
}

/*
 * Lowers a signed or unsigned integer converted to a float.
 *
 * The integer is written to a slot and loaded from it with the integer load
 * of its width: 32 bits for a signed value of up to 32 bits, 64 bits for a
 * signed 64-bit value and for an unsigned 32-bit one, whose high word is zero
 * so that the load of 64 bits sees it as non-negative.  An unsigned 64-bit
 * value is a call that the lowering of runtime operations makes.
 */
static void
i386_x87_convert_to_float(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand source;
	uint32_t slot;
	unsigned from_size;
	unsigned to_size;
	unsigned load_size;
	int is_signed;

	from_size = ir_type_size(inst->from_type);
	to_size = ir_type_size(inst->type);
	is_signed = 0;
	if (inst->op == IR_SITOFP)
		is_signed = 1;

	/* No instruction loads an unsigned 64-bit integer. */
	if (!is_signed && from_size == 8) {
		zc_error(isel->diag, &inst->loc, "%s: unsigned 64-bit to floating is a call that the lowering of runtime operations makes", isel->out->name);
		return;
	}

	slot = cg_slot_new(isel->out, 8, I386_WORD);

	/* A 64-bit integer is stored word by word. */
	if (from_size == 8) {
		source = i386_x87_integer_word(isel, &inst->a[0], inst->from_type, 0, 1);
		i386_x87_emit2(isel, I386_MOV, cg_opd_slot(slot, 0, 4), source);
		source = i386_x87_integer_word(isel, &inst->a[0], inst->from_type, 1, 1);
		i386_x87_emit2(isel, I386_MOV, cg_opd_slot(slot, 4, 4), source);
		load_size = 8;
	} else {
		/* A narrower integer is one word; an unsigned one gets a zero high word and is loaded as 64 bits. */
		source = i386_x87_integer_word(isel, &inst->a[0], inst->from_type, 0, is_signed);
		i386_x87_emit2(isel, I386_MOV, cg_opd_slot(slot, 0, 4), source);
		load_size = 4;
		if (!is_signed) {
			i386_x87_emit2(isel, I386_MOV, cg_opd_slot(slot, 4, 4), cg_opd_imm(0, 4));
			load_size = 8;
		}
	}

	/* Loads the integer and stores it, rounded, in the register's slot. */
	i386_x87_emit2(isel, I386_FILD, cg_opd_slot(slot, 0, load_size), cg_opd_imm((int64_t)load_size, 4));
	i386_x87_emit2(isel, I386_FSTP, i386_x87_slot(isel, inst->result, to_size), cg_opd_imm((int64_t)to_size, 4));
}

/*
 * Lowers a float converted to a signed or unsigned integer.
 *
 * The control word is saved, rounding toward zero is set, the value is stored
 * as an integer, and the control word is restored, all around one slot.  A
 * signed result of up to 32 bits is stored as 32 bits.  An unsigned 32-bit
 * result and a signed 64-bit one are stored as 64 bits, the first because
 * every value of 0 to 2^32 - 1 fits a signed 64-bit integer, whose low word
 * is the answer.  An unsigned 64-bit result is a call that the lowering of
 * runtime operations makes.
 */
static void
i386_x87_convert_to_integer(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_pair pair;
	struct cg_operand source;
	cg_reg control;
	uint32_t slot;
	unsigned to_size;
	unsigned from_size;
	unsigned store_size;

	to_size = ir_type_size(inst->type);
	from_size = ir_type_size(inst->from_type);

	/* No instruction stores an unsigned 64-bit integer. */
	if (inst->op == IR_FPTOUI && to_size == 8) {
		zc_error(isel->diag, &inst->loc, "%s: floating to unsigned 64-bit is a call that the lowering of runtime operations makes", isel->out->name);
		return;
	}

	store_size = 4;
	if (to_size == 8 || inst->op == IR_FPTOUI)
		store_size = 8;

	source = i386_x87_memory(isel, &inst->a[0], inst->from_type);
	slot = cg_slot_new(isel->out, I386_X87_CONVERT_SLOT_SIZE, I386_WORD);

	/* Saves the control word and makes the one that truncates from it. */
	control = i386_x87_new_register(isel);
	i386_x87_emit1(isel, I386_FNSTCW, cg_opd_slot(slot, I386_X87_SAVED_CONTROL, 2));
	i386_x87_emit2(isel, I386_MOVZX, cg_opd_reg(control, 4), cg_opd_slot(slot, I386_X87_SAVED_CONTROL, 2));
	i386_x87_emit2(isel, I386_OR, cg_opd_reg(control, 4), cg_opd_imm(I386_X87_ROUND_TOWARD_ZERO, 4));
	i386_x87_emit2(isel, I386_MOV, cg_opd_slot(slot, I386_X87_TRUNCATING_CONTROL, 2), cg_opd_reg(control, 2));

	/* Stores the integer with the truncating control word, then goes back to the saved one. */
	i386_x87_emit1(isel, I386_FLDCW, cg_opd_slot(slot, I386_X87_TRUNCATING_CONTROL, 2));
	i386_x87_emit2(isel, I386_FLD, source, cg_opd_imm((int64_t)from_size, 4));
	i386_x87_emit2(isel, I386_FISTP, cg_opd_slot(slot, I386_X87_STORED_INTEGER, store_size), cg_opd_imm((int64_t)store_size, 4));
	i386_x87_emit1(isel, I386_FLDCW, cg_opd_slot(slot, I386_X87_SAVED_CONTROL, 2));

	/* A 64-bit result is its two words. */
	if (to_size == 8) {
		pair = cg_pair_of(&isel->pairs, inst->result);
		i386_x87_emit2(isel, I386_MOV, cg_opd_reg(pair.low, 4), cg_opd_slot(slot, I386_X87_STORED_INTEGER, 4));
		i386_x87_emit2(isel, I386_MOV, cg_opd_reg(pair.high, 4), cg_opd_slot(slot, I386_X87_STORED_INTEGER + 4, 4));
		return;
	}

	/* A narrower result is the low word; its upper bits are undefined anyway. */
	i386_x87_emit2(isel, I386_MOV, cg_opd_reg(isel->vreg_map[inst->result], 4), cg_opd_slot(slot, I386_X87_STORED_INTEGER, 4));
}

/*
 * Lowers a change between float and double: the value is loaded with the
 * width of the source and stored with the width of the result, which rounds
 * a double to a float and leaves a float exact in a double.
 */
static void
i386_x87_convert_float(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand source;
	unsigned from_size;
	unsigned to_size;

	from_size = ir_type_size(inst->from_type);
	to_size = ir_type_size(inst->type);
	source = i386_x87_memory(isel, &inst->a[0], inst->from_type);
	i386_x87_emit2(isel, I386_FLD, source, cg_opd_imm((int64_t)from_size, 4));
	i386_x87_emit2(isel, I386_FSTP, i386_x87_slot(isel, inst->result, to_size), cg_opd_imm((int64_t)to_size, 4));
}

/*
 * Compares the two values on the x87 stack, the left one on top, and leaves
 * the answer in the flags of the processor with both of them taken off.
 */
static void
i386_x87_flags_from_compare(
	struct i386_isel *isel)
{
	/* The Pentium Pro and later set the flags directly; the compare pops one value and the other is popped after it. */
	if ((isel->module->features & ZC_FEAT_X86_686) != 0) {
		i386_x87_emit1(isel, I386_FUCOMIP, cg_opd_imm(1, 4));
		i386_x87_emit0(isel, I386_FPOP);
		return;
	}

	/* The older processors compare into the status word, which is stored in ax and loaded into the flags; the compare pops both values. */
	i386_x87_emit0(isel, I386_FUCOMPP);
	i386_x87_emit1(isel, I386_FNSTSW_AX, cg_opd_reg(I386_EAX, 2));
	i386_x87_emit1(isel, I386_SAHF, cg_opd_reg(I386_EAX, 2));
}

/* Makes the 0 or 1 a condition of the flags gives in a register, through the byte of eax that every register file has. */
static void
i386_x87_set_from_flags(
	struct i386_isel *isel,
	unsigned condition,
	cg_reg result)
{
	i386_x87_emit2(isel, I386_SETCC, cg_opd_reg(I386_EAX, 1), cg_opd_imm((int64_t)condition, 4));
	i386_x87_emit2(isel, I386_MOVZX, cg_opd_reg(result, 4), cg_opd_reg(I386_EAX, 1));
}
