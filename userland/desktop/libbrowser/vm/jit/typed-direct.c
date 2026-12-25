/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The typed operations as machine code (typed.h says what such a function is
 * given and may do).  Each gives for every input the answer of the C function
 * of the same operation (typed.c), which the tests compare.  An operation with
 * none here is done by its function.
 */

#include "vm/jit/typed.h"
#include "vm/jit/jit.h"

#include <stddef.h>

/*
 * Reports the machine code of an operation, or NULL when there is none: every
 * operation is done by its function.
 */
vm_jit_typed_direct
vm_jit_typed_direct_of(
	uint32_t op)
{
	/* No operation has machine code yet. */
	(void)op;
	return NULL;
}

/* Tells whether a version writes an operation as machine code rather than a call of its function. */
int
vm_jit_typed_is_direct(
	const struct vm_jit_config *config,
	uint32_t op)
{
	vm_jit_typed_direct direct;

	/* Only a typed operation has machine code. */
	if (op < VM_JIT_IR_CHECK_INT32 || op >= VM_JIT_IR_OP_COUNT)
		return 0;

	/* The tests may keep one on its function. */
	if (((config->opt_c >> (op - VM_JIT_IR_CHECK_INT32)) & 1U) != 0U)
		return 0;

	/* It has machine code. */
	direct = vm_jit_typed_direct_of(op);
	if (direct == NULL)
		return 0;

	/* Written as machine code. */
	return 1;
}
