/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The baseline compiler's templates of named properties and globals.  Each
 * calls the short C function of its instruction (property.c) with the instruction's
 * inline cache entry, whose table is made once and never moves while the unit
 * lives, so its address is an immediate of the code.  Calling C costs a few
 * instructions more than inline code would, and saves the hundreds of bytes
 * an inline hit would take at every instruction.  What the entry holds is
 * read when the code runs, not when it is compiled: an entry that is filled
 * or changes later is answered the same.
 *
 * A template writes no cell of the heap and reads no object; baseline.h says
 * what every template keeps.
 */

#include "vm/jit/baseline.h"
#include "vm/jit/property.h"
#include "vm/bytecode.h"
#include "vm/internal.h"

#include <stddef.h>
#include <stdint.h>

#if VM_MASM_ARCH != VM_MASM_ARCH_NONE

static int jit_bl_property_call(struct vm_jit_bl *bl, uint32_t pc, uint32_t function, uint32_t first, uint32_t second);

/*
 * Writes a named-property or global instruction: VM_JIT_BL_DONE, or
 * VM_JIT_BL_STEP for an instruction whose unit has no cache table or whose registers do not fit
 * the operands' argument.
 */
int
vm_jit_bl_property(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op)
{
	vm_value length_key;
	uint32_t function;
	int result;

	/* Each instruction, with its register operands (a global instruction has one). */
	switch (op[0]) {
	case VM_OP_GET_PROP:
		/* A string answers "length" itself, so that read has a function of its own. */
		function = VM_JIT_C_PROP_GET;
		length_key = vm_common_key(bl->heap, VM_COMMON_KEY_LENGTH);
		if (bl->code->constants[op[3]] == length_key)
			function = VM_JIT_C_PROP_LENGTH;
		result = jit_bl_property_call(bl, pc, function, op[1], op[2]);
		break;
	case VM_OP_PUT_PROP:
		result = jit_bl_property_call(bl, pc, VM_JIT_C_PROP_PUT, op[1], op[3]);
		break;
	case VM_OP_GET_GLOBAL:
	case VM_OP_GET_GLOBAL_TYPEOF:
		result = jit_bl_property_call(bl, pc, VM_JIT_C_PROP_GET_GLOBAL, op[1], 0U);
		break;
	case VM_OP_PUT_GLOBAL:
		result = jit_bl_property_call(bl, pc, VM_JIT_C_PROP_PUT_GLOBAL, op[2], 0U);
		break;
	default:
		result = VM_JIT_BL_STEP;
		break;
	}

	/* What was done with it. */
	return result;
}

/* Calls the short function of the instruction at pc with its cache entry and its register operands. */
static int
jit_bl_property_call(
	struct vm_jit_bl *bl,
	uint32_t pc,
	uint32_t function,
	uint32_t first,
	uint32_t second)
{
	struct vm_masm_arg args[VM_JIT_BL_ARGS_MAX];
	struct vm_inline_cache *cache;
	uint32_t operands;

	/* The operands' argument holds two registers of 16 bits each. */
	if (first > VM_JIT_PROPERTY_REGISTER_MAX || second > VM_JIT_PROPERTY_REGISTER_MAX)
		return VM_JIT_BL_STEP;

	/* The instruction's entry, whose table is made now if no run has made it. */
	cache = vm_code_cache(bl->code, pc);
	if (cache == NULL)
		return VM_JIT_BL_STEP;

	/* The run, the frame's registers, the entry and the operands (an int32 is given sign-extended). */
	operands = first | (second << VM_JIT_PROPERTY_REGISTER_BITS);
	args[0].kind = VM_MASM_ARG_REG;
	args[0].reg = VM_MASM_RUN;
	args[0].value = 0;
	args[1].kind = VM_MASM_ARG_REG;
	args[1].reg = VM_MASM_REGS;
	args[1].value = 0;
	args[2].kind = VM_MASM_ARG_IMM;
	args[2].reg = VM_MASM_RUN;
	args[2].value = (uint64_t)(uintptr_t)cache;
	args[3].kind = VM_MASM_ARG_IMM;
	args[3].reg = VM_MASM_RUN;
	args[3].value = (uint64_t)(int64_t)(int32_t)operands;

	/* The call, which leaves on a status that is not 0. */
	vm_jit_bl_helper(bl, pc, function, 4U, args);

	/* Succeeded: the instruction is written. */
	return VM_JIT_BL_DONE;
}

#endif
