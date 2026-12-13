/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The lowering of the operations a target cannot do in instructions.
 *
 * Software floating point and the 64-bit integer operations of 32-bit
 * targets become calls of the runtime functions (libgcc and compiler-rt
 * names), chosen by a table of rules of the module's target and features.
 * x86_64, arm64 and riscv64 have an empty table: their modules pass through
 * unchanged.
 */

#include <stdint.h>

#include "lib/zc.h"
#include "ir/ir.h"

/*
 * Rewrites the operations the module's target and features cannot do in
 * instructions into calls of the runtime functions: 0, or -1 after a diagnostic.
 */
int
ir_lower_run(
	struct ir_module *module)
{
	ZC_UNUSED_PARAMETER(module);

	ZC_STUB();
	return 0;
}
