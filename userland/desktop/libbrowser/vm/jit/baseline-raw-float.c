/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The baseline compiler's templates of WebAssembly's floating-point
 * arithmetic, square roots, comparisons, minimum, maximum, the operations on
 * the sign (abs, neg and copysign), and the conversions between the floating
 * point's widths and to and from integers.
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
 *
 * A truncation to an integer takes the whole part as an int64 of the macro
 * assembler's, which gives INT64_MIN or INT64_MAX for a number out of range:
 * the fast path keeps it when the result's type holds it, and a NaN, a number
 * the type does not hold and every doubtful int64 go to the cold path, which
 * traps or saturates as the instruction says.  An unsigned i64 whose high bit
 * is set is converted to a number there too.
 *
 * A rounding to a whole number works on the f64 of the magnitude: a number
 * below 2^52 is rounded to the nearest one by adding 2^52 and taking it away,
 * or cut off by a conversion to an int64 and back, with 1 added when floor or
 * ceil goes away from zero; the input's sign is put back, a zero's too.  A
 * magnitude of 2^52 or more, which has no fraction, an infinity and a NaN go
 * to the cold path.
 */

#include "vm/jit/baseline.h"
#include "vm/raw.h"

#include <stdint.h>

#if VM_MASM_ARCH != VM_MASM_ARCH_NONE

/* The roundings to a whole number: up, down, towards zero and to the nearest, ties to the even one. */
enum raw_rounding {
	RAW_CEIL,
	RAW_FLOOR,
	RAW_TRUNC,
	RAW_NEAREST
};

/* The bits of 2^52, from which on an f64 has no fraction, and of 1. */
#define RAW_NO_FRACTION		INT64_C(0x4330000000000000)
#define RAW_ONE			INT64_C(0x3ff0000000000000)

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
static void raw_whole(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op, int wide, int long_result, int is_unsigned);
static void raw_from_integer(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op, int long_operand, int is_unsigned, int wide);
static void raw_resize(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op, int demote);
static void raw_load_double(struct vm_jit_bl *bl, uint32_t index, int wide);
static void raw_round(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op, enum raw_rounding kind, int wide);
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
	case VM_RAW_F32_CEIL:
		raw_round(bl, pc, op, RAW_CEIL, 0);
		break;
	case VM_RAW_F32_FLOOR:
		raw_round(bl, pc, op, RAW_FLOOR, 0);
		break;
	case VM_RAW_F32_TRUNC:
		raw_round(bl, pc, op, RAW_TRUNC, 0);
		break;
	case VM_RAW_F32_NEAREST:
		raw_round(bl, pc, op, RAW_NEAREST, 0);
		break;
	case VM_RAW_F64_CEIL:
		raw_round(bl, pc, op, RAW_CEIL, 1);
		break;
	case VM_RAW_F64_FLOOR:
		raw_round(bl, pc, op, RAW_FLOOR, 1);
		break;
	case VM_RAW_F64_TRUNC:
		raw_round(bl, pc, op, RAW_TRUNC, 1);
		break;
	case VM_RAW_F64_NEAREST:
		raw_round(bl, pc, op, RAW_NEAREST, 1);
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
	case VM_RAW_I32_TRUNC_F32_S:
	case VM_RAW_I32_TRUNC_SAT_F32_S:
		raw_whole(bl, pc, op, 0, 0, 0);
		break;
	case VM_RAW_I32_TRUNC_F32_U:
	case VM_RAW_I32_TRUNC_SAT_F32_U:
		raw_whole(bl, pc, op, 0, 0, 1);
		break;
	case VM_RAW_I32_TRUNC_F64_S:
	case VM_RAW_I32_TRUNC_SAT_F64_S:
		raw_whole(bl, pc, op, 1, 0, 0);
		break;
	case VM_RAW_I32_TRUNC_F64_U:
	case VM_RAW_I32_TRUNC_SAT_F64_U:
		raw_whole(bl, pc, op, 1, 0, 1);
		break;
	case VM_RAW_I64_TRUNC_F32_S:
	case VM_RAW_I64_TRUNC_SAT_F32_S:
		raw_whole(bl, pc, op, 0, 1, 0);
		break;
	case VM_RAW_I64_TRUNC_F32_U:
	case VM_RAW_I64_TRUNC_SAT_F32_U:
		raw_whole(bl, pc, op, 0, 1, 1);
		break;
	case VM_RAW_I64_TRUNC_F64_S:
	case VM_RAW_I64_TRUNC_SAT_F64_S:
		raw_whole(bl, pc, op, 1, 1, 0);
		break;
	case VM_RAW_I64_TRUNC_F64_U:
	case VM_RAW_I64_TRUNC_SAT_F64_U:
		raw_whole(bl, pc, op, 1, 1, 1);
		break;
	case VM_RAW_F32_CONVERT_I32_S:
		raw_from_integer(bl, pc, op, 0, 0, 0);
		break;
	case VM_RAW_F32_CONVERT_I32_U:
		raw_from_integer(bl, pc, op, 0, 1, 0);
		break;
	case VM_RAW_F32_CONVERT_I64_S:
		raw_from_integer(bl, pc, op, 1, 0, 0);
		break;
	case VM_RAW_F32_CONVERT_I64_U:
		raw_from_integer(bl, pc, op, 1, 1, 0);
		break;
	case VM_RAW_F64_CONVERT_I32_S:
		raw_from_integer(bl, pc, op, 0, 0, 1);
		break;
	case VM_RAW_F64_CONVERT_I32_U:
		raw_from_integer(bl, pc, op, 0, 1, 1);
		break;
	case VM_RAW_F64_CONVERT_I64_S:
		raw_from_integer(bl, pc, op, 1, 0, 1);
		break;
	case VM_RAW_F64_CONVERT_I64_U:
		raw_from_integer(bl, pc, op, 1, 1, 1);
		break;
	case VM_RAW_F32_DEMOTE_F64:
		raw_resize(bl, pc, op, 1);
		break;
	case VM_RAW_F64_PROMOTE_F32:
		raw_resize(bl, pc, op, 0);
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

/*
 * Writes a truncation of an f32 or an f64 (wide) to an i32 or an i64
 * (long_result), signed or not: the whole part is taken as an int64 and kept
 * when the result's type holds it.  A NaN, a number whose whole part the type
 * does not hold, and one whose int64 may be the machine's answer for a number
 * out of range, go to the cold path, which traps or saturates as the
 * instruction says.
 */
static void
raw_whole(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op,
	int wide,
	int long_result,
	int is_unsigned)
{
	struct vm_masm *m;
	vm_masm_label slow;

	/* The value as an f64 in F0; a NaN goes to the cold path. */
	m = &bl->masm;
	slow = vm_jit_bl_slow(bl, pc);
	raw_load_double(bl, op[1] & 0xFFFFU, wide);
	vm_masm_fbranch(m, VM_MASM_FUNORD, VM_MASM_F0, VM_MASM_F0, slow);

	/* Its whole part in T0. */
	vm_masm_fcvt_to_i64(m, VM_MASM_T0, VM_MASM_F0);

	/* An i32 holds it when its low 32 bits, extended as the type says, are all of it. */
	if (!long_result) {
		if (is_unsigned)
			vm_masm_zext32(m, VM_MASM_T1, VM_MASM_T0);
		else
			vm_masm_sext32(m, VM_MASM_T1, VM_MASM_T0);
		vm_masm_branch(m, VM_MASM_NE, VM_MASM_T1, VM_MASM_T0, slow);
		vm_masm_zext32(m, VM_MASM_T0, VM_MASM_T0);
		vm_jit_bl_store(bl, VM_MASM_T0, op[0] >> 16);
		return;
	}

	/* A number out of an int64's range gave one of its ends; an unsigned one from 2 to the 63 gave one too. */
	if (is_unsigned) {
		vm_masm_branch_imm(m, VM_MASM_LTS, VM_MASM_T0, 0, slow);
	} else {
		vm_masm_mov_imm(m, VM_MASM_T1, INT64_MIN);
		vm_masm_branch(m, VM_MASM_EQ, VM_MASM_T0, VM_MASM_T1, slow);
	}
	vm_masm_mov_imm(m, VM_MASM_T1, INT64_MAX);
	vm_masm_branch(m, VM_MASM_EQ, VM_MASM_T0, VM_MASM_T1, slow);
	vm_jit_bl_store(bl, VM_MASM_T0, op[0] >> 16);
}

/*
 * Writes the conversion of an i32 or an i64 (long_operand), signed or not, to
 * an f32 or an f64 (wide).  An i32 is extended to an int64, which holds it,
 * and an int64 is rounded once to the result; an unsigned i64 whose high bit
 * is set goes to the cold path.
 */
static void
raw_from_integer(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op,
	int long_operand,
	int is_unsigned,
	int wide)
{
	struct vm_masm *m;
	vm_masm_label slow;
	uint32_t index;
	uint32_t a;

	/* The integer as an int64 in T0. */
	m = &bl->masm;
	index = op[1] & 0xFFFFU;
	a = op[0] >> 16;
	if (!long_operand) {
		if (is_unsigned)
			vm_masm_load32u(m, VM_MASM_T0, VM_MASM_REGS, (int32_t)(index * 8U));
		else
			vm_masm_load32s(m, VM_MASM_T0, VM_MASM_REGS, (int32_t)(index * 8U));
	} else {
		vm_jit_bl_load(bl, VM_MASM_T0, index);
		if (is_unsigned) {
			slow = vm_jit_bl_slow(bl, pc);
			vm_masm_branch_imm(m, VM_MASM_LTS, VM_MASM_T0, 0, slow);
		}
	}

	/* Converted and written; an f32 goes through T0, whose upper half is zero. */
	if (wide) {
		vm_masm_fcvt_from_i64(m, VM_MASM_F0, VM_MASM_T0);
		vm_masm_fstore64(m, VM_MASM_F0, VM_MASM_REGS, (int32_t)(a * 8U));
		return;
	}
	vm_masm_fcvt32_from_i64(m, VM_MASM_F0, VM_MASM_T0);
	vm_masm_fmov32_to(m, VM_MASM_T0, VM_MASM_F0);
	vm_jit_bl_store(bl, VM_MASM_T0, a);
}

/* Writes the demotion of an f64 to an f32, or the promotion of an f32 to an f64; a NaN's answer is the cold path's. */
static void
raw_resize(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op,
	int demote)
{
	struct vm_masm *m;

	/* The value in F0, converted to the other width. */
	m = &bl->masm;
	if (demote) {
		vm_masm_fload64(m, VM_MASM_F0, VM_MASM_REGS, (int32_t)((op[1] & 0xFFFFU) * 8U));
		vm_masm_fdemote(m, VM_MASM_F0, VM_MASM_F0);
		raw_result(bl, pc, op[0] >> 16, 0);
		return;
	}
	raw_load_double(bl, op[1] & 0xFFFFU, 0);
	raw_result(bl, pc, op[0] >> 16, 1);
}

/* Reads the f32 or the f64 of a register into F0 as an f64, which holds every f32. */
static void
raw_load_double(
	struct vm_jit_bl *bl,
	uint32_t index,
	int wide)
{
	/* An f32 is read as one and widened. */
	raw_load_float(bl, VM_MASM_F0, index, wide);
	if (!wide)
		vm_masm_fpromote(&bl->masm, VM_MASM_F0, VM_MASM_F0);
}

/*
 * Writes ceil, floor, trunc or nearest of an f32 or an f64 (wide), worked on
 * the f64 of its magnitude as the head of this file says.
 */
static void
raw_round(
	struct vm_jit_bl *bl,
	uint32_t pc,
	const uint32_t *op,
	enum raw_rounding kind,
	int wide)
{
	struct vm_masm *m;
	vm_masm_label slow;
	vm_masm_label done;

	/* The value in F0, its bits, for the sign, in T0. */
	m = &bl->masm;
	slow = vm_jit_bl_slow(bl, pc);
	raw_load_double(bl, op[1] & 0xFFFFU, wide);
	vm_masm_fmov_to(m, VM_MASM_T0, VM_MASM_F0);

	/* The magnitude in F0. */
	vm_masm_shli(m, VM_MASM_T1, VM_MASM_T0, 1U);
	vm_masm_shri(m, VM_MASM_T1, VM_MASM_T1, 1U);
	vm_masm_fmov_from(m, VM_MASM_F0, VM_MASM_T1);

	/* A number without a fraction, an infinity and a NaN go to the cold path. */
	vm_masm_mov_imm(m, VM_MASM_T2, RAW_NO_FRACTION);
	vm_masm_fmov_from(m, VM_MASM_F1, VM_MASM_T2);
	vm_masm_fbranch(m, VM_MASM_FUNORD, VM_MASM_F0, VM_MASM_F1, slow);
	vm_masm_fbranch(m, VM_MASM_FGE, VM_MASM_F0, VM_MASM_F1, slow);

	/* The rounded magnitude in F1. */
	if (kind == RAW_NEAREST) {
		/* Adding 2^52 leaves no bit for a fraction, so the addition rounds as wanted. */
		vm_masm_fadd(m, VM_MASM_F1, VM_MASM_F0, VM_MASM_F1);
		vm_masm_fmov_from(m, VM_MASM_F2, VM_MASM_T2);
		vm_masm_fsub(m, VM_MASM_F1, VM_MASM_F1, VM_MASM_F2);
	} else {
		/* The magnitude cut off. */
		vm_masm_fcvt_to_i64(m, VM_MASM_T1, VM_MASM_F0);
		vm_masm_fcvt_from_i64(m, VM_MASM_F1, VM_MASM_T1);

		/* floor of a negative number and ceil of a positive one with a fraction go one away from zero. */
		if (kind != RAW_TRUNC) {
			done = vm_masm_label_new(m);
			if (kind == RAW_FLOOR)
				vm_masm_branch_imm(m, VM_MASM_GES, VM_MASM_T0, 0, done);
			else
				vm_masm_branch_imm(m, VM_MASM_LTS, VM_MASM_T0, 0, done);
			vm_masm_fbranch(m, VM_MASM_FEQ, VM_MASM_F1, VM_MASM_F0, done);
			vm_masm_mov_imm(m, VM_MASM_T1, RAW_ONE);
			vm_masm_fmov_from(m, VM_MASM_F2, VM_MASM_T1);
			vm_masm_fadd(m, VM_MASM_F1, VM_MASM_F1, VM_MASM_F2);
			vm_masm_bind(m, done);
		}
	}

	/* The result's bits in T1, an f32's in the low half, and the sign bit alone in T0. */
	if (wide) {
		vm_masm_fmov_to(m, VM_MASM_T1, VM_MASM_F1);
		vm_masm_shri(m, VM_MASM_T0, VM_MASM_T0, 63U);
		vm_masm_shli(m, VM_MASM_T0, VM_MASM_T0, 63U);
	} else {
		vm_masm_fdemote(m, VM_MASM_F1, VM_MASM_F1);
		vm_masm_fmov32_to(m, VM_MASM_T1, VM_MASM_F1);
		vm_masm_shri(m, VM_MASM_T0, VM_MASM_T0, 63U);
		vm_masm_shli(m, VM_MASM_T0, VM_MASM_T0, 31U);
	}

	/* The input's sign, a zero's too, is the result's. */
	vm_masm_or(m, VM_MASM_T0, VM_MASM_T0, VM_MASM_T1);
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
