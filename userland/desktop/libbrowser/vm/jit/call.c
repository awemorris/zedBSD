/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The call and the return of the machine code: the short functions the
 * templates of CALL and RETURN call (baseline.h).
 *
 * Each gives where the code goes on: the machine code of the frame it moved
 * the run to, or a status, which is small (VM_JIT_BL_STATUS_BITS).  A call of
 * a function of this realm whose sealed code may be entered pushes the frame
 * here, and a return to a caller with sealed code pops it.  Every other case
 * runs the instruction's own function (vm_jit_op), which does what the
 * interpreter does.
 *
 * A short way allocates nothing, collects nothing and throws nothing, and the
 * frame it pushes is whole before anything that could: the cells it reads
 * stay where they are, and the stack is a root, so no barrier is due.  The
 * layout of the pushed frame's header is interpreter_push's (interpreter.c).
 */

#include "vm/jit/baseline.h"
#include "vm/jit/opt.h"
#include "vm/bytecode.h"
#include "vm/internal.h"
#include "vm/interpreter-run.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>

/* The statuses a short way gives are told from the code's addresses by their range. */
#define CALL_STATUS_LIMIT	(1 << VM_JIT_BL_STATUS_BITS)

_Static_assert(VM_THROWN > -CALL_STATUS_LIMIT && VM_TERMINATED > -CALL_STATUS_LIMIT &&
    INTERPRETER_DONE > -CALL_STATUS_LIMIT && INTERPRETER_SLOW > -CALL_STATUS_LIMIT &&
    INTERPRETER_STEP > -CALL_STATUS_LIMIT && INTERPRETER_AGAIN > -CALL_STATUS_LIMIT &&
    INTERPRETER_JUMP > -CALL_STATUS_LIMIT && ENOMEM < CALL_STATUS_LIMIT && EIO < CALL_STATUS_LIMIT,
    "every status is told from a code address");

/* The own function of an instruction, in the type it has. */
union call_function {
	vm_jit_function any;
	int (VM_JIT_ABI *call)(struct interpreter *run, uint32_t a, uint64_t cb, uint64_t ed);
	int (VM_JIT_ABI *back)(struct interpreter *run, uint32_t a);
};

static PORTABLE_NOINLINE const void *call_slow(struct interpreter *run, const uint32_t *op);
static PORTABLE_NOINLINE const void *return_slow(struct interpreter *run, const uint32_t *op);
static PORTABLE_NOINLINE const void *call_status(int status);

/*
 * Makes the call of a CALL instruction of machine code: the frame of a
 * function whose code may be entered at once, else what the instruction's
 * own function does.  Returns the code to go on in, with the frame's
 * registers in out[0] and the constant table in out[1], or a status (0 when
 * the call is done and the next instruction follows).
 */
const void *VM_JIT_ABI
vm_jit_call(
	struct interpreter *run,
	uint64_t *out,
	const uint32_t *op)
{
	struct vm_realm *realm;
	struct vm_heap *heap;
	struct vm_function *function;
	const struct vm_jit_code *state;
	const struct vm_jit_baseline *baseline;
	const struct vm_jit_opt *version;
	struct vm_cell *cell;
	struct vm_code *code;
	const vm_value *args;
	const void *slow;
	const void *target;
	vm_value *registers;
	vm_value *frame;
	vm_value callee;
	uint32_t asked;
	uint32_t base;
	uint32_t size;
	uint32_t count;
	uint32_t index;
	int is_cell;

	/* A function of the realm with code; the callable's other kinds are the own function's. */
	realm = run->realm;
	heap = realm->heap;
	registers = &realm->stack[run->base + FRAME_HEADER];
	callee = registers[op[2]];
	is_cell = vm_value_is_cell(callee);
	if (!is_cell) {
		slow = call_slow(run, op);
		return slow;
	}
	cell = vm_value_as_cell(callee);
	if (cell->type != &vm_function_type) {
		slow = call_slow(run, op);
		return slow;
	}
	function = (struct vm_function *)cell;
	code = function->code;
	if (code == NULL || function->realm != realm) {
		slow = call_slow(run, op);
		return slow;
	}

	/* Whose code may be entered by a call. */
	state = code->jit;
	baseline = NULL;
	if (state != NULL)
		baseline = state->baseline;
	if (baseline == NULL || baseline->ready_call != heap->jit.region.generation) {
		slow = call_slow(run, op);
		return slow;
	}

	/* A task asked to end calls nothing more, and a budget that runs out goes to the compilers. */
	asked = portable_atomic_load(&heap->agent->terminate, PORTABLE_RELAXED);
	if (asked != 0U || code->jit_budget < heap->jit.call_weight) {
		slow = call_slow(run, op);
		return slow;
	}

	/* A frame past the room, or past what is committed, is the own function's: it throws or commits. */
	base = realm->stack_top;
	size = FRAME_HEADER + code->register_count;
	if (size > realm->stack_capacity - base || size > realm->stack_committed - base) {
		slow = call_slow(run, op);
		return slow;
	}

	/* Nothing below fails.  The entry takes its weight and the frame goes on top of the stack. */
	code->jit_budget -= heap->jit.call_weight;
	realm->stack_top = base + size;
	frame = &realm->stack[base];
	frame[FRAME_CALLER] = FRAME_WORD_TAG | (run->base + 1U);
	frame[FRAME_RETURN] = FRAME_WORD_TAG | (run->pc + 1U + vm_opcodes[VM_OP_CALL].operand_count);
	frame[FRAME_FUNCTION] = callee;
	frame[FRAME_RESULT] = FRAME_WORD_TAG | op[1];
	frame[FRAME_THIS] = registers[op[3]];
	frame[FRAME_ARGC] = FRAME_WORD_TAG | op[5];
	frame[FRAME_NEW_TARGET] = VM_VALUE_UNDEFINED;

	/* The registers: the arguments the code has parameters for, then undefined (a frame is small, so plain loops are the fastest). */
	frame += FRAME_HEADER;
	args = &registers[op[4]];
	count = op[5];
	if (count > code->parameter_count)
		count = code->parameter_count;
#if defined(__clang__)
#pragma clang loop vectorize(disable) unroll(disable)
#endif
	for (index = 0; index < count; index++)
		frame[index] = args[index];
#if defined(__clang__)
#pragma clang loop vectorize(disable) unroll(disable)
#endif
	for (index = count; index < code->register_count; index++)
		frame[index] = VM_VALUE_UNDEFINED;

	/* The run goes on at the function's first instruction. */
	run->base = base;
	run->code = code;
	run->pc = 0;
	heap->jit.counts.enter++;
	heap->jit.counts.dirty = 1;
	out[0] = (uint64_t)(uintptr_t)frame;

	/* In the version of the first instruction when one is linked to the calls, else in the baseline code. */
	version = NULL;
	if (state->versions != NULL)
		version = state->versions->called;
	if (version != NULL) {
		heap->jit.counts.opt_enter++;
		out[1] = (uint64_t)(uintptr_t)version->consts;
		return version->target;
	}
	out[1] = (uint64_t)(uintptr_t)baseline->consts;
	target = baseline->code + (baseline->pcmap[0] >> VM_JIT_PC_SHIFT);
	return target;
}

/*
 * Makes the return of a RETURN instruction of machine code: pops the frame
 * when the caller's code may be entered at the instruction after its call,
 * else what the instruction's own function does.  Returns as vm_jit_call
 * does.
 */
const void *VM_JIT_ABI
vm_jit_return(
	struct interpreter *run,
	uint64_t *out,
	const uint32_t *op)
{
	struct vm_realm *realm;
	struct vm_heap *heap;
	const struct vm_function *function;
	const struct vm_jit_code *state;
	const struct vm_jit_baseline *baseline;
	struct vm_code *code;
	const vm_value *frame;
	const void *slow;
	const void *target;
	vm_value *registers;
	uint64_t result_slot;
	uint32_t caller;
	uint32_t pc;
	uint32_t entry;

	/* The entry frame's return ends the run, and a construction's answer is checked. */
	realm = run->realm;
	heap = realm->heap;
	frame = &realm->stack[run->base];
	caller = (uint32_t)frame[FRAME_CALLER];
	result_slot = frame[FRAME_RESULT];
	if (caller == 0U || (result_slot & FRAME_CONSTRUCT) != 0U) {
		slow = return_slow(run, op);
		return slow;
	}

	/* A caller whose code may be entered at the instruction after its call. */
	registers = &realm->stack[caller - 1U + FRAME_HEADER];
	function = (const struct vm_function *)vm_value_as_cell(realm->stack[caller - 1U + FRAME_FUNCTION]);
	code = function->code;
	state = code->jit;
	baseline = NULL;
	if (state != NULL)
		baseline = state->baseline;
	if (baseline == NULL || baseline->ready != heap->jit.region.generation) {
		slow = return_slow(run, op);
		return slow;
	}
	pc = (uint32_t)frame[FRAME_RETURN];
	entry = 0;
	if (pc < baseline->word_count)
		entry = baseline->pcmap[pc];
	if (entry == 0U || (entry & VM_JIT_PC_STEP) != 0U) {
		slow = return_slow(run, op);
		return slow;
	}

	/* Nothing below fails.  The value goes to the caller's register and the frame is popped. */
	registers[(uint32_t)result_slot] = frame[FRAME_HEADER + op[1]];
	realm->stack_top = run->base;
	run->base = caller - 1U;
	run->code = code;
	run->pc = pc;
	heap->jit.counts.enter++;
	heap->jit.counts.dirty = 1;
	out[0] = (uint64_t)(uintptr_t)registers;
	out[1] = (uint64_t)(uintptr_t)baseline->consts;
	target = baseline->code + (entry >> VM_JIT_PC_SHIFT);
	return target;
}

/* The call as the instruction's own function makes it, whose status is the answer. */
static PORTABLE_NOINLINE const void *
call_slow(
	struct interpreter *run,
	const uint32_t *op)
{
	union call_function function;
	struct vm_heap *heap;
	const void *answer;
	int status;

	/* The tests count the instructions their own functions run within the machine code. */
	heap = run->realm->heap;
	if (heap->jit.config.step_hist != 0U)
		vm_jit_observe_inside(run);

	/* Two operands in each argument, the first of them low. */
	function.any = heap->jit.op_call;
	status = function.call(run, op[1], ((uint64_t)op[3] << 32) | (uint64_t)op[2], ((uint64_t)op[5] << 32) | (uint64_t)op[4]);

	/* Done, as most calls of natives are, with nothing to tell apart. */
	if (status == 0)
		return NULL;
	answer = call_status(status);
	return answer;
}

/* The same for a return. */
static PORTABLE_NOINLINE const void *
return_slow(
	struct interpreter *run,
	const uint32_t *op)
{
	union call_function function;
	struct vm_heap *heap;
	const void *answer;
	int status;

	/* Counted as a call's. */
	heap = run->realm->heap;
	if (heap->jit.config.step_hist != 0U)
		vm_jit_observe_inside(run);

	/* The instruction's own function. */
	function.any = heap->jit.op_return;
	status = function.back(run, op[1]);
	answer = call_status(status);
	return answer;
}

/*
 * A status as the answer: one a code address could be taken for (none of the
 * engine's, but a native's) becomes EIO.  Out of line, so that a done call
 * runs no more than its test.
 */
static PORTABLE_NOINLINE const void *
call_status(
	int status)
{
	const void *answer;

	/* Out of the range. */
	if (status <= -CALL_STATUS_LIMIT || status >= CALL_STATUS_LIMIT)
		status = EIO;
	answer = (const void *)(intptr_t)status;
	return answer;
}
