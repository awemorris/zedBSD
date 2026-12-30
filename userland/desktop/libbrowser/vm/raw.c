/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * WebAssembly's code units (vm/raw.h): the check of a unit when it is made,
 * and the loop that runs one.
 */

#define VM_SLOT_API 1

#include "vm/interpreter-run.h"
#include "vm/raw.h"

#include <errno.h>

/* The operations of vm/raw-ops.inc: their names, lengths and operands. */
#define VM_RAW_OPERATION(name, words, operands)	{ #name, words, operands },
const struct vm_raw_op_info vm_raw_ops[VM_RAW_OP_COUNT] = {
#include "vm/raw-ops.inc"
};
#undef VM_RAW_OPERATION

/*
 * Checks a unit of WebAssembly's before it is made.
 */
int
vm_raw_check(
	const struct vm_code *code,
	uint32_t *bad_offset)
{
	UNUSED_PARAMETER(code);

	/* Nothing is checked yet, so nothing is let in. */
	*bad_offset = 0;
	return EINVAL;
}

/*
 * Runs the instructions of the frame and of the frames of WebAssembly it
 * calls.
 */
int
vm_raw_run(
	struct interpreter *run)
{
	UNUSED_PARAMETER(run);

	/* No instruction is run yet. */
	return ENOTSUP;
}
