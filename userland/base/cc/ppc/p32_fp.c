/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Floating point for the 32-bit PowerPC: the conversions between integer and
 * floating point.  The arithmetic, the comparisons, the constants and the
 * conversions between single and double are the shared core's.
 *
 * A 32-bit integer is converted to floating point by building a double in a
 * temporary slot from the exponent word of 2^52 and the integer, and
 * subtracting the constant 2^52 (adjusted for the sign); a conversion to
 * integer rounds toward zero in a floating register and reads the low word
 * of the result back from the slot.  The subtracted constant is made in the
 * same slot, since the code generator has no constant pool.
 *
 * The conversions the instruction set has no form of (a floating value to an
 * unsigned integer, and anything with a 64-bit integer) are library calls
 * that the lowering of runtime operations makes before the selection.
 */

#include <stdint.h>

#include "lib/zc.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ppc/ppc.h"

/*
 * The high word of a double that is 2^52 plus a 32-bit integer in its low
 * word, as the immediate of LIS.
 */
#define P32_EXPONENT_2_52_HIGH		0x4330

/*
 * The low word of the constant 2^52 + 2^31 (the high word is the exponent
 * word), as the signed immediate of LIS, and the bit that turns a signed
 * integer into the unsigned one that is 2^31 above it, as the immediate of
 * XORIS.
 */
#define P32_SIGN_WORD_HIGH_SIGNED	(-32768)
#define P32_SIGN_WORD_HIGH		0x8000

static void p32_fp_emit2(struct ppc_isel *isel, uint32_t opcode, struct cg_operand first, struct cg_operand second);
static void p32_fp_emit3(struct ppc_isel *isel, uint32_t opcode, struct cg_operand first, struct cg_operand second, struct cg_operand third);
static void p32_fp_emit4(struct ppc_isel *isel, uint32_t opcode, struct cg_operand first, struct cg_operand second, struct cg_operand third, struct cg_operand fourth);
static cg_reg p32_fp_gpr(struct ppc_isel *isel);
static cg_reg p32_fp_fpr(struct ppc_isel *isel);
static void p32_fp_refuse(struct ppc_isel *isel, const struct ir_inst *inst);
static cg_reg p32_fp_integer_source(struct ppc_isel *isel, const struct ir_inst *inst, int is_signed);
static void p32_fp_to_float(struct ppc_isel *isel, const struct ir_inst *inst);
static void p32_fp_to_integer(struct ppc_isel *isel, const struct ir_inst *inst);

/*
 * Lowers a conversion between integer and floating point.
 */
void
p32_fp_convert(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	/* The register types are binary32 and binary64, and the integers up to 32 bits. */
	if (inst->op == IR_SITOFP || inst->op == IR_UITOFP) {
		if ((inst->type != IR_F32 && inst->type != IR_F64) || (inst->from_type != IR_I8 && inst->from_type != IR_I16 && inst->from_type != IR_I32)) {
			p32_fp_refuse(isel, inst);
			return;
		}

		p32_fp_to_float(isel, inst);
		return;
	}

	/* A floating value to an unsigned integer is a library call. */
	if (inst->op != IR_FPTOSI || (inst->from_type != IR_F32 && inst->from_type != IR_F64) || (inst->type != IR_I8 && inst->type != IR_I16 && inst->type != IR_I32)) {
		p32_fp_refuse(isel, inst);
		return;
	}

	p32_fp_to_integer(isel, inst);
}

/* Appends an instruction of two operands to the block being lowered. */
static void
p32_fp_emit2(
	struct ppc_isel *isel,
	uint32_t opcode,
	struct cg_operand first,
	struct cg_operand second)
{
	struct cg_inst *inst;

	/* Finds the machine block, appends the instruction and sets its operands. */
	inst = cg_append(cg_block_at(isel->out, isel->current), opcode, 2, NULL);
	inst->op[0] = first;
	inst->op[1] = second;
}

/* Appends an instruction of three operands to the block being lowered. */
static void
p32_fp_emit3(
	struct ppc_isel *isel,
	uint32_t opcode,
	struct cg_operand first,
	struct cg_operand second,
	struct cg_operand third)
{
	struct cg_inst *inst;

	/* Finds the machine block, appends the instruction and sets its operands. */
	inst = cg_append(cg_block_at(isel->out, isel->current), opcode, 3, NULL);
	inst->op[0] = first;
	inst->op[1] = second;
	inst->op[2] = third;
}

/* Appends an instruction of four operands to the block being lowered. */
static void
p32_fp_emit4(
	struct ppc_isel *isel,
	uint32_t opcode,
	struct cg_operand first,
	struct cg_operand second,
	struct cg_operand third,
	struct cg_operand fourth)
{
	struct cg_inst *inst;

	/* Finds the machine block, appends the instruction and sets its operands. */
	inst = cg_append(cg_block_at(isel->out, isel->current), opcode, 4, NULL);
	inst->op[0] = first;
	inst->op[1] = second;
	inst->op[2] = third;
	inst->op[3] = fourth;
}

/* Returns a new virtual register of the general class. */
static cg_reg
p32_fp_gpr(
	struct ppc_isel *isel)
{
	cg_reg reg;

	reg = cg_vreg_new(isel->out, PPC_CLASS_GPR);

	/* Succeeded: the new register. */
	return reg;
}

/* Returns a new virtual register of the floating class. */
static cg_reg
p32_fp_fpr(
	struct ppc_isel *isel)
{
	cg_reg reg;

	reg = cg_vreg_new(isel->out, PPC_CLASS_FPR);

	/* Succeeded: the new register. */
	return reg;
}

/* Reports a conversion that has no instruction on this CPU. */
static void
p32_fp_refuse(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	zc_error(isel->diag, &inst->loc, "%s: the 32-bit PowerPC converts with %s only through a call that the lowering of runtime operations makes", isel->out->name, ir_op_name(inst->op));
}

/*
 * Returns a register that holds the integer operand of a conversion as a
 * whole 32-bit value: a narrow value is extended by the signedness of the
 * conversion (the upper bits of a narrow register are undefined), and a
 * constant is made in a register.
 */
static cg_reg
p32_fp_integer_source(
	struct ppc_isel *isel,
	const struct ir_inst *inst,
	int is_signed)
{
	cg_reg source;
	cg_reg extended;
	uint64_t value;
	unsigned bits;

	bits = 32;
	if (inst->from_type == IR_I8)
		bits = 8;
	else if (inst->from_type == IR_I16)
		bits = 16;

	/* A constant is the value of its low bits, made whole in a register. */
	if (inst->a[0].kind == IR_OPD_IMM) {
		value = inst->a[0].u.imm;
		if (bits < 32) {
			value &= ((uint64_t)1 << bits) - 1;
			if (is_signed && (value & ((uint64_t)1 << (bits - 1))) != 0)
				value |= 0xffffffffU & ~(((uint64_t)1 << bits) - 1);
		}

		source = ppc_isel_constant(isel, value & 0xffffffffU, 4);
		return source;
	}

	if (inst->a[0].kind != IR_OPD_VREG)
		zc_internal_error(__FILE__, __LINE__, "integer operand that is neither a register nor a constant");

	source = isel->vreg_map[inst->a[0].u.vreg];
	if (bits == 32)
		return source;

	/* A narrow value is extended with the sign or with zeros. */
	extended = p32_fp_gpr(isel);
	if (!is_signed)
		p32_fp_emit4(isel, PPC_RLWINM, cg_opd_reg(extended, 4), cg_opd_reg(source, 4), cg_opd_imm(0, 8), cg_opd_imm((int64_t)((32 - bits) << 8) | 31, 8));
	else if (bits == 8)
		p32_fp_emit2(isel, PPC_EXTSB, cg_opd_reg(extended, 4), cg_opd_reg(source, 4));
	else
		p32_fp_emit2(isel, PPC_EXTSH, cg_opd_reg(extended, 4), cg_opd_reg(source, 4));

	/* Succeeded: the extended value. */
	return extended;
}

/*
 * Lowers an integer to floating point conversion.
 *
 * A double whose high word is 0x43300000 and whose low word is a 32-bit
 * integer n is 2^52 + n.  An unsigned n is converted by subtracting 2^52.  A
 * signed n has its sign bit flipped first, which makes the low word n + 2^31
 * as an unsigned number, and 2^52 + 2^31 is subtracted.  Both results are
 * exact in a double; a binary32 result is rounded once, by FRSP.
 */
static void
p32_fp_to_float(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg dest;
	cg_reg source;
	cg_reg exponent;
	cg_reg word;
	cg_reg biased;
	cg_reg offset;
	cg_reg subtrahend;
	cg_reg difference;
	uint32_t slot;
	int is_signed;

	is_signed = (inst->op == IR_SITOFP);
	dest = isel->vreg_map[inst->result];
	source = p32_fp_integer_source(isel, inst, is_signed);
	slot = cg_slot_new(isel->out, 8, 8);

	/* The high word is the exponent word of 2^52. */
	exponent = p32_fp_gpr(isel);
	p32_fp_emit2(isel, PPC_LIS, cg_opd_reg(exponent, 4), cg_opd_imm(P32_EXPONENT_2_52_HIGH, 8));
	p32_fp_emit2(isel, PPC_STORE, cg_opd_slot(slot, 0, 4), cg_opd_reg(exponent, 4));

	/* The low word is the integer, with the sign bit flipped when it is signed. */
	word = source;
	if (is_signed) {
		word = p32_fp_gpr(isel);
		p32_fp_emit3(isel, PPC_XORIS, cg_opd_reg(word, 4), cg_opd_reg(source, 4), cg_opd_imm(P32_SIGN_WORD_HIGH, 8));
	}

	p32_fp_emit2(isel, PPC_STORE, cg_opd_slot(slot, 4, 4), cg_opd_reg(word, 4));
	biased = p32_fp_fpr(isel);
	p32_fp_emit2(isel, PPC_LFD, cg_opd_reg(biased, 8), cg_opd_slot(slot, 0, 8));

	/* The same slot then holds the constant that is subtracted: the same high word, and the low word 2^31 or 0. */
	offset = p32_fp_gpr(isel);
	if (is_signed)
		p32_fp_emit2(isel, PPC_LIS, cg_opd_reg(offset, 4), cg_opd_imm(P32_SIGN_WORD_HIGH_SIGNED, 8));
	else
		p32_fp_emit2(isel, PPC_LI, cg_opd_reg(offset, 4), cg_opd_imm(0, 8));

	p32_fp_emit2(isel, PPC_STORE, cg_opd_slot(slot, 4, 4), cg_opd_reg(offset, 4));
	subtrahend = p32_fp_fpr(isel);
	p32_fp_emit2(isel, PPC_LFD, cg_opd_reg(subtrahend, 8), cg_opd_slot(slot, 0, 8));

	/* The difference is the integer; a binary32 result is rounded from it. */
	if (inst->type == IR_F64) {
		p32_fp_emit3(isel, PPC_FSUB, cg_opd_reg(dest, 8), cg_opd_reg(biased, 8), cg_opd_reg(subtrahend, 8));
		return;
	}

	difference = p32_fp_fpr(isel);
	p32_fp_emit3(isel, PPC_FSUB, cg_opd_reg(difference, 8), cg_opd_reg(biased, 8), cg_opd_reg(subtrahend, 8));
	p32_fp_emit2(isel, PPC_FRSP, cg_opd_reg(dest, 4), cg_opd_reg(difference, 8));
}

/*
 * Lowers a floating point to signed integer conversion: the value is
 * rounded toward zero into the low word of a floating register, which is
 * written to a temporary slot and read back (the low word of a big-endian
 * doubleword is at offset 4).  A value outside the range of 32 bits gives the
 * nearest limit, and a NaN the smallest number; a narrower result keeps the
 * low bits of that.
 */
static void
p32_fp_to_integer(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg dest;
	cg_reg source;
	cg_reg rounded;
	uint32_t slot;
	unsigned size;

	if (inst->a[0].kind != IR_OPD_VREG)
		zc_internal_error(__FILE__, __LINE__, "floating operand that is no register");

	dest = isel->vreg_map[inst->result];
	source = isel->vreg_map[inst->a[0].u.vreg];
	size = ir_type_size(inst->from_type);
	slot = cg_slot_new(isel->out, 8, 8);

	rounded = p32_fp_fpr(isel);
	p32_fp_emit2(isel, PPC_FCTIWZ, cg_opd_reg(rounded, 8), cg_opd_reg(source, size));
	p32_fp_emit2(isel, PPC_STFD, cg_opd_slot(slot, 0, 8), cg_opd_reg(rounded, 8));
	p32_fp_emit2(isel, PPC_LOAD, cg_opd_reg(dest, 4), cg_opd_slot(slot, 4, 4));
}
