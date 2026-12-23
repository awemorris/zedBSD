/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The baseline compiler's templates of what is not a number's: for now the
 * end of ADD's, whose operands are not both numbers.  baseline.h says what
 * every template keeps.
 */

#include "vm/jit/baseline.h"

#include <stdint.h>

#if VM_MASM_ARCH != VM_MASM_ARCH_NONE

/*
 * Writes the end of ADD's template: what it does when the operands, which
 * are in T0 and T1 and in the frame, are not both numbers.  It ends by
 * falling through to the next instruction, or goes to slow with nothing
 * written.
 */
void
vm_jit_bl_add_other(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op,
	vm_masm_label slow)
{
	UNUSED_PARAMETER(pc);
	UNUSED_PARAMETER(op);

	/* Every such addition is the step's. */
	vm_masm_jump(&bl->masm, slow);
}

#endif
