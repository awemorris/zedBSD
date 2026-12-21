/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Arithmetic helpers behind the compiler runtime's integer functions.
 *
 * Nothing here uses a 64-bit multiplication, division or variable shift, so
 * the helpers never call back into the runtime function that needs them on a
 * target with 32-bit registers.  The helpers live in a member of their own so
 * that the member holding the 64-bit division entry points keeps exactly the
 * set of names the C library defines for the same job.
 *
 * This file is a member of libzedbsd-builtins.a, which the system's C
 * compiler and the zedBSD compiler both build and link.
 */

#include <stdint.h>

#include "rt.h"

/* The low 32 bits of a 64-bit value. */
#define LOW_WORD_MASK UINT64_C(0xFFFFFFFF)

/* Forward declarations. */
static uint64_t multiply_halves(uint32_t left, uint32_t right);
static uint64_t multiply_wide(uint64_t left, uint64_t right, uint64_t *high);
#if RT_BUILD_128
static int count_leading_zeros(struct rt_u128 value);
#endif

/*
 * Reports the high 64 bits of the 128-bit product of two 64-bit values.
 */
uint64_t
rt_u64_mul_high(
	uint64_t left,
	uint64_t right)
{
	uint64_t high;
	uint64_t low;

	/* Multiplies the two values in full. */
	low = multiply_wide(left, right, &high);

	/* The low half of the product is not wanted here. */
	(void)low;

	/* Reports the upper half of the product. */
	return high;
}

/*
 * Multiplies two 64-bit values into a full 128-bit product.
 *
 * Returns the low half and stores the high half through the pointer.
 */
uint64_t
rt_u64_mul_wide(
	uint64_t left,
	uint64_t right,
	uint64_t *high)
{
	/* Multiplies the two values in full. */
	return multiply_wide(left, right, high);
}

/*
 * Reports the low 64 bits of the product of two 64-bit values.
 */
uint64_t
rt_u64_mul_low(
	uint64_t left,
	uint64_t right)
{
	uint64_t high;
	uint64_t low;

	/* Multiplies the two values in full. */
	low = multiply_wide(left, right, &high);

	/* The high half of the product is not wanted here. */
	(void)high;

	/* Reports the lower half of the product. */
	return low;
}

/*
 * Divides one 64-bit value by another by shifting and subtracting.
 *
 * A zero divisor gives a quotient with every bit set and leaves the dividend
 * as the remainder.  The remainder pointer may be null.
 */
uint64_t
rt_u64_divmod(
	uint64_t numerator,
	uint64_t denominator,
	uint64_t *remainder)
{
	uint64_t quotient;
	uint64_t rest;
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

		return UINT64_MAX;
	}

	/* A dividend below the divisor gives a zero quotient and is its own remainder. */
	if (numerator < denominator) {
		if (remainder != NULL)
			*remainder = numerator;

		return 0;
	}

	/* Skips the leading zero bytes of the dividend: shifting them in changes neither the remainder nor the quotient. */
	quotient = 0;
	rest = 0;
	bit = 0;
	while ((numerator >> 56) == 0) {
		numerator <<= 8;
		bit += 8;
	}

	/* Brings the rest of the dividend in one bit at a time, from the top, and subtracts the divisor whenever it fits. */
	for (;
	     bit < 64;
	     bit++) {
		/* Shifts the next top bit of the dividend into the remainder. */
		rest = (rest << 1) | (numerator >> 63);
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

#if RT_BUILD_128

/*
 * Splits the compiler's 128-bit unsigned type into two halves.
 */
struct rt_u128
rt_u128_from_tu(
	rt_tu value)
{
#if RT_HAS_INT128
	struct rt_u128 result;

	/* Takes the low half by truncation and the high half by shifting down. */
	result.low = (uint64_t)value;
	result.high = (uint64_t)(value >> 64);

	/* Reports the two halves. */
	return result;
#else
	/* The two-half type is already the entry point's type. */
	return value;
#endif
}

/*
 * Joins two halves into the compiler's 128-bit unsigned type.
 */
rt_tu
rt_tu_from_u128(
	struct rt_u128 value)
{
#if RT_HAS_INT128
	rt_tu result;

	/* Puts the high half above the low half. */
	result = value.high;
	result <<= 64;
	result |= value.low;

	/* Reports the joined value. */
	return result;
#else
	/* The two-half type is already the entry point's type. */
	return value;
#endif
}

/*
 * Adds two 128-bit values, dropping any carry out of the top.
 */
struct rt_u128
rt_u128_add(
	struct rt_u128 left,
	struct rt_u128 right)
{
	struct rt_u128 result;

	/* Adds the low halves, then the high halves plus the carry out of the low sum. */
	result.low = left.low + right.low;
	result.high = left.high + right.high;
	if (result.low < left.low)
		result.high++;

	/* Reports the sum. */
	return result;
}

/*
 * Subtracts one 128-bit value from another, dropping any borrow out of the top.
 */
struct rt_u128
rt_u128_sub(
	struct rt_u128 left,
	struct rt_u128 right)
{
	struct rt_u128 result;

	/* Subtracts the low halves, then the high halves minus the borrow out of the low difference. */
	result.low = left.low - right.low;
	result.high = left.high - right.high;
	if (left.low < right.low)
		result.high--;

	/* Reports the difference. */
	return result;
}

/*
 * Negates a 128-bit value in two's complement.
 */
struct rt_u128
rt_u128_neg(
	struct rt_u128 value)
{
	struct rt_u128 zero;
	struct rt_u128 result;

	/* Subtracts the value from zero. */
	zero.low = 0;
	zero.high = 0;
	result = rt_u128_sub(zero, value);

	/* Reports the negated value. */
	return result;
}

/*
 * Multiplies two 128-bit values and keeps the low 128 bits of the product.
 */
struct rt_u128
rt_u128_mul(
	struct rt_u128 left,
	struct rt_u128 right)
{
	struct rt_u128 result;
	uint64_t cross_low;
	uint64_t cross_high;

	/* Multiplies the low halves in full; that product is the bottom of the result. */
	result.low = multiply_wide(left.low, right.low, &result.high);

	/*
	 * Adds the two cross products into the upper half.  They sit 64 bits up,
	 * so only their low 64 bits can land inside the 128-bit result.
	 */
	cross_low = rt_u64_mul_low(left.low, right.high);
	cross_high = rt_u64_mul_low(left.high, right.low);
	result.high += cross_low;
	result.high += cross_high;

	/* Reports the truncated product. */
	return result;
}

/*
 * Shifts a 128-bit value left by a count from 0 to 127.
 */
struct rt_u128
rt_u128_shl(
	struct rt_u128 value,
	unsigned count)
{
	struct rt_u128 result;

	/* Leaves the value alone when there is nothing to shift. */
	if (count == 0)
		return value;

	/* Moves bits across the halves, or only inside the high half once the count passes 64. */
	if (count < 64U) {
		result.high = (value.high << count) | (value.low >> (64U - count));
		result.low = value.low << count;
	} else {
		result.high = value.low << (count - 64U);
		result.low = 0;
	}

	/* Reports the shifted value. */
	return result;
}

/*
 * Shifts a 128-bit value right, filling with zeros, by a count from 0 to 127.
 */
struct rt_u128
rt_u128_lshr(
	struct rt_u128 value,
	unsigned count)
{
	struct rt_u128 result;

	/* Leaves the value alone when there is nothing to shift. */
	if (count == 0)
		return value;

	/* Moves bits across the halves, or only inside the low half once the count passes 64. */
	if (count < 64U) {
		result.low = (value.low >> count) | (value.high << (64U - count));
		result.high = value.high >> count;
	} else {
		result.low = value.high >> (count - 64U);
		result.high = 0;
	}

	/* Reports the shifted value. */
	return result;
}

/*
 * Shifts a 128-bit value right, filling with the sign bit, by a count from 0 to 127.
 */
struct rt_u128
rt_u128_ashr(
	struct rt_u128 value,
	unsigned count)
{
	struct rt_u128 result;
	uint64_t sign_fill;

	/* Leaves the value alone when there is nothing to shift. */
	if (count == 0)
		return value;

	/* Builds a word of copies of the sign bit to fill from the top. */
	sign_fill = 0;
	if ((value.high >> 63) != 0)
		sign_fill = UINT64_MAX;

	/* Moves bits across the halves; past 64 the high half is all sign. */
	if (count < 64U) {
		result.low = (value.low >> count) | (value.high << (64U - count));
		result.high = (value.high >> count) | (sign_fill << (64U - count));
	} else if (count == 64U) {
		result.low = value.high;
		result.high = sign_fill;
	} else {
		result.low = (value.high >> (count - 64U)) | (sign_fill << (128U - count));
		result.high = sign_fill;
	}

	/* Reports the shifted value. */
	return result;
}

/*
 * Compares two 128-bit values as unsigned numbers.
 */
int
rt_u128_cmp(
	struct rt_u128 left,
	struct rt_u128 right)
{
	/* The high halves decide first. */
	if (left.high < right.high)
		return -1;
	if (left.high > right.high)
		return 1;

	/* Equal high halves leave the low halves to decide. */
	if (left.low < right.low)
		return -1;
	if (left.low > right.low)
		return 1;

	/* Every bit matches. */
	return 0;
}

/*
 * Compares two 128-bit values as signed numbers.
 */
int
rt_s128_cmp(
	struct rt_u128 left,
	struct rt_u128 right)
{
	uint64_t left_sign;
	uint64_t right_sign;

	/* A negative number is below a non-negative one whatever the other bits are. */
	left_sign = left.high >> 63;
	right_sign = right.high >> 63;
	if (left_sign > right_sign)
		return -1;
	if (left_sign < right_sign)
		return 1;

	/* With equal signs the unsigned order of the bit patterns is the signed order. */
	return rt_u128_cmp(left, right);
}

/*
 * Counts the zero bits above the highest set bit of a nonzero 128-bit value.
 */
static int
count_leading_zeros(
	struct rt_u128 value)
{
	uint64_t bits;
	int count;

	/* Looks in the high half first, and in the low half when the high half is empty. */
	count = 0;
	bits = value.high;
	if (bits == 0) {
		count = 64;
		bits = value.low;
	}

	/* Narrows the position of the top set bit by halves. */
	if ((bits >> 32) == 0) {
		count += 32;
		bits <<= 32;
	}
	if ((bits >> 48) == 0) {
		count += 16;
		bits <<= 16;
	}
	if ((bits >> 56) == 0) {
		count += 8;
		bits <<= 8;
	}
	if ((bits >> 60) == 0) {
		count += 4;
		bits <<= 4;
	}
	if ((bits >> 62) == 0) {
		count += 2;
		bits <<= 2;
	}
	if ((bits >> 63) == 0)
		count += 1;

	/* Reports the count. */
	return count;
}

/*
 * Divides one 128-bit value by another.
 *
 * Values that fit in 64 bits use the processor's division; the others are
 * divided by shifting and subtracting.  A zero divisor gives a quotient with every bit set and leaves the dividend
 * as the remainder.  The remainder pointer may be null.
 */
struct rt_u128
rt_u128_divmod(
	struct rt_u128 numerator,
	struct rt_u128 denominator,
	struct rt_u128 *remainder)
{
	struct rt_u128 quotient;
	struct rt_u128 rest;
	uint64_t rest_low;
	uint64_t carry;
	uint64_t take;
	int bit;
	int lead;

	/*
	 * Gives a zero divisor the all-ones quotient and the dividend as remainder.
	 *
	 * Values referenced: RISC-V Unprivileged ISA, M extension, division
	 * operations (DIVU by zero gives all ones and REMU by zero gives the
	 * dividend).
	 */
	if ((denominator.low | denominator.high) == 0) {
		quotient.low = UINT64_MAX;
		quotient.high = UINT64_MAX;
		if (remainder != NULL)
			*remainder = numerator;

		return quotient;
	}

	/* A dividend below the divisor gives a zero quotient and is its own remainder. */
	if (rt_u128_cmp(numerator, denominator) < 0) {
		quotient.low = 0;
		quotient.high = 0;
		if (remainder != NULL)
			*remainder = numerator;

		return quotient;
	}

	/* Uses the processor's own 64-bit division when both values fit in 64 bits. */
	if ((numerator.high | denominator.high) == 0) {
		quotient.low = numerator.low / denominator.low;
		quotient.high = 0;
		rest.low = numerator.low % denominator.low;
		rest.high = 0;
		if (remainder != NULL)
			*remainder = rest;

		return quotient;
	}

	/*
	 * A divisor that fits in 64 bits: the high half of the dividend divides
	 * with the processor's division, then the low half comes in bit by bit
	 * with a remainder that needs only 64 bits and one carry.
	 */
	if (denominator.high == 0) {
		quotient.high = numerator.high / denominator.low;
		rest_low = numerator.high % denominator.low;
		quotient.low = 0;
		for (bit = 0;
		     bit < 64;
		     bit++) {
			/* Shifts the next top bit of the dividend into the remainder, keeping the bit that falls off the top. */
			carry = rest_low >> 63;
			rest_low = (rest_low << 1) | (numerator.low >> 63);
			numerator.low <<= 1;
			quotient.low <<= 1;

			/* Takes the divisor out of the remainder when it fits, which it always does after a carry; no branch, as the outcome is unpredictable. */
			take = carry | (uint64_t)(rest_low >= denominator.low);
			rest_low -= denominator.low & ((uint64_t)0 - take);
			quotient.low |= take;
		}
		rest.low = rest_low;
		rest.high = 0;
		if (remainder != NULL)
			*remainder = rest;

		return quotient;
	}

	/* Skips the leading zero bits of the dividend: shifting them in changes neither the remainder nor the quotient. */
	lead = count_leading_zeros(numerator);
	numerator = rt_u128_shl(numerator, (unsigned)lead);

	/* Brings the rest of the dividend in one bit at a time, from the top, and subtracts the divisor whenever it fits. */
	quotient.low = 0;
	quotient.high = 0;
	rest.low = 0;
	rest.high = 0;
	for (bit = lead;
	     bit < 128;
	     bit++) {
		/* Shifts the next top bit of the dividend into the remainder, and a zero into the quotient. */
		rest.high = (rest.high << 1) | (rest.low >> 63);
		rest.low = (rest.low << 1) | (numerator.high >> 63);
		numerator.high = (numerator.high << 1) | (numerator.low >> 63);
		numerator.low <<= 1;
		quotient.high = (quotient.high << 1) | (quotient.low >> 63);
		quotient.low <<= 1;

		/* Takes the divisor out of the remainder when it fits. */
		if (rt_u128_cmp(rest, denominator) >= 0) {
			rest = rt_u128_sub(rest, denominator);
			quotient.low |= 1;
		}
	}

	/* Hands the remainder back when the caller wants it. */
	if (remainder != NULL)
		*remainder = rest;

	/* Reports the quotient. */
	return quotient;
}

#endif

/*
 * Multiplies two 32-bit values into a full 64-bit product from 16-bit pieces.
 */
static uint64_t
multiply_halves(
	uint32_t left,
	uint32_t right)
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
	uint32_t product_high;
	uint64_t product;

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
	product_high = high_high + (low_high >> 16) + (high_low >> 16) + (middle >> 16);

	/* Joins the halves. */
	product = product_high;
	product <<= 32;
	product |= product_low;

	/* Reports the product. */
	return product;
}

/*
 * Multiplies two 64-bit values into a full 128-bit product.
 *
 * Returns the low half and stores the high half through the pointer.
 */
static uint64_t
multiply_wide(
	uint64_t left,
	uint64_t right,
	uint64_t *high)
{
	uint32_t left_low;
	uint32_t left_high;
	uint32_t right_low;
	uint32_t right_high;
	uint64_t low_low;
	uint64_t low_high;
	uint64_t high_low;
	uint64_t high_high;
	uint64_t middle;
	uint64_t product_low;
	uint64_t product_high;

	/* Splits each factor into 32-bit halves. */
	left_low = (uint32_t)(left & LOW_WORD_MASK);
	left_high = (uint32_t)(left >> 32);
	right_low = (uint32_t)(right & LOW_WORD_MASK);
	right_high = (uint32_t)(right >> 32);

	/* Multiplies every pair of halves into a 64-bit product. */
	low_low = multiply_halves(left_low, right_low);
	low_high = multiply_halves(left_low, right_high);
	high_low = multiply_halves(left_high, right_low);
	high_high = multiply_halves(left_high, right_high);

	/* Adds up the pieces that land in the bits just above the lowest 32; the sum cannot overflow 64 bits. */
	middle = (low_low >> 32) + (low_high & LOW_WORD_MASK) + (high_low & LOW_WORD_MASK);

	/* Builds the two 64-bit halves of the product; the carry out of the middle sum goes up. */
	product_low = (low_low & LOW_WORD_MASK) | (middle << 32);
	product_high = high_high + (low_high >> 32) + (high_low >> 32) + (middle >> 32);

	/* Hands the high half back through the pointer. */
	*high = product_high;

	/* Reports the low half. */
	return product_low;
}
