/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The compiler runtime's 32-bit integer functions.
 *
 * Dividing by zero gives an unsigned quotient with every bit set, a signed
 * quotient of -1, and the dividend as the remainder.  The most negative
 * value divided by -1 gives the most negative value and a zero remainder.
 * The code uses no division and no wider arithmetic, so it never calls
 * itself on a target that has neither.
 *
 * This file is a member of libzedbsd-builtins.a, which the system's C
 * compiler and the zedBSD compiler both build and link.
 */

#include <stddef.h>
#include <stdint.h>

/* The sign bit of a 32-bit value. */
#define SIGN_BIT_32 UINT32_C(0x80000000)

/* The functions of this file as the compiler calls them. */
int32_t __divsi3(int32_t numerator, int32_t denominator);
uint32_t __udivsi3(uint32_t numerator, uint32_t denominator);
int32_t __modsi3(int32_t numerator, int32_t denominator);
uint32_t __umodsi3(uint32_t numerator, uint32_t denominator);
int32_t __divmodsi4(int32_t numerator, int32_t denominator, int32_t *remainder);
uint32_t __udivmodsi4(uint32_t numerator, uint32_t denominator, uint32_t *remainder);
int32_t __mulosi4(int32_t left, int32_t right, int *overflow);
int __clzsi2(uint32_t value);
int __ctzsi2(uint32_t value);
int __ffssi2(uint32_t value);
int __paritysi2(uint32_t value);
int __popcountsi2(uint32_t value);
int32_t __bswapsi2(int32_t value);

/* Forward declarations. */
static uint32_t divide_unsigned(uint32_t numerator, uint32_t denominator, uint32_t *remainder);
static int32_t divide_signed(int32_t numerator, int32_t denominator, int32_t *remainder);
static uint32_t magnitude(int32_t value);
static uint32_t multiply_full(uint32_t left, uint32_t right, uint32_t *high);

/*
 * Divides a signed 32-bit value by another, rounding toward zero.
 */
int32_t
__divsi3(
	int32_t numerator,
	int32_t denominator)
{
	int32_t quotient;
	int32_t remainder;

	/* Divides with the shared signed routine. */
	quotient = divide_signed(numerator, denominator, &remainder);

	/* Reports the quotient. */
	return quotient;
}

/*
 * Divides an unsigned 32-bit value by another.
 */
uint32_t
__udivsi3(
	uint32_t numerator,
	uint32_t denominator)
{
	uint32_t quotient;

	/* Divides with the shared unsigned routine. */
	quotient = divide_unsigned(numerator, denominator, NULL);

	/* Reports the quotient. */
	return quotient;
}

/*
 * Reports the remainder of a signed 32-bit division, which has the sign of the dividend.
 */
int32_t
__modsi3(
	int32_t numerator,
	int32_t denominator)
{
	int32_t quotient;
	int32_t remainder;

	/* Divides with the shared signed routine. */
	quotient = divide_signed(numerator, denominator, &remainder);

	/* The quotient is not wanted here. */
	(void)quotient;

	/* Reports the remainder. */
	return remainder;
}

/*
 * Reports the remainder of an unsigned 32-bit division.
 */
uint32_t
__umodsi3(
	uint32_t numerator,
	uint32_t denominator)
{
	uint32_t quotient;
	uint32_t remainder;

	/* Divides with the shared unsigned routine. */
	quotient = divide_unsigned(numerator, denominator, &remainder);

	/* The quotient is not wanted here. */
	(void)quotient;

	/* Reports the remainder. */
	return remainder;
}

/*
 * Divides a signed 32-bit value by another and stores the remainder through the pointer.
 */
int32_t
__divmodsi4(
	int32_t numerator,
	int32_t denominator,
	int32_t *remainder)
{
	int32_t quotient;
	int32_t rest;

	/* Divides with the shared signed routine. */
	quotient = divide_signed(numerator, denominator, &rest);

	/* Hands the remainder back when the caller wants it. */
	if (remainder != NULL)
		*remainder = rest;

	/* Reports the quotient. */
	return quotient;
}

/*
 * Divides an unsigned 32-bit value by another and stores the remainder through the pointer.
 */
uint32_t
__udivmodsi4(
	uint32_t numerator,
	uint32_t denominator,
	uint32_t *remainder)
{
	uint32_t quotient;

	/* Divides with the shared unsigned routine. */
	quotient = divide_unsigned(numerator, denominator, remainder);

	/* Reports the quotient. */
	return quotient;
}

/*
 * Multiplies two signed 32-bit values and reports through the pointer whether the product overflowed.
 *
 * The return value is the product truncated to 32 bits in two's complement.
 */
int32_t
__mulosi4(
	int32_t left,
	int32_t right,
	int *overflow)
{
	uint32_t left_magnitude;
	uint32_t right_magnitude;
	uint32_t product_low;
	uint32_t product_high;
	uint32_t limit;
	int negative;
	int overflowed;
	int32_t result;

	/* Multiplies the magnitudes in full, so the exact product is known. */
	left_magnitude = magnitude(left);
	right_magnitude = magnitude(right);
	product_low = multiply_full(left_magnitude, right_magnitude, &product_high);

	/* The product is negative when exactly one factor is. */
	negative = 0;
	if (left < 0)
		negative = 1;
	if (right < 0)
		negative = 1 - negative;

	/* The product overflows when it does not fit in 32 bits, or does not fit below the sign bit. */
	overflowed = 0;
	limit = SIGN_BIT_32 - 1U;
	if (negative != 0)
		limit = SIGN_BIT_32;
	if (product_high != 0)
		overflowed = 1;
	if (product_low > limit)
		overflowed = 1;

	/* Truncates the product to 32 bits and gives it its sign. */
	if (negative != 0)
		product_low = 0U - product_low;
	result = (int32_t)product_low;

	/* Hands the overflow flag back when the caller wants it. */
	if (overflow != NULL)
		*overflow = overflowed;

	/* Reports the truncated product. */
	return result;
}

/*
 * Counts the zero bits above the highest set bit; the count for zero is 32.
 */
int
__clzsi2(
	uint32_t value)
{
	int count;

	/* Gives zero the full width. */
	if (value == 0)
		return 32;

	/* Narrows the position of the top bit by halving the search window, shifting zeros out of the top. */
	count = 0;
	if ((value >> 16) == 0) {
		count += 16;
		value <<= 16;
	}
	if ((value >> 24) == 0) {
		count += 8;
		value <<= 8;
	}
	if ((value >> 28) == 0) {
		count += 4;
		value <<= 4;
	}
	if ((value >> 30) == 0) {
		count += 2;
		value <<= 2;
	}
	if ((value >> 31) == 0)
		count += 1;

	/* Reports the number of leading zero bits. */
	return count;
}

/*
 * Counts the zero bits below the lowest set bit; the count for zero is 32.
 */
int
__ctzsi2(
	uint32_t value)
{
	uint32_t below;
	int count;

	/* Gives zero the full width. */
	if (value == 0)
		return 32;

	/* Isolates the lowest set bit and turns the zeros under it into ones, then counts them. */
	below = (value & (0U - value)) - 1U;
	count = __popcountsi2(below);

	/* Reports the number of trailing zero bits. */
	return count;
}

/*
 * Reports the position of the lowest set bit counting from 1, or 0 when no bit is set.
 */
int
__ffssi2(
	uint32_t value)
{
	int count;

	/* Gives zero its own answer. */
	if (value == 0)
		return 0;

	/* Counts from 1 instead of 0. */
	count = __ctzsi2(value);
	count += 1;

	/* Reports the one-based position. */
	return count;
}

/*
 * Reports 1 when an odd number of bits are set and 0 otherwise.
 */
int
__paritysi2(
	uint32_t value)
{
	int count;
	int parity;

	/* The parity is the lowest bit of the count of set bits. */
	count = __popcountsi2(value);
	parity = count & 1;

	/* Reports the parity. */
	return parity;
}

/*
 * Counts the set bits.
 */
int
__popcountsi2(
	uint32_t value)
{
	int count;

	/* Adds neighbouring bits into 2-bit fields, those into 4-bit fields, and so on up to the whole word. */
	value = value - ((value >> 1) & UINT32_C(0x55555555));
	value = (value & UINT32_C(0x33333333)) + ((value >> 2) & UINT32_C(0x33333333));
	value = (value + (value >> 4)) & UINT32_C(0x0F0F0F0F);
	value = value + (value >> 8);
	value = value + (value >> 16);
	count = (int)(value & 0x3FU);

	/* Reports the number of set bits. */
	return count;
}

/*
 * Reverses the order of the four bytes.
 */
int32_t
__bswapsi2(
	int32_t value)
{
	uint32_t bits;
	uint32_t swapped;

	/* Moves each byte to the opposite end. */
	bits = (uint32_t)value;
	swapped = (bits << 24) |
		((bits & 0xFF00U) << 8) |
		((bits >> 8) & 0xFF00U) |
		(bits >> 24);

	/* Reports the reversed bytes. */
	return (int32_t)swapped;
}

/*
 * Divides one unsigned value by another by shifting and subtracting.
 *
 * A zero divisor gives a quotient with every bit set and leaves the dividend
 * as the remainder.  The remainder pointer may be null.
 */
static uint32_t
divide_unsigned(
	uint32_t numerator,
	uint32_t denominator,
	uint32_t *remainder)
{
	uint32_t quotient;
	uint32_t rest;
	int bit;

	/*
	 * Gives a zero divisor the all-ones quotient and the dividend as remainder.
	 *
	 * Values referenced: RISC-V Unprivileged ISA, M extension, division
	 * operations (DIVU by zero gives all ones and REMU by zero gives the
	 * dividend).
	 */
	if (denominator == 0) {
		if (remainder != NULL)
			*remainder = numerator;

		return UINT32_MAX;
	}

	/* Brings the dividend in one bit at a time, from the top, and subtracts the divisor whenever it fits. */
	quotient = 0;
	rest = 0;
	for (bit = 0;
	     bit < 32;
	     bit++) {
		/* Shifts the next top bit of the dividend into the remainder. */
		rest = (rest << 1) | (numerator >> 31);
		numerator <<= 1;
		quotient <<= 1;

		/* Takes the divisor out of the remainder when it fits. */
		if (rest >= denominator) {
			rest -= denominator;
			quotient |= 1;
		}
	}

	/* Hands the remainder back when the caller wants it. */
	if (remainder != NULL)
		*remainder = rest;

	/* Reports the quotient. */
	return quotient;
}

/*
 * Divides one signed value by another, rounding toward zero, and stores the remainder.
 */
static int32_t
divide_signed(
	int32_t numerator,
	int32_t denominator,
	int32_t *remainder)
{
	uint32_t numerator_magnitude;
	uint32_t denominator_magnitude;
	uint32_t quotient;
	uint32_t rest;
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
	quotient = divide_unsigned(numerator_magnitude, denominator_magnitude, &rest);

	/* The quotient is negative when exactly one operand is. */
	negative = 0;
	if (numerator < 0)
		negative = 1;
	if (denominator < 0)
		negative = 1 - negative;
	if (negative != 0)
		quotient = 0U - quotient;

	/* The remainder takes the sign of the dividend. */
	if (numerator < 0)
		rest = 0U - rest;
	*remainder = (int32_t)rest;

	/* Reports the quotient. */
	return (int32_t)quotient;
}

/*
 * Reports the absolute value of a signed number as an unsigned number.
 */
static uint32_t
magnitude(
	int32_t value)
{
	uint32_t bits;

	/* Negates a negative value in unsigned arithmetic, which holds the most negative value too. */
	bits = (uint32_t)value;
	if (value < 0)
		bits = 0U - bits;

	/* Reports the magnitude. */
	return bits;
}

/*
 * Multiplies two unsigned 32-bit values into a full 64-bit product from 16-bit pieces.
 *
 * Returns the low half and stores the high half through the pointer.
 */
static uint32_t
multiply_full(
	uint32_t left,
	uint32_t right,
	uint32_t *high)
{
	uint32_t left_low;
	uint32_t left_high;
	uint32_t right_low;
	uint32_t right_high;
	uint32_t low_low;
	uint32_t low_high;
	uint32_t high_low;
	uint32_t high_high;
	uint32_t middle;
	uint32_t product_low;

	/* Splits each factor into 16-bit pieces. */
	left_low = left & 0xFFFFU;
	left_high = left >> 16;
	right_low = right & 0xFFFFU;
	right_high = right >> 16;

	/* Multiplies every pair of pieces; each product fits in 32 bits. */
	low_low = left_low * right_low;
	low_high = left_low * right_high;
	high_low = left_high * right_low;
	high_high = left_high * right_high;

	/* Adds up the pieces that land in the bits just above the lowest 16. */
	middle = (low_low >> 16) + (low_high & 0xFFFFU) + (high_low & 0xFFFFU);

	/* Builds the two 32-bit halves of the product; the carry out of the middle sum goes up. */
	product_low = (low_low & 0xFFFFU) | (middle << 16);
	*high = high_high + (low_high >> 16) + (high_low >> 16) + (middle >> 16);

	/* Reports the low half. */
	return product_low;
}
