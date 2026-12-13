/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The end of the PowerPC code generators: the assembly text of a function
 * body, shared by the 32-bit and the 64-bit targets.  Each line is a tab,
 * the mnemonic (the extended mnemonics for conditional branches), a tab and
 * the operands separated by commas, with registers as %r3, %f1 and %cr0.  A
 * conditional branch whose target is out of the reach of its 14-bit field is
 * written as the inverted branch over an unconditional one.
 */

#include <stdint.h>

#include "lib/zc.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ppc/ppc.h"

/*
 * Writes one function's body as assembly text.
 */
void
ppc_emit_body(
	const struct cg_func *func,
	const struct ir_module *module,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/*
 * Returns the name of a register without the '%'.
 */
const char *
ppc_register_name(
	cg_reg reg,
	unsigned size)
{
	ZC_UNUSED_PARAMETER(reg);
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
	return NULL;
}
