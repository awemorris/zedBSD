/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The baseline compiler's code for the units of WebAssembly (vm/raw.h): the
 * step of an instruction, which the interpreter's own code runs (vm_raw_one),
 * and the two functions the machine code calls for it.
 *
 * The meaning of every instruction is in one place, raw.c: the machine code
 * traps nothing itself, and whatever it does not write it has the
 * interpreter's loop run.  The frame is the interpreter's and no value of
 * WebAssembly's stays in a register of the machine from one instruction to
 * the next, so a run leaves at the head of any instruction and enters again
 * there (baseline.h says what every template keeps).
 */

#include "vm/jit/baseline.h"
#include "vm/raw.h"
#include "vm/internal.h"
#include "base/base.h"

#include <stddef.h>
#include <stdint.h>

#if VM_MASM_ARCH != VM_MASM_ARCH_NONE

static int raw_moves(uint32_t operation);

/* Runs the instruction at run->pc, which goes on at the next one. */
int VM_JIT_ABI
vm_jit_raw_next(
	struct interpreter *run)
{
	int status;

	/* The interpreter's own code for it. */
	status = vm_raw_one(run);
	return status;
}

/*
 * Runs the instruction at run->pc, after which the run is wherever it says
 * (a branch, a call or a return): INTERPRETER_AGAIN for the entrance to go on
 * there, or the status that ends the run.
 */
int VM_JIT_ABI
vm_jit_raw_go(
	struct interpreter *run)
{
	int status;

	/* The instruction moved the run. */
	status = vm_raw_one(run);
	if (status == 0)
		return INTERPRETER_AGAIN;

	/* Succeeded: what ends the run goes out. */
	return status;
}

/*
 * Writes the machine code of the instruction at pc, whose words begin at op:
 * VM_JIT_BL_DONE, or VM_JIT_BL_STEP, with nothing written, for one that has
 * no template.
 */
int
vm_jit_raw_template(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op)
{
	UNUSED_PARAMETER(bl);
	UNUSED_PARAMETER(pc);
	UNUSED_PARAMETER(op);

	/* Every instruction is the interpreter's. */
	return VM_JIT_BL_STEP;
}

/*
 * Has the instruction at pc run by the interpreter's own code: the machine
 * code goes on at the next one when nothing moved the run, else through the
 * exit, which goes on wherever the run is.
 */
void
vm_jit_raw_step(
	struct vm_jit_bl *bl,
	uint32_t pc)
{
	struct vm_masm_arg args[1];
	vm_masm_label exit_ret;
	uint32_t number;
	int moves;

	/* The instruction's offset, then the function of the kind it is. */
	vm_jit_bl_set_pc(bl, pc);
	args[0].kind = VM_MASM_ARG_REG;
	args[0].reg = VM_MASM_RUN;
	args[0].value = 0;
	moves = raw_moves(bl->words[pc] & 0xFFFFU);
	number = VM_JIT_C_RAW_NEXT;
	if (moves)
		number = VM_JIT_C_RAW_GO;
	vm_jit_bl_helper_plain(bl, number, 1U, args);

	/* One that moved the run always leaves; another leaves only with a status. */
	exit_ret = vm_jit_bl_exit_ret(bl);
	if (moves) {
		vm_masm_jump(&bl->masm, exit_ret);
		return;
	}
	vm_masm_branch32_imm(&bl->masm, VM_MASM_NE, VM_MASM_RET, 0, exit_ret);
}

/* Tells whether nothing falls through from an instruction to the next one: its step moved the run or its template jumps. */
int
vm_jit_raw_ends(
	uint32_t operation)
{
	int moves;

	/* A branch taken or not falls through at times. */
	if (operation == VM_RAW_BR_IF || operation == VM_RAW_BR_UNLESS)
		return 0;
	if (operation >= VM_RAW_BR_I32_EQ && operation <= VM_RAW_BR_I32_GE_U)
		return 0;

	/* Succeeded: the others that move the run never do. */
	moves = raw_moves(operation);
	return moves;
}

/* Tells whether an instruction may go on anywhere but at the next one. */
static int
raw_moves(
	uint32_t operation)
{
	/* The branches, the returns, the trap and the calls. */
	switch (operation) {
	case VM_RAW_JUMP:
	case VM_RAW_BR_IF:
	case VM_RAW_BR_UNLESS:
	case VM_RAW_BR_TABLE:
	case VM_RAW_RETURN:
	case VM_RAW_UNREACHABLE:
	case VM_RAW_BR_I32_EQ:
	case VM_RAW_BR_I32_NE:
	case VM_RAW_BR_I32_LT_S:
	case VM_RAW_BR_I32_LT_U:
	case VM_RAW_BR_I32_GT_S:
	case VM_RAW_BR_I32_GT_U:
	case VM_RAW_BR_I32_LE_S:
	case VM_RAW_BR_I32_LE_U:
	case VM_RAW_BR_I32_GE_S:
	case VM_RAW_BR_I32_GE_U:
	case VM_RAW_CALL:
	case VM_RAW_CALL_WIDE:
	case VM_RAW_CALL_INDIRECT:
	case VM_RAW_CALL_INDIRECT_WIDE:
		return 1;
	default:
		break;
	}
	return 0;
}

#endif
