/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The baseline compiler's templates of moves, constants, jumps and loop
 * heads.  Each does what interpreter_loop does for the instruction;
 * baseline.h says what every template keeps.
 */

#include "vm/jit/baseline.h"
#include "vm/bytecode.h"
#include "vm/internal.h"

#include <stddef.h>
#include <stdint.h>

#if VM_MASM_ARCH != VM_MASM_ARCH_NONE

static int32_t jit_bl_register(uint32_t index);
static void jit_bl_load_const(struct vm_jit_bl *bl, const uint32_t *op);
static void jit_bl_jump_if(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op);
static void jit_bl_loop_hint(struct vm_jit_bl *bl, uint32_t pc);

/*
 * Writes the machine code of the instruction at pc, whose words begin at op:
 * VM_JIT_BL_DONE, or VM_JIT_BL_STEP, with nothing written, for one that is
 * not of this group.
 */
int
vm_jit_bl_control(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op)
{
	struct vm_masm *m;

	/* Each instruction. */
	m = &bl->masm;
	switch (op[0]) {
	case VM_OP_NOP:
		/* Nothing. */
		break;
	case VM_OP_MOV:
		/* One register to another, whatever it holds. */
		vm_masm_load64(m, VM_MASM_T0, VM_MASM_REGS, jit_bl_register(op[2]));
		vm_masm_store64(m, VM_MASM_T0, VM_MASM_REGS, jit_bl_register(op[1]));
		break;
	case VM_OP_LOAD_CONST:
		jit_bl_load_const(bl, op);
		break;
	case VM_OP_LOAD_INT:
		/* The operand as an int32 value. */
		vm_masm_mov_imm32(m, VM_MASM_T0, (int32_t)op[2]);
		vm_jit_bl_box_int32(bl, VM_MASM_T0, VM_MASM_T0);
		vm_masm_store64(m, VM_MASM_T0, VM_MASM_REGS, jit_bl_register(op[1]));
		break;
	case VM_OP_LOAD_EMPTY:
		/* The mark of a binding whose declaration has not run. */
		vm_masm_mov_imm(m, VM_MASM_T0, (int64_t)VM_VALUE_EMPTY);
		vm_masm_store64(m, VM_MASM_T0, VM_MASM_REGS, jit_bl_register(op[1]));
		break;
	case VM_OP_JUMP:
		/* To the head the instruction names (the compile checked that it is one). */
		vm_masm_jump(m, bl->heads[pc + op[1]]);
		break;
	case VM_OP_JUMP_IF_TRUE:
	case VM_OP_JUMP_IF_FALSE:
		jit_bl_jump_if(bl, pc, op);
		break;
	case VM_OP_LOOP_HINT:
		jit_bl_loop_hint(bl, pc);
		break;
	default:
		return VM_JIT_BL_STEP;
	}

	/* The instruction is written. */
	return VM_JIT_BL_DONE;
}

/* Gives a frame register's displacement from REGS (the compile refused a frame with one out of range). */
static int32_t
jit_bl_register(
	uint32_t index)
{
	/* Registers are values of 8 bytes. */
	return (int32_t)(index * 8U);
}

/*
 * Writes LOAD_CONST.  The value is read when the instruction runs: the
 * collector may have moved the constant's cell since the compile.
 */
static void
jit_bl_load_const(
	struct vm_jit_bl *bl,
	const uint32_t *op)
{
	struct vm_masm *m;

	/* The unit's constants, the one named, and its register. */
	m = &bl->masm;
	vm_masm_load64(m, VM_MASM_T0, VM_MASM_CONSTS, (int32_t)(VM_JIT_K_CONSTANTS * 8U));
	vm_masm_load64(m, VM_MASM_T0, VM_MASM_T0, (int32_t)(op[2] * 8U));
	vm_masm_store64(m, VM_MASM_T0, VM_MASM_REGS, jit_bl_register(op[1]));
}

/*
 * Writes JUMP_IF_TRUE or JUMP_IF_FALSE.  The booleans and the int32s are
 * finished here (interpreter_truth takes them first too); any other value is
 * the step's.
 */
static void
jit_bl_jump_if(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op)
{
	struct vm_masm *m;
	vm_masm_label taken;
	vm_masm_label next;
	vm_masm_label slow;
	int32_t jumps;
	int32_t stays;
	enum vm_masm_cond zero;

	/* The boolean that jumps, the one that does not, and how an int32 that jumps compares with 0. */
	jumps = (int32_t)VM_VALUE_TRUE;
	stays = (int32_t)VM_VALUE_FALSE;
	zero = VM_MASM_NE;
	if (op[0] == VM_OP_JUMP_IF_FALSE) {
		jumps = (int32_t)VM_VALUE_FALSE;
		stays = (int32_t)VM_VALUE_TRUE;
		zero = VM_MASM_EQ;
	}

	/* Where it goes: the head the instruction names, the next instruction or the step. */
	m = &bl->masm;
	taken = bl->heads[pc + op[2]];
	next = vm_masm_label_new(m);
	slow = vm_jit_bl_slow(bl, pc);

	/* The booleans. */
	vm_masm_load64(m, VM_MASM_T0, VM_MASM_REGS, jit_bl_register(op[1]));
	vm_masm_branch_imm(m, VM_MASM_EQ, VM_MASM_T0, jumps, taken);
	vm_masm_branch_imm(m, VM_MASM_EQ, VM_MASM_T0, stays, next);

	/* An int32 has every bit of the tag; its number is the low 32 bits. */
	vm_masm_and(m, VM_MASM_T1, VM_MASM_T0, VM_MASM_TAG);
	vm_masm_branch(m, VM_MASM_NE, VM_MASM_T1, VM_MASM_TAG, slow);
	vm_masm_branch32_imm(m, zero, VM_MASM_T0, 0, taken);
	vm_masm_bind(m, next);
}

/*
 * Writes LOOP_HINT: a task asked to end, or a budget that runs out, goes to
 * the step, which looks at the head again and takes the budget itself (it is
 * not written here then, so that the head takes one only).
 */
static void
jit_bl_loop_hint(
	struct vm_jit_bl *bl,
	uint32_t pc)
{
	struct vm_masm *m;
	vm_masm_label slow;

	/* The task's request, through the heap's agent of the moment (another page's may be set later). */
	m = &bl->masm;
	slow = vm_jit_bl_slow(bl, pc);
	vm_masm_load64(m, VM_MASM_T0, VM_MASM_CONSTS, (int32_t)(VM_JIT_K_HEAP * 8U));
	vm_masm_load64(m, VM_MASM_T0, VM_MASM_T0, (int32_t)offsetof(struct vm_heap, agent));
	vm_masm_load32u(m, VM_MASM_T0, VM_MASM_T0, (int32_t)offsetof(struct vm_agent, terminate));
	vm_masm_branch32_imm(m, VM_MASM_NE, VM_MASM_T0, 0, slow);

	/* The unit's budget less one, computed in 64 bits, and kept while it has not run out. */
	vm_masm_load64(m, VM_MASM_T1, VM_MASM_RUN, (int32_t)offsetof(struct interpreter, code));
	vm_masm_load32s(m, VM_MASM_T2, VM_MASM_T1, (int32_t)offsetof(struct vm_code, jit_budget));
	vm_masm_addi(m, VM_MASM_T2, VM_MASM_T2, -1);
	vm_masm_branch_imm(m, VM_MASM_LTS, VM_MASM_T2, 0, slow);
	vm_masm_store32(m, VM_MASM_T2, VM_MASM_T1, (int32_t)offsetof(struct vm_code, jit_budget));
}

#endif
