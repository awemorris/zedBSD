/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The compiler runtime's remaining 64-bit integer functions.
 *
 * The 64-bit division, multiplication and shifts are in a member of their
 * own.  Here a 64-bit value is handled as two 32-bit halves wherever a
 * 64-bit operation could turn into a call back into the runtime on a target
 * with 32-bit registers.
 *
 * This file is a member of libzedbsd-builtins.a, which the system's C
 * compiler and the zedBSD compiler both build and link.
 */

#include <stdint.h>

#include "rt.h"

/* The sign bit of a 64-bit value. */
#define SIGN_BIT_64 UINT64_C(0x8000000000000000)

/* The low 32 bits of a 64-bit value. */
#define LOW_WORD_MASK UINT64_C(0xFFFFFFFF)

/* The functions of this file as the compiler calls them. */
int64_t __mulodi4(int64_t left, int64_t right, int *overflow);
int64_t __negdi2(int64_t value);
int __cmpdi2(int64_t left, int64_t right);	/* 0 less, 1 equal, 2 greater */
int __ucmpdi2(uint64_t left, uint64_t right);	/* 0 less, 1 equal, 2 greater */
int __clzdi2(uint64_t value);
int __ctzdi2(uint64_t value);
int __ffsdi2(uint64_t value);
int __paritydi2(uint64_t value);
int __popcountdi2(uint64_t value);
int64_t __bswapdi2(int64_t value);

/* The 32-bit functions this file builds on, defined in the 32-bit member. */
int __clzsi2(uint32_t value);
int __ctzsi2(uint32_t value);
int __popcountsi2(uint32_t value);
int32_t __bswapsi2(int32_t value);

/* Forward declarations. */
static uint64_t magnitude(int64_t value);

/*
 * Multiplies two signed 64-bit values and reports through the pointer whether the product overflowed.
 *
 * The return value is the product truncated to 64 bits in two's complement.
 */
int64_t
__mulodi4(
	int64_t left,
	int64_t right,
	int *overflow)
{
	uint64_t left_magnitude;
	uint64_t right_magnitude;
	uint64_t product_low;
	uint64_t product_high;
	uint64_t limit;
	int negative;
	int overflowed;
	int64_t result;

	/* Multiplies the magnitudes in full, so the exact product is known. */
	left_magnitude = magnitude(left);
	right_magnitude = magnitude(right);
	product_low = rt_u64_mul_wide(left_magnitude, right_magnitude, &product_high);

	/* The product is negative when exactly one factor is. */
	negative = 0;
	if (left < 0)
		negative = 1;
	if (right < 0)
		negative = 1 - negative;

	/* The product overflows when it does not fit in 64 bits, or does not fit below the sign bit. */
	overflowed = 0;
	limit = SIGN_BIT_64 - 1U;
	if (negative != 0)
		limit = SIGN_BIT_64;
	if (product_high != 0)
		overflowed = 1;
	if (product_low > limit)
		overflowed = 1;

	/* Truncates the product to 64 bits and gives it its sign. */
	if (negative != 0)
		product_low = (uint64_t)0 - product_low;
	result = (int64_t)product_low;

	/* Hands the overflow flag back when the caller wants it. */
	if (overflow != NULL)
		*overflow = overflowed;

	/* Reports the truncated product. */
	return result;
}

/*
 * Negates a 64-bit value in two's complement.
 */
int64_t
__negdi2(
	int64_t value)
{
	uint64_t bits;

	/* Negates in unsigned arithmetic so the most negative value wraps instead of overflowing. */
	bits = (uint64_t)value;
	bits = (uint64_t)0 - bits;

	/* Reports the negated value. */
	return (int64_t)bits;
}

/*
 * Compares two signed 64-bit values: 0 when the first is less, 1 when equal, 2 when greater.
 */
int
__cmpdi2(
	int64_t left,
	int64_t right)
{
	/* The first is below the second. */
	if (left < right)
		return 0;

	/* The first is above the second. */
	if (left > right)
		return 2;

	/* The two are equal. */
	return 1;
}

/*
 * Compares two unsigned 64-bit values: 0 when the first is less, 1 when equal, 2 when greater.
 */
int
__ucmpdi2(
	uint64_t left,
	uint64_t right)
{
	/* The first is below the second. */
	if (left < right)
		return 0;

	/* The first is above the second. */
	if (left > right)
		return 2;

	/* The two are equal. */
	return 1;
}

/*
 * Counts the zero bits above the highest set bit; the count for zero is 64.
 */
int
__clzdi2(
	uint64_t value)
{
	uint32_t high;
	uint32_t low;
	int count;

	/* Splits the value into halves. */
	high = (uint32_t)(value >> 32);
	low = (uint32_t)(value & LOW_WORD_MASK);

	/* Counts in the high half when it has a set bit, otherwise the whole high half is zeros. */
	if (high != 0) {
		count = __clzsi2(high);
	} else {
		count = 32 + __clzsi2(low);
	}

	/* Reports the number of leading zero bits. */
	return count;
}

/*
 * Counts the zero bits below the lowest set bit; the count for zero is 64.
 */
int
__ctzdi2(
	uint64_t value)
{
	uint32_t high;
	uint32_t low;
	int count;

	/* Splits the value into halves. */
	high = (uint32_t)(value >> 32);
	low = (uint32_t)(value & LOW_WORD_MASK);

	/* Counts in the low half when it has a set bit, otherwise the whole low half is zeros. */
	if (low != 0) {
		count = __ctzsi2(low);
	} else {
		count = 32 + __ctzsi2(high);
	}

	/* Reports the number of trailing zero bits. */
	return count;
}

/*
 * Reports the position of the lowest set bit counting from 1, or 0 when no bit is set.
 */
int
__ffsdi2(
	uint64_t value)
{
	int count;

	/* Gives zero its own answer. */
	if (value == 0)
		return 0;

	/* Counts from 1 instead of 0. */
	count = __ctzdi2(value);
	count += 1;

	/* Reports the one-based position. */
	return count;
}

/*
 * Reports 1 when an odd number of bits are set and 0 otherwise.
 */
int
__paritydi2(
	uint64_t value)
{
	int count;
	int parity;

	/* The parity is the lowest bit of the count of set bits. */
	count = __popcountdi2(value);
	parity = count & 1;

	/* Reports the parity. */
	return parity;
}

/*
 * Counts the set bits.
 */
int
__popcountdi2(
	uint64_t value)
{
	uint32_t high;
	uint32_t low;
	int count;

	/* Counts the halves separately and adds them. */
	high = (uint32_t)(value >> 32);
	low = (uint32_t)(value & LOW_WORD_MASK);
	count = __popcountsi2(high);
	count += __popcountsi2(low);

	/* Reports the number of set bits. */
	return count;
}

/*
 * Reverses the order of the eight bytes.
 */
int64_t
__bswapdi2(
	int64_t value)
{
	uint64_t bits;
	uint32_t high;
	uint32_t low;
	uint32_t new_high;
	uint32_t new_low;
	uint64_t swapped;

	/* Reverses the bytes of each half and swaps the halves. */
	bits = (uint64_t)value;
	high = (uint32_t)(bits >> 32);
	low = (uint32_t)(bits & LOW_WORD_MASK);
	new_high = (uint32_t)__bswapsi2((int32_t)low);
	new_low = (uint32_t)__bswapsi2((int32_t)high);

	/* Joins the halves. */
	swapped = new_high;
	swapped <<= 32;
	swapped |= new_low;

	/* Reports the reversed bytes. */
	return (int64_t)swapped;
}

/*
 * Reports the absolute value of a signed number as an unsigned number.
 */
static uint64_t
magnitude(
	int64_t value)
{
	uint64_t bits;

	/* Negates a negative value in unsigned arithmetic, which holds the most negative value too. */
	bits = (uint64_t)value;
	if (value < 0)
		bits = (uint64_t)0 - bits;

	/* Reports the magnitude. */
	return bits;
}
