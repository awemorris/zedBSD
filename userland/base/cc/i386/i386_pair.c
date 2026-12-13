/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The 64-bit integer operations of i386, written as instructions on the two
 * halves of a register pair: the carry and borrow chains of addition and
 * subtraction, the shifts by a constant count, the comparisons, and the
 * extensions from and truncations to 32 bits.  The operations that need a
 * helper call have been replaced by calls before selection starts.
 */

#include <stdint.h>

#include "lib/zc.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "i386/i386.h"

/*
 * Lowers a 64-bit ADD, SUB or NEG.
 */
void
i386_pair_add(
	struct i386_isel *isel,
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
i386_pair_shift_imm(
	struct i386_isel *isel,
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
i386_pair_compare(
	struct i386_isel *isel,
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
i386_pair_extend(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}
