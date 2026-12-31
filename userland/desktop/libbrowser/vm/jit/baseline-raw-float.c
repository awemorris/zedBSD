/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The baseline compiler's templates of WebAssembly's floating-point
 * arithmetic, square roots, comparisons, minimum, maximum and the operations
 * on the sign (abs, neg and copysign).
 *
 * An operation that gives a NaN must give the one canonical NaN, which the
 * machines do not: the templates look at the result, and a NaN goes to a cold
 * path, where the interpreter's code writes it.  Every operand is read before
 * anything is written, so the cold path begins the instruction again.  An f32
 * result goes through an integer register, so that the upper half of the
 * frame's register is zero.  A comparison with a NaN is an answer and needs no
 * cold path: only "not equal" holds for one.
 *
 * Of two numbers that compare equal the minimum and the maximum put their bits
 * together, by "or" and by "and", which chooses between -0 and +0; a NaN on
 * either side goes to the cold path.  The operations on the sign change only
 * the sign bit, so they keep a NaN's payload and run on integer registers.
 */

#include "vm/jit/baseline.h"
#include "vm/raw.h"

#include <stdint.h>

#if VM_MASM_ARCH != VM_MASM_ARCH_NONE

/* The condition of each comparison, in the order the operations of a format are in: EQ, NE, LT, GT, LE, GE. */
static const enum vm_masm_fcond raw_fconditions[] = {
	VM_MASM_FEQ, VM_MASM_FNE, VM_MASM_FLT, VM_MASM_FGT, VM_MASM_FLE, VM_MASM_FGE
};

static void raw_arithmetic(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op, enum vm_masm_arithmetic kind, int wide);
static void raw_root(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op, int wide);
static void raw_test(struct vm_jit_bl *bl, const uint32_t *op, uint32_t kind, int wide);
static void raw_operands(struct vm_jit_bl *bl, const uint32_t *op, int wide);
static void raw_load_float(struct vm_jit_bl *bl, enum vm_masm_freg dst, uint32_t index, int wide);
static void raw_result(struct vm_jit_bl *bl, uint32_t pc, uint32_t a, int wide);
static void raw_sign(struct vm_jit_bl *bl, const uint32_t *op, int wide);
static void raw_least(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op, int most, int wide);
static void raw_load_bits(struct vm_jit_bl *bl, enum vm_masm_reg dst, uint32_t index, int wide);

/*
 * Writes the machine code of the instruction at pc, whose words begin at op,
 * when it is one of the floating point's in this file: VM_JIT_BL_DONE, or
 * VM_JIT_BL_STEP, with nothing written, for one that has no template.
 */
int
vm_jit_raw_float(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op)
{
	uint32_t operation;

	/* Each instruction by what it does and by its format (wide is f64). */
	operation = op[0] & 0xFFFFU;
	switch (operation) {
	case VM_RAW_F32_ADD:
		raw_arithmetic(bl, pc, op, VM_MASM_FADD, 0);
		break;
	case VM_RAW_F32_SUB:
		raw_arithmetic(bl, pc, op, VM_MASM_FSUB, 0);
		break;
	case VM_RAW_F32_MUL:
		raw_arithmetic(bl, pc, op, VM_MASM_FMUL, 0);
		break;
	case VM_RAW_F32_DIV:
		raw_arithmetic(bl, pc, op, VM_MASM_FDIV, 0);
		break;
	case VM_RAW_F64_ADD:
		raw_arithmetic(bl, pc, op, VM_MASM_FADD, 1);
		break;
	case VM_RAW_F64_SUB:
		raw_arithmetic(bl, pc, op, VM_MASM_FSUB, 1);
		break;
	case VM_RAW_F64_MUL:
		raw_arithmetic(bl, pc, op, VM_MASM_FMUL, 1);
		break;
	case VM_RAW_F64_DIV:
		raw_arithmetic(bl, pc, op, VM_MASM_FDIV, 1);
		break;
	case VM_RAW_F32_SQRT:
		raw_root(bl, pc, op, 0);
		break;
	case VM_RAW_F64_SQRT:
		raw_root(bl, pc, op, 1);
		break;
	case VM_RAW_F32_EQ:
	case VM_RAW_F32_NE:
	case VM_RAW_F32_LT:
	case VM_RAW_F32_GT:
	case VM_RAW_F32_LE:
	case VM_RAW_F32_GE:
		raw_test(bl, op, operation - VM_RAW_F32_EQ, 0);
		break;
	case VM_RAW_F64_EQ:
	case VM_RAW_F64_NE:
	case VM_RAW_F64_LT:
	case VM_RAW_F64_GT:
	case VM_RAW_F64_LE:
	case VM_RAW_F64_GE:
		raw_test(bl, op, operation - VM_RAW_F64_EQ, 1);
		break;
	case VM_RAW_F32_ABS:
	case VM_RAW_F32_NEG:
	case VM_RAW_F32_COPYSIGN:
		raw_sign(bl, op, 0);
		break;
	case VM_RAW_F64_ABS:
	case VM_RAW_F64_NEG:
	case VM_RAW_F64_COPYSIGN:
		raw_sign(bl, op, 1);
		break;
	case VM_RAW_F32_MIN:
		raw_least(bl, pc, op, 0, 0);
		break;
	case VM_RAW_F32_MAX:
		raw_least(bl, pc, op, 1, 0);
		break;
	case VM_RAW_F64_MIN:
		raw_least(bl, pc, op, 0, 1);
		break;
	case VM_RAW_F64_MAX:
		raw_least(bl, pc, op, 1, 1);
		break;
	default:
		return VM_JIT_BL_STEP;
	}

	/* The instruction is written. */
	return VM_JIT_BL_DONE;
}

/* Writes an addition, a subtraction, a multiplication or a division of two f32s or two f64s. */
static void
raw_arithmetic(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op,
	enum vm_masm_arithmetic kind,
	int wide)
{
	struct vm_masm *m;

	/* The two values, the left in F0 and the right in F1. */
	m = &bl->masm;
	raw_operands(bl, op, wide);

	/* The operation of the format into F0; a single's is one operation, which rounds once. */
	if (wide) {
		switch (kind) {
		case VM_MASM_FADD:
			vm_masm_fadd(m, VM_MASM_F0, VM_MASM_F0, VM_MASM_F1);
			break;
		case VM_MASM_FSUB:
			vm_masm_fsub(m, VM_MASM_F0, VM_MASM_F0, VM_MASM_F1);
			break;
		case VM_MASM_FMUL:
			vm_masm_fmul(m, VM_MASM_F0, VM_MASM_F0, VM_MASM_F1);
			break;
		default:
			/* What is left is the division. */
			vm_masm_fdiv(m, VM_MASM_F0, VM_MASM_F0, VM_MASM_F1);
			break;
		}
	} else {
		vm_masm_farith32(m, kind, VM_MASM_F0, VM_MASM_F0, VM_MASM_F1);
	}
	raw_result(bl, pc, op[0] >> 16, wide);
}

/* Writes the square root of an f32 or an f64. */
static void
raw_root(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op,
	int wide)
{
	struct vm_masm *m;

	/* The value's square root into F0. */
	m = &bl->masm;
	raw_load_float(bl, VM_MASM_F0, op[1] & 0xFFFFU, wide);
	if (wide)
		vm_masm_fsqrt(m, VM_MASM_F0, VM_MASM_F0);
	else
		vm_masm_fsqrt32(m, VM_MASM_F0, VM_MASM_F0);
	raw_result(bl, pc, op[0] >> 16, wide);
}

/* Writes a comparison of two f32s or two f64s, of the kind of its place among the six, as an i32 of 0 or 1. */
static void
raw_test(
	struct vm_jit_bl *bl,
	const uint32_t *op,
	uint32_t kind,
	int wide)
{
	struct vm_masm *m;
	vm_masm_label done;

	/* The two values, then one kept when the condition holds, or zero. */
	m = &bl->masm;
	raw_operands(bl, op, wide);
	done = vm_masm_label_new(m);
	vm_masm_mov_imm32(m, VM_MASM_T2, 1);
	if (wide)
		vm_masm_fbranch(m, raw_fconditions[kind], VM_MASM_F0, VM_MASM_F1, done);
	else
		vm_masm_fbranch32(m, raw_fconditions[kind], VM_MASM_F0, VM_MASM_F1, done);
	vm_masm_mov_imm32(m, VM_MASM_T2, 0);
	vm_masm_bind(m, done);
	vm_jit_bl_store(bl, VM_MASM_T2, op[0] >> 16);
}

/* Reads the two operands of an instruction, f32s or f64s, into F0 and F1. */
static void
raw_operands(
	struct vm_jit_bl *bl,
	const uint32_t *op,
	int wide)
{
	/* The left one in the second word's low half, the right one in its high half. */
	raw_load_float(bl, VM_MASM_F0, op[1] & 0xFFFFU, wide);
	raw_load_float(bl, VM_MASM_F1, op[1] >> 16, wide);
}

/* Reads the f32 or the f64 of a register into dst. */
static void
raw_load_float(
	struct vm_jit_bl *bl,
	enum vm_masm_freg dst,
	uint32_t index,
	int wide)
{
	/* The registers are little-endian, so an f32's 32 bits are first. */
	if (wide)
		vm_masm_fload64(&bl->masm, dst, VM_MASM_REGS, (int32_t)(index * 8U));
	else
		vm_masm_fload32(&bl->masm, dst, VM_MASM_REGS, (int32_t)(index * 8U));
}

/* Writes F0 into register a, but sends a NaN to the cold path, which writes the canonical one. */
static void
raw_result(
	struct vm_jit_bl *bl,
	uint32_t pc,
	uint32_t a,
	int wide)
{
	struct vm_masm *m;
	vm_masm_label slow;

	/* Only a NaN is unordered with itself; an f64 is stored as it is. */
	m = &bl->masm;
	slow = vm_jit_bl_slow(bl, pc);
	if (wide) {
		vm_masm_fbranch(m, VM_MASM_FUNORD, VM_MASM_F0, VM_MASM_F0, slow);
		vm_masm_fstore64(m, VM_MASM_F0, VM_MASM_REGS, (int32_t)(a * 8U));
		return;
	}

	/* An f32 goes through T0, whose upper half is zero, into the whole register. */
	vm_masm_fbranch32(m, VM_MASM_FUNORD, VM_MASM_F0, VM_MASM_F0, slow);
	vm_masm_fmov32_to(m, VM_MASM_T0, VM_MASM_F0);
	vm_jit_bl_store(bl, VM_MASM_T0, a);
}

/* Writes abs, neg or copysign of an f32 or an f64, which changes the sign bit and no other. */
static void
raw_sign(
	struct vm_jit_bl *bl,
	const uint32_t *op,
	int wide)
{
	struct vm_masm *m;
	uint32_t operation;

	/* The first value's bits in T0; only copysign has a second one. */
	m = &bl->masm;
	operation = op[0] & 0xFFFFU;
	raw_load_bits(bl, VM_MASM_T0, op[1] & 0xFFFFU, wide);
	switch (operation) {
	case VM_RAW_F32_NEG:
		/* The sign bit of the 32 is turned, and the upper half stays zero. */
		vm_masm_mov_imm32(m, VM_MASM_T1, INT32_MIN);
		vm_masm_xor32(m, VM_MASM_T0, VM_MASM_T0, VM_MASM_T1);
		break;
	case VM_RAW_F64_NEG:
		vm_masm_mov_imm(m, VM_MASM_T1, INT64_MIN);
		vm_masm_xor(m, VM_MASM_T0, VM_MASM_T0, VM_MASM_T1);
		break;
	default:
		/* The sign is cleared: what abs gives, and what copysign starts from. */
		if (wide) {
			vm_masm_shli(m, VM_MASM_T0, VM_MASM_T0, 1U);
			vm_masm_shri(m, VM_MASM_T0, VM_MASM_T0, 1U);
		} else {
			vm_masm_andi(m, VM_MASM_T0, VM_MASM_T0, INT32_MAX);
		}
		break;
	}

	/* copysign takes the sign bit of the second value, its highest bit. */
	if (operation == VM_RAW_F32_COPYSIGN) {
		raw_load_bits(bl, VM_MASM_T1, op[1] >> 16, wide);
		vm_masm_shri(m, VM_MASM_T1, VM_MASM_T1, 31U);
		vm_masm_shli(m, VM_MASM_T1, VM_MASM_T1, 31U);
		vm_masm_or(m, VM_MASM_T0, VM_MASM_T0, VM_MASM_T1);
	} else if (operation == VM_RAW_F64_COPYSIGN) {
		raw_load_bits(bl, VM_MASM_T1, op[1] >> 16, wide);
		vm_masm_shri(m, VM_MASM_T1, VM_MASM_T1, 63U);
		vm_masm_shli(m, VM_MASM_T1, VM_MASM_T1, 63U);
		vm_masm_or(m, VM_MASM_T0, VM_MASM_T0, VM_MASM_T1);
	}
	vm_jit_bl_store(bl, VM_MASM_T0, op[0] >> 16);
}

/*
 * Writes min, or max (most), of two f32s or two f64s: a NaN on either side
 * goes to the cold path, the value that is smaller (larger) is taken, and of
 * two equal ones their bits are put together, which gives -0 for min and +0
 * for max of -0 and +0 and either value's own bits else.
 */
static void
raw_least(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op,
	int most,
	int wide)
{
	struct vm_masm *m;
	vm_masm_label slow;
	vm_masm_label done;
	vm_masm_label equal;
	enum vm_masm_fcond first;

	/* The condition under which the left value is the answer. */
	first = VM_MASM_FLT;
	if (most)
		first = VM_MASM_FGT;

	/* Both values' bits in T0 and T1, and as numbers in F0 and F1. */
	m = &bl->masm;
	slow = vm_jit_bl_slow(bl, pc);
	done = vm_masm_label_new(m);
	equal = vm_masm_label_new(m);
	raw_load_bits(bl, VM_MASM_T0, op[1] & 0xFFFFU, wide);
	raw_load_bits(bl, VM_MASM_T1, op[1] >> 16, wide);
	raw_operands(bl, op, wide);

	/* T0 stays the left value when it wins, and takes the two together when they are equal. */
	if (wide) {
		vm_masm_fbranch(m, VM_MASM_FUNORD, VM_MASM_F0, VM_MASM_F1, slow);
		vm_masm_fbranch(m, first, VM_MASM_F0, VM_MASM_F1, done);
		vm_masm_fbranch(m, VM_MASM_FEQ, VM_MASM_F0, VM_MASM_F1, equal);
	} else {
		vm_masm_fbranch32(m, VM_MASM_FUNORD, VM_MASM_F0, VM_MASM_F1, slow);
		vm_masm_fbranch32(m, first, VM_MASM_F0, VM_MASM_F1, done);
		vm_masm_fbranch32(m, VM_MASM_FEQ, VM_MASM_F0, VM_MASM_F1, equal);
	}
	vm_masm_mov(m, VM_MASM_T0, VM_MASM_T1);
	vm_masm_jump(m, done);
	vm_masm_bind(m, equal);
	if (most)
		vm_masm_and(m, VM_MASM_T0, VM_MASM_T0, VM_MASM_T1);
	else
		vm_masm_or(m, VM_MASM_T0, VM_MASM_T0, VM_MASM_T1);
	vm_masm_bind(m, done);
	vm_jit_bl_store(bl, VM_MASM_T0, op[0] >> 16);
}

/* Reads the bits of the f32 or the f64 of a register into dst, an f32's with the upper half zero. */
static void
raw_load_bits(
	struct vm_jit_bl *bl,
	enum vm_masm_reg dst,
	uint32_t index,
	int wide)
{
	/* The registers are little-endian, so an f32's 32 bits are first. */
	if (wide)
		vm_jit_bl_load(bl, dst, index);
	else
		vm_masm_load32u(&bl->masm, dst, VM_MASM_REGS, (int32_t)(index * 8U));
}

#endif
