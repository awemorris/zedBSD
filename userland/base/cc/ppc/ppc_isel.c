/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The instruction selection the two PowerPC targets share: the integer
 * instructions of at most the word size, loads and stores, branches and
 * switches, constants, floating-point arithmetic and comparisons, and the
 * description of each MIR instruction the allocator reads.
 *
 * The word size (4 or 8) comes from the variant in struct ppc_isel; what
 * differs between the two CPUs (the calling convention, the way a symbol is
 * reached, 64-bit integers in pairs) is selected in p32_isel.c and
 * p64_isel.c.  Operands are written destination first.  A compare is made
 * in cr0 (cr1 for floating point) and a conditional branch reads it.
 */

#include <stdint.h>

#include "lib/zc.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ppc/ppc.h"

/*
 * Reports the register operands and the properties of one MIR instruction.
 */
void
ppc_operand_info(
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
ppc_successors(
	const struct cg_inst *terminator,
	struct zc_vec *succs)
{
	ZC_UNUSED_PARAMETER(terminator);
	ZC_UNUSED_PARAMETER(succs);

	ZC_STUB();
}

/*
 * Lowers an integer instruction of at most the word size.
 */
void
ppc_isel_word_op(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/*
 * Lowers a load or a store.
 */
void
ppc_isel_load_store(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/*
 * Lowers a branch, conditional or not, and the return.
 */
void
ppc_isel_branch(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/*
 * Lowers a switch.
 */
void
ppc_isel_switch(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/*
 * Makes a virtual register hold an integer constant.
 */
cg_reg
ppc_isel_constant(
	struct ppc_isel *isel,
	uint64_t value,
	unsigned size)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(value);
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
	return CG_REG_NONE;
}

/*
 * Lowers a floating-point arithmetic, comparison, negation, extension or truncation instruction.
 */
void
ppc_isel_fp_op(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}
