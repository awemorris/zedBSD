/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The baseline compiler's templates of moves, constants, jumps, loop heads,
 * calls and returns.  Each does what interpreter_loop does for the instruction;
 * baseline.h says what every template keeps.
 */

#include "vm/jit/baseline.h"
#include "vm/jit/opt.h"
#include "vm/bytecode.h"
#include "vm/internal.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#if VM_MASM_ARCH != VM_MASM_ARCH_NONE

/* The first capacity of the table of the loops' heads that can be linked. */
#define JIT_BL_FIRST_LOOPS	4U

static void jit_bl_load_const(struct vm_jit_bl *bl, const uint32_t *op);
static void jit_bl_call(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op);
static void jit_bl_jump_if(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op);
static void jit_bl_loop_hint(struct vm_jit_bl *bl, uint32_t pc);
static void jit_bl_loop_link(struct vm_jit_bl *bl, uint32_t pc);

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
		vm_jit_bl_load(bl, VM_MASM_T0, op[2]);
		vm_jit_bl_store(bl, VM_MASM_T0, op[1]);
		break;
	case VM_OP_LOAD_CONST:
		jit_bl_load_const(bl, op);
		break;
	case VM_OP_LOAD_INT:
		/* The operand as an int32 value. */
		vm_masm_mov_imm32(m, VM_MASM_T0, (int32_t)op[2]);
		vm_jit_bl_box_int32(bl, VM_MASM_T0, VM_MASM_T0);
		vm_jit_bl_store(bl, VM_MASM_T0, op[1]);
		break;
	case VM_OP_LOAD_EMPTY:
		/* The mark of a binding whose declaration has not run. */
		vm_masm_mov_imm(m, VM_MASM_T0, (int64_t)VM_VALUE_EMPTY);
		vm_jit_bl_store(bl, VM_MASM_T0, op[1]);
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
	case VM_OP_CALL:
	case VM_OP_RETURN:
		/* The optimizing compiler calls the instruction's own function. */
		if (bl->no_fuse)
			return VM_JIT_BL_STEP;
		jit_bl_call(bl, pc, op);
		break;
	default:
		return VM_JIT_BL_STEP;
	}

	/* The instruction is written. */
	return VM_JIT_BL_DONE;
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
	/* The constant named, into its register. */
	vm_jit_bl_load_constant(bl, VM_MASM_T0, op[2]);
	vm_jit_bl_store(bl, VM_MASM_T0, op[1]);
}

/*
 * Writes CALL or RETURN: the short function moves the run and says where the
 * code goes on (bl->go).  A call that is done at once (its status 0, as for an
 * intrinsic) goes on at the next instruction; a return never does.
 */
static void
jit_bl_call(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op)
{
	struct vm_masm_arg args[3];
	struct vm_masm *m;
	uint32_t number;

	/* The instruction's offset, then the run, the two scratch slots of the answer and the instruction's words. */
	m = &bl->masm;
	vm_jit_bl_set_pc(bl, pc);
	args[0].kind = VM_MASM_ARG_REG;
	args[0].reg = VM_MASM_RUN;
	args[0].value = 0;
	args[1].kind = VM_MASM_ARG_SCRATCH;
	args[1].reg = VM_MASM_RUN;
	args[1].value = 0;
	args[2].kind = VM_MASM_ARG_IMM;
	args[2].reg = VM_MASM_RUN;
	args[2].value = (int64_t)(uintptr_t)op;
	number = VM_JIT_C_RETURN;
	if (op[0] == VM_OP_CALL)
		number = VM_JIT_C_CALL;
	vm_jit_bl_helper_plain(bl, number, 3U, args);

	/* Where it said, but on at the next one for a call that is done. */
	if (op[0] == VM_OP_CALL)
		vm_masm_branch_imm(m, VM_MASM_NE, VM_MASM_RET, 0, bl->go);
	else
		vm_masm_jump(m, bl->go);
}

/* Writes JUMP_IF_TRUE or JUMP_IF_FALSE: every value has its truth, so there is no cold path. */
static void
jit_bl_jump_if(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op)
{
	vm_masm_label taken;
	vm_masm_label next;

	/* The head the instruction names when the truth is the one it asks for, else the next instruction. */
	taken = bl->heads[pc + op[2]];
	next = vm_masm_label_new(&bl->masm);
	vm_jit_bl_load(bl, VM_MASM_T0, op[1]);
	if (op[0] == VM_OP_JUMP_IF_FALSE) {
		vm_jit_bl_truth(bl, next, taken);
	} else {
		vm_jit_bl_truth(bl, taken, next);
	}
	vm_masm_bind(&bl->masm, next);
}

/*
 * Writes LOOP_HINT: a task asked to end goes to the cold path, a version of
 * the optimizing compiler linked to the head is gone into, and else a budget
 * that runs out goes to the cold path, where the instruction's own function
 * looks at the head again and takes the budget itself (it is not written here
 * then, so that the head takes one only).
 */
static void
jit_bl_loop_hint(
	struct vm_jit_bl *bl,
	uint32_t pc)
{
	struct vm_masm *m;
	vm_masm_label slow;

	/* The task's request. */
	m = &bl->masm;
	slow = vm_jit_bl_slow(bl, pc);
	vm_jit_bl_branch_terminate(bl, slow);

	/* A version linked to the head is gone into, after the request is looked at and before the budget. */
	jit_bl_loop_link(bl, pc);

	/* The unit's budget less one, computed in 64 bits, and kept while it has not run out. */
	vm_masm_load64(m, VM_MASM_T1, VM_MASM_RUN, (int32_t)offsetof(struct interpreter, code));
	vm_masm_load32s(m, VM_MASM_T2, VM_MASM_T1, (int32_t)offsetof(struct vm_code, jit_budget));
	vm_masm_addi(m, VM_MASM_T2, VM_MASM_T2, -1);
	vm_masm_branch_imm(m, VM_MASM_LTS, VM_MASM_T2, 0, slow);
	vm_masm_store32(m, VM_MASM_T2, VM_MASM_T1, (int32_t)offsetof(struct vm_code, jit_budget));
}

/*
 * Writes the head's jump into a version of the optimizing compiler: an entry
 * of the unit's constant table, 0 until vm_jit_baseline_link writes a version
 * into it, and the code that goes there when it is not 0.  Only a heap that
 * makes versions has it, and not under the stress, whose refusals of entries
 * a jump from the code would go around.
 */
static void
jit_bl_loop_link(
	struct vm_jit_bl *bl,
	uint32_t pc)
{
	struct vm_jit_bl_loop *loops;
	struct vm_masm *m;
	vm_masm_label unlinked;
	uint32_t capacity;
	uint32_t index;

	/* Versions are made in mode 2 alone, and not linked under the stress. */
	if (bl->heap->jit.mode != VM_JIT_MODE_OPT)
		return;
	if (bl->stress != 0U)
		return;

	/* Room for the head in the table, which doubles as it fills. */
	m = &bl->masm;
	if (bl->loop_count == bl->loop_capacity) {
		capacity = JIT_BL_FIRST_LOOPS;
		if (bl->loop_capacity != 0U)
			capacity = bl->loop_capacity * 2U;
		loops = realloc(bl->loops, (size_t)capacity * sizeof(*loops));
		if (loops == NULL) {
			vm_masm_fail(m, ENOMEM);
			return;
		}
		bl->loops = loops;
		bl->loop_capacity = capacity;
	}

	/* The head's entry of the constant table, which holds no version at first. */
	index = vm_jit_bl_const(bl, 0);
	bl->loops[bl->loop_count].pc = pc;
	bl->loops[bl->loop_count].index = index;
	bl->loop_count++;

	/* Without a version the head goes on to its budget. */
	unlinked = vm_masm_label_new(m);
	vm_masm_load64(m, VM_MASM_T1, VM_MASM_CONSTS, (int32_t)(index * 8U));
	vm_masm_branch_imm(m, VM_MASM_EQ, VM_MASM_T1, 0, unlinked);

	/* One more entry of a version from the code, which the heap's counts take up later. */
	vm_masm_load64(m, VM_MASM_T0, VM_MASM_CONSTS, (int32_t)(VM_JIT_K_HEAP * 8U));
	vm_masm_load64(m, VM_MASM_T2, VM_MASM_T0, (int32_t)offsetof(struct vm_heap, jit.counts.opt_link));
	vm_masm_addi(m, VM_MASM_T2, VM_MASM_T2, 1);
	vm_masm_store64(m, VM_MASM_T2, VM_MASM_T0, (int32_t)offsetof(struct vm_heap, jit.counts.opt_link));

	/*
	 * The version goes on from this head in the frame the code has: it
	 * finds the VM's registers and its own table in the two scratch
	 * slots, and its address in RET, which is read last for it may be a
	 * register the others take.  It never reads run->pc, which is not
	 * written here: each of its calls that may look at it, and each of its
	 * exits, writes it first.
	 */
	vm_masm_load64(m, VM_MASM_T2, VM_MASM_T1, (int32_t)offsetof(struct vm_jit_opt, consts));
	vm_masm_store_scratch(m, VM_MASM_REGS, 0U);
	vm_masm_store_scratch(m, VM_MASM_T2, 1U);
	vm_masm_load64(m, VM_MASM_RET, VM_MASM_T1, (int32_t)offsetof(struct vm_jit_opt, target));
	vm_masm_enter_unit(m);
	vm_masm_bind(m, unlinked);
}

#endif
