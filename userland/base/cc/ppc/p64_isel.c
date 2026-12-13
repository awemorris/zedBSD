/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Instruction selection for the 64-bit PowerPC (big endian, ELF V2): IR into
 * MIR over virtual registers, over the selection core the two PowerPC
 * targets share.
 *
 * Every function has a global entry, which computes the TOC pointer r2 from
 * the entry address in r12, and a local entry after it.  Symbols are
 * reached relative to r2.  A direct call is followed by a no-operation word
 * the linker may rewrite into the restore of r2.  This file also holds the
 * frame of an allocated function and the spill code, since the frame of this
 * CPU is its own.
 *
 * The register classes are the general registers (a spilled value is a
 * doubleword) and the floating-point registers.  r0 is never allocated: it
 * reads as zero in the base of an address and the prologue and the constants
 * use it.  r1 is the stack pointer, r2 the TOC pointer and r13 the thread
 * pointer; none of them is allocated.  r31 is kept as the frame base of a
 * function that allocates stack dynamically, so it is never allocated
 * either.  r11 and r12 are the spill scratch registers of the general
 * class, f0 and f31 those of the floating class (f31 belongs to the caller,
 * so a function that spills saves it).
 */

#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ppc/ppc.h"

/*
 * The general registers allocation may use, in preference order:
 * the caller-saved argument registers first so that a leaf function saves nothing, then the callee-saved ones.
 */
static const cg_reg p64_gpr_allocatable[] = {
	PPC_R3, PPC_R4, PPC_R5, PPC_R6, PPC_R7, PPC_R8, PPC_R9, PPC_R10,
	PPC_R14, PPC_R15, PPC_R16, PPC_R17, PPC_R18, PPC_R19, PPC_R20, PPC_R21,
	PPC_R22, PPC_R23, PPC_R24, PPC_R25, PPC_R26, PPC_R27, PPC_R28, PPC_R29,
	PPC_R30,
	CG_REG_NONE
};

/*
 * The two general registers reserved for spill reloads: the scratch registers of the calling convention.
 */
static const cg_reg p64_gpr_scratch[] = {
	PPC_R11, PPC_R12, CG_REG_NONE
};

/*
 * The floating-point registers allocation may use.
 * f13 carries the thirteenth floating argument, so it is allocated and not a scratch register.
 */
static const cg_reg p64_fpr_allocatable[] = {
	PPC_F1, PPC_F2, PPC_F3, PPC_F4, PPC_F5, PPC_F6, PPC_F7, PPC_F8,
	PPC_F9, PPC_F10, PPC_F11, PPC_F12, PPC_F13, PPC_F14, PPC_F15, PPC_F16,
	PPC_F17, PPC_F18, PPC_F19, PPC_F20, PPC_F21, PPC_F22, PPC_F23, PPC_F24,
	PPC_F25, PPC_F26, PPC_F27, PPC_F28, PPC_F29,
	CG_REG_NONE
};

/*
 * The two floating-point registers reserved for spill reloads.
 */
static const cg_reg p64_fpr_scratch[] = {
	PPC_F0, PPC_F31, CG_REG_NONE
};

/*
 * The register classes of the 64-bit PowerPC.
 *
 * Values referenced: [ELFV2] 2.2.1.1 Table 2.19 (r14 to r31 and f14 to f31 belong to the caller;
 * r0, r11, r12 and f0 are volatile scratch registers; f1 to f13 carry arguments).
 */
static const struct cg_reg_class p64_classes[2] = {
	{ "gpr", 8, p64_gpr_allocatable, p64_gpr_scratch, PPC_GPR_CALLEE_SAVED },
	{ "fpr", 8, p64_fpr_allocatable, p64_fpr_scratch, PPC_FPR_CALLEE_SAVED }
};

/*
 * The code generator of the 64-bit PowerPC.
 */
const struct cg_target_ops p64_cg_target_ops = {
	&zc_target_ppc64,
	2,
	p64_classes,
	p64_lower_function,
	ppc_operand_info,
	ppc_successors,
	p64_spill_code,
	p64_finish_frame,
	ppc_emit_body,
	ppc_register_name
};

/*
 * Lowers one IR function into MIR with virtual registers.
 */
int
p64_lower_function(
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
 * Lowers the entry of a function: the global entry, the local entry and the parameters.
 */
void
p64_isel_entry(
	struct ppc_isel *isel)
{
	ZC_UNUSED_PARAMETER(isel);

	ZC_STUB();
}

/*
 * Lowers a call: the argument registers, the branch with the word after it, or the indirect call through r12.
 */
void
p64_isel_call(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/*
 * Lowers the address of a global symbol relative to the TOC pointer.
 */
void
p64_isel_address(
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
p64_spill_code(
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
p64_finish_frame(
	struct cg_func *func)
{
	ZC_UNUSED_PARAMETER(func);

	ZC_STUB();
}
