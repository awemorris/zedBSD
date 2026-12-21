/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The compiler runtime's conversions between a 128-bit integer and a float
 * or a double.
 *
 * Only targets with 64-bit registers have these.  Nothing here performs a
 * floating-point operation.  A conversion to a floating-point type rounds the
 * integer into the bits of the result (rt_pack_binary32 and rt_pack_binary64)
 * and copies them into the type.  A conversion from a floating-point type
 * copies the bits out, reads the sign, the exponent and the significand, and
 * builds the integer from them.
 *
 * The fraction of a value is cut off toward zero.  A value outside the range
 * of the integer type gives the nearest end of the range, and a NaN gives
 * zero.  An unsigned result of a negative value is zero.
 *
 * Values referenced: IEEE 754-2019 3.4 (the bit layout of binary32 and
 * binary64), 4.3.1 (round to nearest, ties to even) and 5.4.1 (the
 * conversion to an integer).
 *
 * This file is a member of libzedbsd-builtins.a, which the system's C
 * compiler and the zedBSD compiler both build and link.
 */

#include <stdint.h>

#include "rt.h"

#if RT_BUILD_128

/* The number of bits of the significand of IEEE 754 binary32, with its leading bit. */
#define BINARY32_PRECISION 24

/* The number of bits of the significand of IEEE 754 binary64, with its leading bit. */
#define BINARY64_PRECISION 53

/* The widths of the stored exponent of the two formats. */
#define BINARY32_EXPONENT_BITS 8
#define BINARY64_EXPONENT_BITS 11

/* The sign bit of the high half of a 128-bit value. */
#define SIGN_BIT_64 UINT64_C(0x8000000000000000)

/*
 * What a floating-point value is, as far as a conversion to an integer cares.
 *
 * A finite value, a zero and a value below one in size all come out as a
 * magnitude, so only the two values with no magnitude need a name of their own.
 */
enum value_kind {
	VALUE_FINITE,	/* the magnitude field is the value cut off toward zero */
	VALUE_HUGE,	/* a magnitude of 2^128 or more, or an infinity */
	VALUE_NAN	/* not a number */
};

/*
 * A floating-point value taken apart.
 *
 * It lives on the stack of the conversion that makes it.
 */
struct decoded_value {
	enum value_kind kind;
	int negative;
	struct rt_u128 magnitude;
};

/* The functions of this file as the compiler calls them. */
float __floattisf(rt_ti value);
double __floattidf(rt_ti value);
float __floatuntisf(rt_tu value);
double __floatuntidf(rt_tu value);
rt_ti __fixsfti(float value);
rt_ti __fixdfti(double value);
rt_tu __fixunssfti(float value);
rt_tu __fixunsdfti(double value);

/* Forward declarations. */
static struct rt_u128 split_signed(rt_ti value);
static rt_ti join_signed(struct rt_u128 value);
static struct rt_u128 sign_magnitude(struct rt_u128 value, int *negative);
static float float_from_bits(uint32_t bits);
static uint32_t bits_from_float(float value);
static double double_from_bits(uint64_t bits);
static uint64_t bits_from_double(double value);
static struct decoded_value decode_binary(uint64_t bits, int precision, int exponent_bits);
static struct rt_u128 saturate_signed(const struct decoded_value *decoded);
static struct rt_u128 saturate_unsigned(const struct decoded_value *decoded);

/*
 * Converts a signed 128-bit integer to a float.
 */
float
__floattisf(
	rt_ti value)
{
	struct rt_u128 magnitude;
	uint32_t bits;
	int negative;

	/* Takes the sign and the size of the integer apart. */
	magnitude = sign_magnitude(split_signed(value), &negative);

	/* Rounds them into the bits of a float. */
	bits = rt_pack_binary32(negative, magnitude);

	/* Reports the float. */
	return float_from_bits(bits);
}

/*
 * Converts a signed 128-bit integer to a double.
 */
double
__floattidf(
	rt_ti value)
{
	struct rt_u128 magnitude;
	uint64_t bits;
	int negative;

	/* Takes the sign and the size of the integer apart. */
	magnitude = sign_magnitude(split_signed(value), &negative);

	/* Rounds them into the bits of a double. */
	bits = rt_pack_binary64(negative, magnitude);

	/* Reports the double. */
	return double_from_bits(bits);
}

/*
 * Converts an unsigned 128-bit integer to a float.
 */
float
__floatuntisf(
	rt_tu value)
{
	uint32_t bits;

	/* Rounds the integer into the bits of a float. */
	bits = rt_pack_binary32(0, rt_u128_from_tu(value));

	/* Reports the float. */
	return float_from_bits(bits);
}

/*
 * Converts an unsigned 128-bit integer to a double.
 */
double
__floatuntidf(
	rt_tu value)
{
	uint64_t bits;

	/* Rounds the integer into the bits of a double. */
	bits = rt_pack_binary64(0, rt_u128_from_tu(value));

	/* Reports the double. */
	return double_from_bits(bits);
}

/*
 * Converts a float to a signed 128-bit integer, cutting off the fraction.
 */
rt_ti
__fixsfti(
	float value)
{
	struct decoded_value decoded;

	/* Takes the float apart and converts it. */
	decoded = decode_binary(bits_from_float(value), BINARY32_PRECISION, BINARY32_EXPONENT_BITS);

	/* Reports the integer. */
	return join_signed(saturate_signed(&decoded));
}

/*
 * Converts a double to a signed 128-bit integer, cutting off the fraction.
 */
rt_ti
__fixdfti(
	double value)
{
	struct decoded_value decoded;

	/* Takes the double apart and converts it. */
	decoded = decode_binary(bits_from_double(value), BINARY64_PRECISION, BINARY64_EXPONENT_BITS);

	/* Reports the integer. */
	return join_signed(saturate_signed(&decoded));
}

/*
 * Converts a float to an unsigned 128-bit integer, cutting off the fraction.
 */
rt_tu
__fixunssfti(
	float value)
{
	struct decoded_value decoded;

	/* Takes the float apart and converts it. */
	decoded = decode_binary(bits_from_float(value), BINARY32_PRECISION, BINARY32_EXPONENT_BITS);

	/* Reports the integer. */
	return rt_tu_from_u128(saturate_unsigned(&decoded));
}

/*
 * Converts a double to an unsigned 128-bit integer, cutting off the fraction.
 */
rt_tu
__fixunsdfti(
	double value)
{
	struct decoded_value decoded;

	/* Takes the double apart and converts it. */
	decoded = decode_binary(bits_from_double(value), BINARY64_PRECISION, BINARY64_EXPONENT_BITS);

	/* Reports the integer. */
	return rt_tu_from_u128(saturate_unsigned(&decoded));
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
 * Reports a float with the given bit pattern.
 */
static float
float_from_bits(
	uint32_t bits)
{
	union {
		float value;
		uint32_t bits;
	} holder;

	/* Copies the bits into the float through a union, which the compiler may do inline or with a block copy. */
	holder.bits = bits;

	/* Reports the float. */
	return holder.value;
}

/*
 * Reports the bit pattern of a float.
 */
static uint32_t
bits_from_float(
	float value)
{
	union {
		float value;
		uint32_t bits;
	} holder;

	/* Copies the float out through a union, which the compiler may do inline or with a block copy. */
	holder.value = value;

	/* Reports the bits. */
	return holder.bits;
}

/*
 * Reports a double with the given bit pattern.
 */
static double
double_from_bits(
	uint64_t bits)
{
	union {
		double value;
		uint64_t bits;
	} holder;

	/* Copies the bits into the double through a union, which the compiler may do inline or with a block copy. */
	holder.bits = bits;

	/* Reports the double. */
	return holder.value;
}

/*
 * Reports the bit pattern of a double.
 */
static uint64_t
bits_from_double(
	double value)
{
	union {
		double value;
		uint64_t bits;
	} holder;

	/* Copies the double out through a union, which the compiler may do inline or with a block copy. */
	holder.value = value;

	/* Reports the bits. */
	return holder.bits;
}

/*
 * Takes the bits of a binary32 or binary64 number apart.
 *
 * A finite value gets its size cut off toward zero.  A value below one, a
 * zero and a subnormal number all give a size of zero.
 */
static struct decoded_value
decode_binary(
	uint64_t bits,
	int precision,
	int exponent_bits)
{
	struct decoded_value decoded;
	uint64_t fraction;
	uint64_t significand;
	int fraction_bits;
	int stored_exponent;
	int exponent;
	int bias;
	int shift;

	/* Starts with a zero magnitude. */
	decoded.kind = VALUE_FINITE;
	decoded.negative = 0;
	decoded.magnitude.low = 0;
	decoded.magnitude.high = 0;

	/* Cuts the bits into the sign, the stored exponent and the fraction. */
	fraction_bits = precision - 1;
	fraction = bits & ((UINT64_C(1) << fraction_bits) - 1);
	stored_exponent = (int)((bits >> fraction_bits) & ((UINT64_C(1) << exponent_bits) - 1));
	if (((bits >> (fraction_bits + exponent_bits)) & 1) != 0)
		decoded.negative = 1;
	bias = (1 << (exponent_bits - 1)) - 1;

	/* The largest stored exponent means infinity, or not a number with a nonzero fraction. */
	if (stored_exponent == (1 << exponent_bits) - 1) {
		decoded.kind = VALUE_HUGE;
		if (fraction != 0)
			decoded.kind = VALUE_NAN;

		return decoded;
	}

	/* A zero stored exponent is a zero or a subnormal number, both below one in size. */
	if (stored_exponent == 0)
		return decoded;

	/* A value below one in size is cut off to zero. */
	exponent = stored_exponent - bias;
	if (exponent < 0)
		return decoded;

	/* A value of 2^128 or more does not fit any integer type this file converts to. */
	if (exponent >= 128) {
		decoded.kind = VALUE_HUGE;

		return decoded;
	}

	/*
	 * Scales the significand, with its leading bit restored, by two to the
	 * exponent less the position of the point.  A negative shift drops the
	 * fraction.
	 */
	significand = fraction | (UINT64_C(1) << fraction_bits);
	decoded.magnitude.low = significand;
	shift = exponent - fraction_bits;
	if (shift >= 0)
		decoded.magnitude = rt_u128_shl(decoded.magnitude, (unsigned)shift);
	else
		decoded.magnitude = rt_u128_lshr(decoded.magnitude, (unsigned)(-shift));

	/* Reports the value taken apart. */
	return decoded;
}

/*
 * Makes the signed 128-bit result of a decoded value, saturating at the ends of the range.
 */
static struct rt_u128
saturate_signed(
	const struct decoded_value *decoded)
{
	struct rt_u128 result;
	int out_of_range;

	/* A number that is not a number gives zero. */
	result.low = 0;
	result.high = 0;
	if (decoded->kind == VALUE_NAN)
		return result;

	/* A magnitude of 2^127 or more is out of range, and gives the end of the range of its sign. */
	out_of_range = 0;
	if (decoded->kind == VALUE_HUGE)
		out_of_range = 1;
	if ((decoded->magnitude.high & SIGN_BIT_64) != 0)
		out_of_range = 1;
	if (out_of_range != 0) {
		if (decoded->negative != 0) {
			result.high = SIGN_BIT_64;
		} else {
			result.low = UINT64_MAX;
			result.high = ~SIGN_BIT_64;
		}

		return result;
	}

	/* Negates the magnitude of a negative value. */
	result = decoded->magnitude;
	if (decoded->negative != 0)
		result = rt_u128_neg(result);

	/* Reports the result. */
	return result;
}

/*
 * Makes the unsigned 128-bit result of a decoded value, saturating at the ends of the range.
 */
static struct rt_u128
saturate_unsigned(
	const struct decoded_value *decoded)
{
	struct rt_u128 result;

	/* A number that is not a number gives zero, and so does every negative value. */
	result.low = 0;
	result.high = 0;
	if (decoded->kind == VALUE_NAN)
		return result;
	if (decoded->negative != 0)
		return result;

	/* A magnitude of 2^128 or more gives the largest value. */
	if (decoded->kind == VALUE_HUGE) {
		result.low = UINT64_MAX;
		result.high = UINT64_MAX;

		return result;
	}

	/* Reports the magnitude. */
	return decoded->magnitude;
}

#endif
