/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Floating point for the 32-bit PowerPC: the conversions between integer and
 * floating point.  The arithmetic, the comparisons and the conversions
 * between single and double are the shared core's.
 *
 * A 32-bit integer is converted to floating point by building a double in a
 * temporary slot from the exponent word of 2^52 and the integer, and
 * subtracting the constant 2^52 (adjusted for the sign); a conversion to
 * integer rounds toward zero in a floating register and reads the low word
 * of the result back from the slot.
 */

#include <stdint.h>

#include "lib/zc.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ppc/ppc.h"

/*
 * Lowers a conversion between integer and floating point.
 */
void
p32_fp_convert(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}
