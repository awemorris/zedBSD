/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The compiler runtime's 128-bit integer functions.
 *
 * Only targets with 64-bit registers have these.  Each entry point takes the
 * compiler's 128-bit type when the compiler has one, splits it into two
 * 64-bit halves, and does the arithmetic on the halves, so the code never
 * asks the compiler for a 128-bit operation.
 *
 * Dividing by zero gives an unsigned quotient with every bit set, a signed
 * quotient of -1, and the dividend as the remainder.  The most negative
 * value divided by -1 gives the most negative value and a zero remainder.  A
 * shift count of 128 or more gives zero, or the sign for an arithmetic right
 * shift.  A negative count is out of range as well.
 *
 * This file is a member of libzedbsd-builtins.a, which the system's C
 * compiler and the zedBSD compiler both build and link.
 */

#include <stdint.h>

#include "rt.h"

#if RT_BUILD_128

/* The sign bit of the high half. */
#define SIGN_BIT_64 UINT64_C(0x8000000000000000)

/* The functions of this file as the compiler calls them. */
rt_ti __divti3(rt_ti numerator, rt_ti denominator);
rt_tu __udivti3(rt_tu numerator, rt_tu denominator);
rt_ti __modti3(rt_ti numerator, rt_ti denominator);
rt_tu __umodti3(rt_tu numerator, rt_tu denominator);
rt_ti __divmodti4(rt_ti numerator, rt_ti denominator, rt_ti *remainder);
rt_tu __udivmodti4(rt_tu numerator, rt_tu denominator, rt_tu *remainder);
rt_ti __multi3(rt_ti left, rt_ti right);
rt_ti __muloti4(rt_ti left, rt_ti right, int *overflow);
rt_ti __ashlti3(rt_ti value, int count);
rt_ti __ashrti3(rt_ti value, int count);
rt_tu __lshrti3(rt_tu value, int count);
rt_ti __negti2(rt_ti value);
int __cmpti2(rt_ti left, rt_ti right);	/* 0 less, 1 equal, 2 greater */
int __ucmpti2(rt_tu left, rt_tu right);	/* 0 less, 1 equal, 2 greater */
int __clzti2(rt_tu value);
int __ctzti2(rt_tu value);
int __ffsti2(rt_tu value);
int __parityti2(rt_tu value);
int __popcountti2(rt_tu value);

/* The 64-bit functions this file builds on, defined in the 64-bit member. */
int __clzdi2(uint64_t value);
int __ctzdi2(uint64_t value);
int __popcountdi2(uint64_t value);

/* Forward declarations. */
static struct rt_u128 split_signed(rt_ti value);
static rt_ti join_signed(struct rt_u128 value);
static int is_negative(struct rt_u128 value);
static struct rt_u128 magnitude(struct rt_u128 value);
static struct rt_u128 divide_signed(struct rt_u128 numerator, struct rt_u128 denominator, struct rt_u128 *remainder);

/*
 * Divides a signed 128-bit value by another, rounding toward zero.
 */
rt_ti
__divti3(
	rt_ti numerator,
	rt_ti denominator)
{
	struct rt_u128 quotient;
	struct rt_u128 remainder;
	rt_ti result;

	/* Divides with the shared signed routine. */
	quotient = divide_signed(split_signed(numerator), split_signed(denominator), &remainder);
	result = join_signed(quotient);

	/* Reports the quotient. */
	return result;
}

/*
 * Divides an unsigned 128-bit value by another.
 */
rt_tu
__udivti3(
	rt_tu numerator,
	rt_tu denominator)
{
	struct rt_u128 quotient;
	rt_tu result;

	/* Divides with the shared helper. */
	quotient = rt_u128_divmod(rt_u128_from_tu(numerator), rt_u128_from_tu(denominator), NULL);
	result = rt_tu_from_u128(quotient);

	/* Reports the quotient. */
	return result;
}

/*
 * Reports the remainder of a signed 128-bit division, which has the sign of the dividend.
 */
rt_ti
__modti3(
	rt_ti numerator,
	rt_ti denominator)
{
	struct rt_u128 quotient;
	struct rt_u128 remainder;
	rt_ti result;

	/* Divides with the shared signed routine. */
	quotient = divide_signed(split_signed(numerator), split_signed(denominator), &remainder);

	/* The quotient is not wanted here. */
	(void)quotient;
	result = join_signed(remainder);

	/* Reports the remainder. */
	return result;
}

/*
 * Reports the remainder of an unsigned 128-bit division.
 */
rt_tu
__umodti3(
	rt_tu numerator,
	rt_tu denominator)
{
	struct rt_u128 quotient;
	struct rt_u128 remainder;
	rt_tu result;

	/* Divides with the shared helper. */
	quotient = rt_u128_divmod(rt_u128_from_tu(numerator), rt_u128_from_tu(denominator), &remainder);

	/* The quotient is not wanted here. */
	(void)quotient;
	result = rt_tu_from_u128(remainder);

	/* Reports the remainder. */
	return result;
}

/*
 * Divides a signed 128-bit value by another and stores the remainder through the pointer.
 */
rt_ti
__divmodti4(
	rt_ti numerator,
	rt_ti denominator,
	rt_ti *remainder)
{
	struct rt_u128 quotient;
	struct rt_u128 rest;
	rt_ti result;

	/* Divides with the shared signed routine. */
	quotient = divide_signed(split_signed(numerator), split_signed(denominator), &rest);
	result = join_signed(quotient);

	/* Hands the remainder back when the caller wants it. */
	if (remainder != NULL)
		*remainder = join_signed(rest);

	/* Reports the quotient. */
	return result;
}

/*
 * Divides an unsigned 128-bit value by another and stores the remainder through the pointer.
 */
rt_tu
__udivmodti4(
	rt_tu numerator,
	rt_tu denominator,
	rt_tu *remainder)
{
	struct rt_u128 quotient;
	struct rt_u128 rest;
	rt_tu result;

	/* Divides with the shared helper. */
	quotient = rt_u128_divmod(rt_u128_from_tu(numerator), rt_u128_from_tu(denominator), &rest);
	result = rt_tu_from_u128(quotient);

	/* Hands the remainder back when the caller wants it. */
	if (remainder != NULL)
		*remainder = rt_tu_from_u128(rest);

	/* Reports the quotient. */
	return result;
}

/*
 * Multiplies two 128-bit values and keeps the low 128 bits of the product.
 */
rt_ti
__multi3(
	rt_ti left,
	rt_ti right)
{
	struct rt_u128 product;
	rt_ti result;

	/* The low bits of a two's complement product do not depend on the signs. */
	product = rt_u128_mul(split_signed(left), split_signed(right));
	result = join_signed(product);

	/* Reports the truncated product. */
	return result;
}

/*
 * Multiplies two signed 128-bit values and reports through the pointer whether the product overflowed.
 *
 * The return value is the product truncated to 128 bits in two's complement.
 */
rt_ti
__muloti4(
	rt_ti left,
	rt_ti right,
	int *overflow)
{
	struct rt_u128 left_magnitude;
	struct rt_u128 right_magnitude;
	struct rt_u128 product;
	uint64_t cross_low;
	uint64_t cross_high;
	uint64_t sum;
	int negative;
	int overflowed;
	int left_negative;
	int right_negative;
	rt_ti result;

	/* Takes the magnitudes of both factors and the signs they came with. */
	left_negative = is_negative(split_signed(left));
	right_negative = is_negative(split_signed(right));
	left_magnitude = magnitude(split_signed(left));
	right_magnitude = magnitude(split_signed(right));

	/* Multiplies the low halves in full; that product is the bottom of the result. */
	overflowed = 0;
	product.low = left_magnitude.low * right_magnitude.low;
	product.high = rt_u64_mul_high(left_magnitude.low, right_magnitude.low);

	/* Both high halves set means the product reaches past 128 bits. */
	if (left_magnitude.high != 0) {
		if (right_magnitude.high != 0)
			overflowed = 1;
	}

	/* Adds the left high half times the right low half, whose upper part would go past 128 bits. */
	cross_low = left_magnitude.high * right_magnitude.low;
	cross_high = rt_u64_mul_high(left_magnitude.high, right_magnitude.low);
	if (cross_high != 0)
		overflowed = 1;
	sum = product.high + cross_low;
	if (sum < product.high)
		overflowed = 1;
	product.high = sum;

	/* Adds the left low half times the right high half the same way. */
	cross_low = left_magnitude.low * right_magnitude.high;
	cross_high = rt_u64_mul_high(left_magnitude.low, right_magnitude.high);
	if (cross_high != 0)
		overflowed = 1;
	sum = product.high + cross_low;
	if (sum < product.high)
		overflowed = 1;
	product.high = sum;

	/* The product is negative when exactly one factor is. */
	negative = left_negative;
	if (right_negative != 0)
		negative = 1 - negative;

	/* The magnitude must stay below the sign bit, or reach it exactly for the most negative result. */
	if ((product.high & SIGN_BIT_64) != 0) {
		if (negative == 0)
			overflowed = 1;
		if (product.high != SIGN_BIT_64)
			overflowed = 1;
		if (product.low != 0)
			overflowed = 1;
	}

	/* Truncates the product to 128 bits and gives it its sign. */
	if (negative != 0)
		product = rt_u128_neg(product);
	result = join_signed(product);

	/* Hands the overflow flag back when the caller wants it. */
	if (overflow != NULL)
		*overflow = overflowed;

	/* Reports the truncated product. */
	return result;
}

/*
 * Shifts a 128-bit value left; a count of 128 or more gives zero.
 */
rt_ti
__ashlti3(
	rt_ti value,
	int count)
{
	struct rt_u128 shifted;
	unsigned int amount;
	rt_ti result;

	/* A negative count becomes a huge unsigned one, which is out of range like any count of 128 or more. */
	amount = (unsigned int)count;
	if (amount >= 128U) {
		shifted.low = 0;
		shifted.high = 0;
	} else {
		shifted = rt_u128_shl(split_signed(value), amount);
	}
	result = join_signed(shifted);

	/* Reports the shifted value. */
	return result;
}

/*
 * Shifts a 128-bit value right, filling with the sign bit; a count of 128 or more gives the sign.
 */
rt_ti
__ashrti3(
	rt_ti value,
	int count)
{
	struct rt_u128 bits;
	struct rt_u128 shifted;
	unsigned int amount;
	rt_ti result;

	/* A negative count becomes a huge unsigned one, which is out of range like any count of 128 or more; the shift then leaves only the sign. */
	bits = split_signed(value);
	amount = (unsigned int)count;
	if (amount >= 128U)
		amount = 127U;
	shifted = rt_u128_ashr(bits, amount);
	result = join_signed(shifted);

	/* Reports the shifted value. */
	return result;
}

/*
 * Shifts a 128-bit value right, filling with zeros; a count of 128 or more gives zero.
 */
rt_tu
__lshrti3(
	rt_tu value,
	int count)
{
	struct rt_u128 shifted;
	unsigned int amount;
	rt_tu result;

	/* A negative count becomes a huge unsigned one, which is out of range like any count of 128 or more. */
	amount = (unsigned int)count;
	if (amount >= 128U) {
		shifted.low = 0;
		shifted.high = 0;
	} else {
		shifted = rt_u128_lshr(rt_u128_from_tu(value), amount);
	}
	result = rt_tu_from_u128(shifted);

	/* Reports the shifted value. */
	return result;
}

/*
 * Negates a 128-bit value in two's complement.
 */
rt_ti
__negti2(
	rt_ti value)
{
	struct rt_u128 negated;
	rt_ti result;

	/* Negates the halves; the most negative value wraps to itself. */
	negated = rt_u128_neg(split_signed(value));
	result = join_signed(negated);

	/* Reports the negated value. */
	return result;
}

/*
 * Compares two signed 128-bit values: 0 when the first is less, 1 when equal, 2 when greater.
 */
int
__cmpti2(
	rt_ti left,
	rt_ti right)
{
	int order;

	/* Compares the signed order of the two values. */
	order = rt_s128_cmp(split_signed(left), split_signed(right));

	/* The first is below the second. */
	if (order < 0)
		return 0;

	/* The first is above the second. */
	if (order > 0)
		return 2;

	/* The two are equal. */
	return 1;
}

/*
 * Compares two unsigned 128-bit values: 0 when the first is less, 1 when equal, 2 when greater.
 */
int
__ucmpti2(
	rt_tu left,
	rt_tu right)
{
	int order;

	/* Compares the unsigned order of the two values. */
	order = rt_u128_cmp(rt_u128_from_tu(left), rt_u128_from_tu(right));

	/* The first is below the second. */
	if (order < 0)
		return 0;

	/* The first is above the second. */
	if (order > 0)
		return 2;

	/* The two are equal. */
	return 1;
}

/*
 * Counts the zero bits above the highest set bit; the count for zero is 128.
 */
int
__clzti2(
	rt_tu value)
{
	struct rt_u128 bits;
	int count;

	/* Counts in the high half when it has a set bit, otherwise the whole high half is zeros. */
	bits = rt_u128_from_tu(value);
	if (bits.high != 0) {
		count = __clzdi2(bits.high);
	} else {
		count = 64 + __clzdi2(bits.low);
	}

	/* Reports the number of leading zero bits. */
	return count;
}

/*
 * Counts the zero bits below the lowest set bit; the count for zero is 128.
 */
int
__ctzti2(
	rt_tu value)
{
	struct rt_u128 bits;
	int count;

	/* Counts in the low half when it has a set bit, otherwise the whole low half is zeros. */
	bits = rt_u128_from_tu(value);
	if (bits.low != 0) {
		count = __ctzdi2(bits.low);
	} else {
		count = 64 + __ctzdi2(bits.high);
	}

	/* Reports the number of trailing zero bits. */
	return count;
}

/*
 * Reports the position of the lowest set bit counting from 1, or 0 when no bit is set.
 */
int
__ffsti2(
	rt_tu value)
{
	struct rt_u128 bits;
	int count;

	/* Gives zero its own answer. */
	bits = rt_u128_from_tu(value);
	if ((bits.low | bits.high) == 0)
		return 0;

	/* Counts from 1 instead of 0. */
	count = __ctzti2(value);
	count += 1;

	/* Reports the one-based position. */
	return count;
}

/*
 * Reports 1 when an odd number of bits are set and 0 otherwise.
 */
int
__parityti2(
	rt_tu value)
{
	int count;
	int parity;

	/* The parity is the lowest bit of the count of set bits. */
	count = __popcountti2(value);
	parity = count & 1;

	/* Reports the parity. */
	return parity;
}

/*
 * Counts the set bits.
 */
int
__popcountti2(
	rt_tu value)
{
	struct rt_u128 bits;
	int count;

	/* Counts the halves separately and adds them. */
	bits = rt_u128_from_tu(value);
	count = __popcountdi2(bits.high);
	count += __popcountdi2(bits.low);

	/* Reports the number of set bits. */
	return count;
}

/*
 * Splits a signed 128-bit value into halves, keeping its bit pattern.
 */
static struct rt_u128
split_signed(
	rt_ti value)
{
	struct rt_u128 halves;

#if RT_HAS_INT128
	/* Reinterprets the bit pattern as unsigned and splits it. */
	halves = rt_u128_from_tu((rt_tu)value);
#else
	/* The two-half type carries the bit pattern already. */
	halves = value;
#endif

	/* Reports the halves. */
	return halves;
}

/*
 * Joins halves into a signed 128-bit value, keeping their bit pattern.
 */
static rt_ti
join_signed(
	struct rt_u128 value)
{
	rt_ti joined;

#if RT_HAS_INT128
	/* Joins the halves as unsigned and reinterprets the bit pattern. */
	joined = (rt_ti)rt_tu_from_u128(value);
#else
	/* The two-half type carries the bit pattern already. */
	joined = value;
#endif

	/* Reports the joined value. */
	return joined;
}

/*
 * Reports 1 when the sign bit of a 128-bit value is set and 0 otherwise.
 */
static int
is_negative(
	struct rt_u128 value)
{
	/* The sign is the top bit of the high half. */
	if ((value.high & SIGN_BIT_64) != 0)
		return 1;

	/* The top bit is clear. */
	return 0;
}

/*
 * Reports the absolute value of a signed number as an unsigned number.
 */
static struct rt_u128
magnitude(
	struct rt_u128 value)
{
	struct rt_u128 result;

	/* Negates a negative value in unsigned arithmetic, which holds the most negative value too. */
	result = value;
	if (is_negative(value) != 0)
		result = rt_u128_neg(value);

	/* Reports the magnitude. */
	return result;
}

/*
 * Divides one signed value by another, rounding toward zero, and stores the remainder.
 */
static struct rt_u128
divide_signed(
	struct rt_u128 numerator,
	struct rt_u128 denominator,
	struct rt_u128 *remainder)
{
	struct rt_u128 numerator_magnitude;
	struct rt_u128 denominator_magnitude;
	struct rt_u128 quotient;
	struct rt_u128 rest;
	int numerator_negative;
	int denominator_negative;
	int negative;

	/*
	 * A zero divisor gives -1 and leaves the dividend as the remainder.
	 *
	 * Values referenced: RISC-V Unprivileged ISA, M extension, division
	 * operations (DIV by zero gives -1 and REM by zero gives the dividend).
	 */
	if ((denominator.low | denominator.high) == 0) {
		quotient.low = UINT64_MAX;
		quotient.high = UINT64_MAX;
		*remainder = numerator;

		return quotient;
	}

	/* Divides the magnitudes; the magnitude of the most negative value fits in the unsigned type. */
	numerator_negative = is_negative(numerator);
	denominator_negative = is_negative(denominator);
	numerator_magnitude = magnitude(numerator);
	denominator_magnitude = magnitude(denominator);
	quotient = rt_u128_divmod(numerator_magnitude, denominator_magnitude, &rest);

	/* The quotient is negative when exactly one operand is. */
	negative = numerator_negative;
	if (denominator_negative != 0)
		negative = 1 - negative;
	if (negative != 0)
		quotient = rt_u128_neg(quotient);

	/* The remainder takes the sign of the dividend. */
	if (numerator_negative != 0)
		rest = rt_u128_neg(rest);
	*remainder = rest;

	/* Reports the quotient. */
	return quotient;
}

#endif
