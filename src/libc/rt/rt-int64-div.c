/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The compiler runtime's 64-bit division, multiplication and shift functions.
 *
 * This file defines exactly the ten names the C library's own 64-bit file
 * defines.  A static link that takes either file never takes the other, so
 * the program never sees one name defined twice.  The remaining 64-bit
 * functions are in a member of their own.
 *
 * Dividing by zero gives an unsigned quotient with every bit set, a signed
 * quotient of -1, and the dividend as the remainder.  The most negative
 * value divided by -1 gives the most negative value and a zero remainder.  A
 * shift count of 64 or more gives zero, or the sign for an arithmetic right
 * shift.  A negative count is out of range as well.
 *
 * This file is a member of libzedbsd-builtins.a, which the system's C
 * compiler and the zedBSD compiler both build and link.
 */

#include <stdint.h>

#include "rt.h"

/* The functions of this file as the compiler calls them. */
uint64_t __udivdi3(uint64_t numerator, uint64_t denominator);
uint64_t __umoddi3(uint64_t numerator, uint64_t denominator);
uint64_t __udivmoddi4(uint64_t numerator, uint64_t denominator, uint64_t *remainder);
int64_t __divdi3(int64_t numerator, int64_t denominator);
int64_t __moddi3(int64_t numerator, int64_t denominator);
int64_t __divmoddi4(int64_t numerator, int64_t denominator, int64_t *remainder);
uint64_t __muldi3(uint64_t left, uint64_t right);
uint64_t __ashldi3(uint64_t value, int count);
uint64_t __lshrdi3(uint64_t value, int count);
int64_t __ashrdi3(int64_t value, int count);

/* Forward declarations. */
static int64_t divide_signed(int64_t numerator, int64_t denominator, int64_t *remainder);
static uint64_t magnitude(int64_t value);
static uint64_t join_halves(uint32_t high, uint32_t low);

/*
 * Divides an unsigned 64-bit value by another.
 */
uint64_t
__udivdi3(
	uint64_t numerator,
	uint64_t denominator)
{
	uint64_t quotient;

	/* Divides with the shared helper. */
	quotient = rt_u64_divmod(numerator, denominator, NULL);

	/* Reports the quotient. */
	return quotient;
}

/*
 * Reports the remainder of an unsigned 64-bit division.
 */
uint64_t
__umoddi3(
	uint64_t numerator,
	uint64_t denominator)
{
	uint64_t quotient;
	uint64_t remainder;

	/* Divides with the shared helper. */
	quotient = rt_u64_divmod(numerator, denominator, &remainder);

	/* The quotient is not wanted here. */
	(void)quotient;

	/* Reports the remainder. */
	return remainder;
}

/*
 * Divides an unsigned 64-bit value by another and stores the remainder through the pointer.
 */
uint64_t
__udivmoddi4(
	uint64_t numerator,
	uint64_t denominator,
	uint64_t *remainder)
{
	uint64_t quotient;

	/* Divides with the shared helper. */
	quotient = rt_u64_divmod(numerator, denominator, remainder);

	/* Reports the quotient. */
	return quotient;
}

/*
 * Divides a signed 64-bit value by another, rounding toward zero.
 */
int64_t
__divdi3(
	int64_t numerator,
	int64_t denominator)
{
	int64_t quotient;
	int64_t remainder;

	/* Divides with the shared signed routine. */
	quotient = divide_signed(numerator, denominator, &remainder);

	/* Reports the quotient. */
	return quotient;
}

/*
 * Reports the remainder of a signed 64-bit division, which has the sign of the dividend.
 */
int64_t
__moddi3(
	int64_t numerator,
	int64_t denominator)
{
	int64_t quotient;
	int64_t remainder;

	/* Divides with the shared signed routine. */
	quotient = divide_signed(numerator, denominator, &remainder);

	/* The quotient is not wanted here. */
	(void)quotient;

	/* Reports the remainder. */
	return remainder;
}

/*
 * Divides a signed 64-bit value by another and stores the remainder through the pointer.
 */
int64_t
__divmoddi4(
	int64_t numerator,
	int64_t denominator,
	int64_t *remainder)
{
	int64_t quotient;
	int64_t rest;

	/* Divides with the shared signed routine. */
	quotient = divide_signed(numerator, denominator, &rest);

	/* Hands the remainder back when the caller wants it. */
	if (remainder != NULL)
		*remainder = rest;

	/* Reports the quotient. */
	return quotient;
}

/*
 * Multiplies two 64-bit values and keeps the low 64 bits of the product.
 */
uint64_t
__muldi3(
	uint64_t left,
	uint64_t right)
{
	uint64_t product;

	/* Multiplies from 32-bit halves, so no 64-bit multiplication is needed. */
	product = rt_u64_mul_low(left, right);

	/* Reports the truncated product. */
	return product;
}

/*
 * Shifts a 64-bit value left; a count of 64 or more gives zero.
 */
uint64_t
__ashldi3(
	uint64_t value,
	int count)
{
	uint32_t low;
	uint32_t high;
	unsigned int amount;
	uint64_t result;

	/* A negative count becomes a huge unsigned one, which is out of range like any count of 64 or more. */
	amount = (unsigned int)count;
	if (amount >= 64U)
		return 0;

	/* Leaves the value alone when there is nothing to shift. */
	if (amount == 0)
		return value;

	/* Works on 32-bit halves, so no variable 64-bit shift is needed. */
	low = (uint32_t)(value & UINT64_C(0xFFFFFFFF));
	high = (uint32_t)(value >> 32);
	if (amount >= 32U) {
		high = low << (amount - 32U);
		low = 0;
	} else {
		high = (high << amount) | (low >> (32U - amount));
		low = low << amount;
	}

	/* Joins the halves. */
	result = join_halves(high, low);

	/* Reports the shifted value. */
	return result;
}

/*
 * Shifts a 64-bit value right, filling with zeros; a count of 64 or more gives zero.
 */
uint64_t
__lshrdi3(
	uint64_t value,
	int count)
{
	uint32_t low;
	uint32_t high;
	unsigned int amount;
	uint64_t result;

	/* A negative count becomes a huge unsigned one, which is out of range like any count of 64 or more. */
	amount = (unsigned int)count;
	if (amount >= 64U)
		return 0;

	/* Leaves the value alone when there is nothing to shift. */
	if (amount == 0)
		return value;

	/* Works on 32-bit halves, so no variable 64-bit shift is needed. */
	low = (uint32_t)(value & UINT64_C(0xFFFFFFFF));
	high = (uint32_t)(value >> 32);
	if (amount >= 32U) {
		low = high >> (amount - 32U);
		high = 0;
	} else {
		low = (low >> amount) | (high << (32U - amount));
		high = high >> amount;
	}

	/* Joins the halves. */
	result = join_halves(high, low);

	/* Reports the shifted value. */
	return result;
}

/*
 * Shifts a 64-bit value right, filling with the sign bit; a count of 64 or more gives the sign.
 */
int64_t
__ashrdi3(
	int64_t value,
	int count)
{
	uint32_t low;
	uint32_t high;
	uint32_t sign_fill;
	unsigned int amount;
	uint64_t result;

	/* Works on 32-bit halves, so no variable 64-bit shift is needed. */
	low = (uint32_t)((uint64_t)value & UINT64_C(0xFFFFFFFF));
	high = (uint32_t)((uint64_t)value >> 32);

	/* Builds a word of copies of the sign bit to fill from the top. */
	sign_fill = 0;
	if ((high >> 31) != 0)
		sign_fill = UINT32_MAX;

	/* A negative count becomes a huge unsigned one, which is out of range like any count of 64 or more. */
	amount = (unsigned int)count;
	if (amount >= 64U) {
		high = sign_fill;
		low = sign_fill;
	} else if (amount == 0) {
		/* Nothing to shift. */
	} else if (amount == 32U) {
		low = high;
		high = sign_fill;
	} else if (amount > 32U) {
		low = (high >> (amount - 32U)) | (sign_fill << (64U - amount));
		high = sign_fill;
	} else {
		low = (low >> amount) | (high << (32U - amount));
		high = (high >> amount) | (sign_fill << (32U - amount));
	}

	/* Joins the halves. */
	result = join_halves(high, low);

	/* Reports the shifted value. */
	return (int64_t)result;
}

/*
 * Divides one signed value by another, rounding toward zero, and stores the remainder.
 */
static int64_t
divide_signed(
	int64_t numerator,
	int64_t denominator,
	int64_t *remainder)
{
	uint64_t numerator_magnitude;
	uint64_t denominator_magnitude;
	uint64_t quotient;
	uint64_t rest;
	int negative;

	/*
	 * A zero divisor gives -1 and leaves the dividend as the remainder.
	 *
	 * Values referenced: RISC-V Unprivileged ISA, M extension, division
	 * operations (DIV by zero gives -1 and REM by zero gives the dividend).
	 */
	if (denominator == 0) {
		*remainder = numerator;

		return -1;
	}

	/* Divides the magnitudes; the magnitude of the most negative value fits in the unsigned type. */
	numerator_magnitude = magnitude(numerator);
	denominator_magnitude = magnitude(denominator);
	quotient = rt_u64_divmod(numerator_magnitude, denominator_magnitude, &rest);

	/* The quotient is negative when exactly one operand is. */
	negative = 0;
	if (numerator < 0)
		negative = 1;
	if (denominator < 0)
		negative = 1 - negative;
	if (negative != 0)
		quotient = (uint64_t)0 - quotient;

	/* The remainder takes the sign of the dividend. */
	if (numerator < 0)
		rest = (uint64_t)0 - rest;
	*remainder = (int64_t)rest;

	/* Reports the quotient. */
	return (int64_t)quotient;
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

/*
 * Joins two 32-bit halves into a 64-bit value.
 */
static uint64_t
join_halves(
	uint32_t high,
	uint32_t low)
{
	uint64_t result;

	/* Puts the high half above the low half. */
	result = high;
	result <<= 32;
	result |= low;

	/* Reports the joined value. */
	return result;
}
