/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The baseline compiler's templates of WebAssembly's integer multiplications,
 * divisions and remainders, rotations and i64 shifts.
 *
 * A division by zero, and a signed division or remainder by -1, goes to a
 * cold path, where the interpreter's code traps with its own words or gives
 * the answer: the machines differ on the most negative number by -1, and one
 * of them faults.  Nothing is written before those checks, so the cold path
 * begins the instruction again.  Every operand is read before the result is
 * written, which may be in the same register.  A rotation to the left is one
 * to the right by the negated count, which the machine takes modulo the
 * width.
 */

#include "vm/jit/baseline.h"
#include "vm/raw.h"

#include <stdint.h>

#if VM_MASM_ARCH != VM_MASM_ARCH_NONE

static void raw_integer32(struct vm_jit_bl *bl, const uint32_t *op, int immediate);
static void raw_integer64(struct vm_jit_bl *bl, const uint32_t *op);
static void raw_divide(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op, enum vm_masm_division kind, int wide);
static void raw_load_i32(struct vm_jit_bl *bl, enum vm_masm_reg dst, uint32_t index);

/*
 * Writes the machine code of the instruction at pc, whose words begin at op,
 * when it is one of the numbers' in this file: VM_JIT_BL_DONE, or
 * VM_JIT_BL_STEP, with nothing written, for one that has no template.
 */
int
vm_jit_raw_number(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op)
{
	/* Each instruction by the width it works on and by whether it can trap. */
	switch (op[0] & 0xFFFFU) {
	case VM_RAW_I32_MUL:
	case VM_RAW_I32_ROTL:
	case VM_RAW_I32_ROTR:
		raw_integer32(bl, op, 0);
		break;
	case VM_RAW_I32_MUL_IMM:
	case VM_RAW_I32_ROTL_IMM:
		raw_integer32(bl, op, 1);
		break;
	case VM_RAW_I64_MUL:
	case VM_RAW_I64_SHL:
	case VM_RAW_I64_SHR_S:
	case VM_RAW_I64_SHR_U:
	case VM_RAW_I64_ROTL:
	case VM_RAW_I64_ROTR:
		raw_integer64(bl, op);
		break;
	case VM_RAW_I32_DIV_S:
		raw_divide(bl, pc, op, VM_MASM_DIVS, 0);
		break;
	case VM_RAW_I32_DIV_U:
		raw_divide(bl, pc, op, VM_MASM_DIVU, 0);
		break;
	case VM_RAW_I32_REM_S:
		raw_divide(bl, pc, op, VM_MASM_REMS, 0);
		break;
	case VM_RAW_I32_REM_U:
		raw_divide(bl, pc, op, VM_MASM_REMU, 0);
		break;
	case VM_RAW_I64_DIV_S:
		raw_divide(bl, pc, op, VM_MASM_DIVS, 1);
		break;
	case VM_RAW_I64_DIV_U:
		raw_divide(bl, pc, op, VM_MASM_DIVU, 1);
		break;
	case VM_RAW_I64_REM_S:
		raw_divide(bl, pc, op, VM_MASM_REMS, 1);
		break;
	case VM_RAW_I64_REM_U:
		raw_divide(bl, pc, op, VM_MASM_REMU, 1);
		break;
	default:
		return VM_JIT_BL_STEP;
	}

	/* The instruction is written. */
	return VM_JIT_BL_DONE;
}

/* Writes an i32 multiplication or rotation, of two registers or with an immediate. */
static void
raw_integer32(
	struct vm_jit_bl *bl,
	const uint32_t *op,
	int immediate)
{
	struct vm_masm *m;
	uint32_t count;

	/* The left operand, then the right one: a register, or the third word. */
	m = &bl->masm;
	raw_load_i32(bl, VM_MASM_T0, op[1] & 0xFFFFU);
	if (!immediate)
		raw_load_i32(bl, VM_MASM_T1, op[1] >> 16);

	/* The operation into T0, whose upper half it leaves zero. */
	switch (op[0] & 0xFFFFU) {
	case VM_RAW_I32_MUL:
		vm_masm_mul32(m, VM_MASM_T0, VM_MASM_T0, VM_MASM_T1);
		break;
	case VM_RAW_I32_MUL_IMM:
		vm_masm_mov_imm32(m, VM_MASM_T1, (int32_t)op[2]);
		vm_masm_mul32(m, VM_MASM_T0, VM_MASM_T0, VM_MASM_T1);
		break;
	case VM_RAW_I32_ROTR:
		vm_masm_rotr32(m, VM_MASM_T0, VM_MASM_T0, VM_MASM_T1);
		break;
	case VM_RAW_I32_ROTL:
		/* The count to the right is the negated count, of which the machine takes the low 5 bits. */
		vm_masm_mov_imm32(m, VM_MASM_T2, 0);
		vm_masm_sub32(m, VM_MASM_T1, VM_MASM_T2, VM_MASM_T1);
		vm_masm_rotr32(m, VM_MASM_T0, VM_MASM_T0, VM_MASM_T1);
		break;
	default:
		/* What is left is ROTL_IMM, whose count to the right is worked out now. */
		count = (32U - (op[2] & 31U)) & 31U;
		vm_masm_mov_imm32(m, VM_MASM_T1, (int32_t)count);
		vm_masm_rotr32(m, VM_MASM_T0, VM_MASM_T0, VM_MASM_T1);
		break;
	}
	vm_jit_bl_store(bl, VM_MASM_T0, op[0] >> 16);
}

/* Writes an i64 multiplication, shift or rotation of two registers. */
static void
raw_integer64(
	struct vm_jit_bl *bl,
	const uint32_t *op)
{
	struct vm_masm *m;

	/* The operands, then the operation into T0: a count's low 6 bits are what the machine takes. */
	m = &bl->masm;
	vm_jit_bl_load(bl, VM_MASM_T0, op[1] & 0xFFFFU);
	vm_jit_bl_load(bl, VM_MASM_T1, op[1] >> 16);
	switch (op[0] & 0xFFFFU) {
	case VM_RAW_I64_MUL:
		vm_masm_mul(m, VM_MASM_T0, VM_MASM_T0, VM_MASM_T1);
		break;
	case VM_RAW_I64_SHL:
		vm_masm_shl(m, VM_MASM_T0, VM_MASM_T0, VM_MASM_T1);
		break;
	case VM_RAW_I64_SHR_S:
		vm_masm_sar(m, VM_MASM_T0, VM_MASM_T0, VM_MASM_T1);
		break;
	case VM_RAW_I64_SHR_U:
		vm_masm_shr(m, VM_MASM_T0, VM_MASM_T0, VM_MASM_T1);
		break;
	case VM_RAW_I64_ROTR:
		vm_masm_rotr(m, VM_MASM_T0, VM_MASM_T0, VM_MASM_T1);
		break;
	default:
		/* What is left is ROTL: a rotation to the right by the negated count. */
		vm_masm_mov_imm32(m, VM_MASM_T2, 0);
		vm_masm_sub(m, VM_MASM_T1, VM_MASM_T2, VM_MASM_T1);
		vm_masm_rotr(m, VM_MASM_T0, VM_MASM_T0, VM_MASM_T1);
		break;
	}
	vm_jit_bl_store(bl, VM_MASM_T0, op[0] >> 16);
}

/*
 * Writes a division or a remainder of kind, of i32s or of i64s (wide): a zero
 * divisor, and -1 for a signed kind, goes to the cold path before anything is
 * written.
 */
static void
raw_divide(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op,
	enum vm_masm_division kind,
	int wide)
{
	struct vm_masm *m;
	vm_masm_label slow;
	int is_signed;

	/* The signed kinds do not take -1 either. */
	is_signed = 0;
	if (kind == VM_MASM_DIVS || kind == VM_MASM_REMS)
		is_signed = 1;

	/* The dividend in T0 and the divisor in T1, checked before the division. */
	m = &bl->masm;
	slow = vm_jit_bl_slow(bl, pc);
	if (wide) {
		vm_jit_bl_load(bl, VM_MASM_T0, op[1] & 0xFFFFU);
		vm_jit_bl_load(bl, VM_MASM_T1, op[1] >> 16);
		vm_masm_branch_imm(m, VM_MASM_EQ, VM_MASM_T1, 0, slow);
		if (is_signed)
			vm_masm_branch_imm(m, VM_MASM_EQ, VM_MASM_T1, -1, slow);
	} else {
		raw_load_i32(bl, VM_MASM_T0, op[1] & 0xFFFFU);
		raw_load_i32(bl, VM_MASM_T1, op[1] >> 16);
		vm_masm_branch32_imm(m, VM_MASM_EQ, VM_MASM_T1, 0, slow);
		if (is_signed)
			vm_masm_branch32_imm(m, VM_MASM_EQ, VM_MASM_T1, -1, slow);
	}

	/* The quotient or the remainder in T0; T2 is lost. */
	vm_masm_divide(m, kind, wide);
	vm_jit_bl_store(bl, VM_MASM_T0, op[0] >> 16);
}

/* Reads the i32 of a register, its low half, into dst with the upper half zero. */
static void
raw_load_i32(
	struct vm_jit_bl *bl,
	enum vm_masm_reg dst,
	uint32_t index)
{
	/* The registers are little-endian, so the low half is first. */
	vm_masm_load32u(&bl->masm, dst, VM_MASM_REGS, (int32_t)(index * 8U));
}

#endif
