/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * riscv64 floating point: F and D instructions for float and double, and
 * binary128 long double in 16-byte slots through the C library's helper
 * functions.
 *
 * A float or double lives in a floating register.  Arithmetic and
 * conversions are single instructions with the dynamic rounding mode, except
 * a conversion to an integer, which rounds toward zero as C requires.  A
 * constant is made in an integer register and moved across (a float with
 * fmv.w.x, which fills the upper half of the register with ones so that the
 * single-precision instructions read it as a properly boxed value).  A
 * comparison writes 0 or 1 in an integer register: feq, flt and fle are
 * false for an unordered pair, so a greater-than swaps the operands of flt
 * and not-equal inverts feq.
 *
 * A long double never lives in a register: it is 16 bytes of a frame slot,
 * and an operation passes the two words of each operand in the integer
 * argument registers, calls the helper and stores the result words back.
 * A negation flips the sign bit in the slot and calls nothing.  The calls
 * are lowered by the common call lowering of the instruction selector, so
 * the registers follow the integer calling convention: a long double
 * travels in an even-odd pair of a registers.
 *
 * Values referenced: [RVISA] "F" and "D" Standard Extensions (the
 * instruction set, the rounding mode field, and the boxing of fmv.w.x);
 * [RVPSABI] "Integer Calling Convention" for the helper calls.
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ld/ld.h"
#include "riscv64/rv.h"

/* The sign bit of a binary128 value, which is bit 63 of its upper eight bytes. */
#define RV_F128_SIGN_BIT	((uint64_t)1 << 63)

/*
 * How one floating comparison condition is computed: the instruction (0
 * feq, 1 flt, 2 fle), whether the operands are swapped, and whether the
 * result is inverted.
 */
struct rv_fcmp_rule {
	unsigned char op;		/* 0 feq, 1 flt, 2 fle */
	unsigned char swap;
	unsigned char invert;
};

/*
 * FCMP condition -> rule, in enum ir_cond order from IR_FEQ.
 *
 * feq, flt and fle write 0 for an unordered pair.  Equal is feq; not-equal
 * is the inverse of feq, which is 1 for an unordered pair (C's !=); less is
 * flt and less-or-equal is fle; greater and greater-or-equal are flt and fle
 * with the operands swapped, since no instruction tests them directly.
 *
 * Values referenced: [RVISA] "D" Standard Extension, FEQ.D, FLT.D, FLE.D.
 */
static const struct rv_fcmp_rule rv_fcmp_rules[6] = {
	{ 0, 0, 0 },
	{ 0, 0, 1 },
	{ 1, 0, 0 },
	{ 2, 0, 0 },
	{ 1, 1, 0 },
	{ 2, 1, 0 }
};

/*
 * The comparison instruction by the rule's instruction (feq, flt, fle) and
 * the width (single, double).
 */
static const unsigned char rv_fcmp_opcodes[3][2] = {
	{ RV_FEQ_S, RV_FEQ_D },
	{ RV_FLT_S, RV_FLT_D },
	{ RV_FLE_S, RV_FLE_D }
};

/*
 * The conversion from an integer by the result width (single, double) and
 * the source kind: a signed word, an unsigned word, a signed doubleword, an
 * unsigned doubleword.
 */
static const unsigned char rv_int_to_fp_opcodes[2][4] = {
	{ RV_FCVT_S_W, RV_FCVT_S_WU, RV_FCVT_S_L, RV_FCVT_S_LU },
	{ RV_FCVT_D_W, RV_FCVT_D_WU, RV_FCVT_D_L, RV_FCVT_D_LU }
};

/*
 * The conversion to an integer by the source width (single, double) and the
 * result kind: a signed word, an unsigned word, a signed doubleword, an
 * unsigned doubleword.
 */
static const unsigned char rv_fp_to_int_opcodes[2][4] = {
	{ RV_FCVT_W_S, RV_FCVT_WU_S, RV_FCVT_L_S, RV_FCVT_LU_S },
	{ RV_FCVT_W_D, RV_FCVT_WU_D, RV_FCVT_L_D, RV_FCVT_LU_D }
};

/*
 * One binary128 helper by IR operation and types, a row of a constant table.
 *
 * An arithmetic row has F128 in both type columns.  A comparison row has
 * F128 in the source column and the IR condition in the result column.  A
 * conversion row names the source and result types, an integer of less than
 * 64 bits being written as I32 (the helper takes an int).
 */
struct rv_f128_helper {
	unsigned char ir_op;		/* enum ir_op, or a conversion key */
	unsigned char from_type;
	unsigned char to_type;
	const char *name;
};

/*
 * The binary128 helpers, ended by a row with no name.
 *
 * Values referenced: the function names of the tree's src/libc/compiler-runtime128.c.
 */
static const struct rv_f128_helper rv_f128_helpers[] = {
	{ IR_FADD, IR_F128, IR_F128, "__addtf3" },
	{ IR_FSUB, IR_F128, IR_F128, "__subtf3" },
	{ IR_FMUL, IR_F128, IR_F128, "__multf3" },
	{ IR_FDIV, IR_F128, IR_F128, "__divtf3" },
	{ IR_FCMP, IR_F128, IR_FEQ, "__eqtf2" },
	{ IR_FCMP, IR_F128, IR_FNE, "__netf2" },
	{ IR_FCMP, IR_F128, IR_FLT, "__lttf2" },
	{ IR_FCMP, IR_F128, IR_FLE, "__letf2" },
	{ IR_FCMP, IR_F128, IR_FGT, "__gttf2" },
	{ IR_FCMP, IR_F128, IR_FGE, "__getf2" },
	{ IR_FPEXT, IR_F32, IR_F128, "__extendsftf2" },
	{ IR_FPEXT, IR_F64, IR_F128, "__extenddftf2" },
	{ IR_FPTRUNC, IR_F128, IR_F32, "__trunctfsf2" },
	{ IR_FPTRUNC, IR_F128, IR_F64, "__trunctfdf2" },
	{ IR_SITOFP, IR_I32, IR_F128, "__floatsitf" },
	{ IR_SITOFP, IR_I64, IR_F128, "__floatditf" },
	{ IR_UITOFP, IR_I32, IR_F128, "__floatunsitf" },
	{ IR_UITOFP, IR_I64, IR_F128, "__floatunditf" },
	{ IR_FPTOSI, IR_F128, IR_I32, "__fixtfsi" },
	{ IR_FPTOSI, IR_F128, IR_I64, "__fixtfdi" },
	{ IR_FPTOUI, IR_F128, IR_I32, "__fixunstfsi" },
	{ IR_FPTOUI, IR_F128, IR_I64, "__fixunstfdi" },
	{ 0, 0, 0, NULL }
};

static void rv_fp_const(struct rv_isel *isel, const struct ir_inst *inst);
static void rv_fp_arith(struct rv_isel *isel, const struct ir_inst *inst);
static void rv_fp_neg(struct rv_isel *isel, const struct ir_inst *inst);
static void rv_fp_compare(struct rv_isel *isel, const struct ir_inst *inst, const struct ir_inst *branch);
static void rv_fp_int_to_fp(struct rv_isel *isel, const struct ir_inst *inst);
static void rv_fp_fp_to_int(struct rv_isel *isel, const struct ir_inst *inst);
static void rv_fp_resize(struct rv_isel *isel, const struct ir_inst *inst);
static void rv_fp_load_store(struct rv_isel *isel, const struct ir_inst *inst);
static void rv_f128_call(struct rv_isel *isel, const char *helper, const struct ir_operand *left, const struct ir_operand *right, enum ir_type left_type, enum ir_type result_type, ir_vreg result);
static void rv_f128_arith(struct rv_isel *isel, const struct ir_inst *inst);
static void rv_f128_compare(struct rv_isel *isel, const struct ir_inst *inst, const struct ir_inst *branch);
static void rv_f128_convert(struct rv_isel *isel, const struct ir_inst *inst);
static void rv_f128_copy_const(struct rv_isel *isel, const struct ir_inst *inst);
static uint32_t rv_runtime_symbol(struct rv_isel *isel, const char *name);

/* The helpers of this file that the design does not name. */
static void rv_fp_copy(struct rv_isel *isel, const struct ir_inst *inst);
static void rv_fp_branch(struct rv_isel *isel, unsigned condition, cg_reg left, cg_reg right, const struct ir_inst *branch);
static void rv_f128_invoke(struct rv_isel *isel, const char *helper, const struct cg_operand *values, const enum ir_type *types, unsigned count, enum ir_type result_type, cg_reg result, int32_t result_slot);
static void rv_f128_argument(struct rv_isel *isel, const struct ir_operand *operand, enum ir_type type, struct cg_operand *value, enum ir_type *passed);
static void rv_f128_negate(struct rv_isel *isel, const struct ir_inst *inst);
static void rv_f128_finish_compare(struct rv_isel *isel, const struct ir_inst *inst, const struct ir_inst *branch);
static const char *rv_f128_helper_name(unsigned ir_op, enum ir_type from_type, unsigned to_type);
static int32_t rv_f128_slot_of(const struct rv_isel *isel, const struct ir_operand *operand);
static struct cg_operand rv_f128_memory(int32_t slot, int64_t offset, unsigned size);
static cg_reg rv_fp_register(const struct rv_isel *isel, const struct ir_operand *operand);
static int64_t rv_fp_word(uint64_t value, unsigned size);

/*
 * Lowers one floating-point instruction: F and D instructions for F32 and F64, binary128 helper calls for F128.
 *
 * A comparison that fuses with the conditional branch after it writes the
 * branch as well, and the caller skips that branch.
 */
void
rv_fp_lower(
	struct rv_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *next)
{
	const struct ir_inst *branch;
	int is_wide;
	int fused;

	/* A long double is the type or the source type of the instructions that name it. */
	is_wide = (inst->type == IR_F128 || inst->from_type == IR_F128);

	/* Lowers the instruction by its operation; a register or a slot by the type. */
	switch (inst->op) {
	case IR_COPY:
		if (is_wide)
			rv_f128_copy_const(isel, inst);
		else
			rv_fp_copy(isel, inst);

		break;

	case IR_CONST:
		if (is_wide)
			rv_f128_copy_const(isel, inst);
		else
			rv_fp_const(isel, inst);

		break;

	case IR_LOAD:
	case IR_STORE:
		rv_fp_load_store(isel, inst);
		break;

	case IR_FADD:
	case IR_FSUB:
	case IR_FMUL:
	case IR_FDIV:
		if (is_wide)
			rv_f128_arith(isel, inst);
		else
			rv_fp_arith(isel, inst);

		break;

	case IR_FNEG:
		if (is_wide)
			rv_f128_arith(isel, inst);
		else
			rv_fp_neg(isel, inst);

		break;

	case IR_FCMP:
		/* A comparison that fuses with its branch writes the branch as well. */
		branch = NULL;
		fused = rv_branch_fused(isel, inst, next);
		if (fused)
			branch = next;

		if (is_wide)
			rv_f128_compare(isel, inst, branch);
		else
			rv_fp_compare(isel, inst, branch);

		break;

	case IR_SITOFP:
	case IR_UITOFP:
		if (is_wide)
			rv_f128_convert(isel, inst);
		else
			rv_fp_int_to_fp(isel, inst);

		break;

	case IR_FPTOSI:
	case IR_FPTOUI:
		if (is_wide)
			rv_f128_convert(isel, inst);
		else
			rv_fp_fp_to_int(isel, inst);

		break;

	case IR_FPEXT:
	case IR_FPTRUNC:
		if (is_wide)
			rv_f128_convert(isel, inst);
		else
			rv_fp_resize(isel, inst);

		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "not a floating-point operation");
		break;
	}
}

/* Returns the floating register of an operand that must be a register of the IR function. */
static cg_reg
rv_fp_register(
	const struct rv_isel *isel,
	const struct ir_operand *operand)
{
	cg_reg reg;

	/* A float or double is always a register of the IR function; its constants are instructions of their own. */
	if (operand->kind != IR_OPD_VREG)
		zc_internal_error(__FILE__, __LINE__, "floating operand that is not a register");

	reg = isel->vreg_map[operand->u.vreg];
	if (reg == CG_REG_NONE)
		zc_internal_error(__FILE__, __LINE__, "floating operand without a register");

	/* Succeeded: the register. */
	return reg;
}

/*
 * Returns the low size bytes of a value as a signed 64-bit number.
 *
 * The constant of a float is made as the sign extension of its 32 bits,
 * the form of a 32-bit integer in a register, which is the cheapest to make;
 * fmv.w.x reads only the low 32 bits.
 */
static int64_t
rv_fp_word(
	uint64_t value,
	unsigned size)
{
	uint64_t sign_bit;

	/* A full-width value is its own signed form. */
	if (size >= 8)
		return (int64_t)value;

	/* A narrower one keeps its low bits and extends the top one. */
	value &= ((uint64_t)1 << (size * 8)) - 1;
	sign_bit = (uint64_t)1 << (size * 8 - 1);
	if ((value & sign_bit) != 0)
		return (int64_t)value - (int64_t)(sign_bit << 1);

	return (int64_t)value;
}

/* Copies a float or double between floating registers. */
static void
rv_fp_copy(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;
	cg_reg source;
	uint32_t opcode;

	result = isel->vreg_map[inst->result];
	source = rv_fp_register(isel, &inst->a[0]);

	/* The move is the sign injection of the register with itself. */
	opcode = RV_FMV_D;
	if (inst->type == IR_F32)
		opcode = RV_FMV_S;

	rv_emit_rr(isel, opcode, result, source);
}

/* Lowers a floating constant: fmv from the zero register, or the bits made in an integer register. */
static void
rv_fp_const(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;
	cg_reg bits_register;
	uint64_t bits;
	unsigned size;
	uint32_t move;

	result = isel->vreg_map[inst->result];
	size = ir_type_size(inst->type);

	/* A float is the low 32 bits of the constant, a double all 64. */
	bits = inst->imm_low;
	if (size == 4)
		bits &= 0xffffffffU;

	move = RV_FMV_D_X;
	if (size == 4)
		move = RV_FMV_W_X;

	/* Positive zero has no bits set, and the zero register makes it. */
	if (bits == 0) {
		rv_emit_rr(isel, move, result, RV_ZERO);
		return;
	}

	/* Any other value is made in an integer register and moved across. */
	bits_register = rv_new_register(isel, RV_CLASS_GPR);
	rv_move_constant(isel, bits_register, rv_fp_word(bits, size));
	rv_emit_rr(isel, move, result, bits_register);
}

/* Lowers FP addition, subtraction, multiplication and division. */
static void
rv_fp_arith(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;
	cg_reg left;
	cg_reg right;
	uint32_t opcode;
	int is_double;

	result = isel->vreg_map[inst->result];
	left = rv_fp_register(isel, &inst->a[0]);
	right = rv_fp_register(isel, &inst->a[1]);
	is_double = (inst->type == IR_F64);

	/* The instruction is the operation's own in the width of the type. */
	switch (inst->op) {
	case IR_FADD:
		opcode = is_double ? RV_FADD_D : RV_FADD_S;
		break;

	case IR_FSUB:
		opcode = is_double ? RV_FSUB_D : RV_FSUB_S;
		break;

	case IR_FMUL:
		opcode = is_double ? RV_FMUL_D : RV_FMUL_S;
		break;

	default:
		opcode = is_double ? RV_FDIV_D : RV_FDIV_S;
		break;
	}

	/* The operands stay in the order written, so that a difference or a quotient has them the right way round. */
	rv_emit_rrr(isel, opcode, result, left, right);
}

/* Lowers floating negation with fsgnjn of the register with itself. */
static void
rv_fp_neg(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;
	cg_reg source;
	uint32_t opcode;

	result = isel->vreg_map[inst->result];
	source = rv_fp_register(isel, &inst->a[0]);

	opcode = RV_FNEG_D;
	if (inst->type == IR_F32)
		opcode = RV_FNEG_S;

	rv_emit_rr(isel, opcode, result, source);
}

/* Writes a conditional branch on two registers and the jump to the other block. */
static void
rv_fp_branch(
	struct rv_isel *isel,
	unsigned condition,
	cg_reg left,
	cg_reg right,
	const struct ir_inst *branch)
{
	struct cg_inst *jump;

	/* The branch goes to the true block on the condition. */
	jump = rv_append(isel, RV_BCC, 4);
	jump->op[0] = rv_imm_operand((int64_t)condition);
	jump->op[1] = rv_reg_operand(left);
	jump->op[2] = rv_reg_operand(right);
	jump->op[3] = cg_opd_block(rv_ir_block(isel, branch->a[1].u.block));

	/* Otherwise it goes to the false block. */
	rv_emit1(isel, RV_J, cg_opd_block(rv_ir_block(isel, branch->a[2].u.block)));
}

/* Lowers an FP comparison, fused with its branch when branch is not NULL. */
static void
rv_fp_compare(
	struct rv_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *branch)
{
	const struct rv_fcmp_rule *rule;
	cg_reg result;
	cg_reg left;
	cg_reg right;
	cg_reg swapped;
	unsigned width;

	if (inst->cond < IR_FEQ || inst->cond > IR_FGE)
		zc_internal_error(__FILE__, __LINE__, "floating comparison with an integer condition");

	rule = &rv_fcmp_rules[inst->cond - IR_FEQ];
	left = rv_fp_register(isel, &inst->a[0]);
	right = rv_fp_register(isel, &inst->a[1]);
	width = 0;
	if (inst->type == IR_F64)
		width = 1;

	/* A condition with no instruction of its own compares the other way round. */
	if (rule->swap) {
		swapped = left;
		left = right;
		right = swapped;
	}

	/* A fused comparison makes its 0 or 1 in a temporary that the branch tests. */
	if (branch != NULL) {
		result = rv_new_register(isel, RV_CLASS_GPR);
		rv_emit_rrr(isel, rv_fcmp_opcodes[rule->op][width], result, left, right);

		/* The inverted result is true when the instruction wrote 0. */
		if (rule->invert)
			rv_fp_branch(isel, RV_CC_EQ, result, RV_ZERO, branch);
		else
			rv_fp_branch(isel, RV_CC_NE, result, RV_ZERO, branch);

		return;
	}

	/* Any other comparison makes its 0 or 1 in the result. */
	result = isel->vreg_map[inst->result];
	rv_emit_rrr(isel, rv_fcmp_opcodes[rule->op][width], result, left, right);
	if (rule->invert)
		rv_emit_rri(isel, RV_XORI, result, result, 1);
}

/* Lowers integer to float or double. */
static void
rv_fp_int_to_fp(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;
	cg_reg source;
	unsigned width;
	unsigned kind;

	result = isel->vreg_map[inst->result];
	width = 0;
	if (inst->type == IR_F64)
		width = 1;

	/* A signed integer of at most 32 bits is its sign-extended register, which the word form reads from its low half. */
	if (inst->op == IR_SITOFP) {
		kind = 0;
		if (inst->from_type == IR_I64)
			kind = 2;

		source = rv_value(isel, &inst->a[0], inst->from_type);
		rv_emit_rr(isel, rv_int_to_fp_opcodes[width][kind], result, source);
		return;
	}

	/* An unsigned byte or halfword is extended with zeros first and then converted as a signed doubleword. */
	if (inst->from_type == IR_I8 || inst->from_type == IR_I16) {
		source = rv_zero_extended(isel, &inst->a[0], inst->from_type);
		rv_emit_rr(isel, rv_int_to_fp_opcodes[width][2], result, source);
		return;
	}

	/* An unsigned word or doubleword has a conversion of its own. */
	kind = 1;
	if (inst->from_type == IR_I64)
		kind = 3;

	source = rv_value(isel, &inst->a[0], inst->from_type);
	rv_emit_rr(isel, rv_int_to_fp_opcodes[width][kind], result, source);
}

/* Lowers float or double to integer, rounding toward zero. */
static void
rv_fp_fp_to_int(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;
	cg_reg source;
	unsigned width;
	unsigned kind;

	result = isel->vreg_map[inst->result];
	source = rv_fp_register(isel, &inst->a[0]);
	width = 0;
	if (inst->from_type == IR_F64)
		width = 1;

	/* A 64-bit result is a doubleword conversion; any other result is a word conversion, whose result is the sign extension of the 32 bits. */
	if (inst->op == IR_FPTOSI)
		kind = 0;
	else
		kind = 1;

	if (inst->type == IR_I64)
		kind += 2;

	rv_emit_rr(isel, rv_fp_to_int_opcodes[width][kind], result, source);

	/* A byte or halfword is put back into its canonical form. */
	if (inst->type == IR_I8 || inst->type == IR_I16)
		rv_canonicalize(isel, result, inst->type);
}

/* Lowers float to double and double to float. */
static void
rv_fp_resize(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;
	cg_reg source;
	uint32_t opcode;

	result = isel->vreg_map[inst->result];
	source = rv_fp_register(isel, &inst->a[0]);

	/* Widening makes a double from a float, narrowing the other way. */
	opcode = RV_FCVT_S_D;
	if (inst->op == IR_FPEXT)
		opcode = RV_FCVT_D_S;

	rv_emit_rr(isel, opcode, result, source);
}

/* Lowers loads and stores of floating values. */
static void
rv_fp_load_store(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand memory;
	struct cg_operand slot_memory;
	cg_reg base;
	cg_reg value;
	cg_reg bits;
	int64_t disp;
	int32_t slot;
	unsigned size;
	unsigned align;

	/* A long double is copied between the slot of its register and memory, two words at a time. */
	if (inst->type == IR_F128) {
		align = inst->align;
		if (align == 0)
			align = 8;

		memory = rv_object_address(isel, &inst->a[0], inst->offset, 16);
		if (inst->op == IR_LOAD) {
			slot_memory = rv_f128_memory(isel->f128_slot[inst->result], 0, 16);
			rv_copy_memory(isel, &slot_memory, &memory, 16, align);
		} else {
			slot_memory = rv_f128_memory(rv_f128_slot_of(isel, &inst->a[1]), 0, 16);
			rv_copy_memory(isel, &memory, &slot_memory, 16, align);
		}

		return;
	}

	size = ir_type_size(inst->type);

	/* A float or double whose alignment is less than its size goes through an integer register, which is read or written in pieces no wider than the alignment. */
	align = inst->align;
	if (align == 0)
		align = size;

	if (align < size) {
		memory = rv_object_address(isel, &inst->a[0], inst->offset, size);
		bits = rv_new_register(isel, RV_CLASS_GPR);
		if (inst->op == IR_LOAD) {
			rv_load_pieces(isel, bits, &memory, size, align);
			if (size == 4)
				rv_emit_rr(isel, RV_FMV_W_X, isel->vreg_map[inst->result], bits);
			else
				rv_emit_rr(isel, RV_FMV_D_X, isel->vreg_map[inst->result], bits);
			return;
		}

		value = rv_fp_register(isel, &inst->a[1]);
		if (size == 4)
			rv_emit_rr(isel, RV_FMV_X_W, bits, value);
		else
			rv_emit_rr(isel, RV_FMV_X_D, bits, value);

		rv_store_pieces(isel, &memory, bits, size, align);
		return;
	}

	rv_address(isel, &inst->a[0], inst->offset, &base, &disp, &slot);
	memory = rv_memory(base, disp, slot, size);

	/* A float or double is loaded into its register. */
	if (inst->op == IR_LOAD) {
		value = isel->vreg_map[inst->result];
		if (size == 4)
			rv_emit2(isel, RV_FLW, rv_reg_operand(value), memory);
		else
			rv_emit2(isel, RV_FLD, rv_reg_operand(value), memory);

		return;
	}

	/* Or stored from its register. */
	value = rv_fp_register(isel, &inst->a[1]);
	if (size == 4)
		rv_emit2(isel, RV_FSW, memory, rv_reg_operand(value));
	else
		rv_emit2(isel, RV_FSD, memory, rv_reg_operand(value));
}

/* Returns the module symbol of a runtime helper. */
static uint32_t
rv_runtime_symbol(
	struct rv_isel *isel,
	const char *name)
{
	uint32_t symbol;

	/* The module put the helper in when it was made. */
	symbol = ir_module_runtime_symbol(isel->module, name);

	/* Succeeded: the module symbol. */
	return symbol;
}

/*
 * Returns the name of the helper for an operation and its types.
 *
 * An integer of less than 64 bits is looked up as I32.  A comparison is
 * looked up by its condition in the place of the result type.
 */
static const char *
rv_f128_helper_name(
	unsigned ir_op,
	enum ir_type from_type,
	unsigned to_type)
{
	unsigned number;

	/* The helpers take an int unless they take a 64-bit integer. */
	if (from_type == IR_I8 || from_type == IR_I16)
		from_type = IR_I32;

	if (to_type == (unsigned)IR_I8 || to_type == (unsigned)IR_I16)
		to_type = (unsigned)IR_I32;

	/* Searches the table up to its terminating row. */
	for (number = 0;
	     rv_f128_helpers[number].name != NULL;
	     number++) {
		if (rv_f128_helpers[number].ir_op != ir_op)
			continue;

		if (rv_f128_helpers[number].from_type != (unsigned)from_type)
			continue;

		if (rv_f128_helpers[number].to_type != to_type)
			continue;

		return rv_f128_helpers[number].name;
	}

	zc_internal_error(__FILE__, __LINE__, "no binary128 helper for the operation");
	return NULL;
}

/* Returns the slot of the long double that a register operand names. */
static int32_t
rv_f128_slot_of(
	const struct rv_isel *isel,
	const struct ir_operand *operand)
{
	/* A long double is always a register of the IR function, kept in a slot. */
	if (operand->kind != IR_OPD_VREG || isel->f128_slot[operand->u.vreg] < 0)
		zc_internal_error(__FILE__, __LINE__, "long double operand without a slot");

	return isel->f128_slot[operand->u.vreg];
}

/* Returns the memory operand of bytes of a long double's slot. */
static struct cg_operand
rv_f128_memory(
	int32_t slot,
	int64_t offset,
	unsigned size)
{
	struct cg_operand memory;

	memory = cg_opd_slot((uint32_t)slot, offset, size);

	/* Succeeded: the memory operand. */
	return memory;
}

/*
 * Makes one argument of a helper call: where its value is and the type it travels as.
 *
 * A long double is the memory of its slot, a float or double its register,
 * and an integer a register that holds it in the form the calling
 * convention wants: a type narrower than 32 bits travels as an int, which
 * its sign-extended register already is.
 */
static void
rv_f128_argument(
	struct rv_isel *isel,
	const struct ir_operand *operand,
	enum ir_type type,
	struct cg_operand *value,
	enum ir_type *passed)
{
	cg_reg reg;

	*passed = type;

	/* A long double stays in its slot, from which the call lowering loads its two words. */
	if (type == IR_F128) {
		*value = rv_f128_memory(rv_f128_slot_of(isel, operand), 0, 16);
		return;
	}

	/* A float or double is in its register. */
	if (type == IR_F32 || type == IR_F64) {
		*value = rv_reg_operand(rv_fp_register(isel, operand));
		return;
	}

	/* An integer is in its canonical register, or is made in one. */
	if (type == IR_I8 || type == IR_I16)
		*passed = IR_I32;

	reg = rv_value(isel, operand, type);
	*value = rv_reg_operand(reg);
}

/*
 * Calls a binary128 helper with the arguments and the result through the call lowering.
 *
 * values and types describe the arguments as the call lowering reads them;
 * the result is a long double stored into result_slot, or a float, double
 * or integer moved into the register result, or nothing for a type of void.
 */
static void
rv_f128_invoke(
	struct rv_isel *isel,
	const char *helper,
	const struct cg_operand *values,
	const enum ir_type *types,
	unsigned count,
	enum ir_type result_type,
	cg_reg result,
	int32_t result_slot)
{
	struct rv_call_request request;
	const struct ir_agg *aggs[2];
	uint32_t symbol;

	aggs[0] = NULL;
	aggs[1] = NULL;

	/* The helper is a function of the module's runtime, called by its symbol. */
	symbol = rv_runtime_symbol(isel, helper);
	memset(&request, 0, sizeof(request));
	request.callee = cg_opd_sym(symbol + 1, 0, CG_REF_CALL);
	request.arg_count = count;
	request.types = types;
	request.aggs = aggs;
	request.values = values;
	request.ret_type = result_type;
	request.result = result;
	request.result_slot = result_slot;
	request.result_memory = cg_opd_none();

	/* The call is lowered like any other. */
	rv_emit_call(isel, &request);
}

/*
 * Calls a binary128 helper with a left operand and a right operand of the same type.
 *
 * The right operand is NULL when the helper takes one argument.  The result
 * goes where the IR register result lives: a long double into its slot, any
 * other type into its register.
 */
static void
rv_f128_call(
	struct rv_isel *isel,
	const char *helper,
	const struct ir_operand *left,
	const struct ir_operand *right,
	enum ir_type left_type,
	enum ir_type result_type,
	ir_vreg result)
{
	struct cg_operand values[2];
	enum ir_type types[2];
	cg_reg result_register;
	int32_t result_slot;
	unsigned count;

	/* The arguments are made in the order written, so that the left one is in the first registers. */
	count = 1;
	rv_f128_argument(isel, left, left_type, &values[0], &types[0]);
	if (right != NULL) {
		count = 2;
		rv_f128_argument(isel, right, left_type, &values[1], &types[1]);
	}

	/* A result nobody reads is dropped. */
	result_register = CG_REG_NONE;
	result_slot = -1;
	if (result != 0) {
		if (result_type == IR_F128)
			result_slot = isel->f128_slot[result];
		else
			result_register = isel->vreg_map[result];
	}

	rv_f128_invoke(isel, helper, values, types, count, result_type, result_register, result_slot);
}

/* Lowers binary128 arithmetic through the helpers, and negation by the sign bit. */
static void
rv_f128_arith(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	const char *helper;

	/* A negation calls nothing. */
	if (inst->op == IR_FNEG) {
		rv_f128_negate(isel, inst);
		return;
	}

	/* The left operand goes in a0 and a1 and the right in a2 and a3, so that a difference or a quotient has its operands the right way round. */
	helper = rv_f128_helper_name(inst->op, IR_F128, IR_F128);
	rv_f128_call(isel, helper, &inst->a[0], &inst->a[1], IR_F128, IR_F128, inst->result);
}

/*
 * Lowers binary128 negation by flipping the sign bit through memory.
 *
 * The lower eight bytes are copied and the upper eight, where bit 127 of the
 * format is the sign, have bit 63 exclusive-ored; no call is made.
 */
static void
rv_f128_negate(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand source;
	struct cg_operand destination;
	cg_reg low;
	cg_reg high;
	cg_reg mask;
	int32_t source_slot;
	int32_t result_slot;

	source_slot = rv_f128_slot_of(isel, &inst->a[0]);
	result_slot = isel->f128_slot[inst->result];

	/* The lower word is copied as it is. */
	low = rv_new_register(isel, RV_CLASS_GPR);
	source = rv_f128_memory(source_slot, 0, 8);
	destination = rv_f128_memory(result_slot, 0, 8);
	rv_emit2(isel, RV_LD, rv_reg_operand(low), source);
	rv_emit2(isel, RV_SD, destination, rv_reg_operand(low));

	/* The upper word comes with its sign bit flipped. */
	high = rv_new_register(isel, RV_CLASS_GPR);
	mask = rv_new_register(isel, RV_CLASS_GPR);
	source = rv_f128_memory(source_slot, 8, 8);
	destination = rv_f128_memory(result_slot, 8, 8);
	rv_emit2(isel, RV_LD, rv_reg_operand(high), source);
	rv_move_constant(isel, mask, (int64_t)RV_F128_SIGN_BIT);
	rv_emit_rrr(isel, RV_XOR, high, high, mask);
	rv_emit2(isel, RV_SD, destination, rv_reg_operand(high));
}

/*
 * Turns the status a comparison helper returned into the value of the condition, or the branch that tests it.
 *
 * The status is in the register of the IR result.  The helpers return
 * a value that is compared with zero by the condition itself, and return the
 * value that makes the test false for an unordered pair (except not-equal,
 * for which it is true).  Equal is zero, not-equal nonzero, less negative,
 * less-or-equal not positive, greater positive, greater-or-equal not
 * negative.
 */
static void
rv_f128_finish_compare(
	struct rv_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *branch)
{
	cg_reg status;

	status = isel->vreg_map[inst->result];

	/* A fused comparison branches on the status against zero; a test of a status that is not positive swaps the two. */
	if (branch != NULL) {
		switch (inst->cond) {
		case IR_FEQ:
			rv_fp_branch(isel, RV_CC_EQ, status, RV_ZERO, branch);
			break;

		case IR_FNE:
			rv_fp_branch(isel, RV_CC_NE, status, RV_ZERO, branch);
			break;

		case IR_FLT:
			rv_fp_branch(isel, RV_CC_LT, status, RV_ZERO, branch);
			break;

		case IR_FLE:
			rv_fp_branch(isel, RV_CC_GE, RV_ZERO, status, branch);
			break;

		case IR_FGT:
			rv_fp_branch(isel, RV_CC_LT, RV_ZERO, status, branch);
			break;

		default:
			rv_fp_branch(isel, RV_CC_GE, status, RV_ZERO, branch);
			break;
		}

		return;
	}

	/* Any other comparison makes its 0 or 1 in the result, in place of the status. */
	switch (inst->cond) {
	case IR_FEQ:
		rv_emit_rri(isel, RV_SLTIU, status, status, 1);
		break;

	case IR_FNE:
		rv_emit_rrr(isel, RV_SLTU, status, RV_ZERO, status);
		break;

	case IR_FLT:
		rv_emit_rrr(isel, RV_SLT, status, status, RV_ZERO);
		break;

	case IR_FLE:
		rv_emit_rri(isel, RV_SLTI, status, status, 1);
		break;

	case IR_FGT:
		rv_emit_rrr(isel, RV_SLT, status, RV_ZERO, status);
		break;

	default:
		rv_emit_rrr(isel, RV_SLT, status, status, RV_ZERO);
		rv_emit_rri(isel, RV_XORI, status, status, 1);
		break;
	}
}

/* Lowers a binary128 comparison through the helpers. */
static void
rv_f128_compare(
	struct rv_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *branch)
{
	const char *helper;

	if (inst->cond < IR_FEQ || inst->cond > IR_FGE)
		zc_internal_error(__FILE__, __LINE__, "floating comparison with an integer condition");

	/* The helper returns its status in a0, which is moved into the result register and tested against zero. */
	helper = rv_f128_helper_name(IR_FCMP, IR_F128, (unsigned)inst->cond);
	rv_f128_call(isel, helper, &inst->a[0], &inst->a[1], IR_F128, IR_I32, inst->result);
	rv_f128_finish_compare(isel, inst, branch);
}

/* Lowers conversions to and from binary128 through the helpers. */
static void
rv_f128_convert(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand value;
	enum ir_type passed;
	enum ir_type result_type;
	const char *helper;
	cg_reg source;

	/* Float or double to long double: the value goes in fa0. */
	if (inst->op == IR_FPEXT) {
		helper = rv_f128_helper_name(inst->op, inst->from_type, IR_F128);
		rv_f128_call(isel, helper, &inst->a[0], NULL, inst->from_type, IR_F128, inst->result);
		return;
	}

	/* Integer to long double: the value goes in a0, a byte or halfword extended by its sign or by zero. */
	if (inst->op == IR_SITOFP) {
		helper = rv_f128_helper_name(inst->op, inst->from_type, IR_F128);
		rv_f128_call(isel, helper, &inst->a[0], NULL, inst->from_type, IR_F128, inst->result);
		return;
	}

	if (inst->op == IR_UITOFP) {
		helper = rv_f128_helper_name(inst->op, inst->from_type, IR_F128);

		/* The canonical register of a byte or halfword has its sign extended, which would reach the helper as a negative number. */
		if (inst->from_type == IR_I8 || inst->from_type == IR_I16) {
			source = rv_zero_extended(isel, &inst->a[0], inst->from_type);
			value = rv_reg_operand(source);
			passed = IR_I32;
			rv_f128_invoke(isel, helper, &value, &passed, 1, IR_F128, CG_REG_NONE, isel->f128_slot[inst->result]);
			return;
		}

		rv_f128_call(isel, helper, &inst->a[0], NULL, inst->from_type, IR_F128, inst->result);
		return;
	}

	/* Long double to float or double: the result comes back in fa0. */
	if (inst->op == IR_FPTRUNC) {
		helper = rv_f128_helper_name(inst->op, IR_F128, inst->type);
		rv_f128_call(isel, helper, &inst->a[0], NULL, IR_F128, inst->type, inst->result);
		return;
	}

	/* Long double to an integer: the helper returns an int or a 64-bit integer in a0; a byte or halfword is put back into its canonical form. */
	result_type = IR_I32;
	if (inst->type == IR_I64)
		result_type = IR_I64;

	helper = rv_f128_helper_name(inst->op, IR_F128, result_type);
	rv_f128_call(isel, helper, &inst->a[0], NULL, IR_F128, result_type, inst->result);
	if (inst->type == IR_I8 || inst->type == IR_I16)
		rv_canonicalize(isel, isel->vreg_map[inst->result], inst->type);
}

/* Lowers a binary128 copy or constant into a slot. */
static void
rv_f128_copy_const(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand destination;
	struct cg_operand source;
	cg_reg word;
	uint64_t value;
	unsigned half;

	/* A copy moves the sixteen bytes between slots, eight at a time. */
	if (inst->op == IR_COPY) {
		destination = rv_f128_memory(isel->f128_slot[inst->result], 0, 16);
		source = rv_f128_memory(rv_f128_slot_of(isel, &inst->a[0]), 0, 16);
		rv_copy_memory(isel, &destination, &source, 16, 8);
		return;
	}

	/* A constant is stored word by word: the lower eight bytes of the object come first and the upper eight after, the order of a little endian store. */
	for (half = 0;
	     half < 2;
	     half++) {
		value = inst->imm_low;
		if (half == 1)
			value = inst->imm_high;

		destination = rv_f128_memory(isel->f128_slot[inst->result], (int64_t)(8 * half), 8);

		/* A word of zero is stored from the zero register. */
		if (value == 0) {
			rv_emit2(isel, RV_SD, destination, rv_reg_operand(RV_ZERO));
			continue;
		}

		word = rv_new_register(isel, RV_CLASS_GPR);
		rv_move_constant(isel, word, (int64_t)value);
		rv_emit2(isel, RV_SD, destination, rv_reg_operand(word));
	}
}
