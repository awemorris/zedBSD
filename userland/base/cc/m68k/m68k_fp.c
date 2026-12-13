/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Floating point for m68k.
 *
 * Hardware floating point uses fp0 and fp1 only as the temporaries of one
 * instruction sequence: each IR instruction loads its operands from their
 * frame slots, computes, and stores the result into the slot of its
 * register, rounding to the type's precision.  The instructions are the set
 * the 68881, the 68882 and the 68040 share.  Software floating point has no
 * floating point instruction; the arithmetic has become calls before
 * selection starts, and what is left to the code generator is the negation,
 * which flips a sign bit of an integer register.
 */

#include <stdint.h>

#include "lib/zc.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "m68k/m68k.h"

/*
 * Lowers a floating-point arithmetic or negation instruction.
 */
void
m68k_fp_arith(
	struct m68k_isel *isel,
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
m68k_fp_compare(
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
 * Lowers a conversion between integer and floating point, or between float and double.
 */
void
m68k_fp_convert(
	struct m68k_isel *isel,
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
m68k_soft_fneg(
	struct m68k_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}
