/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Value bit-width analysis over IR functions: forward data-flow computing for
 * each virtual register the lowest bit count (1..64) above which every bit of
 * the 64-bit machine register is known to be zero.
 *
 * Procedure referenced: forward iterative data-flow over a finite-height
 * lattice (1..64, ordered by <=, with join = max).
 */

#include <stddef.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"

/* Maximum number of whole-function passes before remaining changes saturate to 64. */
#define CG_WIDTH_MAX_PASSES	8U

static unsigned cg_value_bits(uint64_t value);
static uint64_t cg_type_mask(enum ir_type type);
static unsigned cg_subword_bits(const struct cg_width_rules *rules);
static unsigned cg_const_width(uint64_t value, enum ir_type type, const struct cg_width_rules *rules);
static unsigned cg_copy_width(const struct ir_func *func, const struct ir_inst *inst, const unsigned char *widths, const struct cg_width_rules *rules);
static unsigned cg_extend_width(const struct ir_inst *inst, const unsigned char *widths, const struct cg_width_rules *rules);
static unsigned cg_and_width(const struct ir_inst *inst, const unsigned char *widths, const struct cg_width_rules *rules);
static unsigned cg_lshr_width(const struct ir_inst *inst, const unsigned char *widths, const struct cg_width_rules *rules);
static unsigned cg_inst_width(const struct ir_func *func, const struct ir_inst *inst, const unsigned char *widths, const struct cg_width_rules *rules);

/*
 * Computes an upper bound (1..64) on the nonzero low bits of each virtual
 * register of func in the whole 64-bit machine register; free() by the caller.
 */
unsigned char *
cg_width_compute(
	const struct ir_func *func,
	const struct cg_width_rules *rules)
{
	unsigned char *widths;
	const struct ir_param *param;
	const struct ir_block *block;
	const struct ir_inst *inst;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t inst_count;
	uint32_t inst_number;
	unsigned number;
	unsigned pass;
	unsigned width;
	int changed;
	int saturated;

	/* Allocates the per-register table initialized to 0 (undetermined). */
	widths = zc_xcalloc((size_t)func->vreg_count + 1, sizeof(unsigned char));
	if (func->vreg_count == 0)
		return widths;

	/* Scalar parameters arrive from the caller and may hold all 64 bits. */
	for (number = 0;
	     number < func->params.count;
	     number++) {
		param = ir_param_at(func, number);
		if (param->type != IR_BLK && param->vreg != 0 && param->vreg <= func->vreg_count)
			widths[param->vreg] = 64;
	}

	/* Iterates over all instructions, taking the maximum width at each definition. */
	block_count = ir_block_count(func);
	pass = 0;
	saturated = 0;
	for (;;) {
		changed = 0;
		for (block_number = 0;
		     block_number < block_count;
		     block_number++) {
			block = ir_block_at(func, block_number);
			inst_count = ir_inst_count(block);
			for (inst_number = 0;
			     inst_number < inst_count;
			     inst_number++) {
				inst = ir_inst_at(block, inst_number);
				if (inst->result == 0 || inst->result > func->vreg_count)
					continue;

				width = cg_inst_width(func, inst, widths, rules);
				if (width > widths[inst->result]) {
					if (saturated)
						widths[inst->result] = 64;
					else
						widths[inst->result] = (unsigned char)width;

					changed = 1;
				}
			}
		}

		if (!changed)
			break;

		pass++;
		if (pass >= CG_WIDTH_MAX_PASSES)
			saturated = 1;
	}

	/* Any register with no reached definition keeps the conservative full width. */
	for (number = 1;
	     number <= func->vreg_count;
	     number++) {
		if (widths[number] == 0)
			widths[number] = 64;
	}

	/* Succeeded: caller frees the array. */
	return widths;
}

/* Returns the bit count needed to represent value (1..64). */
static unsigned
cg_value_bits(
	uint64_t value)
{
	unsigned bits;

	/* Zero still occupies one width slot so 0 stays reserved for undetermined. */
	if (value == 0)
		return 1;

	/* Counts up to the highest set bit. */
	bits = 0;
	while (value != 0) {
		bits++;
		value >>= 1;
	}

	/* Succeeded: the bit position plus one. */
	return bits;
}

/* Returns the bit mask of an integer type. */
static uint64_t
cg_type_mask(
	enum ir_type type)
{
	unsigned size;

	size = ir_type_size(type);

	/* 64-bit values use every bit of the word. */
	if (size >= 8)
		return ~(uint64_t)0;

	/* Narrower values mask to their low bits. */
	return ((uint64_t)1 << (size * 8)) - 1;
}

/* Returns the width left by an 8-bit or 16-bit operation, defaulting to 64. */
static unsigned
cg_subword_bits(
	const struct cg_width_rules *rules)
{
	/* Zero means the caller did not fill subword_bits, so assume upper bits remain. */
	if (rules->subword_bits == 0)
		return 64;

	/* Returns the rule's subword width. */
	return rules->subword_bits;
}

/* Returns the width left by loading a constant of type into a register. */
static unsigned
cg_const_width(
	uint64_t value,
	enum ir_type type,
	const struct cg_width_rules *rules)
{
	unsigned subword;

	/* Subword constants may preserve upper bits if the instruction writes 8 or 16 bits. */
	if (type == IR_I8 || type == IR_I16) {
		subword = cg_subword_bits(rules);
		if (subword > 32)
			return subword;

		return cg_value_bits(value & cg_type_mask(type));
	}

	/* 32-bit constants clear the upper half unless narrow_bits says otherwise. */
	if (type == IR_I32) {
		if (rules->narrow_bits > 32)
			return 64;

		return cg_value_bits(value & 0xffffffffU);
	}

	/* 64-bit constants write all 64 bits directly. */
	return cg_value_bits(value);
}

/* Returns the width of IR_COPY or IR_TRUNC. */
static unsigned
cg_copy_width(
	const struct ir_func *func,
	const struct ir_inst *inst,
	const unsigned char *widths,
	const struct cg_width_rules *rules)
{
	unsigned src_width;
	unsigned subword;

	/* Immediate copies materialize a constant of the result type. */
	if (inst->a[0].kind == IR_OPD_IMM)
		return cg_const_width(inst->a[0].u.imm, inst->type, rules);

	if (inst->a[0].kind != IR_OPD_VREG)
		return 64;

	src_width = widths[inst->a[0].u.vreg];
	if (src_width == 0)
		return 0;

	/* Full-width register copies preserve every bit of the source register. */
	if ((func->passes & IR_PASS_WIDE_COPY) != 0)
		return src_width;

	if (inst->type == IR_I64)
		return src_width;

	/* Without wide-copy, 32-bit moves clear the upper half and subword moves may leave it. */
	if (inst->type == IR_I32) {
		if (rules->narrow_bits > 32)
			return 64;

		return (src_width < 32U) ? src_width : 32U;
	}

	subword = cg_subword_bits(rules);
	if (subword > 32)
		return subword;

	/* 32-bit subword moves preserve up to 32 low bits. */
	return (src_width < 32U) ? src_width : 32U;
}

/* Returns the width of IR_ZEXT or IR_SEXT. */
static unsigned
cg_extend_width(
	const struct ir_inst *inst,
	const unsigned char *widths,
	const struct cg_width_rules *rules)
{
	unsigned from_bits;
	unsigned src_width;
	unsigned width;

	from_bits = ir_type_size(inst->from_type) * 8;
	if (inst->a[0].kind == IR_OPD_VREG)
		src_width = widths[inst->a[0].u.vreg];
	else if (inst->a[0].kind == IR_OPD_IMM)
		src_width = cg_value_bits(inst->a[0].u.imm & cg_type_mask(inst->from_type));
	else
		return 64;

	if (src_width == 0)
		return 0;

	/* Zero extension bounds the result by the source type's bit width. */
	if (inst->op == IR_ZEXT) {
		width = (src_width < from_bits) ? src_width : from_bits;
		if (width < 1)
			width = 1;

		return width;
	}

	/* Sign extension leaves the value unchanged if the sign bit is known zero. */
	if (src_width <= from_bits - 1)
		return src_width;

	/* Sign extension to I32 clears the upper 32 bits when 32-bit ops do. */
	if (inst->type == IR_I32 && rules->narrow_bits <= 32)
		return 32;

	/* Sign extension to I64 (or subword when upper bits remain) may fill all bits. */
	return 64;
}

/* Returns the width of IR_AND. */
static unsigned
cg_and_width(
	const struct ir_inst *inst,
	const unsigned char *widths,
	const struct cg_width_rules *rules)
{
	const struct ir_operand *imm_opd;
	const struct ir_operand *reg_opd;
	uint64_t mask_value;
	unsigned subword;
	unsigned const_bits;
	unsigned src_width;
	unsigned width;

	/* Subword operations that do not clear upper bits keep all 64 bits live. */
	if (inst->type == IR_I8 || inst->type == IR_I16) {
		subword = cg_subword_bits(rules);
		if (subword > 32)
			return subword;
	}

	if (inst->type == IR_I32 && rules->narrow_bits > 32)
		return 64;

	/* Finds a constant operand if one is present. */
	imm_opd = NULL;
	reg_opd = NULL;
	if (inst->a[1].kind == IR_OPD_IMM) {
		imm_opd = &inst->a[1];
		reg_opd = &inst->a[0];
	} else if (inst->a[0].kind == IR_OPD_IMM) {
		imm_opd = &inst->a[0];
		reg_opd = &inst->a[1];
	}

	if (imm_opd == NULL) {
		if (inst->type == IR_I64)
			return 64;

		return rules->narrow_bits;
	}

	/* Masks the constant to the type width; a negative 64-bit mask leaves bit 63 set. */
	mask_value = imm_opd->u.imm & cg_type_mask(inst->type);
	const_bits = cg_value_bits(mask_value);
	if (reg_opd->kind != IR_OPD_VREG)
		return const_bits;

	src_width = widths[reg_opd->u.vreg];
	if (src_width == 0)
		return 0;

	width = (src_width < const_bits) ? src_width : const_bits;
	if (inst->type != IR_I64 && rules->narrow_bits < width)
		width = rules->narrow_bits;

	/* Succeeded: bounded by both the source and the mask. */
	return width;
}

/* Returns the width of IR_LSHR. */
static unsigned
cg_lshr_width(
	const struct ir_inst *inst,
	const unsigned char *widths,
	const struct cg_width_rules *rules)
{
	unsigned shift;
	unsigned src_width;
	unsigned top;

	/* Subword shifts follow the subword operation rule. */
	if (inst->type == IR_I8 || inst->type == IR_I16)
		return cg_subword_bits(rules);

	if (inst->a[1].kind != IR_OPD_IMM) {
		if (inst->type == IR_I32)
			return rules->narrow_bits;

		return 64;
	}

	/* 32-bit logical right shift by a constant clears the top shift bits. */
	if (inst->type == IR_I32) {
		if (rules->narrow_bits > 32)
			return 64;

		shift = (unsigned)(inst->a[1].u.imm & 31U);
		if (inst->a[0].kind == IR_OPD_VREG) {
			src_width = widths[inst->a[0].u.vreg];
			if (src_width == 0)
				return 0;

			top = (src_width < 32U) ? src_width : 32U;
			return (top > shift) ? (top - shift) : 1U;
		}

		return (32U > shift) ? (32U - shift) : 1U;
	}

	/* 64-bit logical right shift reduces the source width by the shift amount. */
	shift = (unsigned)(inst->a[1].u.imm & 63U);
	if (inst->a[0].kind == IR_OPD_VREG) {
		src_width = widths[inst->a[0].u.vreg];
		if (src_width == 0)
			return 0;

		return (src_width > shift) ? (src_width - shift) : 1U;
	}

	/* Unknown source operand leaves full width. */
	return 64;
}

/* Returns the output bit width produced by one IR instruction. */
static unsigned
cg_inst_width(
	const struct ir_func *func,
	const struct ir_inst *inst,
	const unsigned char *widths,
	const struct cg_width_rules *rules)
{
	/* Floating and non-integer results do not participate in integer width tracking. */
	if (!ir_type_is_int(inst->type))
		return 64;

	/* Computes the width from the instruction operation. */
	switch (inst->op) {
	case IR_CONST:
		return cg_const_width(inst->imm_low, inst->type, rules);

	case IR_COPY:
	case IR_TRUNC:
		return cg_copy_width(func, inst, widths, rules);

	case IR_LOAD:
		if (inst->type == IR_I8)
			return rules->load_bits_8;

		if (inst->type == IR_I16)
			return rules->load_bits_16;

		if (inst->type == IR_I32)
			return rules->load_bits_32;

		return 64;

	case IR_ICMP:
	case IR_FCMP:
		if (rules->narrow_bits <= 32)
			return 1;

		return 64;

	case IR_ZEXT:
	case IR_SEXT:
		return cg_extend_width(inst, widths, rules);

	case IR_AND:
		return cg_and_width(inst, widths, rules);

	case IR_LSHR:
		return cg_lshr_width(inst, widths, rules);

	case IR_ADD:
	case IR_SUB:
	case IR_MUL:
	case IR_SDIV:
	case IR_UDIV:
	case IR_SREM:
	case IR_UREM:
	case IR_OR:
	case IR_XOR:
	case IR_SHL:
	case IR_ASHR:
	case IR_NEG:
	case IR_NOT:
	case IR_MULHU:
	case IR_MULHS:
	case IR_ROTL:
		if (inst->type == IR_I8 || inst->type == IR_I16)
			return cg_subword_bits(rules);

		if (inst->type == IR_I32)
			return rules->narrow_bits;

		return 64;

	default:
		/* Calls, atomics, va_arg, addresses and other operations keep full width. */
		return 64;
	}
}
