/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Instruction selection for the 32-bit PowerPC: IR into MIR over virtual
 * registers, over the selection core the two PowerPC targets share.
 *
 * A 64-bit integer lives in two virtual registers (the high word and the low
 * word) and is added, subtracted and negated through the carry bit of the
 * fixed-point exception register.  Floating-point values live in the
 * floating-point registers.  This file also holds the frame of an allocated
 * function and the spill code, since the frame of this CPU is its own.
 *
 * The register classes are the general registers (a spilled value is one
 * word) and the floating-point registers (a spilled value is a doubleword).
 * r0 is never allocated: it reads as zero in the base of an address and the
 * prologue and the constants use it.  r1 is the stack pointer, r2 the thread
 * pointer and r13 the small data pointer; none of them is allocated.  r31 is
 * kept as the frame base of a function that allocates stack dynamically, so
 * it is never allocated either, and position-independent code keeps r30 for
 * the global offset table pointer.  r11 and r12 are the spill scratch
 * registers of the general class, f0 and f13 those of the floating class.
 */

#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ppc/ppc.h"

/*
 * The general registers allocation may use in code that does not reserve r30, in preference order:
 * the caller-saved argument registers first so that a leaf function saves nothing, then the callee-saved ones.
 */
static const cg_reg p32_gpr_allocatable[] = {
	PPC_R3, PPC_R4, PPC_R5, PPC_R6, PPC_R7, PPC_R8, PPC_R9, PPC_R10,
	PPC_R14, PPC_R15, PPC_R16, PPC_R17, PPC_R18, PPC_R19, PPC_R20, PPC_R21,
	PPC_R22, PPC_R23, PPC_R24, PPC_R25, PPC_R26, PPC_R27, PPC_R28, PPC_R29,
	PPC_R30,
	CG_REG_NONE
};

/*
 * The general registers of position-independent code: the same without r30, which holds the global offset table pointer.
 */
static const cg_reg p32_gpr_allocatable_pic[] = {
	PPC_R3, PPC_R4, PPC_R5, PPC_R6, PPC_R7, PPC_R8, PPC_R9, PPC_R10,
	PPC_R14, PPC_R15, PPC_R16, PPC_R17, PPC_R18, PPC_R19, PPC_R20, PPC_R21,
	PPC_R22, PPC_R23, PPC_R24, PPC_R25, PPC_R26, PPC_R27, PPC_R28, PPC_R29,
	CG_REG_NONE
};

/*
 * The two general registers reserved for spill reloads: the scratch registers of the calling convention.
 */
static const cg_reg p32_gpr_scratch[] = {
	PPC_R11, PPC_R12, CG_REG_NONE
};

/*
 * The floating-point registers allocation may use.
 * f0 and f13 are the spill scratch registers; f1 to f8 carry arguments.
 */
static const cg_reg p32_fpr_allocatable[] = {
	PPC_F1, PPC_F2, PPC_F3, PPC_F4, PPC_F5, PPC_F6, PPC_F7, PPC_F8,
	PPC_F9, PPC_F10, PPC_F11, PPC_F12,
	PPC_F14, PPC_F15, PPC_F16, PPC_F17, PPC_F18, PPC_F19, PPC_F20, PPC_F21,
	PPC_F22, PPC_F23, PPC_F24, PPC_F25, PPC_F26, PPC_F27, PPC_F28, PPC_F29,
	PPC_F30, PPC_F31,
	CG_REG_NONE
};

/*
 * The two floating-point registers reserved for spill reloads.
 */
static const cg_reg p32_fpr_scratch[] = {
	PPC_F0, PPC_F13, CG_REG_NONE
};

/*
 * The register classes of code that does not reserve r30.
 *
 * Values referenced: [PPCABI] 3 "Registers" (r14 to r31 and f14 to f31 belong to the caller; r0,
 * r11, r12, f0 and f9 to f13 are volatile scratch registers).
 */
static const struct cg_reg_class p32_classes[2] = {
	{ "gpr", 4, p32_gpr_allocatable, p32_gpr_scratch, PPC_GPR_CALLEE_SAVED },
	{ "fpr", 8, p32_fpr_allocatable, p32_fpr_scratch, PPC_FPR_CALLEE_SAVED }
};

/*
 * The register classes of position-independent code: the same, without r30 to allocate.
 */
static const struct cg_reg_class p32_classes_pic[2] = {
	{ "gpr", 4, p32_gpr_allocatable_pic, p32_gpr_scratch, PPC_GPR_CALLEE_SAVED },
	{ "fpr", 8, p32_fpr_allocatable, p32_fpr_scratch, PPC_FPR_CALLEE_SAVED }
};

/*
 * The code generator of the 32-bit PowerPC for code that does not need the global offset table.
 */
const struct cg_target_ops p32_cg_target_ops = {
	&zc_target_ppc32,
	2,
	p32_classes,
	p32_lower_function,
	ppc_operand_info,
	ppc_successors,
	p32_spill_code,
	p32_finish_frame,
	ppc_emit_body,
	ppc_register_name
};

/*
 * The code generator of the 32-bit PowerPC for position-independent code, which keeps r30 for the global offset table pointer.
 */
const struct cg_target_ops p32_cg_target_ops_pic = {
	&zc_target_ppc32,
	2,
	p32_classes_pic,
	p32_lower_function,
	ppc_operand_info,
	ppc_successors,
	p32_spill_code,
	p32_finish_frame,
	ppc_emit_body,
	ppc_register_name
};

/*
 * Lowers one IR function into MIR with virtual registers.
 */
int
p32_lower_function(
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
 * Lowers a 64-bit integer instruction in a register pair.
 */
void
p32_isel_pair(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/*
 * Lowers a call: the argument registers, the variable-argument mark in cr1, the branch and the result.
 */
void
p32_isel_call(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/*
 * Lowers the address of a global symbol.
 */
void
p32_isel_address(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/*
 * Appends the load or store of a physical register from or to a spill slot.
 */
void
p32_spill_code(
	struct cg_func *func,
	struct zc_vec *insts,
	cg_reg reg,
	unsigned reg_class,
	int32_t slot,
	int is_load)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(insts);
	ZC_UNUSED_PARAMETER(reg);
	ZC_UNUSED_PARAMETER(reg_class);
	ZC_UNUSED_PARAMETER(slot);
	ZC_UNUSED_PARAMETER(is_load);

	ZC_STUB();
}

/*
 * Lays out the frame of an allocated function: slots, saves, prologue and epilogues.
 */
void
p32_finish_frame(
	struct cg_func *func)
{
	ZC_UNUSED_PARAMETER(func);

	ZC_STUB();
}
