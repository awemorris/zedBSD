/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Floating point for i386.
 *
 * Hardware floating point uses the x87 stack, which is empty between IR
 * instructions: each instruction loads its operands from their frame slots,
 * computes, and stores the result into the slot of its register, rounding to
 * the type's precision.  Software floating point has no x87 instruction; the
 * arithmetic has become calls before selection starts, and what is left to
 * the code generator is the negation, which flips a sign bit of an integer
 * register.
 */

#include <stdint.h>

#include "lib/zc.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "i386/i386.h"

/*
 * Lowers a floating-point arithmetic or negation instruction.
 */
void
i386_x87_arith(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/*
 * Lowers a floating-point comparison, fused with the branch that follows it when there is one.
 */
void
i386_x87_compare(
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
 * Lowers a conversion between integer and floating point, or between float and double.
 */
void
i386_x87_convert(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/*
 * Lowers the negation of a software-floating value.
 */
void
i386_soft_fneg(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}
