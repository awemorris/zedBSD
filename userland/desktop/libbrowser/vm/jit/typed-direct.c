/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The typed operations as machine code (typed.h says what such a function is
 * given and may do).  Each gives for every input the answer of the C function
 * of the same operation (typed.c), which the tests compare.  An operation with
 * none here is done by its function.
 *
 * On a machine with no macro assembler there is none.
 */

#include "vm/jit/typed.h"
#include "vm/jit/baseline.h"
#include "vm/jit/jit.h"
#include "vm/value.h"

#include <stddef.h>
#include <stdint.h>

#if VM_MASM_ARCH != VM_MASM_ARCH_NONE

/* CHECK_BOOL takes FALSE away from a value and BOX_BOOL adds it to a truth of 0 or 1. */
_Static_assert(VM_VALUE_TRUE == VM_VALUE_FALSE + 1U, "TRUE follows FALSE");

static void typed_direct_check_int32(struct vm_jit_bl *bl, enum vm_masm_reg to, enum vm_masm_reg left, enum vm_masm_reg right, vm_masm_label out);
static void typed_direct_check_bool(struct vm_jit_bl *bl, enum vm_masm_reg to, enum vm_masm_reg left, enum vm_masm_reg right, vm_masm_label out);
static void typed_direct_add_int32(struct vm_jit_bl *bl, enum vm_masm_reg to, enum vm_masm_reg left, enum vm_masm_reg right, vm_masm_label out);
static void typed_direct_sub_int32(struct vm_jit_bl *bl, enum vm_masm_reg to, enum vm_masm_reg left, enum vm_masm_reg right, vm_masm_label out);
static void typed_direct_neg_int32(struct vm_jit_bl *bl, enum vm_masm_reg to, enum vm_masm_reg left, enum vm_masm_reg right, vm_masm_label out);
static void typed_direct_and_int32(struct vm_jit_bl *bl, enum vm_masm_reg to, enum vm_masm_reg left, enum vm_masm_reg right, vm_masm_label out);
static void typed_direct_or_int32(struct vm_jit_bl *bl, enum vm_masm_reg to, enum vm_masm_reg left, enum vm_masm_reg right, vm_masm_label out);
static void typed_direct_xor_int32(struct vm_jit_bl *bl, enum vm_masm_reg to, enum vm_masm_reg left, enum vm_masm_reg right, vm_masm_label out);
static void typed_direct_shl_int32(struct vm_jit_bl *bl, enum vm_masm_reg to, enum vm_masm_reg left, enum vm_masm_reg right, vm_masm_label out);
static void typed_direct_sar_int32(struct vm_jit_bl *bl, enum vm_masm_reg to, enum vm_masm_reg left, enum vm_masm_reg right, vm_masm_label out);
static void typed_direct_shr_int32(struct vm_jit_bl *bl, enum vm_masm_reg to, enum vm_masm_reg left, enum vm_masm_reg right, vm_masm_label out);
static void typed_direct_not_int32(struct vm_jit_bl *bl, enum vm_masm_reg to, enum vm_masm_reg left, enum vm_masm_reg right, vm_masm_label out);
static void typed_direct_lt_int32(struct vm_jit_bl *bl, enum vm_masm_reg to, enum vm_masm_reg left, enum vm_masm_reg right, vm_masm_label out);
static void typed_direct_le_int32(struct vm_jit_bl *bl, enum vm_masm_reg to, enum vm_masm_reg left, enum vm_masm_reg right, vm_masm_label out);
static void typed_direct_eq_int32(struct vm_jit_bl *bl, enum vm_masm_reg to, enum vm_masm_reg left, enum vm_masm_reg right, vm_masm_label out);
static void typed_direct_compare(struct vm_jit_bl *bl, enum vm_masm_cond cond, enum vm_masm_reg to, enum vm_masm_reg left, enum vm_masm_reg right);
static void typed_direct_not_bool(struct vm_jit_bl *bl, enum vm_masm_reg to, enum vm_masm_reg left, enum vm_masm_reg right, vm_masm_label out);
static void typed_direct_truth_int32(struct vm_jit_bl *bl, enum vm_masm_reg to, enum vm_masm_reg left, enum vm_masm_reg right, vm_masm_label out);
static void typed_direct_box_int32(struct vm_jit_bl *bl, enum vm_masm_reg to, enum vm_masm_reg left, enum vm_masm_reg right, vm_masm_label out);
static void typed_direct_box_bool(struct vm_jit_bl *bl, enum vm_masm_reg to, enum vm_masm_reg left, enum vm_masm_reg right, vm_masm_label out);

#endif

/* Reports the machine code of an operation, or NULL when it has none. */
vm_jit_typed_direct
vm_jit_typed_direct_of(
	uint32_t op)
{
#if VM_MASM_ARCH != VM_MASM_ARCH_NONE
	/* The operations written as machine code; every other is done by its function. */
	switch (op) {
	case VM_JIT_IR_CHECK_INT32:
		return typed_direct_check_int32;
	case VM_JIT_IR_CHECK_BOOL:
		return typed_direct_check_bool;
	case VM_JIT_IR_ADD_INT32:
		return typed_direct_add_int32;
	case VM_JIT_IR_SUB_INT32:
		return typed_direct_sub_int32;
	case VM_JIT_IR_NEG_INT32:
		return typed_direct_neg_int32;
	case VM_JIT_IR_AND_INT32:
		return typed_direct_and_int32;
	case VM_JIT_IR_OR_INT32:
		return typed_direct_or_int32;
	case VM_JIT_IR_XOR_INT32:
		return typed_direct_xor_int32;
	case VM_JIT_IR_SHL_INT32:
		return typed_direct_shl_int32;
	case VM_JIT_IR_SAR_INT32:
		return typed_direct_sar_int32;
	case VM_JIT_IR_SHR_INT32:
		return typed_direct_shr_int32;
	case VM_JIT_IR_NOT_INT32:
		return typed_direct_not_int32;
	case VM_JIT_IR_LT_INT32:
		return typed_direct_lt_int32;
	case VM_JIT_IR_LE_INT32:
		return typed_direct_le_int32;
	case VM_JIT_IR_EQ_INT32:
		return typed_direct_eq_int32;
	case VM_JIT_IR_NOT_BOOL:
		return typed_direct_not_bool;
	case VM_JIT_IR_TRUTH_INT32:
		return typed_direct_truth_int32;
	case VM_JIT_IR_BOX_INT32:
		return typed_direct_box_int32;
	case VM_JIT_IR_BOX_BOOL:
		return typed_direct_box_bool;
	default:
		break;
	}
#else
	UNUSED_PARAMETER(op);
#endif

	/* None. */
	return NULL;
}

/* Tells whether a version writes an operation as machine code rather than a call of its function. */
int
vm_jit_typed_is_direct(
	const struct vm_jit_config *config,
	uint32_t op)
{
	vm_jit_typed_direct direct;

	/* Only a typed operation has machine code. */
	if (op < VM_JIT_IR_CHECK_INT32 || op >= VM_JIT_IR_OP_COUNT)
		return 0;

	/* The tests may keep one on its function. */
	if (((config->opt_c >> (op - VM_JIT_IR_CHECK_INT32)) & 1U) != 0U)
		return 0;

	/* It has machine code. */
	direct = vm_jit_typed_direct_of(op);
	if (direct == NULL)
		return 0;

	/* Written as machine code. */
	return 1;
}

#if VM_MASM_ARCH != VM_MASM_ARCH_NONE

/* A value of the int32 tag, the highest of all, is its number in the low 32 bits. */
static void
typed_direct_check_int32(
	struct vm_jit_bl *bl,
	enum vm_masm_reg to,
	enum vm_masm_reg left,
	enum vm_masm_reg right,
	vm_masm_label out)
{
	struct vm_masm *m;

	/* The test the baseline templates make of an int32. */
	UNUSED_PARAMETER(right);
	m = &bl->masm;
	vm_masm_branch(m, VM_MASM_LTU, left, VM_MASM_TAG, out);
	vm_masm_mov(m, to, left);
}

/* FALSE and TRUE, one after the other, become 0 and 1. */
static void
typed_direct_check_bool(
	struct vm_jit_bl *bl,
	enum vm_masm_reg to,
	enum vm_masm_reg left,
	enum vm_masm_reg right,
	vm_masm_label out)
{
	struct vm_masm *m;

	/* Any other value is above 1 once FALSE is taken away. */
	UNUSED_PARAMETER(right);
	m = &bl->masm;
	vm_masm_addi(m, to, left, -(int32_t)VM_VALUE_FALSE);
	vm_masm_branch_imm(m, VM_MASM_GTU, to, 1, out);
}

/* The sum of two int32s, when it is one. */
static void
typed_direct_add_int32(
	struct vm_jit_bl *bl,
	enum vm_masm_reg to,
	enum vm_masm_reg left,
	enum vm_masm_reg right,
	vm_masm_label out)
{
	/* Only an overflow leaves: a sum of int32s is no -0 and no NaN. */
	vm_masm_add32_ovf(&bl->masm, to, left, right, out);
}

/* The difference of two int32s, when it is one. */
static void
typed_direct_sub_int32(
	struct vm_jit_bl *bl,
	enum vm_masm_reg to,
	enum vm_masm_reg left,
	enum vm_masm_reg right,
	vm_masm_label out)
{
	/* Only an overflow leaves. */
	vm_masm_sub32_ovf(&bl->masm, to, left, right, out);
}

/* The negation of an int32, when it is one. */
static void
typed_direct_neg_int32(
	struct vm_jit_bl *bl,
	enum vm_masm_reg to,
	enum vm_masm_reg left,
	enum vm_masm_reg right,
	vm_masm_label out)
{
	struct vm_masm *m;

	/* The negation of zero is -0, which no int32 holds; that of the smallest number overflows the difference from 0. */
	UNUSED_PARAMETER(right);
	m = &bl->masm;
	vm_masm_branch32_imm(m, VM_MASM_EQ, left, 0, out);
	vm_masm_mov_imm32(m, to, 0);
	vm_masm_sub32_ovf(m, to, to, left, out);
}

/* The bitwise and of two int32s. */
static void
typed_direct_and_int32(
	struct vm_jit_bl *bl,
	enum vm_masm_reg to,
	enum vm_masm_reg left,
	enum vm_masm_reg right,
	vm_masm_label out)
{
	/* It never leaves. */
	UNUSED_PARAMETER(out);
	vm_masm_and32(&bl->masm, to, left, right);
}

/* The bitwise or of two int32s. */
static void
typed_direct_or_int32(
	struct vm_jit_bl *bl,
	enum vm_masm_reg to,
	enum vm_masm_reg left,
	enum vm_masm_reg right,
	vm_masm_label out)
{
	/* It never leaves. */
	UNUSED_PARAMETER(out);
	vm_masm_or32(&bl->masm, to, left, right);
}

/* The bitwise exclusive or of two int32s. */
static void
typed_direct_xor_int32(
	struct vm_jit_bl *bl,
	enum vm_masm_reg to,
	enum vm_masm_reg left,
	enum vm_masm_reg right,
	vm_masm_label out)
{
	/* It never leaves. */
	UNUSED_PARAMETER(out);
	vm_masm_xor32(&bl->masm, to, left, right);
}

/* An int32 shifted left by the right one's low five bits, which the machine's shift takes. */
static void
typed_direct_shl_int32(
	struct vm_jit_bl *bl,
	enum vm_masm_reg to,
	enum vm_masm_reg left,
	enum vm_masm_reg right,
	vm_masm_label out)
{
	/* It never leaves. */
	UNUSED_PARAMETER(out);
	vm_masm_shl32(&bl->masm, to, left, right);
}

/* An int32 shifted right, its sign kept. */
static void
typed_direct_sar_int32(
	struct vm_jit_bl *bl,
	enum vm_masm_reg to,
	enum vm_masm_reg left,
	enum vm_masm_reg right,
	vm_masm_label out)
{
	/* It never leaves. */
	UNUSED_PARAMETER(out);
	vm_masm_sar32(&bl->masm, to, left, right);
}

/* An int32 shifted right as a uint32, when the answer is an int32. */
static void
typed_direct_shr_int32(
	struct vm_jit_bl *bl,
	enum vm_masm_reg to,
	enum vm_masm_reg left,
	enum vm_masm_reg right,
	vm_masm_label out)
{
	struct vm_masm *m;

	/* A uint32 above the greatest int32 has its top bit set: the answer is not taken. */
	m = &bl->masm;
	vm_masm_shr32(m, to, left, right);
	vm_masm_branch32_imm(m, VM_MASM_LTS, to, 0, out);
}

/* The bitwise not of an int32. */
static void
typed_direct_not_int32(
	struct vm_jit_bl *bl,
	enum vm_masm_reg to,
	enum vm_masm_reg left,
	enum vm_masm_reg right,
	vm_masm_label out)
{
	/* It never leaves. */
	UNUSED_PARAMETER(right);
	UNUSED_PARAMETER(out);
	vm_masm_not32(&bl->masm, to, left);
}

/* left < right of two int32s. */
static void
typed_direct_lt_int32(
	struct vm_jit_bl *bl,
	enum vm_masm_reg to,
	enum vm_masm_reg left,
	enum vm_masm_reg right,
	vm_masm_label out)
{
	/* It never leaves. */
	UNUSED_PARAMETER(out);
	typed_direct_compare(bl, VM_MASM_LTS, to, left, right);
}

/* left <= right of two int32s. */
static void
typed_direct_le_int32(
	struct vm_jit_bl *bl,
	enum vm_masm_reg to,
	enum vm_masm_reg left,
	enum vm_masm_reg right,
	vm_masm_label out)
{
	/* It never leaves. */
	UNUSED_PARAMETER(out);
	typed_direct_compare(bl, VM_MASM_LES, to, left, right);
}

/* left === right of two int32s. */
static void
typed_direct_eq_int32(
	struct vm_jit_bl *bl,
	enum vm_masm_reg to,
	enum vm_masm_reg left,
	enum vm_masm_reg right,
	vm_masm_label out)
{
	/* It never leaves. */
	UNUSED_PARAMETER(out);
	typed_direct_compare(bl, VM_MASM_EQ, to, left, right);
}

/* Writes 1 into to when the low 32 bits of left and right meet cond, else 0. */
static void
typed_direct_compare(
	struct vm_jit_bl *bl,
	enum vm_masm_cond cond,
	enum vm_masm_reg to,
	enum vm_masm_reg left,
	enum vm_masm_reg right)
{
	struct vm_masm *m;
	vm_masm_label done;

	/* 1, kept by the jump over the 0 when the condition holds. */
	m = &bl->masm;
	done = vm_masm_label_new(m);
	vm_masm_mov_imm32(m, to, 1);
	vm_masm_branch32(m, cond, left, right, done);
	vm_masm_mov_imm32(m, to, 0);
	vm_masm_bind(m, done);
}

/* The other truth. */
static void
typed_direct_not_bool(
	struct vm_jit_bl *bl,
	enum vm_masm_reg to,
	enum vm_masm_reg left,
	enum vm_masm_reg right,
	vm_masm_label out)
{
	/* 0 and 1 change places; no reader looks at the high bits of a BOOL. */
	UNUSED_PARAMETER(right);
	UNUSED_PARAMETER(out);
	vm_masm_xori(&bl->masm, to, left, 1);
}

/* The truth of an int32: false for zero. */
static void
typed_direct_truth_int32(
	struct vm_jit_bl *bl,
	enum vm_masm_reg to,
	enum vm_masm_reg left,
	enum vm_masm_reg right,
	vm_masm_label out)
{
	struct vm_masm *m;
	vm_masm_label done;

	/* 1, kept by the jump over the 0 for a number that is not zero. */
	UNUSED_PARAMETER(right);
	UNUSED_PARAMETER(out);
	m = &bl->masm;
	done = vm_masm_label_new(m);
	vm_masm_mov_imm32(m, to, 1);
	vm_masm_branch32_imm(m, VM_MASM_NE, left, 0, done);
	vm_masm_mov_imm32(m, to, 0);
	vm_masm_bind(m, done);
}

/* An int32 as a value. */
static void
typed_direct_box_int32(
	struct vm_jit_bl *bl,
	enum vm_masm_reg to,
	enum vm_masm_reg left,
	enum vm_masm_reg right,
	vm_masm_label out)
{
	/* The tag above the number. */
	UNUSED_PARAMETER(right);
	UNUSED_PARAMETER(out);
	vm_jit_bl_box_int32(bl, to, left);
}

/* A truth as FALSE or TRUE. */
static void
typed_direct_box_bool(
	struct vm_jit_bl *bl,
	enum vm_masm_reg to,
	enum vm_masm_reg left,
	enum vm_masm_reg right,
	vm_masm_label out)
{
	struct vm_masm *m;

	/* The truth alone, then FALSE added: TRUE is the next one. */
	UNUSED_PARAMETER(right);
	UNUSED_PARAMETER(out);
	m = &bl->masm;
	vm_masm_zext32(m, to, left);
	vm_masm_addi(m, to, to, (int32_t)VM_VALUE_FALSE);
}

#endif
