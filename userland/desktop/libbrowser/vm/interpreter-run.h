/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the interpreter and the machine code of the just-in-time compilers
 * share: the layout of a frame's header on the VM stack, the run's state,
 * and what an instruction reports to the loop of the run.
 *
 * Machine code runs on the interpreter's own frames.  Between two
 * instructions the frame and the run are as the interpreter would have them,
 * so either can go on where the other stopped.  Its compilers take the
 * offsets of the fields from this header, never from numbers of their own.
 *
 * The functions of interpreter.c that machine code calls (the instructions'
 * own, vm_jit_op) are declared here too.
 */

#ifndef KEILAND_BROWSER_VM_INTERPRETER_RUN_H
#define KEILAND_BROWSER_VM_INTERPRETER_RUN_H

#include "vm/bytecode.h"
#include "vm/jit/abi.h"
#include "vm/raw.h"
#include "vm/vm.h"

#include <stddef.h>
#include <stdint.h>

/* The header's slots. */
#define FRAME_CALLER		0U
#define FRAME_RETURN		1U
#define FRAME_FUNCTION		2U
#define FRAME_RESULT		3U
#define FRAME_THIS		4U
#define FRAME_ARGC		5U
#define FRAME_NEW_TARGET	6U
#define FRAME_HEADER		7U

/* The bit of the result slot that marks a construction's frame. */
#define FRAME_CONSTRUCT		(1ULL << 32)

/*
 * The tag of the header's raw numbers (the caller's base, the return pc,
 * the result slot and the argument count): the top bits of an int32 value,
 * which no cell's address has, so the collector can take every other word
 * of a frame whose code holds only values for a value (a word equal to a
 * cell's address refers to that cell).  Reading a number back as a uint32_t
 * drops the tag; FRAME_CONSTRUCT lies below it.
 */
#define FRAME_WORD_TAG		VM_VALUE_INT32_TAG

/* The words of a call or construct instruction (the opcode and five operands): a frame's return pc is that far past its call. */
#define INTERPRETER_CALL_WORDS	6U

/* What a step reports when the run's entry frame returned. */
#define INTERPRETER_DONE	(-2)

/*
 * What a helper of interpreter_loop gives for an instruction it leaves to
 * interpreter_step.  It differs from every status an instruction ends with
 * (VM_* and errno), which interpreter_quick passes on as they are.
 */
#define INTERPRETER_SLOW	(-4)

/*
 * What machine code reports when it leaves the instruction at run->pc to
 * interpreter_step: the loop runs it there and goes on as after any step.
 */
#define INTERPRETER_STEP	(-5)

/*
 * What an instruction that moves the frame or the pc itself reports instead
 * of leaving run->pc to be moved past it.  AGAIN: the run goes on from the
 * frame as it now is (a frame was pushed or popped, or the loop's head is to
 * be looked at again).  JUMP: the instruction's jump is taken.
 */
#define INTERPRETER_AGAIN	(-6)
#define INTERPRETER_JUMP	(-7)

/* A status and what a helper gives instead are told apart by their numbers. */
_Static_assert(INTERPRETER_SLOW != VM_THROWN && INTERPRETER_SLOW != VM_TERMINATED &&
    INTERPRETER_STEP != VM_THROWN && INTERPRETER_STEP != VM_TERMINATED &&
    INTERPRETER_DONE != VM_THROWN && INTERPRETER_DONE != VM_TERMINATED &&
    INTERPRETER_SLOW != INTERPRETER_STEP && INTERPRETER_SLOW != INTERPRETER_DONE &&
    INTERPRETER_STEP != INTERPRETER_DONE &&
    INTERPRETER_AGAIN != VM_THROWN && INTERPRETER_AGAIN != VM_TERMINATED &&
    INTERPRETER_JUMP != VM_THROWN && INTERPRETER_JUMP != VM_TERMINATED &&
    INTERPRETER_AGAIN != INTERPRETER_SLOW && INTERPRETER_AGAIN != INTERPRETER_STEP &&
    INTERPRETER_AGAIN != INTERPRETER_DONE && INTERPRETER_JUMP != INTERPRETER_SLOW &&
    INTERPRETER_JUMP != INTERPRETER_STEP && INTERPRETER_JUMP != INTERPRETER_DONE &&
    INTERPRETER_AGAIN != INTERPRETER_JUMP &&
    INTERPRETER_SLOW < 0 && INTERPRETER_STEP < 0 && INTERPRETER_AGAIN < 0 && INTERPRETER_JUMP < 0,
    "the interpreter's own values are no statuses and are each their own");

/*
 * One run of the interpreter: the realm, the base of the run's entry frame
 * and of the frame running, the offset of the instruction to run in that
 * frame's code, and the value the entry frame returned.  A run of a
 * generator or an async function has its generator, which the entry
 * frame's suspend instruction saves the frame to; suspended then says the
 * run ended there (result is the value yielded or awaited) rather than by
 * returning.  outer is the run of the same realm that was running when this
 * one began (NULL for the first), the one a native function called from
 * C entered this one from; the realm's running is the innermost.
 * heap_outer is the run of any realm of the heap that was running when this
 * one began, and the heap's running the innermost of those.
 *
 * result, generator (its cell's value, or the empty value) and slots are
 * values the collector knows for as long as the run is: the function that
 * enters it from C pins them.  slots are for what one instruction makes
 * or holds over a call that may collect, before it is in a register: an
 * instruction leaves them undefined, and one that runs script meanwhile runs
 * it in another run.  What each is used for:
 *
 *	0	the result of an instruction (a call's, a read's, an operator's);
 *		for FIND_SCOPE, the scope object looked at
 *	1	a converted key until its instruction ends (which alone keeps
 *		a symbol made for it), a literal's compiled pattern, the
 *		this of a direct eval, what a with statement's object hides,
 *		and the iterator a rest parameter's array is made with
 *	2	the scope objects of a function, for FIND_SCOPE
 *
 * While the run is being entered they hold the function, its this and its
 * new.target, until the frame does, or what a resumption brings.
 *
 * A run that C entered in WebAssembly (vm_raw_call) has where its entry
 * frame's results go (vm/raw.h; NULL arrays for a run of JavaScript).
 */
#define INTERPRETER_SLOTS	3U
struct interpreter {
	struct vm_realm *realm;
	uint32_t entry;
	uint32_t base;
	uint32_t pc;
	struct vm_code *code;
	vm_value result;
	vm_value generator;
	vm_value slots[INTERPRETER_SLOTS];
	int suspended;
	struct interpreter *outer;
	struct interpreter *heap_outer;
	struct vm_raw_values raw_results;
};

/* The values of a run are one run of slots, which one pin stands for. */
#define INTERPRETER_VALUES	(2U + INTERPRETER_SLOTS)
_Static_assert(offsetof(struct interpreter, generator) == offsetof(struct interpreter, result) + sizeof(vm_value) &&
	       offsetof(struct interpreter, slots) == offsetof(struct interpreter, generator) + sizeof(vm_value),
	       "the values of a run follow one another");

/*
 * The functions that run one instruction each for the machine code: gives the
 * function of opcode and the number of operands it takes, or 0 for an
 * instruction that has none.
 */
#define VM_JIT_OP_FUNCTIONS	1
int vm_jit_op(uint32_t opcode, vm_jit_function *function, uint32_t *operands);

/*
 * The same functions for a unit that records what its numbers were (vm/jit/feedback.h):
 * each notes the kinds of its operands, then runs the instruction.  They are
 * found by a rank from 0 to VM_JIT_OP_NOTED_COUNT - 1, which gives the opcode
 * and the function.
 */
#define VM_JIT_OP_NOTED_COUNT	20U
int vm_jit_op_noted(uint32_t rank, uint32_t *opcode, vm_jit_function *function);

/*
 * Pushes the frame of a function of WebAssembly's whose code is compiled and
 * whose shape the caller compared (raw.c).
 */
int vm_raw_push(struct interpreter *run, vm_value callee, uint32_t caller, uint32_t return_pc, const uint64_t *numbers, const vm_value *references);

/*
 * Writes the header of a frame being pushed, which the interpreter's push and
 * the machine code's call both do with this: the caller's base plus one (0
 * for the run's entry frame), the return pc, the result's register with its
 * flags (FRAME_CONSTRUCT for a construction) and the argument count as raw
 * numbers, then the function, this and new.target.  The register, this and
 * the count are given where they are, so that each is read as it is written:
 * the machine code's call has them in the instruction's words and the frame,
 * and reading them all before the first write costs it registers.
 */
static __inline void
interpreter_frame_header(
	vm_value *frame,
	uint32_t caller,
	uint32_t return_pc,
	vm_value function,
	const uint32_t *result_register,
	uint64_t result_flags,
	const vm_value *this_value,
	const uint32_t *count,
	vm_value new_target)
{
	frame[FRAME_CALLER] = FRAME_WORD_TAG | caller;
	frame[FRAME_RETURN] = FRAME_WORD_TAG | return_pc;
	frame[FRAME_FUNCTION] = function;
	frame[FRAME_RESULT] = FRAME_WORD_TAG | result_flags | *result_register;
	frame[FRAME_THIS] = *this_value;
	frame[FRAME_ARGC] = FRAME_WORD_TAG | *count;
	frame[FRAME_NEW_TARGET] = new_target;
}

#endif
