/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The baseline compiler's code for the units of WebAssembly (vm/raw.h): the
 * templates of the moves, the constants, the branches, the plain integer
 * operations, the comparisons, the choices and the references' own (those of
 * the integers' multiplications, divisions, rotations and i64 shifts are
 * baseline-raw-number.c's, those of floating point baseline-raw-float.c's,
 * those of the memory and of the globals baseline-raw-memory.c's), the step of every other instruction, which the
 * interpreter's own code runs (vm_raw_one), and the two functions the machine
 * code calls for it.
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

/* The most registers ENTER zeroes by a template; more are the interpreter's memset. */
#define RAW_ENTER_MAX	8U

/*
 * The condition of each comparison, in the order the operations of a kind are
 * in: the i32's of two registers and with an immediate, the i64's and the
 * branches.
 */
static const enum vm_masm_cond raw_conditions[] = {
	VM_MASM_EQ, VM_MASM_NE, VM_MASM_LTS, VM_MASM_LTU, VM_MASM_GTS, VM_MASM_GTU,
	VM_MASM_LES, VM_MASM_LEU, VM_MASM_GES, VM_MASM_GEU
};

static int raw_integer(struct vm_jit_bl *bl, const uint32_t *op);
static void raw_enter(struct vm_jit_bl *bl, uint32_t first, uint32_t count);
static void raw_load32(struct vm_jit_bl *bl, enum vm_masm_reg dst, uint32_t index);
static void raw_operands32(struct vm_jit_bl *bl, const uint32_t *op, int immediate);
static void raw_binary32(struct vm_jit_bl *bl, const uint32_t *op, int immediate);
static void raw_binary64(struct vm_jit_bl *bl, const uint32_t *op);
static void raw_compare(struct vm_jit_bl *bl, const uint32_t *op, uint32_t kind, int immediate, int wide);
static void raw_truth(struct vm_jit_bl *bl, enum vm_masm_cond condition, int wide, uint32_t a);
static void raw_zero(struct vm_jit_bl *bl, const uint32_t *op, int wide);
static void raw_extend(struct vm_jit_bl *bl, const uint32_t *op, int sign);
static void raw_select(struct vm_jit_bl *bl, const uint32_t *op);
static void raw_move(struct vm_jit_bl *bl, const uint32_t *op);
static void raw_constant(struct vm_jit_bl *bl, uint64_t value, uint32_t index);
static void raw_branch_if(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op);
static void raw_branch_i32(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op);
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
	int result;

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
		/* The plain integer operations and the references' own, else the other numbers', else floating point's, else the memory's and the globals'. */
		result = raw_integer(bl, op);
		if (result == VM_JIT_BL_STEP)
			result = vm_jit_raw_number(bl, pc, op);
		if (result == VM_JIT_BL_STEP)
			result = vm_jit_raw_float(bl, pc, op);
		if (result == VM_JIT_BL_STEP)
			result = vm_jit_raw_memory(bl, pc, op);
		return result;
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

/*
 * Writes an integer operation, a comparison, a choice or a reference's own:
 * VM_JIT_BL_DONE, or VM_JIT_BL_STEP, with nothing written.  None can trap,
 * and each reads its operands before it writes its register, which may be one
 * of them.
 */
static int
raw_integer(
	struct vm_jit_bl *bl,
	const uint32_t *op)
{
	uint32_t a;
	uint32_t operation;

	/* The operation and the first register it names. */
	operation = op[0] & 0xFFFFU;
	a = op[0] >> 16;

	switch (operation) {
	case VM_RAW_ENTER:
		if (op[1] > RAW_ENTER_MAX)
			return VM_JIT_BL_STEP;
		raw_enter(bl, a, op[1]);
		break;
	case VM_RAW_I32_ADD:
	case VM_RAW_I32_SUB:
	case VM_RAW_I32_AND:
	case VM_RAW_I32_OR:
	case VM_RAW_I32_XOR:
	case VM_RAW_I32_SHL:
	case VM_RAW_I32_SHR_S:
	case VM_RAW_I32_SHR_U:
		raw_binary32(bl, op, 0);
		break;
	case VM_RAW_I32_ADD_IMM:
	case VM_RAW_I32_AND_IMM:
	case VM_RAW_I32_OR_IMM:
	case VM_RAW_I32_XOR_IMM:
	case VM_RAW_I32_SHL_IMM:
	case VM_RAW_I32_SHR_S_IMM:
	case VM_RAW_I32_SHR_U_IMM:
		raw_binary32(bl, op, 1);
		break;
	case VM_RAW_I32_EQ:
	case VM_RAW_I32_NE:
	case VM_RAW_I32_LT_S:
	case VM_RAW_I32_LT_U:
	case VM_RAW_I32_GT_S:
	case VM_RAW_I32_GT_U:
	case VM_RAW_I32_LE_S:
	case VM_RAW_I32_LE_U:
	case VM_RAW_I32_GE_S:
	case VM_RAW_I32_GE_U:
		raw_compare(bl, op, operation - VM_RAW_I32_EQ, 0, 0);
		break;
	case VM_RAW_I32_EQ_IMM:
	case VM_RAW_I32_NE_IMM:
	case VM_RAW_I32_LT_S_IMM:
	case VM_RAW_I32_LT_U_IMM:
	case VM_RAW_I32_GT_S_IMM:
	case VM_RAW_I32_GT_U_IMM:
	case VM_RAW_I32_LE_S_IMM:
	case VM_RAW_I32_LE_U_IMM:
	case VM_RAW_I32_GE_S_IMM:
	case VM_RAW_I32_GE_U_IMM:
		raw_compare(bl, op, operation - VM_RAW_I32_EQ_IMM, 1, 0);
		break;
	case VM_RAW_I64_EQ:
	case VM_RAW_I64_NE:
	case VM_RAW_I64_LT_S:
	case VM_RAW_I64_LT_U:
	case VM_RAW_I64_GT_S:
	case VM_RAW_I64_GT_U:
	case VM_RAW_I64_LE_S:
	case VM_RAW_I64_LE_U:
	case VM_RAW_I64_GE_S:
	case VM_RAW_I64_GE_U:
		raw_compare(bl, op, operation - VM_RAW_I64_EQ, 0, 1);
		break;
	case VM_RAW_I32_EQZ:
		raw_zero(bl, op, 0);
		break;
	case VM_RAW_I64_EQZ:
		raw_zero(bl, op, 1);
		break;
	case VM_RAW_I64_ADD:
	case VM_RAW_I64_SUB:
	case VM_RAW_I64_AND:
	case VM_RAW_I64_OR:
	case VM_RAW_I64_XOR:
		raw_binary64(bl, op);
		break;
	case VM_RAW_I32_WRAP_I64:
	case VM_RAW_I64_EXTEND_I32_U:
		raw_extend(bl, op, 0);
		break;
	case VM_RAW_I64_EXTEND_I32_S:
	case VM_RAW_I64_EXTEND32_S:
		raw_extend(bl, op, 1);
		break;
	case VM_RAW_SELECT:
	case VM_RAW_REF_SELECT:
		raw_select(bl, op);
		break;
	case VM_RAW_REF_NULL:
		vm_masm_mov_imm(&bl->masm, VM_MASM_T0, (int64_t)VM_VALUE_NULL);
		vm_jit_bl_store(bl, VM_MASM_T0, a);
		break;
	case VM_RAW_REF_IS_NULL:
		/* Only null, not undefined, is the null reference. */
		vm_jit_bl_load(bl, VM_MASM_T0, op[1] & 0xFFFFU);
		vm_masm_mov_imm(&bl->masm, VM_MASM_T1, (int64_t)VM_VALUE_NULL);
		raw_truth(bl, VM_MASM_EQ, 1, a);
		break;
	default:
		return VM_JIT_BL_STEP;
	}

	/* The instruction is written. */
	return VM_JIT_BL_DONE;
}

/* Writes ENTER: count number registers from first are zeroed. */
static void
raw_enter(
	struct vm_jit_bl *bl,
	uint32_t first,
	uint32_t count)
{
	uint32_t index;

	/* One store a register. */
	vm_masm_mov_imm(&bl->masm, VM_MASM_T0, 0);
	for (index = 0U; index < count; index++)
		vm_jit_bl_store(bl, VM_MASM_T0, first + index);
}

/* Reads the i32 of a register, its low half, into dst with the upper half zero. */
static void
raw_load32(
	struct vm_jit_bl *bl,
	enum vm_masm_reg dst,
	uint32_t index)
{
	/* The registers are little-endian, so the low half is first. */
	vm_masm_load32u(&bl->masm, dst, VM_MASM_REGS, (int32_t)(index * 8U));
}

/* Reads the two i32s of an operation into T0 and T1: two registers, or a register and the third word. */
static void
raw_operands32(
	struct vm_jit_bl *bl,
	const uint32_t *op,
	int immediate)
{
	/* The left one is always a register. */
	raw_load32(bl, VM_MASM_T0, op[1] & 0xFFFFU);
	if (immediate) {
		/* The 32-bit operations read only the low half of the sign-extended constant. */
		vm_masm_mov_imm32(&bl->masm, VM_MASM_T1, (int32_t)op[2]);
		return;
	}
	raw_load32(bl, VM_MASM_T1, op[1] >> 16);
}

/* Writes an i32 operation whose result is an i32, of two registers or with an immediate. */
static void
raw_binary32(
	struct vm_jit_bl *bl,
	const uint32_t *op,
	int immediate)
{
	struct vm_masm *m;

	/* The operands, then the operation into T0, whose upper half it leaves zero. */
	m = &bl->masm;
	raw_operands32(bl, op, immediate);
	switch (op[0] & 0xFFFFU) {
	case VM_RAW_I32_ADD:
	case VM_RAW_I32_ADD_IMM:
		vm_masm_add32(m, VM_MASM_T0, VM_MASM_T0, VM_MASM_T1);
		break;
	case VM_RAW_I32_SUB:
		vm_masm_sub32(m, VM_MASM_T0, VM_MASM_T0, VM_MASM_T1);
		break;
	case VM_RAW_I32_AND:
	case VM_RAW_I32_AND_IMM:
		vm_masm_and32(m, VM_MASM_T0, VM_MASM_T0, VM_MASM_T1);
		break;
	case VM_RAW_I32_OR:
	case VM_RAW_I32_OR_IMM:
		vm_masm_or32(m, VM_MASM_T0, VM_MASM_T0, VM_MASM_T1);
		break;
	case VM_RAW_I32_XOR:
	case VM_RAW_I32_XOR_IMM:
		vm_masm_xor32(m, VM_MASM_T0, VM_MASM_T0, VM_MASM_T1);
		break;
	case VM_RAW_I32_SHL:
	case VM_RAW_I32_SHL_IMM:
		/* A shift's count is the low 5 bits, as the interpreter's. */
		vm_masm_shl32(m, VM_MASM_T0, VM_MASM_T0, VM_MASM_T1);
		break;
	case VM_RAW_I32_SHR_S:
	case VM_RAW_I32_SHR_S_IMM:
		vm_masm_sar32(m, VM_MASM_T0, VM_MASM_T0, VM_MASM_T1);
		break;
	default:
		/* What is left is SHR_U. */
		vm_masm_shr32(m, VM_MASM_T0, VM_MASM_T0, VM_MASM_T1);
		break;
	}
	vm_jit_bl_store(bl, VM_MASM_T0, op[0] >> 16);
}

/* Writes an i64 operation of two registers: ADD, SUB, AND, OR or XOR. */
static void
raw_binary64(
	struct vm_jit_bl *bl,
	const uint32_t *op)
{
	struct vm_masm *m;

	/* The operands, then the operation into T0. */
	m = &bl->masm;
	vm_jit_bl_load(bl, VM_MASM_T0, op[1] & 0xFFFFU);
	vm_jit_bl_load(bl, VM_MASM_T1, op[1] >> 16);
	switch (op[0] & 0xFFFFU) {
	case VM_RAW_I64_ADD:
		vm_masm_add(m, VM_MASM_T0, VM_MASM_T0, VM_MASM_T1);
		break;
	case VM_RAW_I64_SUB:
		vm_masm_sub(m, VM_MASM_T0, VM_MASM_T0, VM_MASM_T1);
		break;
	case VM_RAW_I64_AND:
		vm_masm_and(m, VM_MASM_T0, VM_MASM_T0, VM_MASM_T1);
		break;
	case VM_RAW_I64_OR:
		vm_masm_or(m, VM_MASM_T0, VM_MASM_T0, VM_MASM_T1);
		break;
	default:
		/* What is left is XOR. */
		vm_masm_xor(m, VM_MASM_T0, VM_MASM_T0, VM_MASM_T1);
		break;
	}
	vm_jit_bl_store(bl, VM_MASM_T0, op[0] >> 16);
}

/* Writes a comparison, of the kind of its place among the ten, as an i32 of 0 or 1. */
static void
raw_compare(
	struct vm_jit_bl *bl,
	const uint32_t *op,
	uint32_t kind,
	int immediate,
	int wide)
{
	/* The operands of the width. */
	if (wide) {
		vm_jit_bl_load(bl, VM_MASM_T0, op[1] & 0xFFFFU);
		vm_jit_bl_load(bl, VM_MASM_T1, op[1] >> 16);
	} else {
		raw_operands32(bl, op, immediate);
	}
	raw_truth(bl, raw_conditions[kind], wide, op[0] >> 16);
}

/* Writes into register a 1 when T0 compares so with T1, and 0 when not. */
static void
raw_truth(
	struct vm_jit_bl *bl,
	enum vm_masm_cond condition,
	int wide,
	uint32_t a)
{
	struct vm_masm *m;
	vm_masm_label done;

	/* One, kept when the condition holds, or zero. */
	m = &bl->masm;
	done = vm_masm_label_new(m);
	vm_masm_mov_imm32(m, VM_MASM_T2, 1);
	if (wide)
		vm_masm_branch(m, condition, VM_MASM_T0, VM_MASM_T1, done);
	else
		vm_masm_branch32(m, condition, VM_MASM_T0, VM_MASM_T1, done);
	vm_masm_mov_imm32(m, VM_MASM_T2, 0);
	vm_masm_bind(m, done);
	vm_jit_bl_store(bl, VM_MASM_T2, a);
}

/* Writes EQZ of an i32 or an i64: a comparison with zero. */
static void
raw_zero(
	struct vm_jit_bl *bl,
	const uint32_t *op,
	int wide)
{
	/* The value of the width against zero. */
	if (wide)
		vm_jit_bl_load(bl, VM_MASM_T0, op[1] & 0xFFFFU);
	else
		raw_load32(bl, VM_MASM_T0, op[1] & 0xFFFFU);
	vm_masm_mov_imm32(&bl->masm, VM_MASM_T1, 0);
	raw_truth(bl, VM_MASM_EQ, wide, op[0] >> 16);
}

/* Writes a conversion between the widths: the low half of a register, sign-extended or with the upper half zero. */
static void
raw_extend(
	struct vm_jit_bl *bl,
	const uint32_t *op,
	int sign)
{
	uint32_t source;

	/* The half is read and written whole. */
	source = op[1] & 0xFFFFU;
	if (sign)
		vm_masm_load32s(&bl->masm, VM_MASM_T0, VM_MASM_REGS, (int32_t)(source * 8U));
	else
		raw_load32(bl, VM_MASM_T0, source);
	vm_jit_bl_store(bl, VM_MASM_T0, op[0] >> 16);
}

/*
 * Writes SELECT or REF_SELECT: the first of the two registers when the i32 of
 * the third is not zero, the second when it is.  A reference stays in no
 * register over a call of C.
 */
static void
raw_select(
	struct vm_jit_bl *bl,
	const uint32_t *op)
{
	struct vm_masm *m;
	vm_masm_label keep;

	/* Both values and the condition before the result is written. */
	m = &bl->masm;
	keep = vm_masm_label_new(m);
	vm_jit_bl_load(bl, VM_MASM_T0, op[1] & 0xFFFFU);
	vm_jit_bl_load(bl, VM_MASM_T1, op[1] >> 16);
	raw_load32(bl, VM_MASM_T2, op[2] & 0xFFFFU);
	vm_masm_branch32_imm(m, VM_MASM_NE, VM_MASM_T2, 0, keep);
	vm_masm_mov(m, VM_MASM_T0, VM_MASM_T1);
	vm_masm_bind(m, keep);
	vm_jit_bl_store(bl, VM_MASM_T0, op[0] >> 16);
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
	raw_load32(bl, VM_MASM_T0, op[0] >> 16);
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
	condition = raw_conditions[(op[0] & 0xFFFFU) - VM_RAW_BR_I32_EQ];

	/* The two i32s, the registers' low halves. */
	left = op[0] >> 16;
	right = op[1] & 0xFFFFU;
	raw_load32(bl, VM_MASM_T0, left);
	raw_load32(bl, VM_MASM_T1, right);
	raw_when(bl, pc, pc + op[2], condition, 0);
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
	case VM_RAW_RETURN_CALL:
	case VM_RAW_RETURN_CALL_WIDE:
	case VM_RAW_RETURN_CALL_INDIRECT:
	case VM_RAW_RETURN_CALL_INDIRECT_WIDE:
		return 1;
	default:
		break;
	}
	return 0;
}

#endif
