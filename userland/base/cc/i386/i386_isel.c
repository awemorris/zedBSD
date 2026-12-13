/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Instruction selection for i386: IR into MIR over virtual registers.
 *
 * Values that the calling convention or an instruction fixes in a register
 * (results, the dividend of idiv, shift counts, byte stores) are copied into
 * that physical register right around the instruction; two-address
 * instructions copy their first source into the destination first.  A
 * 64-bit integer and a software-floating double live in two virtual
 * registers (the low half and the high half); a hardware-floating value
 * lives in a frame slot, since the x87 stack is empty between instructions.
 *
 * Only the general registers are allocated.  esi and edi are the spill
 * scratch registers, and ebx is the global offset table pointer in code that
 * is position independent, so that table of allocatable registers is a
 * second table.
 *
 * Operands are written destination first.  A virtual register is as wide as
 * the machine register; the size of an operand is the width of the access.
 */

#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "i386/i386.h"

/*
 * The general registers allocation may use in code that does not reserve ebx, in preference order:
 * the caller-saved ones first so that a leaf function saves nothing.
 * esp and ebp are the stack and frame pointers; esi and edi are the spill scratch registers.
 */
static const cg_reg i386_gpr_allocatable[] = {
	I386_EAX, I386_ECX, I386_EDX, I386_EBX,
	CG_REG_NONE
};

/*
 * The general registers allocation may use in position-independent code:
 * ebx holds the global offset table pointer, so only the caller-saved ones remain.
 */
static const cg_reg i386_gpr_allocatable_pic[] = {
	I386_EAX, I386_ECX, I386_EDX,
	CG_REG_NONE
};

/*
 * The two general registers reserved for spill reloads.
 * They are the callee-saved esi and edi, since only three caller-saved registers exist
 * and division, shifts and calls need them fixed.
 */
static const cg_reg i386_gpr_scratch[] = {
	I386_ESI, I386_EDI, CG_REG_NONE
};

/*
 * The register classes of code that does not reserve ebx: the general registers only.
 * ebx, esi and edi survive a call; a spilled value is one word, so it takes 4 bytes.
 *
 * Values referenced: [I386ABI] 1.0, 2.2.1 (Table 2.3: ebx, esi, edi, ebp and esp belong to the caller).
 */
static const struct cg_reg_class i386_classes[1] = {
	{ "gpr", 4, i386_gpr_allocatable, i386_gpr_scratch,
	  ((uint64_t)1 << I386_EBX) | ((uint64_t)1 << I386_ESI) | ((uint64_t)1 << I386_EDI) }
};

/*
 * The register classes of position-independent code: the same, without ebx to allocate.
 */
static const struct cg_reg_class i386_classes_pic[1] = {
	{ "gpr", 4, i386_gpr_allocatable_pic, i386_gpr_scratch,
	  ((uint64_t)1 << I386_EBX) | ((uint64_t)1 << I386_ESI) | ((uint64_t)1 << I386_EDI) }
};

/*
 * The code generator of i386 for code that does not need the global offset table.
 */
const struct cg_target_ops i386_cg_target_ops = {
	&zc_target_i386,
	1,
	i386_classes,
	i386_lower_function,
	i386_operand_info,
	i386_successors,
	i386_spill_code,
	i386_finish_frame,
	i386_emit_body,
	i386_register_name
};

/*
 * The code generator of i386 for position-independent code, which keeps ebx for the global offset table pointer.
 */
const struct cg_target_ops i386_cg_target_ops_pic = {
	&zc_target_i386,
	1,
	i386_classes_pic,
	i386_lower_function,
	i386_operand_info,
	i386_successors,
	i386_spill_code,
	i386_finish_frame,
	i386_emit_body,
	i386_register_name
};

/*
 * Lowers one IR function into MIR with virtual registers.
 */
int
i386_lower_function(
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
i386_operand_info(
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
i386_successors(
	const struct cg_inst *terminator,
	struct zc_vec *succs)
{
	ZC_UNUSED_PARAMETER(terminator);
	ZC_UNUSED_PARAMETER(succs);

	ZC_STUB();
}
