/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * x86_64 floating point: SSE scalar instructions for float and double, and
 * x87 for long double through memory (each operation loads its operands,
 * computes, and stores its result to a slot), so that no x87 register is
 * live between instructions.
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "x86_64/x64.h"

/*
 * The bits of the constants the lowering builds in registers.
 *
 * Values referenced: IEEE 754 binary32 and binary64 layouts.  2^63 has sign
 * 0, biased exponent 63 + 127 = 0xBE (binary32) or 63 + 1023 = 0x43E
 * (binary64) and a zero fraction, giving 0x5F000000 and
 * 0x43E0000000000000.  2^64 in binary32 has exponent 64 + 127 = 0xBF, giving
 * 0x5F800000.  The sign masks are the top bit of each format.
 */
#define X64_FP_F32_TWO_POW_63		0x5F000000UL
#define X64_FP_F32_TWO_POW_64		0x5F800000UL
#define X64_FP_F32_SIGN			0x80000000UL
#define X64_FP_F64_TWO_POW_63		(((uint64_t)0x43E00000UL << 32) | (uint64_t)0x00000000UL)
#define X64_FP_F64_SIGN			(((uint64_t)0x80000000UL << 32) | (uint64_t)0x00000000UL)

/*
 * The rounding control field of the x87 control word is bits 10 and 11, and
 * 11b selects rounding toward zero.
 *
 * Value referenced: [SDM1] Vol.1 8.1.5.3 and Table 4-9.
 */
#define X64_FP_ROUND_TOWARD_ZERO	0x0C00

/*
 * The imaginary part of a long double _Complex follows the real part, which
 * takes 16 bytes (the 10 bytes of the value and 6 of padding).
 *
 * Value referenced: [X64] 3.1.2 "Data Representation" (long double is 16 bytes, aligned to 16).
 */
#define X64_FP_COMPLEX_PART_OFFSET	16

/*
 * How one floating comparison condition is computed from ucomis flags:
 * whether to swap the operands, the first SETCC, the second SETCC (0xff
 * when one suffices) and whether the two combine with OR or AND.
 */
struct x64_fcmp_rule {
	unsigned char swap;
	unsigned char first;
	unsigned char second;	/* 0xff when one SETCC suffices */
	unsigned char combine_or;
};

/*
 * FCMP condition -> rule, in enum ir_cond order from IR_FEQ: FEQ, FNE, FLT,
 * FLE, FGT, FGE.
 *
 * UCOMISD and FUCOMI set ZF, PF, CF to 111 when unordered, 000 when the
 * first operand is greater, 001 when it is less and 100 when equal.  Equal
 * is therefore ZF set and PF clear; "not equal or unordered" is ZF clear or
 * PF set; "greater" (CF and ZF both clear) and "greater or equal" (CF clear)
 * are false when unordered.  A less-than is a greater-than with the operands
 * swapped.
 *
 * Values referenced: [SDM2] Vol.2 UCOMISD and UCOMISS pages (Operation), and
 * FCOMI/FUCOMI page (Table 3-24); condition codes from [SDM1] Vol.1
 * appendix B.
 */
static const struct x64_fcmp_rule x64_fcmp_rules[6] = {
	{ 0, X64_CC_E, X64_CC_NP, 0 },
	{ 0, X64_CC_NE, X64_CC_P, 1 },
	{ 1, X64_CC_A, 0xff, 0 },
	{ 1, X64_CC_AE, 0xff, 0 },
	{ 0, X64_CC_A, 0xff, 0 },
	{ 0, X64_CC_AE, 0xff, 0 }
};

static void x64_fp_const(struct x64_isel *isel, const struct ir_inst *inst);
static void x64_fp_arith_sse(struct x64_isel *isel, const struct ir_inst *inst);
static void x64_fp_neg_sse(struct x64_isel *isel, const struct ir_inst *inst);
static void x64_fp_compare_sse(struct x64_isel *isel, const struct ir_inst *inst, const struct ir_inst *branch);
static void x64_fp_int_to_sse(struct x64_isel *isel, const struct ir_inst *inst);
static void x64_fp_sse_to_int(struct x64_isel *isel, const struct ir_inst *inst);
static void x64_fp_sse_resize(struct x64_isel *isel, const struct ir_inst *inst);
static void x64_fp_x87_arith(struct x64_isel *isel, const struct ir_inst *inst);
static void x64_fp_x87_compare(struct x64_isel *isel, const struct ir_inst *inst, const struct ir_inst *branch);
static void x64_fp_x87_convert(struct x64_isel *isel, const struct ir_inst *inst);
static void x64_fp_x87_truncate_to_int(struct x64_isel *isel, int32_t source_slot, cg_reg result, unsigned size, int is_signed);
static void x64_fp_store_f80_constant(struct x64_isel *isel, int32_t slot, uint64_t low, uint64_t high);
static struct cg_inst *x64_fp_append(struct x64_isel *isel, uint32_t opcode, unsigned operand_count);
static void x64_fp_emit1(struct x64_isel *isel, uint32_t opcode, struct cg_operand first);
static void x64_fp_emit2(struct x64_isel *isel, uint32_t opcode, struct cg_operand first, struct cg_operand second);
static cg_reg x64_fp_new_register(struct x64_isel *isel, unsigned reg_class);
static uint32_t x64_fp_new_block(struct x64_isel *isel);
static uint32_t x64_fp_ir_block(const struct x64_isel *isel, uint32_t block);
static struct cg_operand x64_fp_temporary_slot(struct x64_isel *isel, unsigned size);
static struct cg_operand x64_fp_f80_operand(const struct x64_isel *isel, ir_vreg vreg);
static cg_reg x64_fp_xmm_register(const struct x64_isel *isel, const struct ir_operand *operand);
static cg_reg x64_fp_integer_register(struct x64_isel *isel, const struct ir_operand *operand, enum ir_type type);
static int64_t x64_fp_sign_extend(uint64_t value, unsigned size);
static void x64_fp_move_integer(struct x64_isel *isel, cg_reg dst, uint64_t value, unsigned size);
static int x64_fp_fused(const struct x64_isel *isel, const struct ir_inst *inst, const struct ir_inst *next);
static void x64_fp_finish_compare(struct x64_isel *isel, const struct ir_inst *inst, const struct x64_fcmp_rule *rule, const struct ir_inst *branch);
static const struct x64_fcmp_rule *x64_fp_compare_rule(const struct ir_inst *inst);
static void x64_fp_convert_integer(struct x64_isel *isel, enum ir_type type, cg_reg result, cg_reg source, unsigned source_size);
static cg_reg x64_fp_widen_integer(struct x64_isel *isel, const struct ir_inst *inst, unsigned *size);
static void x64_fp_unsigned64_to_sse(struct x64_isel *isel, const struct ir_inst *inst, cg_reg source);
static void x64_fp_sse_to_unsigned64(struct x64_isel *isel, const struct ir_inst *inst, cg_reg source);
static void x64_fp_x87_from_sse(struct x64_isel *isel, const struct ir_inst *inst);
static void x64_fp_x87_to_sse(struct x64_isel *isel, const struct ir_inst *inst);
static void x64_fp_x87_from_integer(struct x64_isel *isel, const struct ir_inst *inst);
static void x64_fp_x87_truncate_unsigned64(struct x64_isel *isel, struct cg_operand source, struct cg_operand old_word, cg_reg result);

/*
 * Lowers one floating-point instruction: SSE for F32 and F64, x87 through memory for F80.
 *
 * next is the instruction after inst in its block, or NULL.  A comparison
 * whose only user is the conditional branch next to it writes that branch
 * too, as the integer comparison does; the caller skips the branch then.
 */
void
x64_fp_lower(
	struct x64_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *next)
{
	const struct ir_inst *branch;
	int fused;

	/* A 128-bit format has no lowering on this target. */
	if (inst->type == IR_F128 || inst->from_type == IR_F128) {
		zc_error(isel->diag, &inst->loc, "%s: x86_64 has no lowering for a 128-bit floating type", isel->out->name);
		return;
	}

	/* Lowers the instruction by its operation, SSE or x87 by the type. */
	switch (inst->op) {
	case IR_CONST:
		if (inst->type == IR_F80)
			x64_fp_store_f80_constant(isel, isel->f80_slot[inst->result], inst->imm_low, inst->imm_high);
		else
			x64_fp_const(isel, inst);
		break;

	case IR_FADD:
	case IR_FSUB:
	case IR_FMUL:
	case IR_FDIV:
		if (inst->type == IR_F80)
			x64_fp_x87_arith(isel, inst);
		else
			x64_fp_arith_sse(isel, inst);
		break;

	case IR_FNEG:
		if (inst->type == IR_F80)
			x64_fp_x87_arith(isel, inst);
		else
			x64_fp_neg_sse(isel, inst);
		break;

	case IR_FCMP:
		/* A comparison that fuses with its branch writes the branch as well. */
		branch = NULL;
		fused = x64_fp_fused(isel, inst, next);
		if (fused)
			branch = next;

		if (inst->type == IR_F80)
			x64_fp_x87_compare(isel, inst, branch);
		else
			x64_fp_compare_sse(isel, inst, branch);
		break;

	case IR_SITOFP:
	case IR_UITOFP:
		if (inst->type == IR_F80)
			x64_fp_x87_convert(isel, inst);
		else
			x64_fp_int_to_sse(isel, inst);
		break;

	case IR_FPTOSI:
	case IR_FPTOUI:
		if (inst->from_type == IR_F80)
			x64_fp_x87_convert(isel, inst);
		else
			x64_fp_sse_to_int(isel, inst);
		break;

	case IR_FPEXT:
	case IR_FPTRUNC:
		if (inst->type == IR_F80 || inst->from_type == IR_F80)
			x64_fp_x87_convert(isel, inst);
		else
			x64_fp_sse_resize(isel, inst);
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "not a floating-point operation");
		break;
	}
}

/* Appends an instruction to the machine block being lowered. */
static struct cg_inst *
x64_fp_append(
	struct x64_isel *isel,
	uint32_t opcode,
	unsigned operand_count)
{
	struct cg_block *block;
	struct cg_inst *inst;

	/* Finds the machine block and adds the empty instruction to it. */
	block = cg_block_at(isel->out, isel->current);
	inst = cg_append(block, opcode, operand_count, NULL);

	/* Succeeded: the instruction, whose operands the caller fills. */
	return inst;
}

/* Appends an instruction of one operand. */
static void
x64_fp_emit1(
	struct x64_isel *isel,
	uint32_t opcode,
	struct cg_operand first)
{
	struct cg_inst *inst;

	/* Appends the instruction and sets its operand. */
	inst = x64_fp_append(isel, opcode, 1);
	inst->op[0] = first;
}

/* Appends an instruction of two operands. */
static void
x64_fp_emit2(
	struct x64_isel *isel,
	uint32_t opcode,
	struct cg_operand first,
	struct cg_operand second)
{
	struct cg_inst *inst;

	/* Appends the instruction and sets its operands. */
	inst = x64_fp_append(isel, opcode, 2);
	inst->op[0] = first;
	inst->op[1] = second;
}

/* Returns a new virtual register of a class. */
static cg_reg
x64_fp_new_register(
	struct x64_isel *isel,
	unsigned reg_class)
{
	cg_reg reg;

	/* Asks the function for the register. */
	reg = cg_vreg_new(isel->out, reg_class);

	/* Succeeded: the new register. */
	return reg;
}

/* Appends an empty machine block and returns its number. */
static uint32_t
x64_fp_new_block(
	struct x64_isel *isel)
{
	struct cg_block *block;

	/* Asks the function for the block. */
	block = cg_block_new(isel->out);

	/* Succeeded: the number of the new block. */
	return block->index;
}

/* Returns the machine block of an IR block. */
static uint32_t
x64_fp_ir_block(
	const struct x64_isel *isel,
	uint32_t block)
{
	/* The entry block comes first, so every IR block moves up by the base. */
	return block + isel->block_base;
}

/* Returns a memory operand over a new frame slot of size bytes, for a value that passes between the integer, SSE and x87 units. */
static struct cg_operand
x64_fp_temporary_slot(
	struct x64_isel *isel,
	unsigned size)
{
	struct cg_operand memory;
	uint32_t slot;

	/* The slot is aligned to its own size, which every access here is. */
	slot = cg_slot_new(isel->out, size, size);
	memory = cg_opd_slot(slot, 0, size);

	/* Succeeded: the memory of the new slot. */
	return memory;
}

/* Returns the memory operand of the slot that holds a long double register of the IR function. */
static struct cg_operand
x64_fp_f80_operand(
	const struct x64_isel *isel,
	ir_vreg vreg)
{
	struct cg_operand memory;

	/* A long double has no register, only a frame slot. */
	if (isel->f80_slot[vreg] < 0)
		zc_internal_error(__FILE__, __LINE__, "long double operand without a slot");

	memory = cg_opd_slot((uint32_t)isel->f80_slot[vreg], 0, 10);

	/* Succeeded: the ten bytes of the value. */
	return memory;
}

/* Returns the XMM register that holds a float or double operand. */
static cg_reg
x64_fp_xmm_register(
	const struct x64_isel *isel,
	const struct ir_operand *operand)
{
	cg_reg reg;

	/* A floating value is always a register of the function; there is no floating immediate. */
	if (operand->kind != IR_OPD_VREG)
		zc_internal_error(__FILE__, __LINE__, "floating operand that is not a register");

	reg = isel->vreg_map[operand->u.vreg];
	if (reg == CG_REG_NONE)
		zc_internal_error(__FILE__, __LINE__, "floating operand without a register");

	/* Succeeded: the register of the value. */
	return reg;
}

/* Extends the low size bytes of value to a signed 64-bit value. */
static int64_t
x64_fp_sign_extend(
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

/* Moves an integer constant into a register with the shortest form. */
static void
x64_fp_move_integer(
	struct x64_isel *isel,
	cg_reg dst,
	uint64_t value,
	unsigned size)
{
	int64_t signed_value;

	/* The constant as the signed value of the width. */
	signed_value = x64_fp_sign_extend(value, size);

	/* A 64-bit constant outside the sign-extended 32-bit range needs the long form. */
	if (size == 8 && (signed_value < -2147483647 - 1 || signed_value > 2147483647)) {
		x64_fp_emit2(isel, X64_MOVABS, cg_opd_reg(dst, 8), cg_opd_imm(signed_value, 8));
		return;
	}

	/* Any other constant is an immediate move. */
	x64_fp_emit2(isel, X64_MOV, cg_opd_reg(dst, size), cg_opd_imm(signed_value, size));
}

/* Returns the general register that holds an integer operand, moving a constant into a new one. */
static cg_reg
x64_fp_integer_register(
	struct x64_isel *isel,
	const struct ir_operand *operand,
	enum ir_type type)
{
	cg_reg reg;

	/* A register of the function is used as it is. */
	if (operand->kind == IR_OPD_VREG)
		return isel->vreg_map[operand->u.vreg];

	/* Nothing else is an integer value here. */
	if (operand->kind != IR_OPD_IMM)
		zc_internal_error(__FILE__, __LINE__, "integer operand that is neither register nor constant");

	/* A constant goes into a new register of its width. */
	reg = x64_fp_new_register(isel, X64_CLASS_GPR);
	x64_fp_move_integer(isel, reg, operand->u.imm, ir_type_size(type));

	/* Succeeded: the register that holds the constant. */
	return reg;
}

/*
 * Tells whether a comparison and the conditional branch after it become one
 * compare and jumps: the branch tests nothing but the comparison's result,
 * and that result has no other use.  It is the same rule that the integer
 * comparison and the block loop apply.
 */
static int
x64_fp_fused(
	const struct x64_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *next)
{
	/* Only the branch right after the comparison fuses. */
	if (next == NULL)
		return 0;

	if (next->op != IR_CBR)
		return 0;

	/* The branch must read exactly the comparison's result. */
	if (inst->result == 0)
		return 0;

	if (next->a[0].kind != IR_OPD_VREG)
		return 0;

	if (next->a[0].u.vreg != inst->result)
		return 0;

	/* Nothing else may read the result, since no register holds it. */
	if (isel->use_count[inst->result] != 1)
		return 0;

	/* Succeeded: one compare and jumps. */
	return 1;
}

/* Returns the rule of the comparison's floating condition. */
static const struct x64_fcmp_rule *
x64_fp_compare_rule(
	const struct ir_inst *inst)
{
	/* A floating comparison carries one of the six floating conditions. */
	if ((unsigned)inst->cond < (unsigned)IR_FEQ || (unsigned)inst->cond > (unsigned)IR_FGE)
		zc_internal_error(__FILE__, __LINE__, "floating comparison with an integer condition");

	/* Succeeded: the row of the condition. */
	return &x64_fcmp_rules[(unsigned)inst->cond - (unsigned)IR_FEQ];
}

/*
 * Writes what follows a floating comparison: the branch when the comparison
 * fused with one, otherwise the 0 or 1 result.
 *
 * A rule with two conditions combines them with AND (equal: ZF set and PF
 * clear) or OR (not equal: ZF clear or PF set).  The jumps of a fused
 * branch do the same: an AND that fails in either condition goes to the false
 * block, an OR that holds in either goes to the true block.
 */
static void
x64_fp_finish_compare(
	struct x64_isel *isel,
	const struct ir_inst *inst,
	const struct x64_fcmp_rule *rule,
	const struct ir_inst *branch)
{
	cg_reg flag;
	cg_reg other;
	uint32_t true_block;
	uint32_t false_block;

	/* A fused branch jumps on the flags. */
	if (branch != NULL) {
		true_block = x64_fp_ir_block(isel, branch->a[1].u.block);
		false_block = x64_fp_ir_block(isel, branch->a[2].u.block);

		/* One condition decides: jump when it holds, else fall to the false block. */
		if (rule->second == 0xff) {
			x64_fp_emit2(isel, X64_JCC, cg_opd_imm((int64_t)rule->first, 4), cg_opd_block(true_block));
			x64_fp_emit1(isel, X64_JMP, cg_opd_block(false_block));
			return;
		}

		/* Both must hold: the opposite of either (the low bit of a condition code negates it) leaves for the false block. */
		if (!rule->combine_or) {
			x64_fp_emit2(isel, X64_JCC, cg_opd_imm((int64_t)(rule->first ^ 1U), 4), cg_opd_block(false_block));
			x64_fp_emit2(isel, X64_JCC, cg_opd_imm((int64_t)(rule->second ^ 1U), 4), cg_opd_block(false_block));
			x64_fp_emit1(isel, X64_JMP, cg_opd_block(true_block));
			return;
		}

		/* Either may hold: each leaves for the true block. */
		x64_fp_emit2(isel, X64_JCC, cg_opd_imm((int64_t)rule->first, 4), cg_opd_block(true_block));
		x64_fp_emit2(isel, X64_JCC, cg_opd_imm((int64_t)rule->second, 4), cg_opd_block(true_block));
		x64_fp_emit1(isel, X64_JMP, cg_opd_block(false_block));
		return;
	}

	/* The first condition is made into a byte. */
	flag = x64_fp_new_register(isel, X64_CLASS_GPR);
	x64_fp_emit2(isel, X64_SETCC, cg_opd_reg(flag, 1), cg_opd_imm((int64_t)rule->first, 4));

	/* A second condition is made into another byte and combined. */
	if (rule->second != 0xff) {
		other = x64_fp_new_register(isel, X64_CLASS_GPR);
		x64_fp_emit2(isel, X64_SETCC, cg_opd_reg(other, 1), cg_opd_imm((int64_t)rule->second, 4));
		if (rule->combine_or)
			x64_fp_emit2(isel, X64_OR, cg_opd_reg(flag, 1), cg_opd_reg(other, 1));
		else
			x64_fp_emit2(isel, X64_AND, cg_opd_reg(flag, 1), cg_opd_reg(other, 1));
	}

	/* The result is the byte zero-extended to the 32-bit result. */
	x64_fp_emit2(isel, X64_MOVZX, cg_opd_reg(isel->vreg_map[inst->result], 4), cg_opd_reg(flag, 1));
}

/* Lowers a floating constant: xor for +0, a constant load otherwise. */
static void
x64_fp_const(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;
	cg_reg bits;
	uint64_t value;

	result = isel->vreg_map[inst->result];
	value = inst->imm_low;
	if (inst->type == IR_F32)
		value &= 0xffffffffUL;

	/* Positive zero is every bit clear, which an xor of the register with itself makes. */
	if (value == 0) {
		x64_fp_emit1(isel, X64_XMM_ZERO, cg_opd_reg(result, 16));
		return;
	}

	/* Any other value is built in a general register and moved across; there is no constant pool to load it from. */
	bits = x64_fp_new_register(isel, X64_CLASS_GPR);
	if ((value >> 32) == 0)
		x64_fp_emit2(isel, X64_MOV, cg_opd_reg(bits, 4), cg_opd_imm(x64_fp_sign_extend(value, 4), 4));
	else
		x64_fp_emit2(isel, X64_MOVABS, cg_opd_reg(bits, 8), cg_opd_imm((int64_t)value, 8));

	x64_fp_emit2(isel, X64_MOVQ_TO_XMM, cg_opd_reg(result, 8), cg_opd_reg(bits, 8));
}

/* Lowers SSE addition, subtraction, multiplication and division. */
static void
x64_fp_arith_sse(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	const struct ir_inst *load_inst;
	struct cg_operand second_op;
	cg_reg result;
	cg_reg first;
	cg_reg second;
	cg_reg target;
	uint32_t opcode;
	unsigned size;

	result = isel->vreg_map[inst->result];
	size = ir_type_size(inst->type);

	/* Picks the instruction of the operation and the width. */
	opcode = X64_ADDSD;
	switch (inst->op) {
	case IR_FADD:
		opcode = X64_ADDSD;
		if (inst->type == IR_F32)
			opcode = X64_ADDSS;
		break;

	case IR_FSUB:
		opcode = X64_SUBSD;
		if (inst->type == IR_F32)
			opcode = X64_SUBSS;
		break;

	case IR_FMUL:
		opcode = X64_MULSD;
		if (inst->type == IR_F32)
			opcode = X64_MULSS;
		break;

	default:
		opcode = X64_DIVSD;
		if (inst->type == IR_F32)
			opcode = X64_DIVSS;
		break;
	}

	load_inst = NULL;
	if (isel->folded_load != NULL)
		load_inst = isel->folded_load[isel->current_inst_id];

	if (load_inst != NULL) {
		second_op = x64_load_store_address(isel, load_inst, isel->folded_load_id[isel->current_inst_id], size);
		if (inst->a[1].kind == IR_OPD_VREG && inst->a[1].u.vreg == load_inst->result)
			first = x64_fp_xmm_register(isel, &inst->a[0]);
		else
			first = x64_fp_xmm_register(isel, &inst->a[1]);

		if (first != result)
			x64_fp_emit2(isel, X64_MOVAPS, cg_opd_reg(result, 16), cg_opd_reg(first, 16));

		x64_fp_emit2(isel, opcode, cg_opd_reg(result, size), second_op);
		return;
	}

	first = x64_fp_xmm_register(isel, &inst->a[0]);
	second = x64_fp_xmm_register(isel, &inst->a[1]);

	/* The copy of the first operand into the result would destroy a second operand that lives there, so the work is then done in a new register. */
	target = result;
	if (second == result && first != result)
		target = x64_fp_new_register(isel, X64_CLASS_XMM);

	/* Puts the first operand in the target unless it is there already. */
	if (first != target)
		x64_fp_emit2(isel, X64_MOVAPS, cg_opd_reg(target, 16), cg_opd_reg(first, 16));

	/* Operates on the target with the second operand. */
	x64_fp_emit2(isel, opcode, cg_opd_reg(target, size), cg_opd_reg(second, size));

	/* Moves the answer to the result when it was made elsewhere. */
	if (target != result)
		x64_fp_emit2(isel, X64_MOVAPS, cg_opd_reg(result, 16), cg_opd_reg(target, 16));
}

/* Lowers SSE negation by flipping the sign bit. */
static void
x64_fp_neg_sse(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;
	cg_reg source;
	cg_reg bits;
	cg_reg mask;

	result = isel->vreg_map[inst->result];
	source = x64_fp_xmm_register(isel, &inst->a[0]);

	/* The value is taken into a general register, where its sign bit can be flipped. */
	bits = x64_fp_new_register(isel, X64_CLASS_GPR);
	x64_fp_emit2(isel, X64_MOVQ_TO_GPR, cg_opd_reg(bits, 8), cg_opd_reg(source, 8));

	/* A float flips bit 31 with a 32-bit immediate. */
	if (inst->type == IR_F32) {
		x64_fp_emit2(isel, X64_XOR, cg_opd_reg(bits, 4), cg_opd_imm(x64_fp_sign_extend(X64_FP_F32_SIGN, 4), 4));
	} else {
		/* A double flips bit 63, which no immediate of the xor reaches, so the mask is built in a register. */
		mask = x64_fp_new_register(isel, X64_CLASS_GPR);
		x64_fp_emit2(isel, X64_MOVABS, cg_opd_reg(mask, 8), cg_opd_imm((int64_t)X64_FP_F64_SIGN, 8));
		x64_fp_emit2(isel, X64_XOR, cg_opd_reg(bits, 8), cg_opd_reg(mask, 8));
	}

	/* The flipped value goes back to the result's register. */
	x64_fp_emit2(isel, X64_MOVQ_TO_XMM, cg_opd_reg(result, 8), cg_opd_reg(bits, 8));
}

/* Lowers an SSE comparison by its rule, fused with its branch when next. */
static void
x64_fp_compare_sse(
	struct x64_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *branch)
{
	const struct x64_fcmp_rule *rule;
	cg_reg first;
	cg_reg second;
	cg_reg swapped;
	uint32_t opcode;
	unsigned size;

	rule = x64_fp_compare_rule(inst);
	first = x64_fp_xmm_register(isel, &inst->a[0]);
	second = x64_fp_xmm_register(isel, &inst->a[1]);
	size = ir_type_size(inst->type);

	/* A less-than compares the operands the other way round, so that the flags say "above". */
	if (rule->swap) {
		swapped = first;
		first = second;
		second = swapped;
	}

	opcode = X64_UCOMISD;
	if (inst->type == IR_F32)
		opcode = X64_UCOMISS;

	/* Compares the two values; an unordered result sets the zero, parity and carry flags. */
	x64_fp_emit2(isel, opcode, cg_opd_reg(first, size), cg_opd_reg(second, size));
	x64_fp_finish_compare(isel, inst, rule, branch);
}

/* Converts an integer register to float or double. */
static void
x64_fp_convert_integer(
	struct x64_isel *isel,
	enum ir_type type,
	cg_reg result,
	cg_reg source,
	unsigned source_size)
{
	/* The instruction is chosen by the width of the result; the width of the source is its suffix. */
	if (type == IR_F32)
		x64_fp_emit2(isel, X64_CVTSI2SS, cg_opd_reg(result, 4), cg_opd_reg(source, source_size));
	else
		x64_fp_emit2(isel, X64_CVTSI2SD, cg_opd_reg(result, 8), cg_opd_reg(source, source_size));
}

/*
 * Widens an integer operand of a conversion to float to a register that the
 * conversion instruction takes: narrow signed values to 32 bits by sign
 * extension, narrow unsigned values to 64 bits by zero extension.  A 32-bit
 * unsigned value is zero-extended too, since the instruction reads it as
 * signed; a 64-bit value is returned as it is.  *size is the width of the
 * returned register.
 */
static cg_reg
x64_fp_widen_integer(
	struct x64_isel *isel,
	const struct ir_inst *inst,
	unsigned *size)
{
	cg_reg source;
	cg_reg wide;
	unsigned from_size;

	from_size = ir_type_size(inst->from_type);
	source = x64_fp_integer_register(isel, &inst->a[0], inst->from_type);

	/* A signed 32-bit or 64-bit value is converted as it is. */
	if (inst->op == IR_SITOFP && from_size >= 4) {
		*size = from_size;
		return source;
	}

	/* A narrow signed value is sign-extended to 32 bits. */
	if (inst->op == IR_SITOFP) {
		wide = x64_fp_new_register(isel, X64_CLASS_GPR);
		x64_fp_emit2(isel, X64_MOVSX, cg_opd_reg(wide, 4), cg_opd_reg(source, from_size));
		*size = 4;
		return wide;
	}

	/* A 64-bit unsigned value has no signed form; the caller handles it. */
	if (from_size == 8) {
		*size = 8;
		return source;
	}

	/* A narrower unsigned value is zero-extended to 64 bits: a 32-bit write clears the upper half. */
	wide = x64_fp_new_register(isel, X64_CLASS_GPR);
	if (from_size == 4)
		x64_fp_emit2(isel, X64_ZEXT32, cg_opd_reg(wide, 4), cg_opd_reg(source, 4));
	else
		x64_fp_emit2(isel, X64_MOVZX, cg_opd_reg(wide, 4), cg_opd_reg(source, from_size));

	/* Succeeded: the value in a full register, to be read as 64 bits. */
	*size = 8;
	return wide;
}

/*
 * Converts an unsigned 64-bit integer to float or double.
 *
 * A value below 2^63 converts as signed.  A larger one is halved with its
 * lowest bit kept (so that the rounding is the same as the exact value's),
 * converted, and doubled.
 */
static void
x64_fp_unsigned64_to_sse(
	struct x64_isel *isel,
	const struct ir_inst *inst,
	cg_reg source)
{
	cg_reg result;
	cg_reg half;
	cg_reg low_bit;
	uint32_t small_block;
	uint32_t big_block;
	uint32_t done_block;
	uint32_t add;
	unsigned result_size;

	result = isel->vreg_map[inst->result];
	result_size = ir_type_size(inst->type);
	small_block = x64_fp_new_block(isel);
	big_block = x64_fp_new_block(isel);
	done_block = x64_fp_new_block(isel);

	/* Tests the top bit: set means the value does not fit a signed 64-bit one. */
	x64_fp_emit2(isel, X64_TEST, cg_opd_reg(source, 8), cg_opd_reg(source, 8));
	x64_fp_emit2(isel, X64_JCC, cg_opd_imm((int64_t)X64_CC_S, 4), cg_opd_block(big_block));
	x64_fp_emit1(isel, X64_JMP, cg_opd_block(small_block));

	/* A value that fits is converted as signed. */
	isel->current = small_block;
	x64_fp_convert_integer(isel, inst->type, result, source, 8);
	x64_fp_emit1(isel, X64_JMP, cg_opd_block(done_block));

	/* A larger value is halved keeping the lowest bit, converted and doubled. */
	isel->current = big_block;
	half = x64_fp_new_register(isel, X64_CLASS_GPR);
	low_bit = x64_fp_new_register(isel, X64_CLASS_GPR);
	x64_fp_emit2(isel, X64_MOV, cg_opd_reg(half, 8), cg_opd_reg(source, 8));
	x64_fp_emit2(isel, X64_SHR, cg_opd_reg(half, 8), cg_opd_imm(1, 1));
	x64_fp_emit2(isel, X64_MOV, cg_opd_reg(low_bit, 8), cg_opd_reg(source, 8));
	x64_fp_emit2(isel, X64_AND, cg_opd_reg(low_bit, 8), cg_opd_imm(1, 4));
	x64_fp_emit2(isel, X64_OR, cg_opd_reg(half, 8), cg_opd_reg(low_bit, 8));
	x64_fp_convert_integer(isel, inst->type, result, half, 8);
	add = X64_ADDSD;
	if (inst->type == IR_F32)
		add = X64_ADDSS;

	x64_fp_emit2(isel, add, cg_opd_reg(result, result_size), cg_opd_reg(result, result_size));
	x64_fp_emit1(isel, X64_JMP, cg_opd_block(done_block));

	/* The rest of the function continues after the join. */
	isel->current = done_block;
}

/* Lowers integer to float or double, with the unsigned 64-bit sequence. */
static void
x64_fp_int_to_sse(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;
	cg_reg source;
	unsigned size;

	result = isel->vreg_map[inst->result];
	source = x64_fp_widen_integer(isel, inst, &size);

	/* An unsigned 64-bit value needs the sequence for the values above 2^63. */
	if (inst->op == IR_UITOFP && ir_type_size(inst->from_type) == 8) {
		x64_fp_unsigned64_to_sse(isel, inst, source);
		return;
	}

	/* Any other value is one conversion of a register of the width the widening left. */
	x64_fp_convert_integer(isel, inst->type, result, source, size);
}

/*
 * Converts a float or double to an unsigned 64-bit integer.
 *
 * A value below 2^63 converts as signed.  A larger one has 2^63 taken off,
 * is converted, and gets the top bit back with an exclusive or.
 */
static void
x64_fp_sse_to_unsigned64(
	struct x64_isel *isel,
	const struct ir_inst *inst,
	cg_reg source)
{
	cg_reg result;
	cg_reg limit_bits;
	cg_reg limit;
	cg_reg reduced;
	cg_reg top_bit;
	uint32_t small_block;
	uint32_t big_block;
	uint32_t done_block;
	uint32_t compare;
	uint32_t subtract;
	uint32_t convert;
	unsigned size;

	result = isel->vreg_map[inst->result];
	size = ir_type_size(inst->from_type);
	small_block = x64_fp_new_block(isel);
	big_block = x64_fp_new_block(isel);
	done_block = x64_fp_new_block(isel);

	/* Picks the instructions of the width of the source. */
	compare = X64_UCOMISD;
	subtract = X64_SUBSD;
	convert = X64_CVTTSD2SI;
	if (inst->from_type == IR_F32) {
		compare = X64_UCOMISS;
		subtract = X64_SUBSS;
		convert = X64_CVTTSS2SI;
	}

	/* The limit 2^63 is built in a general register and moved across. */
	limit_bits = x64_fp_new_register(isel, X64_CLASS_GPR);
	limit = x64_fp_new_register(isel, X64_CLASS_XMM);
	if (inst->from_type == IR_F32)
		x64_fp_emit2(isel, X64_MOV, cg_opd_reg(limit_bits, 4), cg_opd_imm((int64_t)X64_FP_F32_TWO_POW_63, 4));
	else
		x64_fp_emit2(isel, X64_MOVABS, cg_opd_reg(limit_bits, 8), cg_opd_imm((int64_t)X64_FP_F64_TWO_POW_63, 8));

	x64_fp_emit2(isel, X64_MOVQ_TO_XMM, cg_opd_reg(limit, 8), cg_opd_reg(limit_bits, 8));

	/* A value at or above the limit (not below it, and not unordered) takes the long way. */
	x64_fp_emit2(isel, compare, cg_opd_reg(source, size), cg_opd_reg(limit, size));
	x64_fp_emit2(isel, X64_JCC, cg_opd_imm((int64_t)X64_CC_AE, 4), cg_opd_block(big_block));
	x64_fp_emit1(isel, X64_JMP, cg_opd_block(small_block));

	/* A value below the limit converts as signed. */
	isel->current = small_block;
	x64_fp_emit2(isel, convert, cg_opd_reg(result, 8), cg_opd_reg(source, size));
	x64_fp_emit1(isel, X64_JMP, cg_opd_block(done_block));

	/* A larger value is converted after taking the limit off, and the top bit it lost is set again. */
	isel->current = big_block;
	reduced = x64_fp_new_register(isel, X64_CLASS_XMM);
	top_bit = x64_fp_new_register(isel, X64_CLASS_GPR);
	x64_fp_emit2(isel, X64_MOVAPS, cg_opd_reg(reduced, 16), cg_opd_reg(source, 16));
	x64_fp_emit2(isel, subtract, cg_opd_reg(reduced, size), cg_opd_reg(limit, size));
	x64_fp_emit2(isel, convert, cg_opd_reg(result, 8), cg_opd_reg(reduced, size));
	x64_fp_emit2(isel, X64_MOVABS, cg_opd_reg(top_bit, 8), cg_opd_imm((int64_t)X64_FP_F64_SIGN, 8));
	x64_fp_emit2(isel, X64_XOR, cg_opd_reg(result, 8), cg_opd_reg(top_bit, 8));
	x64_fp_emit1(isel, X64_JMP, cg_opd_block(done_block));

	/* The rest of the function continues after the join. */
	isel->current = done_block;
}

/* Lowers float or double to integer, with the unsigned 64-bit sequence. */
static void
x64_fp_sse_to_int(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;
	cg_reg source;
	uint32_t convert;
	unsigned source_size;
	unsigned result_size;

	result = isel->vreg_map[inst->result];
	source = x64_fp_xmm_register(isel, &inst->a[0]);
	source_size = ir_type_size(inst->from_type);

	/* An unsigned 64-bit result needs the sequence for the values above 2^63. */
	if (inst->op == IR_FPTOUI && inst->type == IR_I64) {
		x64_fp_sse_to_unsigned64(isel, inst, source);
		return;
	}

	convert = X64_CVTTSD2SI;
	if (inst->from_type == IR_F32)
		convert = X64_CVTTSS2SI;

	/*
	 * A 64-bit result converts to 64 bits.  An unsigned narrower result
	 * converts to 64 bits too, so that every value of the narrow type is
	 * in range, and the low bytes are the answer.  A signed narrow one
	 * converts to 32 bits.
	 */
	result_size = 4;
	if (inst->type == IR_I64 || inst->op == IR_FPTOUI)
		result_size = 8;

	x64_fp_emit2(isel, convert, cg_opd_reg(result, result_size), cg_opd_reg(source, source_size));
}

/* Lowers float to double and double to float. */
static void
x64_fp_sse_resize(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;
	cg_reg source;

	result = isel->vreg_map[inst->result];
	source = x64_fp_xmm_register(isel, &inst->a[0]);

	/* A float widens to a double. */
	if (inst->op == IR_FPEXT) {
		x64_fp_emit2(isel, X64_CVTSS2SD, cg_opd_reg(result, 8), cg_opd_reg(source, 4));
		return;
	}

	/* A double narrows to a float. */
	x64_fp_emit2(isel, X64_CVTSD2SS, cg_opd_reg(result, 4), cg_opd_reg(source, 8));
}

/* Lowers long double arithmetic through memory. */
static void
x64_fp_x87_arith(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand result;
	struct cg_operand first;
	struct cg_operand second;
	int64_t operation;

	result = x64_fp_f80_operand(isel, inst->result);
	first = x64_fp_f80_operand(isel, inst->a[0].u.vreg);

	/* A negation loads the value, flips its sign and stores it. */
	if (inst->op == IR_FNEG) {
		x64_fp_emit1(isel, X64_FLD, first);
		x64_fp_append(isel, X64_FCHS, 0);
		x64_fp_emit1(isel, X64_FSTP, result);
		return;
	}

	second = x64_fp_f80_operand(isel, inst->a[1].u.vreg);

	/* Picks the operation of the x87 instruction. */
	operation = X64_FARITH_DIV;
	if (inst->op == IR_FADD)
		operation = X64_FARITH_ADD;
	else if (inst->op == IR_FSUB)
		operation = X64_FARITH_SUB;
	else if (inst->op == IR_FMUL)
		operation = X64_FARITH_MUL;

	/*
	 * The second operand goes on the x87 stack first, so that the first
	 * is on top: the instruction computes top op next, which is first op
	 * second.  The result is stored and popped; the second operand is then
	 * popped too, leaving the x87 stack empty.
	 */
	x64_fp_emit1(isel, X64_FLD, second);
	x64_fp_emit1(isel, X64_FLD, first);
	x64_fp_emit1(isel, X64_FARITH, cg_opd_imm(operation, 4));
	x64_fp_emit1(isel, X64_FSTP, result);
	x64_fp_append(isel, X64_FPOP, 0);
}

/* Lowers a long double comparison. */
static void
x64_fp_x87_compare(
	struct x64_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *branch)
{
	const struct x64_fcmp_rule *rule;
	struct cg_operand top;
	struct cg_operand next;

	rule = x64_fp_compare_rule(inst);
	top = x64_fp_f80_operand(isel, inst->a[0].u.vreg);
	next = x64_fp_f80_operand(isel, inst->a[1].u.vreg);

	/* A less-than compares the operands the other way round, as the SSE comparison does. */
	if (rule->swap) {
		top = x64_fp_f80_operand(isel, inst->a[1].u.vreg);
		next = x64_fp_f80_operand(isel, inst->a[0].u.vreg);
	}

	/*
	 * Loads the operand to compare against first so that the other is on
	 * top, compares the top with the next one setting the integer flags
	 * and pops the top, then pops the other.  Popping changes no integer
	 * flag.
	 */
	x64_fp_emit1(isel, X64_FLD, next);
	x64_fp_emit1(isel, X64_FLD, top);
	x64_fp_append(isel, X64_FUCOMIP, 0);
	x64_fp_append(isel, X64_FPOP, 0);
	x64_fp_finish_compare(isel, inst, rule, branch);
}

/* Lowers a conversion from a float or double to a long double. */
static void
x64_fp_x87_from_sse(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand scratch;
	struct cg_operand result;
	cg_reg source;
	unsigned size;

	source = x64_fp_xmm_register(isel, &inst->a[0]);
	size = ir_type_size(inst->from_type);
	result = x64_fp_f80_operand(isel, inst->result);

	/* The value goes through memory, since the x87 unit loads only from there. */
	scratch = x64_fp_temporary_slot(isel, size);
	if (inst->from_type == IR_F32)
		x64_fp_emit2(isel, X64_MOVSS, scratch, cg_opd_reg(source, size));
	else
		x64_fp_emit2(isel, X64_MOVSD, scratch, cg_opd_reg(source, size));

	x64_fp_emit1(isel, X64_FLD, scratch);
	x64_fp_emit1(isel, X64_FSTP, result);
}

/* Lowers a conversion from a long double to a float or double. */
static void
x64_fp_x87_to_sse(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand scratch;
	struct cg_operand source;
	cg_reg result;
	unsigned size;

	result = isel->vreg_map[inst->result];
	size = ir_type_size(inst->type);
	source = x64_fp_f80_operand(isel, inst->a[0].u.vreg);

	/* The x87 unit rounds the value to the narrower format as it stores it. */
	scratch = x64_fp_temporary_slot(isel, size);
	x64_fp_emit1(isel, X64_FLD, source);
	x64_fp_emit1(isel, X64_FSTP, scratch);

	/* The narrow value is read back into the register. */
	if (inst->type == IR_F32)
		x64_fp_emit2(isel, X64_MOVSS, cg_opd_reg(result, size), scratch);
	else
		x64_fp_emit2(isel, X64_MOVSD, cg_opd_reg(result, size), scratch);
}

/*
 * Lowers a conversion from an integer to a long double.
 *
 * The integer is stored to memory and loaded by the x87 unit, which reads a
 * signed 32-bit or 64-bit integer.  An unsigned value is zero-extended to 64
 * bits; one whose top bit is set reads as negative, and 2^64 is added back.
 * The addend is the constant or zero, picked without a branch by the sign of
 * the value, so that the x87 stack is never live across a block boundary.
 */
static void
x64_fp_x87_from_integer(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand scratch;
	struct cg_operand addend;
	struct cg_operand result;
	cg_reg source;
	cg_reg mask;
	unsigned size;

	result = x64_fp_f80_operand(isel, inst->result);
	source = x64_fp_widen_integer(isel, inst, &size);

	/* The integer is stored to a slot of its width and loaded as an integer. */
	scratch = x64_fp_temporary_slot(isel, size);
	x64_fp_emit2(isel, X64_MOV, scratch, cg_opd_reg(source, size));
	x64_fp_emit1(isel, X64_FILD, scratch);

	/* An unsigned 64-bit value that reads as negative gets 2^64 added. */
	if (inst->op == IR_UITOFP && size == 8 && ir_type_size(inst->from_type) == 8) {
		/* The sign is spread over the register and keeps the bits of 2^64 or none. */
		mask = x64_fp_new_register(isel, X64_CLASS_GPR);
		x64_fp_emit2(isel, X64_MOV, cg_opd_reg(mask, 8), cg_opd_reg(source, 8));
		x64_fp_emit2(isel, X64_SAR, cg_opd_reg(mask, 8), cg_opd_imm(63, 1));
		x64_fp_emit2(isel, X64_AND, cg_opd_reg(mask, 4), cg_opd_imm((int64_t)X64_FP_F32_TWO_POW_64, 4));

		/* The single-precision addend is stored, loaded and added to the integer. */
		addend = x64_fp_temporary_slot(isel, 4);
		x64_fp_emit2(isel, X64_MOV, addend, cg_opd_reg(mask, 4));
		x64_fp_emit1(isel, X64_FLD, addend);
		x64_fp_emit1(isel, X64_FARITH, cg_opd_imm(X64_FARITH_ADD, 4));
		x64_fp_emit1(isel, X64_FSTP, result);
		x64_fp_append(isel, X64_FPOP, 0);
		return;
	}

	/* Any other value is exact as loaded. */
	x64_fp_emit1(isel, X64_FSTP, result);
}

/* Lowers conversions to and from long double. */
static void
x64_fp_x87_convert(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;
	int is_signed;

	/* Picks the conversion by the operation. */
	switch (inst->op) {
	case IR_FPEXT:
		x64_fp_x87_from_sse(isel, inst);
		break;

	case IR_FPTRUNC:
		x64_fp_x87_to_sse(isel, inst);
		break;

	case IR_SITOFP:
	case IR_UITOFP:
		x64_fp_x87_from_integer(isel, inst);
		break;

	case IR_FPTOSI:
	case IR_FPTOUI:
		result = isel->vreg_map[inst->result];
		is_signed = 1;
		if (inst->op == IR_FPTOUI)
			is_signed = 0;

		x64_fp_x87_truncate_to_int(isel, isel->f80_slot[inst->a[0].u.vreg], result, ir_type_size(inst->type), is_signed);
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "not a long double conversion");
		break;
	}
}

/*
 * Converts a long double that may be 2^63 or more to an unsigned 64-bit
 * integer, with the rounding control word already set toward zero.
 *
 * Below 2^63 the value converts as signed.  At or above it, 2^63 is taken
 * off, the rest converts as signed, and the top bit is set with an exclusive
 * or.  Both paths put the old control word back before they join.
 */
static void
x64_fp_x87_truncate_unsigned64(
	struct x64_isel *isel,
	struct cg_operand source,
	struct cg_operand old_word,
	cg_reg result)
{
	struct cg_operand limit;
	struct cg_operand scratch;
	cg_reg top_bit;
	uint32_t small_block;
	uint32_t big_block;
	uint32_t done_block;

	small_block = x64_fp_new_block(isel);
	big_block = x64_fp_new_block(isel);
	done_block = x64_fp_new_block(isel);
	scratch = x64_fp_temporary_slot(isel, 8);

	/* The limit 2^63 is a single-precision constant stored to memory. */
	limit = x64_fp_temporary_slot(isel, 4);
	x64_fp_emit2(isel, X64_MOV, limit, cg_opd_imm((int64_t)X64_FP_F32_TWO_POW_63, 4));

	/* Compares the value with the limit and leaves the x87 stack empty before the jump. */
	x64_fp_emit1(isel, X64_FLD, limit);
	x64_fp_emit1(isel, X64_FLD, source);
	x64_fp_append(isel, X64_FUCOMIP, 0);
	x64_fp_append(isel, X64_FPOP, 0);
	x64_fp_emit2(isel, X64_JCC, cg_opd_imm((int64_t)X64_CC_AE, 4), cg_opd_block(big_block));
	x64_fp_emit1(isel, X64_JMP, cg_opd_block(small_block));

	/* A value below the limit converts as signed. */
	isel->current = small_block;
	x64_fp_emit1(isel, X64_FLD, source);
	x64_fp_emit1(isel, X64_FISTP, scratch);
	x64_fp_emit1(isel, X64_FLDCW, old_word);
	x64_fp_emit2(isel, X64_MOV, cg_opd_reg(result, 8), scratch);
	x64_fp_emit1(isel, X64_JMP, cg_opd_block(done_block));

	/* A value at or above the limit converts after the limit is taken off. */
	isel->current = big_block;
	x64_fp_emit1(isel, X64_FLD, limit);
	x64_fp_emit1(isel, X64_FLD, source);
	x64_fp_emit1(isel, X64_FARITH, cg_opd_imm(X64_FARITH_SUB, 4));
	x64_fp_emit1(isel, X64_FISTP, scratch);
	x64_fp_append(isel, X64_FPOP, 0);
	x64_fp_emit1(isel, X64_FLDCW, old_word);
	x64_fp_emit2(isel, X64_MOV, cg_opd_reg(result, 8), scratch);
	top_bit = x64_fp_new_register(isel, X64_CLASS_GPR);
	x64_fp_emit2(isel, X64_MOVABS, cg_opd_reg(top_bit, 8), cg_opd_imm((int64_t)X64_FP_F64_SIGN, 8));
	x64_fp_emit2(isel, X64_XOR, cg_opd_reg(result, 8), cg_opd_reg(top_bit, 8));
	x64_fp_emit1(isel, X64_JMP, cg_opd_block(done_block));

	/* The rest of the function continues after the join. */
	isel->current = done_block;
}

/* Converts a long double slot to an integer truncating, with the control word changed around it. */
static void
x64_fp_x87_truncate_to_int(
	struct x64_isel *isel,
	int32_t source_slot,
	cg_reg result,
	unsigned size,
	int is_signed)
{
	struct cg_operand source;
	struct cg_operand old_word;
	struct cg_operand new_word;
	struct cg_operand scratch;
	cg_reg word;

	source = cg_opd_slot((uint32_t)source_slot, 0, 10);
	old_word = x64_fp_temporary_slot(isel, 2);
	new_word = x64_fp_temporary_slot(isel, 2);

	/* Saves the control word and installs a copy whose rounding control is toward zero. */
	word = x64_fp_new_register(isel, X64_CLASS_GPR);
	x64_fp_emit1(isel, X64_FNSTCW, old_word);
	x64_fp_emit2(isel, X64_MOVZX, cg_opd_reg(word, 4), old_word);
	x64_fp_emit2(isel, X64_OR, cg_opd_reg(word, 4), cg_opd_imm(X64_FP_ROUND_TOWARD_ZERO, 4));
	x64_fp_emit2(isel, X64_MOV, new_word, cg_opd_reg(word, 2));
	x64_fp_emit1(isel, X64_FLDCW, new_word);

	/* An unsigned 64-bit result may be beyond the signed range. */
	if (!is_signed && size == 8) {
		x64_fp_x87_truncate_unsigned64(isel, source, old_word, result);
		return;
	}

	/*
	 * Any other result converts as a signed 64-bit integer, so that every
	 * value of a narrower type, signed or unsigned, is in range; the low
	 * bytes are the answer.
	 */
	scratch = x64_fp_temporary_slot(isel, 8);
	x64_fp_emit1(isel, X64_FLD, source);
	x64_fp_emit1(isel, X64_FISTP, scratch);
	x64_fp_emit1(isel, X64_FLDCW, old_word);
	scratch.size = size;
	x64_fp_emit2(isel, X64_MOV, cg_opd_reg(result, size), scratch);
}

/* Stores a long double constant into a slot. */
static void
x64_fp_store_f80_constant(
	struct x64_isel *isel,
	int32_t slot,
	uint64_t low,
	uint64_t high)
{
	struct cg_operand low_part;
	struct cg_operand high_part;
	cg_reg bits;
	int64_t low_value;

	low_part = cg_opd_slot((uint32_t)slot, 0, 8);
	high_part = cg_opd_slot((uint32_t)slot, 8, 2);
	low_value = (int64_t)low;

	/* A low half that a sign-extended 32-bit immediate holds is stored directly. */
	if (low_value >= -2147483647 - 1 && low_value <= 2147483647) {
		x64_fp_emit2(isel, X64_MOV, low_part, cg_opd_imm(low_value, 8));
	} else {
		/* Any other half is built in a register, since a store has no 64-bit immediate. */
		bits = x64_fp_new_register(isel, X64_CLASS_GPR);
		x64_fp_emit2(isel, X64_MOVABS, cg_opd_reg(bits, 8), cg_opd_imm(low_value, 8));
		x64_fp_emit2(isel, X64_MOV, low_part, cg_opd_reg(bits, 8));
	}

	/* The sign and exponent are the top two bytes, stored as a 16-bit immediate. */
	x64_fp_emit2(isel, X64_MOV, high_part, cg_opd_imm(x64_fp_sign_extend(high, 2), 2));
}

/*
 * Puts a long double _Complex return value on the x87 stack: the imaginary part, then the real part.
 *
 * The real part is loaded last so that it is st(0) and the imaginary part st(1).
 *
 * Procedure referenced: [X64] 3.2.3 "Returning of Values" (rule 8: complex long double in st0 and st1).
 */
void
x64_fp_complex_return(
	struct x64_isel *isel,
	const struct cg_operand *object)
{
	struct cg_operand part;

	/* The imaginary part is the second long double of the object. */
	part = *object;
	part.u.mem.disp += X64_FP_COMPLEX_PART_OFFSET;
	part.size = 10;
	x64_fp_emit1(isel, X64_FLD, part);

	/* The real part is the first, loaded on top. */
	part = *object;
	part.size = 10;
	x64_fp_emit1(isel, X64_FLD, part);
}

/*
 * Stores a long double _Complex call result from the x87 stack: the real part, then the imaginary part.
 *
 * Procedure referenced: [X64] 3.2.3 "Returning of Values" (rule 8: complex long double in st0 and st1).
 */
void
x64_fp_complex_call_result(
	struct x64_isel *isel,
	const struct cg_operand *result)
{
	struct cg_operand part;

	/* st(0) is the real part: it goes to the first long double and is popped. */
	part = *result;
	part.size = 10;
	x64_fp_emit1(isel, X64_FSTP, part);

	/* The imaginary part is now st(0), and goes to the second. */
	part.u.mem.disp += X64_FP_COMPLEX_PART_OFFSET;
	x64_fp_emit1(isel, X64_FSTP, part);
}
