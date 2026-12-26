/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Leaving the machine code of an optimized version (opt.h): the one place
 * that puts the values the code holds back into the registers of the frame,
 * so that the interpreter can run the instruction the code left at.
 */

#include "vm/jit/opt.h"
#include "vm/jit/feedback.h"
#include "vm/jit/typed.h"
#include "vm/interpreter-run.h"
#include "vm/internal.h"

#include <assert.h>
#include <stdlib.h>

static vm_value opt_leave_value(const struct interpreter *run, const vm_value *registers,
				const struct vm_jit_opt_value *value, const uint64_t *locals);
static vm_value opt_leave_box(uint32_t operation, uint64_t bits);
static void opt_leave_note(const struct interpreter *run, const struct vm_jit_opt_exit *record);

/*
 * Restores the frame of a run that leaves a version at one of its exits: every
 * value of the exit's record is read and boxed into the version's room first,
 * then written into its register, so that registers may take each other's
 * values.  locals are the version's slots.  Sets run->pc to the instruction
 * left at and returns INTERPRETER_STEP.  It allocates nothing and cannot fail.
 */
int VM_JIT_ABI
vm_jit_leave(
	struct interpreter *run,
	struct vm_jit_opt *version,
	uint32_t exit,
	const uint64_t *locals)
{
	const struct vm_jit_opt_exit *record;
	const struct vm_jit_opt_value *value;
	vm_value *registers;
	uint32_t index;

	/* The exit's record, within the tables the version was made with, and the frame's registers. */
	assert(exit < version->exit_count);
	record = &version->exits[exit];
	assert(record->count <= version->work_count);
	registers = &run->realm->stack[run->base + FRAME_HEADER];

	/* Every value, before any register changes. */
	for (index = 0; index < record->count; index++) {
		value = &version->values[record->first + index];
		version->work[index] = opt_leave_value(run, registers, value, locals);
	}

	/* Then into the registers. */
	for (index = 0; index < record->count; index++) {
		value = &version->values[record->first + index];
		registers[value->reg] = version->work[index];
	}

	/* The interpreter does the instruction. */
	run->pc = record->pc;

	/* What the step cannot see of why the code left goes into the type record. */
	opt_leave_note(run, record);

	/* What the exit does to the version and its unit (opt-run.c). */
	vm_jit_opt_left(run, version, exit);

	/* Succeeded: the frame is restored. */
	return INTERPRETER_STEP;
}

/* Gives the value a register is to hold, from where the record says it is. */
static vm_value
opt_leave_value(
	const struct interpreter *run,
	const vm_value *registers,
	const struct vm_jit_opt_value *value,
	const uint64_t *locals)
{
	vm_value result;

	/* A slot's value is boxed, a register's or a constant is taken as it is. */
	switch (value->kind) {
	case VM_JIT_OPT_FROM_INT32:
		result = opt_leave_box(VM_JIT_IR_BOX_INT32, locals[value->where]);
		break;
	case VM_JIT_OPT_FROM_DOUBLE:
		result = opt_leave_box(VM_JIT_IR_BOX_DOUBLE, locals[value->where]);
		break;
	case VM_JIT_OPT_FROM_BOOL:
		result = opt_leave_box(VM_JIT_IR_BOX_BOOL, locals[value->where]);
		break;
	case VM_JIT_OPT_FROM_REGISTER:
		result = registers[value->where];
		break;
	case VM_JIT_OPT_FROM_CONSTANT_INT32:
		result = vm_value_int32((int32_t)value->where);
		break;
	case VM_JIT_OPT_FROM_POOL:
		result = run->code->constants[value->where];
		break;
	case VM_JIT_OPT_FROM_UNDEFINED:
		result = VM_VALUE_UNDEFINED;
		break;
	case VM_JIT_OPT_FROM_EMPTY:
		result = VM_VALUE_EMPTY;
		break;
	default:
		/* No plan makes another kind: the version's tables are broken. */
		abort();
	}

	/* Gives the value for the register. */
	return result;
}

/* Boxes a slot's bits by the typed operation that means it, which always does. */
static vm_value
opt_leave_box(
	uint32_t operation,
	uint64_t bits)
{
	const struct vm_jit_typed *typed;
	uint64_t result;

	/* A box never leaves. */
	typed = vm_jit_typed_op(operation);
	result = VM_VALUE_UNDEFINED;
	(void)typed->function(bits, 0, &result);

	/* Gives the boxed value. */
	return (vm_value)result;
}

/*
 * Records in the unit's type feedback what an exit saw that the step cannot:
 * the operands of an operation are int32s and its result is not.  An exit that
 * was forced, by the stress or by a test, saw nothing, and a version with no
 * unit state has no record.
 */
static void
opt_leave_note(
	const struct interpreter *run,
	const struct vm_jit_opt_exit *record)
{
	/* Only a result that was no int32 is for the record. */
	if (record->note != VM_JIT_TYPED_NOTE_RESULT_DOUBLE)
		return;

	/* A forced exit is no failure of the operation. */
	if (record->forced != 0U)
		return;

	/* A unit the compilers hold no state of. */
	if (run->code->jit == NULL)
		return;

	/* A version given up writes it too: the record is the unit's, not the version's. */
	vm_jit_feedback_result(run->code->jit->feedback, record->pc);
}
