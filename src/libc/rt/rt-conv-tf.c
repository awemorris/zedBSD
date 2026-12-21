/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The compiler runtime's conversions between 128-bit integers and the IEEE 754 binary128 type (long double on arm64 and
 * riscv64).
 *
 * Nothing here performs a floating-point operation.  A conversion to the type rounds the integer into the sixteen bytes of
 * the format and copies them in.  A conversion from the type copies the sixteen bytes out, reads the sign, the exponent and
 * the fraction, and builds the integer from them.
 *
 * The format has a sign bit, a 15-bit exponent with a bias of 16383 and a 112-bit fraction below an implied leading bit; the
 * bytes are stored least significant first.  The fraction of a value is cut off toward zero.  A value outside the range of
 * the integer type gives the nearest end of the range, and a NaN gives zero.  An unsigned result of a negative value is
 * zero.
 *
 * Values referenced: IEEE 754-2019 3.4 (the binary128 interchange format) and 4.3.1 (rounding to nearest, ties to even);
 * the names and types of the routines of the GCC manual "The GCC low-level runtime library", the section "Soft float
 * library routines".
 *
 * This file is a member of libzedbsd-builtins.a, which the system's C
 * compiler and the zedBSD compiler both build and link.
 */

#include <stdint.h>

#include "rt.h"

/*
 * An ISO C translation unit holds at least one declaration, and on a target without the binary128 type the rest of this file
 * is left out.
 */
typedef int rt_conv_tf_unit;

#if RT_HAS_TF && RT_BUILD_128

/* Fails to compile when the type has no room for the sixteen bytes of the format. */
typedef char rt_tf_size_check[(sizeof(rt_tf) >= 16) ? 1 : -1];

/* The exponent bias of binary128, and the stored exponent that means infinity or NaN. */
#define TF_BIAS 16383
#define TF_MAX_EXPONENT 0x7FFF

/* The place of the leading bit of the 113-bit significand: bit 112, which is bit 48 of the high half. */
#define TF_LEADING_BIT_HIGH UINT64_C(0x0001000000000000)

/* The bits of the high half that belong to the fraction. */
#define TF_FRACTION_MASK_HIGH UINT64_C(0x0000FFFFFFFFFFFF)

/* The weight of the leading bit of the significand, as a power of two. */
#define TF_LEADING_WEIGHT 112

/* The place of the stored exponent in the high half. */
#define TF_EXPONENT_SHIFT 48

/* The sign bit of the high half of a 128-bit value. */
#define SIGN_BIT_64 UINT64_C(0x8000000000000000)

/*
 * What a binary128 value is, as far as a conversion to an integer cares.
 */
enum tf_kind {
	TF_FINITE,	/* a number, a zero or a subnormal number */
	TF_INFINITY,	/* positive or negative infinity */
	TF_NAN		/* not a number */
};

/*
 * A binary128 value taken apart.
 *
 * It lives on the stack of the conversion that makes it.  The exponent is the unbiased one, and is below zero for a value
 * below one in size.  The significand holds the leading bit at bit 112.
 */
struct tf_value {
	enum tf_kind kind;
	int negative;
	int exponent;
	struct rt_u128 significand;
};

/* The functions of this file as the compiler calls them. */
rt_tf __floattitf(rt_ti value);
rt_tf __floatuntitf(rt_tu value);
rt_ti __fixtfti(rt_tf value);
rt_tu __fixunstfti(rt_tf value);

/* Forward declarations. */
static struct rt_u128 split_signed(rt_ti value);
static rt_ti join_signed(struct rt_u128 value);
static struct rt_u128 sign_magnitude(struct rt_u128 value, int *negative);
static int top_bit(struct rt_u128 value);
static struct rt_u128 pack_binary128(int negative, struct rt_u128 magnitude);
static rt_tf tf_from_bits(struct rt_u128 bits);
static struct tf_value decode_tf(rt_tf value);
static struct rt_u128 magnitude_128(const struct tf_value *decoded);

/*
 * Converts a signed 128-bit integer to the binary128 type.
 */
rt_tf
__floattitf(
	rt_ti value)
{
	struct rt_u128 magnitude;
	struct rt_u128 bits;
	int negative;

	/* Takes the sign and the size of the integer apart. */
	magnitude = sign_magnitude(split_signed(value), &negative);

	/* Rounds them into the bits of the type. */
	bits = pack_binary128(negative, magnitude);

	/* Reports the value. */
	return tf_from_bits(bits);
}

/*
 * Converts an unsigned 128-bit integer to the binary128 type.
 */
rt_tf
__floatuntitf(
	rt_tu value)
{
	struct rt_u128 bits;

	/* Rounds the integer into the bits of the type. */
	bits = pack_binary128(0, rt_u128_from_tu(value));

	/* Reports the value. */
	return tf_from_bits(bits);
}

/*
 * Converts the binary128 type to a signed 128-bit integer, cutting off the fraction.
 */
rt_ti
__fixtfti(
	rt_tf value)
{
	struct tf_value decoded;
	struct rt_u128 result;
	int out_of_range;

	/* Takes the value apart. */
	decoded = decode_tf(value);

	/* A number that is not a number gives zero. */
	result.low = 0;
	result.high = 0;
	if (decoded.kind == TF_NAN)
		return join_signed(result);

	/* An infinity, and a magnitude of 2^127 or more, give the end of the range of the sign. */
	out_of_range = 0;
	if (decoded.kind == TF_INFINITY)
		out_of_range = 1;
	if (decoded.exponent >= 127)
		out_of_range = 1;
	if (out_of_range != 0) {
		if (decoded.negative != 0) {
			result.high = SIGN_BIT_64;
		} else {
			result.low = UINT64_MAX;
			result.high = ~SIGN_BIT_64;
		}

		return join_signed(result);
	}

	/* Cuts the fraction off and negates the magnitude of a negative value. */
	result = magnitude_128(&decoded);
	if (decoded.negative != 0)
		result = rt_u128_neg(result);

	/* Reports the integer. */
	return join_signed(result);
}

/*
 * Converts the binary128 type to an unsigned 128-bit integer, cutting off the fraction.
 */
rt_tu
__fixunstfti(
	rt_tf value)
{
	struct tf_value decoded;
	struct rt_u128 result;
	int out_of_range;

	/* A number that is not a number gives zero, and so does every negative value. */
	decoded = decode_tf(value);
	result.low = 0;
	result.high = 0;
	if (decoded.kind == TF_NAN)
		return rt_tu_from_u128(result);
	if (decoded.negative != 0)
		return rt_tu_from_u128(result);

	/* An infinity, and a magnitude of 2^128 or more, give the largest value. */
	out_of_range = 0;
	if (decoded.kind == TF_INFINITY)
		out_of_range = 1;
	if (decoded.exponent >= 128)
		out_of_range = 1;
	if (out_of_range != 0) {
		result.low = UINT64_MAX;
		result.high = UINT64_MAX;

		return rt_tu_from_u128(result);
	}

	/* Cuts the fraction off. */
	return rt_tu_from_u128(magnitude_128(&decoded));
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
 * Reports the size of a signed value as an unsigned number, and whether it was negative.
 */
static struct rt_u128
sign_magnitude(
	struct rt_u128 value,
	int *negative)
{
	struct rt_u128 result;

	/* A negative value is negated in unsigned arithmetic, which holds the most negative value too. */
	result = value;
	*negative = 0;
	if ((value.high & SIGN_BIT_64) != 0) {
		result = rt_u128_neg(value);
		*negative = 1;
	}

	/* Reports the size. */
	return result;
}

/*
 * Reports the place of the highest set bit of a value that is not zero, counted from zero at the lowest bit.
 */
static int
top_bit(
	struct rt_u128 value)
{
	uint64_t half;
	int base;
	int place;

	/* Looks in the high half when it has a bit set, and in the low half otherwise. */
	half = value.low;
	base = 0;
	if (value.high != 0) {
		half = value.high;
		base = 64;
	}

	/* Finds the highest set bit of the half by testing from the top. */
	place = 63;
	while (place > 0 && ((half >> place) & 1) == 0)
		place--;

	/* Reports the place. */
	return base + place;
}

/*
 * Rounds a magnitude into the bit pattern of a binary128 value with the given sign.
 *
 * The result is the nearest representable value, a tie going to the one whose last bit is even.  A magnitude of zero gives
 * positive zero whatever the sign.  Every 128-bit magnitude is far below the largest exponent, so there is no overflow.
 */
static struct rt_u128
pack_binary128(
	int negative,
	struct rt_u128 magnitude)
{
	struct rt_u128 result;
	struct rt_u128 significand;
	struct rt_u128 remainder;
	struct rt_u128 half;
	struct rt_u128 one;
	int top;
	int order;
	unsigned int drop;

	/* A zero has no exponent to find. */
	result.low = 0;
	result.high = 0;
	if (magnitude.low == 0 && magnitude.high == 0)
		return result;

	/* Finds the weight of the leading bit of the magnitude. */
	top = top_bit(magnitude);
	one.low = 1;
	one.high = 0;

	/* A magnitude that fits the 113 bits of the significand is exact: it is shifted up to put its leading bit in place. */
	if (top <= TF_LEADING_WEIGHT) {
		significand = rt_u128_shl(magnitude, (unsigned int)(TF_LEADING_WEIGHT - top));
	} else {
		/* A larger magnitude drops its low bits, and keeps the rest. */
		drop = (unsigned int)(top - TF_LEADING_WEIGHT);
		significand = rt_u128_lshr(magnitude, drop);
		remainder = rt_u128_sub(magnitude, rt_u128_shl(significand, drop));
		half = rt_u128_shl(one, drop - 1);

		/* Rounds up above half, and on a tie when the kept bits are odd. */
		order = rt_u128_cmp(remainder, half);
		if (order > 0)
			significand = rt_u128_add(significand, one);
		else if (order == 0 && (significand.low & 1) != 0)
			significand = rt_u128_add(significand, one);

		/* A carry out of the 113 bits leaves a power of two, which has one more weight and the same fraction of zero. */
		if (significand.high >= (TF_LEADING_BIT_HIGH << 1)) {
			significand = rt_u128_lshr(significand, 1);
			top++;
		}
	}

	/* Drops the leading bit, which the format implies, and adds the stored exponent and the sign. */
	result.low = significand.low;
	result.high = significand.high & TF_FRACTION_MASK_HIGH;
	result.high = result.high | ((uint64_t)(top + TF_BIAS) << TF_EXPONENT_SHIFT);
	if (negative != 0)
		result.high = result.high | SIGN_BIT_64;

	/* Reports the bit pattern. */
	return result;
}

/*
 * Reports the binary128 value that has the bit pattern.
 */
static rt_tf
tf_from_bits(
	struct rt_u128 bits)
{
	union {
		rt_tf value;
		unsigned char bytes[sizeof(rt_tf)];
	} holder;
	size_t index;

	/* Clears the whole storage. */
	for (index = 0;
	     index < sizeof(holder.bytes);
	     index++)
		holder.bytes[index] = 0;

	/* Stores the low half and then the high half, least significant byte first. */
	for (index = 0;
	     index < 8;
	     index++)
		holder.bytes[index] = (unsigned char)((bits.low >> (8 * index)) & 0xFF);
	for (index = 0;
	     index < 8;
	     index++)
		holder.bytes[8 + index] = (unsigned char)((bits.high >> (8 * index)) & 0xFF);

	/* Reports the value. */
	return holder.value;
}

/*
 * Takes a binary128 value apart.
 */
static struct tf_value
decode_tf(
	rt_tf value)
{
	union {
		rt_tf value;
		unsigned char bytes[sizeof(rt_tf)];
	} holder;
	struct tf_value decoded;
	uint64_t low;
	uint64_t high;
	uint64_t stored_exponent;
	int index;

	/* Copies the value out. */
	holder.value = value;

	/* Reads the low half and the high half, least significant byte first. */
	low = 0;
	for (index = 7;
	     index >= 0;
	     index--)
		low = (low << 8) | holder.bytes[index];
	high = 0;
	for (index = 7;
	     index >= 0;
	     index--)
		high = (high << 8) | holder.bytes[8 + index];

	/* Splits the high half into the sign, the stored exponent and the top of the fraction. */
	decoded.negative = 0;
	if ((high & SIGN_BIT_64) != 0)
		decoded.negative = 1;
	stored_exponent = (high >> TF_EXPONENT_SHIFT) & TF_MAX_EXPONENT;
	decoded.significand.low = low;
	decoded.significand.high = high & TF_FRACTION_MASK_HIGH;
	decoded.kind = TF_FINITE;
	decoded.exponent = (int)stored_exponent - TF_BIAS;

	/* The largest stored exponent is an infinity when the fraction is zero, and a NaN otherwise. */
	if (stored_exponent == TF_MAX_EXPONENT) {
		decoded.kind = TF_NAN;
		if (decoded.significand.low == 0 && decoded.significand.high == 0)
			decoded.kind = TF_INFINITY;

		return decoded;
	}

	/* A zero stored exponent is a zero or a subnormal number, below one in size whatever the fraction. */
	if (stored_exponent == 0) {
		decoded.exponent = -1;

		return decoded;
	}

	/* A normal number has the leading bit implied. */
	decoded.significand.high = decoded.significand.high | TF_LEADING_BIT_HIGH;

	/* Reports the value taken apart. */
	return decoded;
}

/*
 * Reports the size of a finite binary128 value below 2^128, with the fraction cut off.
 *
 * A value below one gives zero.
 */
static struct rt_u128
magnitude_128(
	const struct tf_value *decoded)
{
	struct rt_u128 result;
	int shift;

	/* A value below one in size is cut off to zero. */
	result.low = 0;
	result.high = 0;
	if (decoded->exponent < 0)
		return result;

	/* The leading bit stands for 2^112 in the significand, so the shift is the exponent less 112. */
	result = decoded->significand;
	shift = decoded->exponent - TF_LEADING_WEIGHT;
	if (shift >= 0)
		result = rt_u128_shl(result, (unsigned int)shift);
	else
		result = rt_u128_lshr(result, (unsigned int)(-shift));

	/* Reports the size. */
	return result;
}

#endif
