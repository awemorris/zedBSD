/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Instruction selection for m68k: IR into MIR over virtual registers.
 *
 * Integer values live in the data registers; a value used as the base of a
 * memory access is moved to an address register first.  A 64-bit integer and
 * a software-floating double live in two virtual registers (the high word
 * and the low word, since the machine is big endian); a hardware-floating
 * value lives in a frame slot, since fp0 and fp1 are only the temporaries of
 * one instruction sequence.
 *
 * The register classes are the data registers d0 to d5 and the address
 * registers a0 to a3.  d6 and d7 are the spill scratch registers of the data
 * class, a4 and a5 those of the address class; a6 is the frame pointer and a7
 * the stack pointer, so neither is allocated.  A scratch register survives a
 * call, so a function that spills saves it.
 *
 * Operands are written source first and destination last, as in the text.
 */

#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "m68k/m68k.h"

/*
 * The data registers allocation may use, in preference order: the caller-saved
 * d0 and d1 first so that a leaf function saves nothing.
 */
static const cg_reg m68k_data_allocatable[] = {
	M68K_D0, M68K_D1, M68K_D2, M68K_D3, M68K_D4, M68K_D5,
	CG_REG_NONE
};

/*
 * The two data registers reserved for spill reloads.
 */
static const cg_reg m68k_data_scratch[] = {
	M68K_D6, M68K_D7, CG_REG_NONE
};

/*
 * The address registers allocation may use, in preference order.
 */
static const cg_reg m68k_addr_allocatable[] = {
	M68K_A0, M68K_A1, M68K_A2, M68K_A3,
	CG_REG_NONE
};

/*
 * The two address registers reserved for spill reloads.
 */
static const cg_reg m68k_addr_scratch[] = {
	M68K_A4, M68K_A5, CG_REG_NONE
};

/*
 * The callee-saved data registers d2 to d7 and address registers a2 to a5.
 */
#define M68K_DATA_CALLEE_SAVED	((uint64_t)0x3FU << M68K_D2)
#define M68K_ADDR_CALLEE_SAVED	((uint64_t)0x0FU << M68K_A2)

/*
 * The register classes of m68k: the data registers and the address registers (a spilled value is one word in both).
 *
 * Values referenced: the GNU m68k ABI as observed in objects compiled by GCC 14.4.0 for m68k-elf (d2 to d7 and
 * a2 to a6 belong to the caller: the prologue saves them with the movem.l mask 0x3f3e; d0, d1, a0 and a1 are
 * volatile).
 */
static const struct cg_reg_class m68k_classes[2] = {
	{ "data", 4, m68k_data_allocatable, m68k_data_scratch, M68K_DATA_CALLEE_SAVED },
	{ "addr", 4, m68k_addr_allocatable, m68k_addr_scratch, M68K_ADDR_CALLEE_SAVED }
};

/*
 * The code generator of m68k.
 */
const struct cg_target_ops m68k_cg_target_ops = {
	&zc_target_m68k,
	2,
	m68k_classes,
	m68k_lower_function,
	m68k_operand_info,
	m68k_successors,
	m68k_spill_code,
	m68k_finish_frame,
	m68k_emit_body,
	m68k_register_name
};

/*
 * Lowers one IR function into MIR with virtual registers.
 */
int
m68k_lower_function(
	struct cg_func *out,
	const struct ir_module *module,
	const struct ir_func *func,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(out);
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return 0;
}

/*
 * Reports the register operands and the properties of one MIR instruction.
 */
void
m68k_operand_info(
	const struct cg_inst *inst,
	struct cg_operand_info *info)
{
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(info);

	ZC_STUB();
}

/*
 * Appends the blocks one terminator can reach.
 */
void
m68k_successors(
	const struct cg_inst *terminator,
	struct zc_vec *succs)
{
	ZC_UNUSED_PARAMETER(terminator);
	ZC_UNUSED_PARAMETER(succs);

	ZC_STUB();
}

/*
 * Lowers a 64-bit ADD, SUB or NEG.
 */
void
m68k_pair_add(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/*
 * Lowers a 64-bit SHL, LSHR or ASHR by a constant count.
 */
void
m68k_pair_shift_imm(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/*
 * Lowers a 64-bit comparison, fused with the branch that follows it when there is one.
 */
void
m68k_pair_compare(
	struct m68k_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *next)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(next);

	ZC_STUB();
}

/*
 * Lowers a 64-bit SEXT, ZEXT or TRUNC.
 */
void
m68k_pair_extend(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}
