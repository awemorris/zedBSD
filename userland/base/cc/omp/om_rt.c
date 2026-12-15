/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The table of the OpenMP runtime entries (names, result and argument
 * types) and the calls of them, the ABI mark and the builder's block.
 */

#include <stddef.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "omp/om.h"

/*
 * Returns the module symbol of a runtime entry.
 */
uint32_t
om_rt_symbol(
	struct ir_module *m,
	enum om_rt_entry entry)
{
	ZC_UNUSED_PARAMETER(m);
	ZC_UNUSED_PARAMETER(entry);

	ZC_STUB();
	return 0;
}

/*
 * Emits a call of a runtime entry.
 */
ir_vreg
om_rt_call(
	struct ir_builder *b,
	enum om_rt_entry entry,
	const struct ir_operand *args,
	unsigned arg_count)
{
	ZC_UNUSED_PARAMETER(b);
	ZC_UNUSED_PARAMETER(entry);
	ZC_UNUSED_PARAMETER(args);
	ZC_UNUSED_PARAMETER(arg_count);

	ZC_STUB();
	return 0;
}

/*
 * Adds the reference to the runtime's ABI mark.
 */
void
om_rt_abi_mark(
	struct ir_module *m)
{
	ZC_UNUSED_PARAMETER(m);

	ZC_STUB();
}

/*
 * Gives the builder a current block.
 */
void
om_builder_ready(
	struct ir_builder *b)
{
	ZC_UNUSED_PARAMETER(b);

	ZC_STUB();
}
