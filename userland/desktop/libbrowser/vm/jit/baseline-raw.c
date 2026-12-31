/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The baseline compiler's code for the units of WebAssembly (vm/raw.h): the
 * templates of the moves, the constants and the branches, the step of every
 * other instruction, which the interpreter's own code runs (vm_raw_one), and
 * the two functions the machine code calls for it.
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

static void raw_move(struct vm_jit_bl *bl, const uint32_t *op);
static void raw_constant(struct vm_jit_bl *bl, uint64_t value, uint32_t index);
static void raw_branch_if(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op);
static void raw_branch_i32(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op);
static enum vm_masm_cond raw_condition(uint32_t operation);
static enum vm_masm_cond raw_inverse(enum vm_masm_cond condition);
static void raw_branch(struct vm_jit_bl *bl, enum vm_masm_cond condition, int zero, vm_masm_label label);
static void raw_when(struct vm_jit_bl *bl, uint32_t pc, uint32_t target, enum vm_masm_cond condition, int zero);
static void raw_goto(struct vm_jit_bl *bl, uint32_t pc, uint32_t target);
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
	uint32_t a;
	uint64_t value;

	/* The first register the instruction names. */
	a = op[0] >> 16;

	/* The moves, the constants and the branches, none of which can trap. */
	switch (op[0] & 0xFFFFU) {
	case VM_RAW_MOVE:
	case VM_RAW_REF_MOVE:
		raw_move(bl, op);
		break;
	case VM_RAW_CONST32:
		raw_constant(bl, (uint64_t)op[1], a);
		break;
	case VM_RAW_CONST64:
		/* The low half, then the high one. */
		value = (uint64_t)op[1] | ((uint64_t)op[2] << 32);
		raw_constant(bl, value, a);
		break;
	case VM_RAW_JUMP:
		raw_goto(bl, pc, pc + op[1]);
		break;
	case VM_RAW_BR_IF:
	case VM_RAW_BR_UNLESS:
		raw_branch_if(bl, pc, op);
		break;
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
		raw_branch_i32(bl, pc, op);
		break;
	default:
		return VM_JIT_BL_STEP;
	}

	/* The instruction is written. */
	return VM_JIT_BL_DONE;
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

/* Writes MOVE or REF_MOVE: one register to another, whatever it holds. */
static void
raw_move(
	struct vm_jit_bl *bl,
	const uint32_t *op)
{
	/* The frame holds both, so there is no barrier. */
	vm_jit_bl_load(bl, VM_MASM_T0, op[1] & 0xFFFFU);
	vm_jit_bl_store(bl, VM_MASM_T0, op[0] >> 16);
}

/* Writes a constant into a register. */
static void
raw_constant(
	struct vm_jit_bl *bl,
	uint64_t value,
	uint32_t index)
{
	/* The bits as they are. */
	vm_masm_mov_imm(&bl->masm, VM_MASM_T0, (int64_t)value);
	vm_jit_bl_store(bl, VM_MASM_T0, index);
}

/* Writes BR_IF or BR_UNLESS: taken when the i32 is not zero, or is zero. */
static void
raw_branch_if(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op)
{
	enum vm_masm_cond condition;

	/* The condition that takes the branch. */
	condition = VM_MASM_NE;
	if ((op[0] & 0xFFFFU) == VM_RAW_BR_UNLESS)
		condition = VM_MASM_EQ;

	/* The i32 is the register's low half. */
	vm_masm_load32u(&bl->masm, VM_MASM_T0, VM_MASM_REGS, (int32_t)((op[0] >> 16) * 8U));
	raw_when(bl, pc, pc + op[1], condition, 1);
}

/* Writes a branch on a comparison of two i32 registers. */
static void
raw_branch_i32(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op)
{
	enum vm_masm_cond condition;
	uint32_t left;
	uint32_t right;

	/* The condition that takes the branch. */
	condition = raw_condition(op[0] & 0xFFFFU);

	/* The two i32s, the registers' low halves. */
	left = op[0] >> 16;
	right = op[1] & 0xFFFFU;
	vm_masm_load32u(&bl->masm, VM_MASM_T0, VM_MASM_REGS, (int32_t)(left * 8U));
	vm_masm_load32u(&bl->masm, VM_MASM_T1, VM_MASM_REGS, (int32_t)(right * 8U));
	raw_when(bl, pc, pc + op[2], condition, 0);
}

/* The condition of a BR_I32 operation. */
static enum vm_masm_cond
raw_condition(
	uint32_t operation)
{
	/* Signed or unsigned as the operation says. */
	switch (operation) {
	case VM_RAW_BR_I32_EQ:
		return VM_MASM_EQ;
	case VM_RAW_BR_I32_NE:
		return VM_MASM_NE;
	case VM_RAW_BR_I32_LT_S:
		return VM_MASM_LTS;
	case VM_RAW_BR_I32_LT_U:
		return VM_MASM_LTU;
	case VM_RAW_BR_I32_GT_S:
		return VM_MASM_GTS;
	case VM_RAW_BR_I32_GT_U:
		return VM_MASM_GTU;
	case VM_RAW_BR_I32_LE_S:
		return VM_MASM_LES;
	case VM_RAW_BR_I32_LE_U:
		return VM_MASM_LEU;
	case VM_RAW_BR_I32_GE_S:
		return VM_MASM_GES;
	default:
		break;
	}

	/* What is left is GE_U. */
	return VM_MASM_GEU;
}

/* The condition that holds when another does not. */
static enum vm_masm_cond
raw_inverse(
	enum vm_masm_cond condition)
{
	/* Each with the one that divides the pairs the other way. */
	switch (condition) {
	case VM_MASM_EQ:
		return VM_MASM_NE;
	case VM_MASM_NE:
		return VM_MASM_EQ;
	case VM_MASM_LTS:
		return VM_MASM_GES;
	case VM_MASM_GES:
		return VM_MASM_LTS;
	case VM_MASM_LES:
		return VM_MASM_GTS;
	case VM_MASM_GTS:
		return VM_MASM_LES;
	case VM_MASM_LTU:
		return VM_MASM_GEU;
	case VM_MASM_GEU:
		return VM_MASM_LTU;
	case VM_MASM_LEU:
		return VM_MASM_GTU;
	default:
		break;
	}

	/* What is left is GTU. */
	return VM_MASM_LEU;
}

/* Branches to a label when T0 compares so with zero, or with T1. */
static void
raw_branch(
	struct vm_jit_bl *bl,
	enum vm_masm_cond condition,
	int zero,
	vm_masm_label label)
{
	/* The test against zero is a BR_IF's. */
	if (zero) {
		vm_masm_branch32_imm(&bl->masm, condition, VM_MASM_T0, 0, label);
		return;
	}
	vm_masm_branch32(&bl->masm, condition, VM_MASM_T0, VM_MASM_T1, label);
}

/*
 * Writes the taking of a conditional branch at pc: to the target's head when
 * the condition holds, and on to the next instruction when it does not.
 */
static void
raw_when(
	struct vm_jit_bl *bl,
	uint32_t pc,
	uint32_t target,
	enum vm_masm_cond condition,
	int zero)
{
	enum vm_masm_cond inverse;
	vm_masm_label next;

	/* A branch forwards goes there at once. */
	if (target > pc) {
		raw_branch(bl, condition, zero, bl->heads[target]);
		return;
	}

	/* One backwards steps round the jump when it is not taken. */
	inverse = raw_inverse(condition);
	next = vm_masm_label_new(&bl->masm);
	raw_branch(bl, inverse, zero, next);
	raw_goto(bl, pc, target);
	vm_masm_bind(&bl->masm, next);
}

/*
 * Writes the jump of a branch at pc.  One backwards looks first for a task
 * asked to end: its cold path has the interpreter redo the whole branch,
 * which looks and leaves (T0 is lost).
 */
static void
raw_goto(
	struct vm_jit_bl *bl,
	uint32_t pc,
	uint32_t target)
{
	vm_masm_label slow;

	/* A loop's back edge. */
	if (target <= pc) {
		slow = vm_jit_bl_slow(bl, pc);
		vm_jit_bl_branch_terminate(bl, slow);
	}
	vm_masm_jump(&bl->masm, bl->heads[target]);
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
