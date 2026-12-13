/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Floating point for the 64-bit PowerPC: the conversions between integer and
 * floating point.  The arithmetic, the comparisons and the conversions
 * between single and double are the shared core's.
 *
 * An integer is converted to floating point by extending it to a doubleword,
 * storing it in a temporary slot, loading it into a floating register and
 * converting the doubleword; a conversion to integer rounds toward zero in a
 * floating register, stores the doubleword in the slot and reads the integer
 * back from it.  A single is held in a floating register as the double of
 * the same value, so a conversion to a single rounds once at the end.
 *
 * The conversions the hardware has no single instruction for are not made
 * here: a 64-bit integer to a single (a double rounding), the unsigned
 * 64-bit conversions in both directions, are calls to the runtime functions
 * the IR lowering put in their place before the code generator saw them.
 */

#include <stdint.h>

#include "lib/zc.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ppc/ppc.h"

static struct cg_inst *p64_fp_append(struct ppc_isel *isel, const struct ir_inst *inst, uint32_t opcode, unsigned operand_count);
static cg_reg p64_fp_new_register(struct ppc_isel *isel, unsigned reg_class);
static cg_reg p64_fp_integer_source(struct ppc_isel *isel, const struct ir_inst *inst, int is_signed);
static void p64_fp_to_float(struct ppc_isel *isel, const struct ir_inst *inst, int is_signed);
static void p64_fp_to_integer(struct ppc_isel *isel, const struct ir_inst *inst);

/*
 * Lowers a conversion between integer and floating point.
 */
void
p64_fp_convert(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	/* Lowers the conversion by its direction and its signedness. */
	switch (inst->op) {
	case IR_SITOFP:
		p64_fp_to_float(isel, inst, 1);
		break;

	case IR_UITOFP:
		p64_fp_to_float(isel, inst, 0);
		break;

	case IR_FPTOSI:
	case IR_FPTOUI:
		p64_fp_to_integer(isel, inst);
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "operation that is not a conversion");
		break;
	}
}

/* Appends an instruction to the block being lowered, with the position of the IR instruction it comes from. */
static struct cg_inst *
p64_fp_append(
	struct ppc_isel *isel,
	const struct ir_inst *inst,
	uint32_t opcode,
	unsigned operand_count)
{
	struct cg_block *block;
	struct cg_inst *added;

	/* Finds the machine block and adds the instruction to it. */
	block = cg_block_at(isel->out, isel->current);
	added = cg_append(block, opcode, operand_count, &inst->loc);

	/* Succeeded: the instruction, whose operands the caller fills. */
	return added;
}

/* Returns a new virtual register of a class. */
static cg_reg
p64_fp_new_register(
	struct ppc_isel *isel,
	unsigned reg_class)
{
	cg_reg reg;

	/* Asks the function for the register. */
	reg = cg_vreg_new(isel->out, reg_class);

	/* Succeeded: the new register. */
	return reg;
}

/*
 * Returns a register that holds the integer operand of a conversion extended
 * to a doubleword: sign extended for a signed conversion, zero extended for an
 * unsigned one.
 *
 * A constant is extended as the value is made; a register is extended by the
 * instruction that fits its width (a 64-bit value needs none).
 */
static cg_reg
p64_fp_integer_source(
	struct ppc_isel *isel,
	const struct ir_inst *inst,
	int is_signed)
{
	struct cg_inst *extend;
	cg_reg source;
	cg_reg extended;
	uint64_t value;
	unsigned bits;

	bits = ir_type_size(inst->from_type) * 8;

	/* A constant is made in its extended form. */
	if (inst->a[0].kind == IR_OPD_IMM) {
		value = (uint64_t)inst->a[0].u.imm;
		if (bits < 64) {
			value &= ((uint64_t)1 << bits) - 1;
			if (is_signed && (value & ((uint64_t)1 << (bits - 1))) != 0)
				value |= ~(((uint64_t)1 << bits) - 1);
		}

		source = ppc_isel_constant(isel, value, 8);

		/* Succeeded: the constant's register. */
		return source;
	}

	if (inst->a[0].kind != IR_OPD_VREG)
		zc_internal_error(__FILE__, __LINE__, "conversion of an operand that is no value");

	source = isel->vreg_map[inst->a[0].u.vreg];
	if (source == CG_REG_NONE)
		zc_internal_error(__FILE__, __LINE__, "value that has no register");

	/* A doubleword is already whole. */
	if (bits == 64)
		return source;

	/* The upper bits of a narrower value are undefined: the extension makes the doubleword. */
	extended = p64_fp_new_register(isel, PPC_CLASS_GPR);
	if (is_signed) {
		if (bits == 8)
			extend = p64_fp_append(isel, inst, PPC_EXTSB, 2);
		else if (bits == 16)
			extend = p64_fp_append(isel, inst, PPC_EXTSH, 2);
		else
			extend = p64_fp_append(isel, inst, PPC_EXTSW, 2);

		extend->op[0] = cg_opd_reg(extended, 8);
		extend->op[1] = cg_opd_reg(source, 4);
	} else {
		/* A zero extension clears the bits above the width: the rotate with a mask that begins at 64 minus the width. */
		extend = p64_fp_append(isel, inst, PPC_RLDICL, 4);
		extend->op[0] = cg_opd_reg(extended, 8);
		extend->op[1] = cg_opd_reg(source, 4);
		extend->op[2] = cg_opd_imm(0, 8);
		extend->op[3] = cg_opd_imm((int64_t)(64 - bits), 8);
	}

	/* Succeeded: the extended value. */
	return extended;
}

/*
 * Lowers a conversion of an integer to a floating value.
 *
 * Only the conversions the hardware does exactly are made here: a 32-bit
 * or narrower integer to a single or a double, and a 64-bit signed integer to
 * a double.  The others were replaced by calls.
 *
 * Values referenced: [PEM64] 8 "fcfid" (converts the doubleword in a floating register, as a signed
 * integer, to a double, rounding to nearest) and "frsp".
 */
static void
p64_fp_to_float(
	struct ppc_isel *isel,
	const struct ir_inst *inst,
	int is_signed)
{
	struct cg_inst *added;
	cg_reg source;
	cg_reg loaded;
	cg_reg converted;
	cg_reg result;
	int32_t slot;
	unsigned bits;

	bits = ir_type_size(inst->from_type) * 8;

	/* These conversions are calls: the double rounding of a 64-bit integer to a single, and the unsigned 64-bit ones. */
	if (bits == 64 && (!is_signed || inst->type == IR_F32))
		zc_internal_error(__FILE__, __LINE__, "conversion that is a runtime call");

	result = isel->vreg_map[inst->result];

	/* Makes the integer a doubleword and stores it where a floating register can load it. */
	source = p64_fp_integer_source(isel, inst, is_signed);
	slot = (int32_t)cg_slot_new(isel->out, 8, 8);
	added = p64_fp_append(isel, inst, PPC_STORE, 2);
	added->op[0] = cg_opd_slot((uint32_t)slot, 0, 8);
	added->op[1] = cg_opd_reg(source, 8);

	loaded = p64_fp_new_register(isel, PPC_CLASS_FPR);
	added = p64_fp_append(isel, inst, PPC_LFD, 2);
	added->op[0] = cg_opd_reg(loaded, 8);
	added->op[1] = cg_opd_slot((uint32_t)slot, 0, 8);

	/* Converts the doubleword to a double; a single is that double rounded. */
	converted = result;
	if (inst->type == IR_F32)
		converted = p64_fp_new_register(isel, PPC_CLASS_FPR);

	added = p64_fp_append(isel, inst, PPC_FCFID, 2);
	added->op[0] = cg_opd_reg(converted, 8);
	added->op[1] = cg_opd_reg(loaded, 8);

	if (inst->type == IR_F32) {
		added = p64_fp_append(isel, inst, PPC_FRSP, 2);
		added->op[0] = cg_opd_reg(result, 4);
		added->op[1] = cg_opd_reg(converted, 8);
	}
}

/*
 * Lowers a conversion of a floating value to an integer.
 *
 * The value is rounded toward zero to a doubleword in a floating register,
 * stored, and read back as a doubleword or, for a result of 32 bits or less,
 * as its low word (the word at the higher address on a big endian CPU).  An
 * unsigned 32-bit result is the low word of the same doubleword, since every
 * unsigned 32-bit value is a signed 64-bit one.  An unsigned 64-bit result is
 * a call.
 *
 * Values referenced: [PEM64] 8 "fctidz" (converts a double to a signed doubleword, rounding toward zero).
 */
static void
p64_fp_to_integer(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_inst *added;
	cg_reg source;
	cg_reg rounded;
	cg_reg result;
	int32_t slot;
	unsigned source_size;
	unsigned size;

	size = ir_type_size(inst->type);

	/* A single is a 4-byte value held as a double, a double is 8 bytes. */
	source_size = ir_type_size(inst->from_type);

	/* The conversion to an unsigned 64-bit integer is a call. */
	if (inst->op == IR_FPTOUI && size == 8)
		zc_internal_error(__FILE__, __LINE__, "conversion that is a runtime call");

	if (inst->a[0].kind != IR_OPD_VREG)
		zc_internal_error(__FILE__, __LINE__, "conversion of an operand that is no value");

	source = isel->vreg_map[inst->a[0].u.vreg];
	result = isel->vreg_map[inst->result];

	/* Rounds toward zero into a doubleword held in a floating register. */
	rounded = p64_fp_new_register(isel, PPC_CLASS_FPR);
	added = p64_fp_append(isel, inst, PPC_FCTIDZ, 2);
	added->op[0] = cg_opd_reg(rounded, 8);
	added->op[1] = cg_opd_reg(source, source_size);

	/* Stores the doubleword where a general register can load it. */
	slot = (int32_t)cg_slot_new(isel->out, 8, 8);
	added = p64_fp_append(isel, inst, PPC_STFD, 2);
	added->op[0] = cg_opd_slot((uint32_t)slot, 0, 8);
	added->op[1] = cg_opd_reg(rounded, 8);

	/* A doubleword result reads all of it, a narrower one its low word. */
	added = p64_fp_append(isel, inst, PPC_LOAD, 2);
	if (size == 8) {
		added->op[0] = cg_opd_reg(result, 8);
		added->op[1] = cg_opd_slot((uint32_t)slot, 0, 8);
	} else {
		added->op[0] = cg_opd_reg(result, 4);
		added->op[1] = cg_opd_slot((uint32_t)slot, 4, 4);
	}
}
