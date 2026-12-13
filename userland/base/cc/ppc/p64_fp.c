/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Floating point for the 64-bit PowerPC: the conversions between integer and
 * floating point.  The arithmetic, the comparisons and the conversions
 * between single and double are the shared core's.
 *
 * An integer is converted to floating point by storing it in a temporary
 * slot, loading it into a floating register and converting the doubleword;
 * a conversion to integer rounds toward zero in a floating register and
 * reads the doubleword back from the slot.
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
p64_fp_convert(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}
