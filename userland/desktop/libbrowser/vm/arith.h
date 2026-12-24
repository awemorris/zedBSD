/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The arithmetic of the numbers' instructions that needs no realm, written
 * once for the interpreter (interpreter.c) and for the optimizing
 * compiler's typed operations (jit/typed.c): what one of them gives for some
 * numbers is what the other gives.
 */

#ifndef KEILAND_BROWSER_VM_ARITH_H
#define KEILAND_BROWSER_VM_ARITH_H

#include "vm/bytecode.h"
#include "vm/vm.h"

#include <stdint.h>

/* Tells whether two values are both int32s. */
static __inline int
vm_arith_int32s(
	vm_value left,
	vm_value right)
{
	int left_int32;
	int right_int32;

	/* Each one's tag. */
	left_int32 = vm_value_is_int32(left);
	right_int32 = vm_value_is_int32(right);
	if (left_int32 && right_int32)
		return 1;

	/* At least one is not. */
	return 0;
}

/* Makes the value of a whole number within 2^33: an int32 when it is one, else a double. */
static __inline vm_value
vm_arith_whole(
	int64_t number)
{
	/* Out of int32's range: a double, which holds it exactly. */
	if (number < (int64_t)INT32_MIN || number > (int64_t)INT32_MAX)
		return vm_value_double((double)number);

	/* An int32. */
	return vm_value_int32((int32_t)number);
}

/* Applies a bitwise operator to two int32s; count is the right's low five bits. */
static __inline vm_value
vm_arith_bitwise(
	uint32_t opcode,
	int32_t left,
	int32_t right,
	uint32_t count)
{
	uint32_t unsigned_value;

	/* The operator. */
	switch (opcode) {
	case VM_OP_BIT_AND:
		return vm_value_int32(left & right);
	case VM_OP_BIT_OR:
		return vm_value_int32(left | right);
	case VM_OP_BIT_XOR:
		return vm_value_int32(left ^ right);
	case VM_OP_SHL:
		return vm_value_int32((int32_t)((uint32_t)left << count));
	case VM_OP_SAR:
		/* A negative number shifts its complement, so no negative is shifted right. */
		if (left < 0)
			return vm_value_int32(~(int32_t)((uint32_t)~left >> count));
		return vm_value_int32((int32_t)((uint32_t)left >> count));
	default:
		break;
	}

	/* >>> works on the uint32, which may be beyond int32. */
	unsigned_value = (uint32_t)left >> count;
	if (unsigned_value > (uint32_t)INT32_MAX)
		return vm_value_double((double)unsigned_value);
	return vm_value_int32((int32_t)unsigned_value);
}

/* Applies a relation (<, <=, >, >=) to two numbers; a NaN makes it false. */
static __inline int
vm_arith_relation(
	uint32_t opcode,
	vm_value left,
	vm_value right)
{
	double left_number;
	double right_number;
	int numbers;

	/* Two int32s compare as they are; other numbers as their doubles. */
	numbers = vm_arith_int32s(left, right);
	if (numbers) {
		left_number = (double)vm_value_as_int32(left);
		right_number = (double)vm_value_as_int32(right);
	} else {
		left_number = vm_value_as_number(left);
		right_number = vm_value_as_number(right);
	}

	/* The relation asked for. */
	switch (opcode) {
	case VM_OP_LESS:
		if (left_number < right_number)
			return 1;
		return 0;
	case VM_OP_LESS_EQ:
		if (left_number <= right_number)
			return 1;
		return 0;
	case VM_OP_GREATER:
		if (left_number > right_number)
			return 1;
		return 0;
	default:
		break;
	}

	/* >=. */
	if (left_number >= right_number)
		return 1;
	return 0;
}

#endif
