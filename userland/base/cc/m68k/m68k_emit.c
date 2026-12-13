/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The end of the m68k code generator: the frame of an allocated function
 * (slot offsets from a6, the saves of the callee-saved registers, the
 * prologue and the epilogues), the spill loads and stores, and the Motorola
 * text of a function body.
 */

#include <stdint.h>

#include "lib/zc.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "m68k/m68k.h"

/*
 * Appends the load or store of a physical register from or to a spill slot.
 */
void
m68k_spill_code(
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
m68k_finish_frame(
	struct cg_func *func)
{
	ZC_UNUSED_PARAMETER(func);

	ZC_STUB();
}

/*
 * Writes one function's body as Motorola assembly.
 */
void
m68k_emit_body(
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
 * Returns the name of a register accessed with size bytes, without '%'.
 */
const char *
m68k_register_name(
	cg_reg reg,
	unsigned size)
{
	ZC_UNUSED_PARAMETER(reg);
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
	return NULL;
}
