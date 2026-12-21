/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Rounding of an integer into the bit pattern of a floating-point number.
 *
 * The conversion from an integer to a floating-point type is written on the
 * integer's sign and magnitude and produces the bits of the result, so the
 * code never performs a floating-point operation and never asks the compiler
 * for a conversion that would call back into the runtime.  The rounding is to
 * the nearest representable value with a tie going to the value whose last
 * bit is even (IEEE 754-2019 4.3.1), whatever the rounding mode of the
 * running program is.
 *
 * The helpers work on the two-half type with their own shifts, because the
 * conversion from a 64-bit integer to the x87 type is also built for a
 * target with 32-bit registers, where the 128-bit helpers of the integer
 * files do not exist.
 *
 * This file is a member of libzedbsd-builtins.a, which the system's C
 * compiler and the zedBSD compiler both build and link.
 */

#include <stdint.h>

#include "rt.h"

/* The number of bits of the significand of IEEE 754 binary32, with its leading bit. */
#define BINARY32_PRECISION 24

/* The number of bits of the significand of IEEE 754 binary64, with its leading bit. */
#define BINARY64_PRECISION 53

/* The number of bits of the significand of the x87 extended type, which stores its leading bit. */
#define X87_PRECISION 64

/* The exponent bias of binary32, and the stored exponent that means infinity. */
#define BINARY32_BIAS 127
#define BINARY32_INFINITY_EXPONENT 255

/* The exponent bias of binary64. */
#define BINARY64_BIAS 1023

/* The exponent bias of the x87 extended type. */
#define X87_BIAS 16383

/* Forward declarations. */
static int bit_length_64(uint64_t value);
static int bit_length(struct rt_u128 value);
static struct rt_u128 shift_left(struct rt_u128 value, int count);
static struct rt_u128 shift_right(struct rt_u128 value, int count);
static struct rt_u128 subtract(struct rt_u128 left, struct rt_u128 right);
static int compare(struct rt_u128 left, struct rt_u128 right);
static uint64_t round_significand(struct rt_u128 magnitude, int precision, int *exponent);

/*
 * Packs a sign and a magnitude into the bits of an IEEE 754 binary32 number.
 *
 * A magnitude that rounds to 2^128 or more does not fit and gives infinity.
 */
uint32_t
rt_pack_binary32(
	int negative,
	struct rt_u128 magnitude)
{
	uint64_t significand;
	uint32_t bits;
	int exponent;
	int stored_exponent;

	/* Zero has no leading bit to find, and gives positive zero. */
	if (magnitude.low == 0) {
		if (magnitude.high == 0)
			return 0;
	}

	/* Rounds the magnitude to the 24 bits binary32 keeps. */
	significand = round_significand(magnitude, BINARY32_PRECISION, &exponent);

	/* Biases the exponent. */
	stored_exponent = exponent + BINARY32_BIAS;

	/* Builds infinity for a value that rounded past the largest finite number, or the number itself. */
	if (stored_exponent >= BINARY32_INFINITY_EXPONENT) {
		bits = (uint32_t)BINARY32_INFINITY_EXPONENT << 23;
	} else {
		bits = (uint32_t)stored_exponent << 23;
		bits |= (uint32_t)significand & UINT32_C(0x7FFFFF);
	}

	/* Sets the sign. */
	if (negative != 0)
		bits |= UINT32_C(0x80000000);

	/* Reports the bits. */
	return bits;
}

/*
 * Packs a sign and a magnitude into the bits of an IEEE 754 binary64 number.
 */
uint64_t
rt_pack_binary64(
	int negative,
	struct rt_u128 magnitude)
{
	uint64_t significand;
	uint64_t bits;
	int exponent;

	/* Zero has no leading bit to find, and gives positive zero. */
	if (magnitude.low == 0) {
		if (magnitude.high == 0)
			return 0;
	}

	/* Rounds the magnitude to the 53 bits binary64 keeps.  The largest exponent, 128, always fits. */
	significand = round_significand(magnitude, BINARY64_PRECISION, &exponent);

	/* Joins the biased exponent and the significand without its leading bit. */
	bits = (uint64_t)(exponent + BINARY64_BIAS) << 52;
	bits |= significand & UINT64_C(0xFFFFFFFFFFFFF);

	/* Sets the sign. */
	if (negative != 0)
		bits |= UINT64_C(0x8000000000000000);

	/* Reports the bits. */
	return bits;
}

/*
 * Packs a sign and a magnitude into the ten bytes of an x87 extended precision number.
 *
 * The bytes are the 64-bit significand with its leading bit stored, least
 * significant byte first, then the sign and the 15-bit exponent as a 16-bit
 * value, least significant byte first.
 */
void
rt_pack_x87(
	int negative,
	struct rt_u128 magnitude,
	unsigned char out[10])
{
	uint64_t significand;
	unsigned int sign_exponent;
	int exponent;
	int index;

	/* Zero has no leading bit to find, and gives positive zero. */
	if (magnitude.low == 0) {
		if (magnitude.high == 0) {
			for (index = 0;
			     index < 10;
			     index++)
				out[index] = 0;

			return;
		}
	}

	/* Rounds the magnitude to the 64 bits the type keeps.  The largest exponent, 128, always fits. */
	significand = round_significand(magnitude, X87_PRECISION, &exponent);

	/* Joins the sign and the biased exponent. */
	sign_exponent = (unsigned int)(exponent + X87_BIAS);
	if (negative != 0)
		sign_exponent |= 0x8000u;

	/* Stores the significand, least significant byte first. */
	for (index = 0;
	     index < 8;
	     index++)
		out[index] = (unsigned char)((significand >> (8 * index)) & 0xFF);

	/* Stores the sign and the exponent. */
	out[8] = (unsigned char)(sign_exponent & 0xFF);
	out[9] = (unsigned char)((sign_exponent >> 8) & 0xFF);
}

/*
 * Rounds a nonzero magnitude to a significand of the given number of bits.
 *
 * The significand returned has its top bit (bit precision - 1) set, and the
 * exponent stored through the pointer is that of the rounded value: the
 * position of its leading bit.  The precision is at most 64.
 */
static uint64_t
round_significand(
	struct rt_u128 magnitude,
	int precision,
	int *exponent)
{
	struct rt_u128 dropped;
	struct rt_u128 half;
	struct rt_u128 kept;
	struct rt_u128 one;
	uint64_t all_ones;
	uint64_t significand;
	int length;
	int drop;
	int order;
	int round_up;

	/* Finds how many bits the magnitude has. */
	length = bit_length(magnitude);

	/* A magnitude that fits in the precision is exact and only needs its leading bit moved to the top. */
	if (length <= precision) {
		significand = magnitude.low << (precision - length);
		*exponent = length - 1;

		return significand;
	}

	/* Keeps the top bits and works out the bits below them. */
	drop = length - precision;
	kept = shift_right(magnitude, drop);
	significand = kept.low;
	dropped = subtract(magnitude, shift_left(kept, drop));

	/* Compares the bits below with one half of the last kept bit's weight. */
	one.low = 1;
	one.high = 0;
	half = shift_left(one, drop - 1);
	order = compare(dropped, half);

	/* Rounds up when above one half, and when exactly one half and the kept bits are odd. */
	round_up = 0;
	if (order > 0) {
		round_up = 1;
	} else if (order == 0) {
		if ((significand & 1) != 0)
			round_up = 1;
	}

	/* Adds one in the last place, carrying into a longer value when every kept bit is set. */
	all_ones = UINT64_MAX;
	if (precision < 64)
		all_ones = (UINT64_C(1) << precision) - 1;
	if (round_up != 0) {
		if (significand == all_ones) {
			significand = UINT64_C(1) << (precision - 1);
			length++;
		} else {
			significand++;
		}
	}

	/* Reports the significand and the exponent. */
	*exponent = length - 1;

	return significand;
}

/*
 * Reports how many bits are needed to hold a 64-bit value, 0 for zero.
 */
static int
bit_length_64(
	uint64_t value)
{
	int length;

	/* Halves the range of the leading bit each step. */
	length = 0;
	if ((value >> 32) != 0) {
		length += 32;
		value >>= 32;
	}
	if ((value >> 16) != 0) {
		length += 16;
		value >>= 16;
	}
	if ((value >> 8) != 0) {
		length += 8;
		value >>= 8;
	}
	if ((value >> 4) != 0) {
		length += 4;
		value >>= 4;
	}
	if ((value >> 2) != 0) {
		length += 2;
		value >>= 2;
	}
	if ((value >> 1) != 0) {
		length += 1;
		value >>= 1;
	}

	/* What is left is 0 or 1. */
	length += (int)value;

	/* Reports the length. */
	return length;
}

/*
 * Reports how many bits are needed to hold a 128-bit value, 0 for zero.
 */
static int
bit_length(
	struct rt_u128 value)
{
	/* The high half decides when it is not empty. */
	if (value.high != 0)
		return 64 + bit_length_64(value.high);

	/* Otherwise the low half does. */
	return bit_length_64(value.low);
}

/*
 * Shifts a 128-bit value left by 0 to 127 bits.
 */
static struct rt_u128
shift_left(
	struct rt_u128 value,
	int count)
{
	struct rt_u128 result;

	/* A zero count leaves the value alone, and avoids a shift by the full word below. */
	if (count == 0)
		return value;

	/* A count of a word or more moves the low half into the high half. */
	if (count >= 64) {
		result.high = value.low << (count - 64);
		result.low = 0;

		return result;
	}

	/* A smaller count carries the top bits of the low half into the high half. */
	result.high = (value.high << count) | (value.low >> (64 - count));
	result.low = value.low << count;

	/* Reports the shifted value. */
	return result;
}

/*
 * Shifts a 128-bit value right by 0 to 127 bits, filling with zeros.
 */
static struct rt_u128
shift_right(
	struct rt_u128 value,
	int count)
{
	struct rt_u128 result;

	/* A zero count leaves the value alone, and avoids a shift by the full word below. */
	if (count == 0)
		return value;

	/* A count of a word or more moves the high half into the low half. */
	if (count >= 64) {
		result.low = value.high >> (count - 64);
		result.high = 0;

		return result;
	}

	/* A smaller count carries the bottom bits of the high half into the low half. */
	result.low = (value.low >> count) | (value.high << (64 - count));
	result.high = value.high >> count;

	/* Reports the shifted value. */
	return result;
}

/*
 * Subtracts one 128-bit value from another, which must not be larger.
 */
static struct rt_u128
subtract(
	struct rt_u128 left,
	struct rt_u128 right)
{
	struct rt_u128 result;

	/* Subtracts the halves, taking a borrow from the high half when the low half runs short. */
	result.low = left.low - right.low;
	result.high = left.high - right.high;
	if (left.low < right.low)
		result.high--;

	/* Reports the difference. */
	return result;
}

/*
 * Compares two unsigned 128-bit values and reports -1, 0 or 1.
 */
static int
compare(
	struct rt_u128 left,
	struct rt_u128 right)
{
	/* The high halves decide first. */
	if (left.high < right.high)
		return -1;
	if (left.high > right.high)
		return 1;

	/* Equal high halves leave the low halves. */
	if (left.low < right.low)
		return -1;
	if (left.low > right.low)
		return 1;

	/* Every bit is equal. */
	return 0;
}
