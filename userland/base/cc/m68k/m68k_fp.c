/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Floating point for m68k.
 *
 * Hardware floating point uses fp0 and fp1 only as the temporaries of one
 * instruction sequence: each IR instruction loads its operands from their
 * frame slots, computes, and stores the result into the slot of its
 * register, rounding to the type's precision.  The instructions are the set
 * the 68881, the 68882 and the 68040 share.  Software floating point has no
 * floating point instruction; the arithmetic has become calls before
 * selection starts, and what is left to the code generator is the negation,
 * which flips a sign bit of an integer register.
 *
 * The machine instructions of a sequence name the floating point registers
 * they use: the left side of an operation is fp0, which the sequence loaded,
 * and the instruction that reads the right side names only that side (a
 * frame slot, whose size says single or double precision, or fp1).  A
 * comparison leaves its answer in the floating point condition codes, which
 * the predicate of the instruction after it reads: a comparison involving a
 * NaN is unordered, so the predicates that must be false for a NaN are the
 * ordered ones and the one that must be true is "not equal".
 *
 * A conversion to an integer truncates, which the default rounding mode does
 * not: the control register is saved, set to round toward zero for the one
 * conversion, and restored.  The conversion of the smallest 32-bit integer
 * is done on a value one above it, since the 68040 refuses to convert a
 * value that is exactly that minimum when its software package is absent.
 */

#include <stdint.h>

#include "lib/zc.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "m68k/m68k.h"

/* The top bit of a word, which is the sign of a binary32 value and of the high word of a binary64 value, as the signed immediate an exclusive or takes. */
#define M68K_FP_SIGN_WORD		(-2147483647L - 1L)

/* The rounding mode field of the control register, which is bits 5 and 4: its mask, and round toward zero (01) in place. */
#define M68K_FP_ROUND_MASK		0x30L
#define M68K_FP_ROUND_TOWARD_ZERO	0x10L

/* The smallest 32-bit integer, the value a conversion to an integer is made one above. */
#define M68K_FP_INT_MINIMUM		(-2147483647L - 1L)

static cg_reg m68k_fp_new_register(struct m68k_isel *isel);
static void m68k_fp_emit0(struct m68k_isel *isel, uint32_t opcode);
static void m68k_fp_emit1(struct m68k_isel *isel, uint32_t opcode, struct cg_operand first);
static void m68k_fp_emit2(struct m68k_isel *isel, uint32_t opcode, struct cg_operand first, struct cg_operand second);
static int64_t m68k_fp_sign_extend(uint64_t value, unsigned size);
static struct cg_operand m68k_fp_slot(const struct m68k_isel *isel, ir_vreg vreg, unsigned size);
static struct cg_operand m68k_fp_memory(const struct m68k_isel *isel, const struct ir_operand *operand, enum ir_type type);
static struct cg_operand m68k_fp_integer(const struct m68k_isel *isel, const struct ir_operand *operand, enum ir_type type);
static void m68k_fp_convert_to_float(struct m68k_isel *isel, const struct ir_inst *inst);
static void m68k_fp_convert_to_integer(struct m68k_isel *isel, const struct ir_inst *inst);
static void m68k_fp_convert_float(struct m68k_isel *isel, const struct ir_inst *inst);

/*
 * Lowers a floating-point arithmetic or negation instruction.
 *
 * The first operand is loaded into fp0, the arithmetic instruction combines
 * it with the second one in memory, and the result is stored with the width
 * of the type, which rounds it.
 */
void
m68k_fp_arith(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand first;
	struct cg_operand second;
	struct cg_operand result;
	struct cg_operand accumulator;
	unsigned size;
	int operation;

	size = ir_type_size(inst->type);
	first = m68k_fp_memory(isel, &inst->a[0], inst->type);
	result = m68k_fp_slot(isel, inst->result, size);
	accumulator = cg_opd_reg(M68K_FP0, 4);

	/* A negation flips the sign of the value in fp0. */
	if (inst->op == IR_FNEG) {
		m68k_fp_emit2(isel, M68K_FMOVE, first, accumulator);
		m68k_fp_emit0(isel, M68K_FNEG);
		m68k_fp_emit2(isel, M68K_FMOVE, accumulator, result);
		return;
	}

	/* The operation the arithmetic instruction performs: fp0 is its left side. */
	switch (inst->op) {
	case IR_FADD:
		operation = M68K_FARITH_ADD;
		break;

	case IR_FSUB:
		operation = M68K_FARITH_SUB;
		break;

	case IR_FMUL:
		operation = M68K_FARITH_MUL;
		break;

	default:
		operation = M68K_FARITH_DIV;
		break;
	}

	second = m68k_fp_memory(isel, &inst->a[1], inst->type);
	m68k_fp_emit2(isel, M68K_FMOVE, first, accumulator);
	m68k_fp_emit2(isel, M68K_FARITH, cg_opd_imm((int64_t)operation, 4), second);
	m68k_fp_emit2(isel, M68K_FMOVE, accumulator, result);
}

/*
 * Lowers a floating-point comparison, fused with the branch that follows it when there is one.
 *
 * The left side is loaded into fp0 and compared with the right side in
 * memory; the condition codes then tell less, greater, equal or unordered.
 * Each IR condition has a predicate that reads them as the IR means it:
 * equality and the four orderings are false for a NaN (the ordered
 * predicates, which also do not signal), and inequality is true for it.
 */
void
m68k_fp_compare(
	struct m68k_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *next)
{
	struct cg_operand left;
	struct cg_operand right;
	cg_reg result;
	unsigned predicate;
	uint32_t true_block;
	uint32_t false_block;

	left = m68k_fp_memory(isel, &inst->a[0], inst->type);
	right = m68k_fp_memory(isel, &inst->a[1], inst->type);

	/* Picks the predicate that reads the condition codes as the condition means. */
	predicate = M68K_FCC_EQ;
	switch (inst->cond) {
	case IR_FEQ:
		predicate = M68K_FCC_EQ;
		break;

	case IR_FNE:
		predicate = M68K_FCC_NE;
		break;

	case IR_FLT:
		predicate = M68K_FCC_OLT;
		break;

	case IR_FLE:
		predicate = M68K_FCC_OLE;
		break;

	case IR_FGT:
		predicate = M68K_FCC_OGT;
		break;

	case IR_FGE:
		predicate = M68K_FCC_OGE;
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "floating comparison with an integer condition");
		break;
	}

	m68k_fp_emit2(isel, M68K_FMOVE, left, cg_opd_reg(M68K_FP0, 4));
	m68k_fp_emit1(isel, M68K_FCMP, right);

	/* A fused branch jumps on the condition codes; the blocks follow the entry block. */
	if (next != NULL) {
		true_block = next->a[1].u.block + isel->block_base;
		false_block = next->a[2].u.block + isel->block_base;
		m68k_fp_emit2(isel, M68K_FBCC, cg_opd_imm((int64_t)predicate, 4), cg_opd_block(true_block));
		m68k_fp_emit1(isel, M68K_BRA, cg_opd_block(false_block));
		return;
	}

	/* Any other comparison sets a byte from the condition codes and keeps its lowest bit. */
	result = isel->vreg_map[inst->result];
	m68k_fp_emit2(isel, M68K_FSCC, cg_opd_imm((int64_t)predicate, 4), cg_opd_reg(result, 1));
	m68k_fp_emit2(isel, M68K_AND, cg_opd_imm(1, 4), cg_opd_reg(result, 4));
}

/*
 * Lowers a conversion between integer and floating point, or between float and double.
 */
void
m68k_fp_convert(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	/* An integer becomes a float through fp0. */
	if (inst->op == IR_SITOFP || inst->op == IR_UITOFP) {
		m68k_fp_convert_to_float(isel, inst);
		return;
	}

	/* A float becomes an integer through fp0 with the control register set to truncate. */
	if (inst->op == IR_FPTOSI || inst->op == IR_FPTOUI) {
		m68k_fp_convert_to_integer(isel, inst);
		return;
	}

	/* The rest changes the width of a float. */
	m68k_fp_convert_float(isel, inst);
}

/*
 * Lowers the negation of a software-floating value.
 *
 * A binary32 value is one register and a binary64 value is a pair of them;
 * the sign is the top bit of the only word or of the high word, and is
 * flipped with an exclusive or.
 */
void
m68k_soft_fneg(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_pair source;
	struct cg_pair result;
	cg_reg source_register;
	cg_reg result_register;

	/* The IR holds no floating constant as an operand; a constant is made by an instruction of its own. */
	if (inst->a[0].kind != IR_OPD_VREG)
		zc_internal_error(__FILE__, __LINE__, "floating operand that is not a register");

	/* A binary32 value is one register. */
	if (inst->type == IR_F32) {
		result_register = isel->vreg_map[inst->result];
		source_register = isel->vreg_map[inst->a[0].u.vreg];
		if (source_register != result_register)
			m68k_fp_emit2(isel, M68K_MOVE, cg_opd_reg(source_register, 4), cg_opd_reg(result_register, 4));

		m68k_fp_emit2(isel, M68K_EOR, cg_opd_imm(M68K_FP_SIGN_WORD, 4), cg_opd_reg(result_register, 4));
		return;
	}

	/* A binary64 value is a pair: the low word is copied and the sign is in the high one. */
	result = cg_pair_of(&isel->pairs, inst->result);
	source = cg_pair_of(&isel->pairs, inst->a[0].u.vreg);
	if (source.low != result.low)
		m68k_fp_emit2(isel, M68K_MOVE, cg_opd_reg(source.low, 4), cg_opd_reg(result.low, 4));

	if (source.high != result.high)
		m68k_fp_emit2(isel, M68K_MOVE, cg_opd_reg(source.high, 4), cg_opd_reg(result.high, 4));

	m68k_fp_emit2(isel, M68K_EOR, cg_opd_imm(M68K_FP_SIGN_WORD, 4), cg_opd_reg(result.high, 4));
}

/* Returns a new virtual register of the data class. */
static cg_reg
m68k_fp_new_register(
	struct m68k_isel *isel)
{
	cg_reg reg;

	/* Asks the function for the register. */
	reg = cg_vreg_new(isel->out, M68K_CLASS_DATA);

	/* Succeeded: the new register. */
	return reg;
}

/* Appends an instruction without operands to the block being lowered. */
static void
m68k_fp_emit0(
	struct m68k_isel *isel,
	uint32_t opcode)
{
	struct cg_block *block;

	/* Finds the machine block and adds the instruction to it. */
	block = cg_block_at(isel->out, isel->current);
	cg_append(block, opcode, 0, NULL);
}

/* Appends an instruction of one operand to the block being lowered. */
static void
m68k_fp_emit1(
	struct m68k_isel *isel,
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
m68k_fp_emit2(
	struct m68k_isel *isel,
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

/* Extends the low size bytes (1, 2 or 4) of value to a signed 64-bit value. */
static int64_t
m68k_fp_sign_extend(
	uint64_t value,
	unsigned size)
{
	uint64_t mask;
	uint64_t sign;
	unsigned bits;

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

/* Returns the slot a hardware-floating register lives in, accessed with the width of its type. */
static struct cg_operand
m68k_fp_slot(
	const struct m68k_isel *isel,
	ir_vreg vreg,
	unsigned size)
{
	/* A register of a floating type always has its slot. */
	if (isel->fp_slot[vreg] < 0)
		zc_internal_error(__FILE__, __LINE__, "floating register that has no slot");

	return cg_opd_slot((uint32_t)isel->fp_slot[vreg], 0, size);
}

/* Returns the slot of the register a floating operand is, which the instructions of the FPU read in the width of its type. */
static struct cg_operand
m68k_fp_memory(
	const struct m68k_isel *isel,
	const struct ir_operand *operand,
	enum ir_type type)
{
	/* The IR holds no floating constant as an operand; a constant is made by an instruction of its own. */
	if (operand->kind != IR_OPD_VREG)
		zc_internal_error(__FILE__, __LINE__, "floating operand that is not a register");

	return m68k_fp_slot(isel, operand->u.vreg, ir_type_size(type));
}

/*
 * Returns an integer operand as the source of a move into a floating point
 * register: a register in the width of its type, which the move extends by
 * sign, or a constant extended to a long.
 */
static struct cg_operand
m68k_fp_integer(
	const struct m68k_isel *isel,
	const struct ir_operand *operand,
	enum ir_type type)
{
	unsigned size;

	size = ir_type_size(type);

	/* A constant is extended from its width and moved as a long. */
	if (operand->kind == IR_OPD_IMM)
		return cg_opd_imm(m68k_fp_sign_extend(operand->u.imm, size), 4);

	/* A register is read in the width of its type; the bytes above it are undefined. */
	return cg_opd_reg(isel->vreg_map[operand->u.vreg], size);
}

/*
 * Lowers a signed integer converted to a float.
 *
 * The integer is moved into fp0, which holds every 32-bit integer exactly,
 * and stored with the width of the result, which rounds it.  An unsigned
 * integer and a 64-bit integer are calls that the lowering of runtime
 * operations makes.
 */
static void
m68k_fp_convert_to_float(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand accumulator;
	unsigned from_size;
	unsigned to_size;

	from_size = ir_type_size(inst->from_type);
	to_size = ir_type_size(inst->type);

	/* No instruction converts an unsigned integer or a 64-bit one. */
	if (inst->op == IR_UITOFP || from_size == 8) {
		zc_error(isel->diag, &inst->loc, "%s: this conversion to floating is a call that the lowering of runtime operations makes", isel->out->name);
		return;
	}

	accumulator = cg_opd_reg(M68K_FP0, 4);
	m68k_fp_emit2(isel, M68K_FMOVE, m68k_fp_integer(isel, &inst->a[0], inst->from_type), accumulator);
	m68k_fp_emit2(isel, M68K_FMOVE, accumulator, m68k_fp_slot(isel, inst->result, to_size));
}

/*
 * Lowers a float converted to a signed integer of up to 32 bits.
 *
 * The control register is saved and set to round toward zero, and restored
 * after the conversion.  A value that is at most the smallest 32-bit integer
 * is converted one above it, and the one is taken off the result after, since
 * the conversion of that minimum itself is refused by the 68040 without its
 * software package.  A narrower result is the low part of the 32-bit one.
 * An unsigned result and a 64-bit one are calls that the lowering of runtime
 * operations makes.
 */
static void
m68k_fp_convert_to_integer(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand accumulator;
	struct cg_operand control;
	struct cg_operand saved_operand;
	struct cg_operand carried_operand;
	struct cg_operand result_operand;
	cg_reg saved;
	cg_reg truncating;
	cg_reg carried;
	unsigned to_size;

	to_size = ir_type_size(inst->type);

	/* No instruction converts to an unsigned integer or a 64-bit one. */
	if (inst->op == IR_FPTOUI || to_size == 8) {
		zc_error(isel->diag, &inst->loc, "%s: this conversion from floating is a call that the lowering of runtime operations makes", isel->out->name);
		return;
	}

	accumulator = cg_opd_reg(M68K_FP0, 4);
	control = cg_opd_reg(M68K_FPCR, 4);
	saved = m68k_fp_new_register(isel);
	truncating = m68k_fp_new_register(isel);
	carried = m68k_fp_new_register(isel);
	saved_operand = cg_opd_reg(saved, 4);
	carried_operand = cg_opd_reg(carried, 4);
	result_operand = cg_opd_reg(isel->vreg_map[inst->result], 4);

	/* Saves the control register and makes the one that rounds toward zero from it. */
	m68k_fp_emit2(isel, M68K_FMOVE_FPCR, control, saved_operand);
	m68k_fp_emit2(isel, M68K_MOVE, saved_operand, cg_opd_reg(truncating, 4));
	m68k_fp_emit2(isel, M68K_AND, cg_opd_imm(~M68K_FP_ROUND_MASK, 4), cg_opd_reg(truncating, 4));
	m68k_fp_emit2(isel, M68K_OR, cg_opd_imm(M68K_FP_ROUND_TOWARD_ZERO, 4), cg_opd_reg(truncating, 4));
	m68k_fp_emit2(isel, M68K_FMOVE_FPCR, cg_opd_reg(truncating, 4), control);

	/* Loads the value and finds out whether it is at most the smallest integer: the one to add is 1 then, else 0. */
	m68k_fp_emit2(isel, M68K_FMOVE, m68k_fp_memory(isel, &inst->a[0], inst->from_type), accumulator);
	m68k_fp_emit1(isel, M68K_FCMP, cg_opd_imm(M68K_FP_INT_MINIMUM, 4));
	m68k_fp_emit2(isel, M68K_FSCC, cg_opd_imm(M68K_FCC_OLE, 4), cg_opd_reg(carried, 1));
	m68k_fp_emit2(isel, M68K_AND, cg_opd_imm(1, 4), carried_operand);

	/* Adds the one in fp1, converts the sum and takes the one off the integer. */
	m68k_fp_emit2(isel, M68K_FMOVE, carried_operand, cg_opd_reg(M68K_FP1, 4));
	m68k_fp_emit2(isel, M68K_FARITH, cg_opd_imm(M68K_FARITH_ADD, 4), cg_opd_reg(M68K_FP1, 4));
	m68k_fp_emit2(isel, M68K_FMOVE, accumulator, result_operand);
	m68k_fp_emit2(isel, M68K_SUB, carried_operand, result_operand);

	/* Goes back to the control register the function had. */
	m68k_fp_emit2(isel, M68K_FMOVE_FPCR, saved_operand, control);
}

/*
 * Lowers a change between float and double: the value is loaded with the
 * width of the source and stored with the width of the result, which rounds
 * a double to a float and leaves a float exact in a double.
 */
static void
m68k_fp_convert_float(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand accumulator;
	unsigned to_size;

	to_size = ir_type_size(inst->type);
	accumulator = cg_opd_reg(M68K_FP0, 4);
	m68k_fp_emit2(isel, M68K_FMOVE, m68k_fp_memory(isel, &inst->a[0], inst->from_type), accumulator);
	m68k_fp_emit2(isel, M68K_FMOVE, accumulator, m68k_fp_slot(isel, inst->result, to_size));
}
