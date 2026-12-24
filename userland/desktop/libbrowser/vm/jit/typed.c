/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The table of the typed operations (typed.h) and their C functions.
 *
 * A function gives the answer the interpreter gives: where it can, it makes
 * the interpreter's value and takes it only when it is of the kind the
 * operation gives.  The arithmetic is the interpreter's own (vm/arith.h) or
 * that of the functions its general paths call.
 */

#include "vm/jit/typed.h"
#include "vm/arith.h"

#include <math.h>
#include <string.h>

/* The bits of the bitwise operators' shift count. */
#define TYPED_SHIFT_MASK	31U

static int VM_JIT_ABI typed_check_int32(uint64_t left, uint64_t right, uint64_t *result);
static int VM_JIT_ABI typed_check_number(uint64_t left, uint64_t right, uint64_t *result);
static int VM_JIT_ABI typed_check_bool(uint64_t left, uint64_t right, uint64_t *result);
static int VM_JIT_ABI typed_int32_to_double(uint64_t left, uint64_t right, uint64_t *result);
static int VM_JIT_ABI typed_double_to_int32(uint64_t left, uint64_t right, uint64_t *result);
static int VM_JIT_ABI typed_wrap_int32(uint64_t left, uint64_t right, uint64_t *result);
static int VM_JIT_ABI typed_add_int32(uint64_t left, uint64_t right, uint64_t *result);
static int VM_JIT_ABI typed_sub_int32(uint64_t left, uint64_t right, uint64_t *result);
static int VM_JIT_ABI typed_mul_int32(uint64_t left, uint64_t right, uint64_t *result);
static int VM_JIT_ABI typed_mod_int32(uint64_t left, uint64_t right, uint64_t *result);
static int VM_JIT_ABI typed_neg_int32(uint64_t left, uint64_t right, uint64_t *result);
static int VM_JIT_ABI typed_add_double(uint64_t left, uint64_t right, uint64_t *result);
static int VM_JIT_ABI typed_sub_double(uint64_t left, uint64_t right, uint64_t *result);
static int VM_JIT_ABI typed_mul_double(uint64_t left, uint64_t right, uint64_t *result);
static int VM_JIT_ABI typed_div_double(uint64_t left, uint64_t right, uint64_t *result);
static int VM_JIT_ABI typed_mod_double(uint64_t left, uint64_t right, uint64_t *result);
static int VM_JIT_ABI typed_neg_double(uint64_t left, uint64_t right, uint64_t *result);
static int VM_JIT_ABI typed_and_int32(uint64_t left, uint64_t right, uint64_t *result);
static int VM_JIT_ABI typed_or_int32(uint64_t left, uint64_t right, uint64_t *result);
static int VM_JIT_ABI typed_xor_int32(uint64_t left, uint64_t right, uint64_t *result);
static int VM_JIT_ABI typed_shl_int32(uint64_t left, uint64_t right, uint64_t *result);
static int VM_JIT_ABI typed_sar_int32(uint64_t left, uint64_t right, uint64_t *result);
static int VM_JIT_ABI typed_shr_int32(uint64_t left, uint64_t right, uint64_t *result);
static int VM_JIT_ABI typed_not_int32(uint64_t left, uint64_t right, uint64_t *result);
static int VM_JIT_ABI typed_lt_int32(uint64_t left, uint64_t right, uint64_t *result);
static int VM_JIT_ABI typed_le_int32(uint64_t left, uint64_t right, uint64_t *result);
static int VM_JIT_ABI typed_eq_int32(uint64_t left, uint64_t right, uint64_t *result);
static int VM_JIT_ABI typed_lt_double(uint64_t left, uint64_t right, uint64_t *result);
static int VM_JIT_ABI typed_le_double(uint64_t left, uint64_t right, uint64_t *result);
static int VM_JIT_ABI typed_eq_double(uint64_t left, uint64_t right, uint64_t *result);
static int VM_JIT_ABI typed_not_bool(uint64_t left, uint64_t right, uint64_t *result);
static int VM_JIT_ABI typed_truth_int32(uint64_t left, uint64_t right, uint64_t *result);
static int VM_JIT_ABI typed_truth_double(uint64_t left, uint64_t right, uint64_t *result);
static int VM_JIT_ABI typed_box_int32(uint64_t left, uint64_t right, uint64_t *result);
static int VM_JIT_ABI typed_box_bool(uint64_t left, uint64_t right, uint64_t *result);
static int VM_JIT_ABI typed_box_double(uint64_t left, uint64_t right, uint64_t *result);

/*
 * The typed operations, in the order of enum vm_jit_ir_op from
 * VM_JIT_IR_CHECK_INT32: the name, the number of operands and what each is,
 * the result, whether it may leave and what its exit teaches, the C function,
 * and the machine code (none yet: every operation is done by its function).
 * It is constant for the whole life of the process.
 */
static const struct vm_jit_typed typed_ops[] = {
	{ "check_int32", 1, { VM_JIT_REPR_BOXED, VM_JIT_REPR_NONE }, VM_JIT_REPR_INT32, 1, VM_JIT_TYPED_NOTE_NONE, typed_check_int32, NULL },
	{ "check_number", 1, { VM_JIT_REPR_BOXED, VM_JIT_REPR_NONE }, VM_JIT_REPR_DOUBLE, 1, VM_JIT_TYPED_NOTE_NONE, typed_check_number, NULL },
	{ "check_bool", 1, { VM_JIT_REPR_BOXED, VM_JIT_REPR_NONE }, VM_JIT_REPR_BOOL, 1, VM_JIT_TYPED_NOTE_NONE, typed_check_bool, NULL },
	{ "int32_to_double", 1, { VM_JIT_REPR_INT32, VM_JIT_REPR_NONE }, VM_JIT_REPR_DOUBLE, 0, VM_JIT_TYPED_NOTE_NONE, typed_int32_to_double, NULL },
	{ "double_to_int32", 1, { VM_JIT_REPR_DOUBLE, VM_JIT_REPR_NONE }, VM_JIT_REPR_INT32, 1, VM_JIT_TYPED_NOTE_RESULT_DOUBLE, typed_double_to_int32, NULL },
	{ "wrap_int32", 1, { VM_JIT_REPR_DOUBLE, VM_JIT_REPR_NONE }, VM_JIT_REPR_INT32, 0, VM_JIT_TYPED_NOTE_NONE, typed_wrap_int32, NULL },
	{ "add_int32", 2, { VM_JIT_REPR_INT32, VM_JIT_REPR_INT32 }, VM_JIT_REPR_INT32, 1, VM_JIT_TYPED_NOTE_RESULT_DOUBLE, typed_add_int32, NULL },
	{ "sub_int32", 2, { VM_JIT_REPR_INT32, VM_JIT_REPR_INT32 }, VM_JIT_REPR_INT32, 1, VM_JIT_TYPED_NOTE_RESULT_DOUBLE, typed_sub_int32, NULL },
	{ "mul_int32", 2, { VM_JIT_REPR_INT32, VM_JIT_REPR_INT32 }, VM_JIT_REPR_INT32, 1, VM_JIT_TYPED_NOTE_RESULT_DOUBLE, typed_mul_int32, NULL },
	{ "mod_int32", 2, { VM_JIT_REPR_INT32, VM_JIT_REPR_INT32 }, VM_JIT_REPR_INT32, 1, VM_JIT_TYPED_NOTE_RESULT_DOUBLE, typed_mod_int32, NULL },
	{ "neg_int32", 1, { VM_JIT_REPR_INT32, VM_JIT_REPR_NONE }, VM_JIT_REPR_INT32, 1, VM_JIT_TYPED_NOTE_RESULT_DOUBLE, typed_neg_int32, NULL },
	{ "add_double", 2, { VM_JIT_REPR_DOUBLE, VM_JIT_REPR_DOUBLE }, VM_JIT_REPR_DOUBLE, 0, VM_JIT_TYPED_NOTE_NONE, typed_add_double, NULL },
	{ "sub_double", 2, { VM_JIT_REPR_DOUBLE, VM_JIT_REPR_DOUBLE }, VM_JIT_REPR_DOUBLE, 0, VM_JIT_TYPED_NOTE_NONE, typed_sub_double, NULL },
	{ "mul_double", 2, { VM_JIT_REPR_DOUBLE, VM_JIT_REPR_DOUBLE }, VM_JIT_REPR_DOUBLE, 0, VM_JIT_TYPED_NOTE_NONE, typed_mul_double, NULL },
	{ "div_double", 2, { VM_JIT_REPR_DOUBLE, VM_JIT_REPR_DOUBLE }, VM_JIT_REPR_DOUBLE, 0, VM_JIT_TYPED_NOTE_NONE, typed_div_double, NULL },
	{ "mod_double", 2, { VM_JIT_REPR_DOUBLE, VM_JIT_REPR_DOUBLE }, VM_JIT_REPR_DOUBLE, 0, VM_JIT_TYPED_NOTE_NONE, typed_mod_double, NULL },
	{ "neg_double", 1, { VM_JIT_REPR_DOUBLE, VM_JIT_REPR_NONE }, VM_JIT_REPR_DOUBLE, 0, VM_JIT_TYPED_NOTE_NONE, typed_neg_double, NULL },
	{ "and_int32", 2, { VM_JIT_REPR_INT32, VM_JIT_REPR_INT32 }, VM_JIT_REPR_INT32, 0, VM_JIT_TYPED_NOTE_NONE, typed_and_int32, NULL },
	{ "or_int32", 2, { VM_JIT_REPR_INT32, VM_JIT_REPR_INT32 }, VM_JIT_REPR_INT32, 0, VM_JIT_TYPED_NOTE_NONE, typed_or_int32, NULL },
	{ "xor_int32", 2, { VM_JIT_REPR_INT32, VM_JIT_REPR_INT32 }, VM_JIT_REPR_INT32, 0, VM_JIT_TYPED_NOTE_NONE, typed_xor_int32, NULL },
	{ "shl_int32", 2, { VM_JIT_REPR_INT32, VM_JIT_REPR_INT32 }, VM_JIT_REPR_INT32, 0, VM_JIT_TYPED_NOTE_NONE, typed_shl_int32, NULL },
	{ "sar_int32", 2, { VM_JIT_REPR_INT32, VM_JIT_REPR_INT32 }, VM_JIT_REPR_INT32, 0, VM_JIT_TYPED_NOTE_NONE, typed_sar_int32, NULL },
	{ "shr_int32", 2, { VM_JIT_REPR_INT32, VM_JIT_REPR_INT32 }, VM_JIT_REPR_INT32, 1, VM_JIT_TYPED_NOTE_RESULT_DOUBLE, typed_shr_int32, NULL },
	{ "not_int32", 1, { VM_JIT_REPR_INT32, VM_JIT_REPR_NONE }, VM_JIT_REPR_INT32, 0, VM_JIT_TYPED_NOTE_NONE, typed_not_int32, NULL },
	{ "lt_int32", 2, { VM_JIT_REPR_INT32, VM_JIT_REPR_INT32 }, VM_JIT_REPR_BOOL, 0, VM_JIT_TYPED_NOTE_NONE, typed_lt_int32, NULL },
	{ "le_int32", 2, { VM_JIT_REPR_INT32, VM_JIT_REPR_INT32 }, VM_JIT_REPR_BOOL, 0, VM_JIT_TYPED_NOTE_NONE, typed_le_int32, NULL },
	{ "eq_int32", 2, { VM_JIT_REPR_INT32, VM_JIT_REPR_INT32 }, VM_JIT_REPR_BOOL, 0, VM_JIT_TYPED_NOTE_NONE, typed_eq_int32, NULL },
	{ "lt_double", 2, { VM_JIT_REPR_DOUBLE, VM_JIT_REPR_DOUBLE }, VM_JIT_REPR_BOOL, 0, VM_JIT_TYPED_NOTE_NONE, typed_lt_double, NULL },
	{ "le_double", 2, { VM_JIT_REPR_DOUBLE, VM_JIT_REPR_DOUBLE }, VM_JIT_REPR_BOOL, 0, VM_JIT_TYPED_NOTE_NONE, typed_le_double, NULL },
	{ "eq_double", 2, { VM_JIT_REPR_DOUBLE, VM_JIT_REPR_DOUBLE }, VM_JIT_REPR_BOOL, 0, VM_JIT_TYPED_NOTE_NONE, typed_eq_double, NULL },
	{ "not_bool", 1, { VM_JIT_REPR_BOOL, VM_JIT_REPR_NONE }, VM_JIT_REPR_BOOL, 0, VM_JIT_TYPED_NOTE_NONE, typed_not_bool, NULL },
	{ "truth_int32", 1, { VM_JIT_REPR_INT32, VM_JIT_REPR_NONE }, VM_JIT_REPR_BOOL, 0, VM_JIT_TYPED_NOTE_NONE, typed_truth_int32, NULL },
	{ "truth_double", 1, { VM_JIT_REPR_DOUBLE, VM_JIT_REPR_NONE }, VM_JIT_REPR_BOOL, 0, VM_JIT_TYPED_NOTE_NONE, typed_truth_double, NULL },
	{ "box_int32", 1, { VM_JIT_REPR_INT32, VM_JIT_REPR_NONE }, VM_JIT_REPR_BOXED, 0, VM_JIT_TYPED_NOTE_NONE, typed_box_int32, NULL },
	{ "box_bool", 1, { VM_JIT_REPR_BOOL, VM_JIT_REPR_NONE }, VM_JIT_REPR_BOXED, 0, VM_JIT_TYPED_NOTE_NONE, typed_box_bool, NULL },
	{ "box_double", 1, { VM_JIT_REPR_DOUBLE, VM_JIT_REPR_NONE }, VM_JIT_REPR_BOXED, 0, VM_JIT_TYPED_NOTE_NONE, typed_box_double, NULL }
};

/* An operation added to the nodes' enum has to be added to the table. */
_Static_assert(sizeof(typed_ops) / sizeof(typed_ops[0]) == VM_JIT_IR_OP_COUNT - VM_JIT_IR_CHECK_INT32,
	       "a row of the typed operations' table for each of them");

static int typed_int32_result(vm_value value, uint64_t *result);
static int32_t typed_int32_of(uint64_t bits);
static double typed_double_of(uint64_t bits);
static uint64_t typed_bits_of(double number);
static vm_value typed_int32_value(uint64_t bits);
static vm_value typed_double_value(uint64_t bits);
static int typed_bitwise(uint32_t opcode, uint64_t left, uint64_t right, uint64_t *result);
static int typed_relation(uint32_t opcode, vm_value left, vm_value right, uint64_t *result);

/*
 * Reports the typed operation a node's op is, or NULL for an op that is none:
 * an instruction's node, a value's, or a number outside the enum.
 */
const struct vm_jit_typed *
vm_jit_typed_op(
	uint32_t op)
{
	/* The typed operations stand together after every other node. */
	if (op < VM_JIT_IR_CHECK_INT32 || op >= VM_JIT_IR_OP_COUNT)
		return NULL;

	/* Succeeded: its row. */
	return &typed_ops[op - VM_JIT_IR_CHECK_INT32];
}

/* A value as an int32, when it is one. */
static int VM_JIT_ABI
typed_check_int32(
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	int taken;

	UNUSED_PARAMETER(right);

	/* The value's number, when it is an int32. */
	taken = typed_int32_result((vm_value)left, result);
	return taken;
}

/* A number's value as a double, an int32 one too. */
static int VM_JIT_ABI
typed_check_number(
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	int number;

	UNUSED_PARAMETER(right);

	/* Only a number. */
	number = vm_value_is_number((vm_value)left);
	if (!number)
		return VM_JIT_TYPED_LEAVES;

	/* Succeeded: its double. */
	*result = typed_bits_of(vm_value_as_number((vm_value)left));
	return VM_JIT_TYPED_DONE;
}

/* A boolean's value as 0 or 1. */
static int VM_JIT_ABI
typed_check_bool(
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	int boolean;

	UNUSED_PARAMETER(right);

	/* Only true or false. */
	boolean = vm_value_is_boolean((vm_value)left);
	if (!boolean)
		return VM_JIT_TYPED_LEAVES;

	/* Which of the two it is. */
	*result = 0;
	if ((vm_value)left == VM_VALUE_TRUE)
		*result = 1;

	/* Succeeded: the truth. */
	return VM_JIT_TYPED_DONE;
}

/* The double of an int32, which holds it exactly. */
static int VM_JIT_ABI
typed_int32_to_double(
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	UNUSED_PARAMETER(right);

	/* Succeeded: the number as a double. */
	*result = typed_bits_of((double)typed_int32_of(left));
	return VM_JIT_TYPED_DONE;
}

/* The int32 a double is, when it is exactly one (not -0, no fraction, in range). */
static int VM_JIT_ABI
typed_double_to_int32(
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	vm_value number;
	int taken;

	UNUSED_PARAMETER(right);

	/* The number's value, which is an int32 when the number is one. */
	number = vm_value_number(typed_double_of(left));
	taken = typed_int32_result(number, result);
	return taken;
}

/* ECMAScript's ToInt32 of a double: its whole part modulo 2^32, NaN and the infinities zero. */
static int VM_JIT_ABI
typed_wrap_int32(
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	vm_value number;
	int32_t whole;
	int status;

	UNUSED_PARAMETER(right);

	/* The number as the interpreter holds it. */
	number = typed_double_value(left);

	/* The interpreter's conversion, which reads no realm for a number. */
	whole = 0;
	status = vm_to_int32(NULL, number, &whole);
	if (status != 0)
		return VM_JIT_TYPED_LEAVES;

	/* Succeeded: the number in int32's range. */
	*result = (uint32_t)whole;
	return VM_JIT_TYPED_DONE;
}

/* The sum of two int32s, when it is one. */
static int VM_JIT_ABI
typed_add_int32(
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	vm_value sum;
	int taken;

	/* The sum as the interpreter gives it; one that is no int32 is not taken. */
	sum = vm_arith_whole((int64_t)typed_int32_of(left) + (int64_t)typed_int32_of(right));
	taken = typed_int32_result(sum, result);
	return taken;
}

/* The difference of two int32s, when it is one. */
static int VM_JIT_ABI
typed_sub_int32(
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	vm_value difference;
	int taken;

	/* The difference as the interpreter gives it; one that is no int32 is not taken. */
	difference = vm_arith_whole((int64_t)typed_int32_of(left) - (int64_t)typed_int32_of(right));
	taken = typed_int32_result(difference, result);
	return taken;
}

/* The product of two int32s, when it is one: not out of range and not -0 (a zero by a negative number). */
static int VM_JIT_ABI
typed_mul_int32(
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	vm_value product;
	int taken;

	/* The interpreter multiplies as doubles. */
	product = vm_value_number((double)typed_int32_of(left) * (double)typed_int32_of(right));
	taken = typed_int32_result(product, result);
	return taken;
}

/* The remainder of two int32s, when it is one: not NaN (a zero divisor) and not -0. */
static int VM_JIT_ABI
typed_mod_int32(
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	vm_value remainder;
	int taken;

	/* The general path's fmod, which also covers the smallest number by -1, undefined for C's %. */
	remainder = vm_value_number(fmod((double)typed_int32_of(left), (double)typed_int32_of(right)));
	taken = typed_int32_result(remainder, result);
	return taken;
}

/* The negation of an int32, when it is one: not of zero (-0) and not of the smallest number. */
static int VM_JIT_ABI
typed_neg_int32(
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	vm_value negated;
	int taken;

	UNUSED_PARAMETER(right);

	/* The interpreter negates as a double. */
	negated = vm_value_number(-(double)typed_int32_of(left));
	taken = typed_int32_result(negated, result);
	return taken;
}

/* The sum of two doubles. */
static int VM_JIT_ABI
typed_add_double(
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	/* Succeeded: the sum, which stays a double until it is boxed. */
	*result = typed_bits_of(typed_double_of(left) + typed_double_of(right));
	return VM_JIT_TYPED_DONE;
}

/* The difference of two doubles. */
static int VM_JIT_ABI
typed_sub_double(
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	/* Succeeded: the difference. */
	*result = typed_bits_of(typed_double_of(left) - typed_double_of(right));
	return VM_JIT_TYPED_DONE;
}

/* The product of two doubles. */
static int VM_JIT_ABI
typed_mul_double(
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	/* Succeeded: the product. */
	*result = typed_bits_of(typed_double_of(left) * typed_double_of(right));
	return VM_JIT_TYPED_DONE;
}

/* The quotient of two doubles. */
static int VM_JIT_ABI
typed_div_double(
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	/* Succeeded: the quotient (a division by zero gives an infinity or NaN). */
	*result = typed_bits_of(typed_double_of(left) / typed_double_of(right));
	return VM_JIT_TYPED_DONE;
}

/* The remainder of two doubles. */
static int VM_JIT_ABI
typed_mod_double(
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	/* Succeeded: the general path's remainder. */
	*result = typed_bits_of(fmod(typed_double_of(left), typed_double_of(right)));
	return VM_JIT_TYPED_DONE;
}

/* The negation of a double. */
static int VM_JIT_ABI
typed_neg_double(
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	UNUSED_PARAMETER(right);

	/* Succeeded: the number with its sign turned. */
	*result = typed_bits_of(-typed_double_of(left));
	return VM_JIT_TYPED_DONE;
}

/* The bitwise and of two int32s. */
static int VM_JIT_ABI
typed_and_int32(
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	int taken;

	/* The interpreter's operator. */
	taken = typed_bitwise(VM_OP_BIT_AND, left, right, result);
	return taken;
}

/* The bitwise or of two int32s. */
static int VM_JIT_ABI
typed_or_int32(
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	int taken;

	/* The interpreter's operator. */
	taken = typed_bitwise(VM_OP_BIT_OR, left, right, result);
	return taken;
}

/* The bitwise exclusive or of two int32s. */
static int VM_JIT_ABI
typed_xor_int32(
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	int taken;

	/* The interpreter's operator. */
	taken = typed_bitwise(VM_OP_BIT_XOR, left, right, result);
	return taken;
}

/* An int32 shifted left by the right one's low five bits. */
static int VM_JIT_ABI
typed_shl_int32(
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	int taken;

	/* The interpreter's operator. */
	taken = typed_bitwise(VM_OP_SHL, left, right, result);
	return taken;
}

/* An int32 shifted right, its sign kept. */
static int VM_JIT_ABI
typed_sar_int32(
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	int taken;

	/* The interpreter's operator. */
	taken = typed_bitwise(VM_OP_SAR, left, right, result);
	return taken;
}

/* An int32 shifted right as a uint32, when the answer is an int32. */
static int VM_JIT_ABI
typed_shr_int32(
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	int taken;

	/* The interpreter's operator, whose answer may be beyond int32. */
	taken = typed_bitwise(VM_OP_SHR, left, right, result);
	return taken;
}

/* The bitwise not of an int32. */
static int VM_JIT_ABI
typed_not_int32(
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	UNUSED_PARAMETER(right);

	/* Succeeded: every bit turned. */
	*result = (uint32_t)~typed_int32_of(left);
	return VM_JIT_TYPED_DONE;
}

/* Whether one int32 is less than another. */
static int VM_JIT_ABI
typed_lt_int32(
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	vm_value left_value;
	vm_value right_value;
	int taken;

	/* The operands as the interpreter holds them. */
	left_value = typed_int32_value(left);
	right_value = typed_int32_value(right);

	/* The interpreter's relation. */
	taken = typed_relation(VM_OP_LESS, left_value, right_value, result);
	return taken;
}

/* Whether one int32 is less than or equal to another. */
static int VM_JIT_ABI
typed_le_int32(
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	vm_value left_value;
	vm_value right_value;
	int taken;

	/* The operands as the interpreter holds them. */
	left_value = typed_int32_value(left);
	right_value = typed_int32_value(right);

	/* The interpreter's relation. */
	taken = typed_relation(VM_OP_LESS_EQ, left_value, right_value, result);
	return taken;
}

/* Whether two int32s are the same. */
static int VM_JIT_ABI
typed_eq_int32(
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	int32_t left_number;
	int32_t right_number;

	/* Each one's number. */
	left_number = typed_int32_of(left);
	right_number = typed_int32_of(right);

	/* The same number or not. */
	*result = 0;
	if (left_number == right_number)
		*result = 1;

	/* Succeeded: the truth. */
	return VM_JIT_TYPED_DONE;
}

/* Whether one double is less than another; a NaN makes it false. */
static int VM_JIT_ABI
typed_lt_double(
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	vm_value left_value;
	vm_value right_value;
	int taken;

	/* The operands as the interpreter holds them. */
	left_value = typed_double_value(left);
	right_value = typed_double_value(right);

	/* The interpreter's relation. */
	taken = typed_relation(VM_OP_LESS, left_value, right_value, result);
	return taken;
}

/* Whether one double is less than or equal to another; a NaN makes it false. */
static int VM_JIT_ABI
typed_le_double(
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	vm_value left_value;
	vm_value right_value;
	int taken;

	/* The operands as the interpreter holds them. */
	left_value = typed_double_value(left);
	right_value = typed_double_value(right);

	/* The interpreter's relation. */
	taken = typed_relation(VM_OP_LESS_EQ, left_value, right_value, result);
	return taken;
}

/* Whether two doubles are strictly equal: a NaN equals nothing, and +0 equals -0. */
static int VM_JIT_ABI
typed_eq_double(
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	vm_value left_value;
	vm_value right_value;
	int equal;

	/* The operands as the interpreter holds them. */
	left_value = typed_double_value(left);
	right_value = typed_double_value(right);

	/* The interpreter's comparison. */
	equal = vm_strict_equals(left_value, right_value);

	/* Succeeded: the truth. */
	*result = (uint32_t)equal;
	return VM_JIT_TYPED_DONE;
}

/* The other truth. */
static int VM_JIT_ABI
typed_not_bool(
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	int32_t truth;

	UNUSED_PARAMETER(right);

	/* False gives true, true gives false. */
	truth = typed_int32_of(left);
	*result = 0;
	if (truth == 0)
		*result = 1;

	/* Succeeded: the truth. */
	return VM_JIT_TYPED_DONE;
}

/* The truth of an int32: false for zero. */
static int VM_JIT_ABI
typed_truth_int32(
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	vm_value value;
	int truth;

	UNUSED_PARAMETER(right);

	/* The operand as the interpreter holds it. */
	value = typed_int32_value(left);

	/* The interpreter's truth of the value. */
	truth = vm_to_boolean(value);

	/* Succeeded: the truth. */
	*result = (uint32_t)truth;
	return VM_JIT_TYPED_DONE;
}

/* The truth of a double: false for +0, -0 and NaN. */
static int VM_JIT_ABI
typed_truth_double(
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	vm_value value;
	int truth;

	UNUSED_PARAMETER(right);

	/* The operand as the interpreter holds it. */
	value = typed_double_value(left);

	/* The interpreter's truth of the value. */
	truth = vm_to_boolean(value);

	/* Succeeded: the truth. */
	*result = (uint32_t)truth;
	return VM_JIT_TYPED_DONE;
}

/* The value of an int32. */
static int VM_JIT_ABI
typed_box_int32(
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	UNUSED_PARAMETER(right);

	/* Succeeded: the boxed number. */
	*result = vm_value_int32(typed_int32_of(left));
	return VM_JIT_TYPED_DONE;
}

/* The value of a truth. */
static int VM_JIT_ABI
typed_box_bool(
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	UNUSED_PARAMETER(right);

	/* Succeeded: true or false. */
	*result = vm_value_boolean(typed_int32_of(left));
	return VM_JIT_TYPED_DONE;
}

/* The value of a double, as the interpreter gives a number: an int32 when it is one, else a double with one NaN. */
static int VM_JIT_ABI
typed_box_double(
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	UNUSED_PARAMETER(right);

	/* Succeeded: the number's value. */
	*result = vm_value_number(typed_double_of(left));
	return VM_JIT_TYPED_DONE;
}

/* Gives a value's int32 as the result, when the value is one. */
static int
typed_int32_result(
	vm_value value,
	uint64_t *result)
{
	int whole;

	/* A value of another kind is not taken, and nothing is written. */
	whole = vm_value_is_int32(value);
	if (!whole)
		return VM_JIT_TYPED_LEAVES;

	/* Succeeded: its 32 bits. */
	*result = (uint32_t)vm_value_as_int32(value);
	return VM_JIT_TYPED_DONE;
}

/* Reads an int32 operand's low 32 bits, whatever the high ones hold. */
static int32_t
typed_int32_of(
	uint64_t bits)
{
	/* The low half. */
	return (int32_t)(uint32_t)bits;
}

/* Reads a double operand's bits. */
static double
typed_double_of(
	uint64_t bits)
{
	double number;

	/* The same 64 bits as a double. */
	memcpy(&number, &bits, sizeof(number));
	return number;
}

/* Gives a double's bits as a result. */
static uint64_t
typed_bits_of(
	double number)
{
	uint64_t bits;

	/* The same 64 bits as an integer. */
	memcpy(&bits, &number, sizeof(bits));
	return bits;
}

/* Gives an int32 operand as the value the interpreter holds. */
static vm_value
typed_int32_value(
	uint64_t bits)
{
	int32_t number;

	/* The number, then its value. */
	number = typed_int32_of(bits);
	return vm_value_int32(number);
}

/* Gives a double operand as a value (a double's, not an int32's: the relations read both the same). */
static vm_value
typed_double_value(
	uint64_t bits)
{
	double number;

	/* The number, then its value. */
	number = typed_double_of(bits);
	return vm_value_double(number);
}

/* Applies the interpreter's bitwise operator to two int32 operands, taking an answer that is an int32. */
static int
typed_bitwise(
	uint32_t opcode,
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	int32_t right_number;
	vm_value value;
	int taken;

	/* A shift's count is the right's low five bits. */
	right_number = typed_int32_of(right);
	value = vm_arith_bitwise(opcode, typed_int32_of(left), right_number, (uint32_t)right_number & TYPED_SHIFT_MASK);

	/* The answer as an int32. */
	taken = typed_int32_result(value, result);
	return taken;
}

/* Applies the interpreter's relation to two number values: the truth, which no operand refuses. */
static int
typed_relation(
	uint32_t opcode,
	vm_value left,
	vm_value right,
	uint64_t *result)
{
	int truth;

	/* The relation on the two numbers. */
	truth = vm_arith_relation(opcode, left, right);

	/* Succeeded: the truth. */
	*result = (uint32_t)truth;
	return VM_JIT_TYPED_DONE;
}
