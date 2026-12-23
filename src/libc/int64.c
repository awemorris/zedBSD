/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The 64-bit division, multiplication and shift functions the compiler calls
 * on a 32-bit processor.
 *
 * The C library carries them for libc.so and for a static link that finds
 * libc.a first.  The compiler runtime's rt/rt-int64-div.c defines the same ten
 * names, and either file can win a link, so both give the same result for
 * every operand, those the C standard leaves undefined too: dividing by zero
 * gives an unsigned quotient with every bit set, a signed quotient of -1, and
 * the dividend as the remainder; a shift count outside 0 to 63 gives zero, or
 * the sign for an arithmetic right shift.
 */

#include <stdint.h>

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
static int64_t signed_divide(int64_t numerator, int64_t denominator, int64_t *remainder);
static uint64_t join_halves(uint32_t high, uint32_t low);

static uint64_t
unsigned_divide(uint64_t numerator, uint64_t denominator, uint64_t *remainder)
{
	uint64_t quotient = 0;
	uint64_t rest = 0;
	int bit;

	if (denominator == 0) {
		if (remainder != 0)
			*remainder = numerator;
		return UINT64_MAX;
	}
	for (bit = 0; bit < 64; bit++) {
		rest = (rest << 1) | (numerator >> 63);
		numerator <<= 1;
		quotient <<= 1;
		if (rest >= denominator) {
			rest -= denominator;
			quotient |= 1;
		}
	}
	if (remainder != 0)
		*remainder = rest;
	return quotient;
}

uint64_t
__udivdi3(uint64_t numerator, uint64_t denominator)
{
	return unsigned_divide(numerator, denominator, 0);
}

uint64_t
__umoddi3(uint64_t numerator, uint64_t denominator)
{
	uint64_t remainder;
	(void)unsigned_divide(numerator, denominator, &remainder);
	return remainder;
}

uint64_t
__udivmoddi4(uint64_t numerator, uint64_t denominator, uint64_t *remainder)
{
	return unsigned_divide(numerator, denominator, remainder);
}

/*
 * Divides a signed 64-bit value by another, rounding toward zero.
 */
int64_t
__divdi3(int64_t numerator, int64_t denominator)
{
	int64_t quotient;
	int64_t remainder;

	/* The remainder is not wanted here. */
	quotient = signed_divide(numerator, denominator, &remainder);

	/* Reports the quotient. */
	return quotient;
}

/*
 * Reports the remainder of a signed 64-bit division, which has the sign of the dividend.
 */
int64_t
__moddi3(int64_t numerator, int64_t denominator)
{
	int64_t remainder;

	/* The quotient is not wanted here. */
	(void)signed_divide(numerator, denominator, &remainder);

	/* Reports the remainder. */
	return remainder;
}

/*
 * Divides a signed 64-bit value by another and stores the remainder through the pointer.
 */
int64_t
__divmoddi4(int64_t numerator, int64_t denominator, int64_t *remainder)
{
	int64_t quotient;
	int64_t rest;

	/* Divides, and hands the remainder back when the caller wants it. */
	quotient = signed_divide(numerator, denominator, &rest);
	if (remainder != 0)
		*remainder = rest;

	/* Reports the quotient. */
	return quotient;
}

uint64_t
__muldi3(uint64_t left, uint64_t right)
{
	uint64_t result = 0;
	while (right != 0) {
		if ((right & 1U) != 0)
			result += left;
		left <<= 1;
		right >>= 1;
	}
	return result;
}

/*
 * Shifts a 64-bit value left; a count outside 0 to 63 gives zero.
 */
uint64_t
__ashldi3(uint64_t value, int count)
{
	uint32_t low;
	uint32_t high;
	unsigned int shift;
	uint64_t result;

	/* A negative count becomes a large one, which is out of range too. */
	shift = (unsigned int)count;
	if (shift >= 64U)
		return 0;
	if (shift == 0)
		return value;

	/* Works on the halves, so the compiler does not call this function again. */
	low = (uint32_t)value;
	high = (uint32_t)(value >> 32);
	if (shift < 32U) {
		high = (high << shift) | (low >> (32U - shift));
		low <<= shift;
	} else {
		high = low << (shift - 32U);
		low = 0;
	}

	/* Reports the shifted value. */
	result = join_halves(high, low);
	return result;
}

/*
 * Shifts a 64-bit value right, filling with zeros; a count outside 0 to 63 gives zero.
 */
uint64_t
__lshrdi3(uint64_t value, int count)
{
	uint32_t low;
	uint32_t high;
	unsigned int shift;
	uint64_t result;

	/* A negative count becomes a large one, which is out of range too. */
	shift = (unsigned int)count;
	if (shift >= 64U)
		return 0;
	if (shift == 0)
		return value;

	/* Works on the halves, so the compiler does not call this function again. */
	low = (uint32_t)value;
	high = (uint32_t)(value >> 32);
	if (shift < 32U) {
		low = (low >> shift) | (high << (32U - shift));
		high >>= shift;
	} else {
		low = high >> (shift - 32U);
		high = 0;
	}

	/* Reports the shifted value. */
	result = join_halves(high, low);
	return result;
}

/*
 * Shifts a 64-bit value right, filling with the sign bit; a count outside 0 to 63 gives the sign.
 */
int64_t
__ashrdi3(int64_t value, int count)
{
	uint64_t shifted;

	/*
	 * A negative value is the complement of one that is not, and the
	 * complement turns the zeros a logical shift fills with into sign bits.
	 */
	if (value < 0) {
		shifted = ~__lshrdi3(~(uint64_t)value, count);
	} else {
		shifted = __lshrdi3((uint64_t)value, count);
	}

	/* Reports the shifted value. */
	return (int64_t)shifted;
}

/* Divides one signed value by another, rounding toward zero, and stores the remainder. */
static int64_t
signed_divide(int64_t numerator, int64_t denominator, int64_t *remainder)
{
	uint64_t left;
	uint64_t right;
	uint64_t quotient;
	uint64_t rest;

	/* A zero divisor gives -1 whatever the sign of the dividend, which is the remainder. */
	if (denominator == 0) {
		*remainder = numerator;
		return -1;
	}

	/* Divides the magnitudes; the one of the most negative value fits the unsigned type. */
	left = (uint64_t)numerator;
	if (numerator < 0)
		left = 0U - left;
	right = (uint64_t)denominator;
	if (denominator < 0)
		right = 0U - right;
	quotient = unsigned_divide(left, right, &rest);

	/* The quotient is negative when exactly one operand is, and the remainder when the dividend is. */
	if ((numerator < 0) != (denominator < 0))
		quotient = 0U - quotient;
	if (numerator < 0)
		rest = 0U - rest;
	*remainder = (int64_t)rest;

	/* Reports the quotient. */
	return (int64_t)quotient;
}

/* Joins two 32-bit halves into a 64-bit value; the order of the halves in memory does not matter. */
static uint64_t
join_halves(uint32_t high, uint32_t low)
{
	uint64_t value;

	/* Puts the high half above the low half. */
	value = high;
	value <<= 32;
	value |= low;

	/* Reports the joined value. */
	return value;
}
