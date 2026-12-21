/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The compiler runtime's conversions between integers and the x87 extended
 * precision type (long double on x86).
 *
 * Nothing here performs a floating-point operation.  A conversion to the type
 * rounds the integer into its ten bytes (rt_pack_x87) and copies them in.  A
 * conversion from the type copies the ten bytes out, reads the sign, the
 * exponent and the significand, and builds the integer from them.
 *
 * The format has a sign bit and a 15-bit exponent with a bias of 16383 in the
 * last two bytes, and a 64-bit significand whose leading bit is stored.  Only
 * the first ten bytes of the type's storage mean anything.  The fraction of a
 * value is cut off toward zero.  A value outside the range of the integer type
 * gives the nearest end of the range, and a NaN gives zero.  An unsigned
 * result of a negative value is zero.  A pattern with a stored exponent that is
 * not zero but a leading bit that is clear (an unnormal number, a pseudo-NaN
 * or a pseudo-infinity) is read as a NaN.
 *
 * The compiler must give the type the extended precision, not the precision
 * of double.
 *
 * Values referenced: Intel 64 and IA-32 Architectures Software Developer's
 * Manual, Volume 1, 4.2.2 and 8.2 (the double extended-precision format).
 *
 * This file is a member of libzedbsd-builtins.a, which the system's C
 * compiler and the zedBSD compiler both build and link.
 */

#include <stdint.h>

#include "rt.h"

/* Using the double precision for long double on x86_64 is a mistake in the build flags. */
#if defined(__x86_64__) && defined(__LDBL_MANT_DIG__) && __LDBL_MANT_DIG__ != 64
#error "long double must have the x87 extended precision (64-bit significand)"
#endif

#if (defined(__x86_64__) || defined(__i386__)) && (!defined(__LDBL_MANT_DIG__) || __LDBL_MANT_DIG__ == 64)

/* Fails to compile when the type has no room for the ten bytes of the format. */
typedef char rt_x87_size_check[(sizeof(long double) >= 10) ? 1 : -1];

/* The exponent bias of the x87 extended type, and the stored exponent that means infinity or NaN. */
#define X87_BIAS 16383
#define X87_MAX_EXPONENT 0x7FFF

/* The leading bit of the significand, which the format stores. */
#define X87_LEADING_BIT UINT64_C(0x8000000000000000)

/* The sign bit of the high half of a 128-bit value. */
#define SIGN_BIT_64 UINT64_C(0x8000000000000000)

/*
 * What an x87 value is, as far as a conversion to an integer cares.
 */
enum x87_kind {
	X87_FINITE,	/* a number, a zero or a subnormal number */
	X87_INFINITY,	/* positive or negative infinity */
	X87_NAN		/* not a number, or a pattern the format does not define */
};

/*
 * An x87 value taken apart.
 *
 * It lives on the stack of the conversion that makes it.  The exponent is
 * the unbiased one, and is below zero for a value below one in size.
 */
struct x87_value {
	enum x87_kind kind;
	int negative;
	int exponent;
	uint64_t significand;
};

/* The functions of this file as the compiler calls them. */
long double __floatdixf(int64_t value);
long double __floatundixf(uint64_t value);
int64_t __fixxfdi(long double value);
uint64_t __fixunsxfdi(long double value);
uint32_t __fixunsxfsi(long double value);
#if RT_BUILD_128
long double __floattixf(rt_ti value);
long double __floatuntixf(rt_tu value);
rt_ti __fixxfti(long double value);
rt_tu __fixunsxfti(long double value);
#endif

/* Forward declarations. */
static long double x87_from_bytes(const unsigned char bytes[10]);
static struct x87_value decode_x87(long double value);
static uint64_t magnitude_64(const struct x87_value *decoded);
#if RT_BUILD_128
static struct rt_u128 split_signed(rt_ti value);
static rt_ti join_signed(struct rt_u128 value);
static struct rt_u128 sign_magnitude(struct rt_u128 value, int *negative);
static struct rt_u128 magnitude_128(const struct x87_value *decoded);
#endif

/*
 * Converts a signed 64-bit integer to the x87 type.
 */
long double
__floatdixf(
	int64_t value)
{
	struct rt_u128 magnitude;
	unsigned char bytes[10];
	int negative;

	/* Takes the sign and the size of the integer apart; the size of the most negative value fits unsigned. */
	negative = 0;
	magnitude.low = (uint64_t)value;
	magnitude.high = 0;
	if (value < 0) {
		negative = 1;
		magnitude.low = (uint64_t)0 - (uint64_t)value;
	}

	/* Rounds them into the bytes of the type. */
	rt_pack_x87(negative, magnitude, bytes);

	/* Reports the value. */
	return x87_from_bytes(bytes);
}

/*
 * Converts an unsigned 64-bit integer to the x87 type.
 */
long double
__floatundixf(
	uint64_t value)
{
	struct rt_u128 magnitude;
	unsigned char bytes[10];

	/* Rounds the integer into the bytes of the type. */
	magnitude.low = value;
	magnitude.high = 0;
	rt_pack_x87(0, magnitude, bytes);

	/* Reports the value. */
	return x87_from_bytes(bytes);
}

/*
 * Converts the x87 type to a signed 64-bit integer, cutting off the fraction.
 */
int64_t
__fixxfdi(
	long double value)
{
	struct x87_value decoded;
	uint64_t magnitude;
	int64_t result;
	int out_of_range;

	/* Takes the value apart. */
	decoded = decode_x87(value);

	/* A number that is not a number gives zero. */
	if (decoded.kind == X87_NAN)
		return 0;

	/* An infinity, and a magnitude of 2^63 or more, give the end of the range of the sign. */
	out_of_range = 0;
	if (decoded.kind == X87_INFINITY)
		out_of_range = 1;
	if (decoded.exponent >= 63)
		out_of_range = 1;
	if (out_of_range != 0) {
		if (decoded.negative != 0)
			return INT64_MIN;

		return INT64_MAX;
	}

	/* Cuts the fraction off; the magnitude is below 2^63, so it fits the signed type. */
	magnitude = magnitude_64(&decoded);
	result = (int64_t)magnitude;
	if (decoded.negative != 0)
		result = -result;

	/* Reports the integer. */
	return result;
}

/*
 * Converts the x87 type to an unsigned 64-bit integer, cutting off the fraction.
 */
uint64_t
__fixunsxfdi(
	long double value)
{
	struct x87_value decoded;
	int out_of_range;

	/* Takes the value apart. */
	decoded = decode_x87(value);

	/* A number that is not a number gives zero, and so does every negative value. */
	if (decoded.kind == X87_NAN)
		return 0;
	if (decoded.negative != 0)
		return 0;

	/* An infinity, and a magnitude of 2^64 or more, give the largest value. */
	out_of_range = 0;
	if (decoded.kind == X87_INFINITY)
		out_of_range = 1;
	if (decoded.exponent >= 64)
		out_of_range = 1;
	if (out_of_range != 0)
		return UINT64_MAX;

	/* Cuts the fraction off. */
	return magnitude_64(&decoded);
}

/*
 * Converts the x87 type to an unsigned 32-bit integer, cutting off the fraction.
 */
uint32_t
__fixunsxfsi(
	long double value)
{
	struct x87_value decoded;
	int out_of_range;

	/* Takes the value apart. */
	decoded = decode_x87(value);

	/* A number that is not a number gives zero, and so does every negative value. */
	if (decoded.kind == X87_NAN)
		return 0;
	if (decoded.negative != 0)
		return 0;

	/* An infinity, and a magnitude of 2^32 or more, give the largest value. */
	out_of_range = 0;
	if (decoded.kind == X87_INFINITY)
		out_of_range = 1;
	if (decoded.exponent >= 32)
		out_of_range = 1;
	if (out_of_range != 0)
		return UINT32_MAX;

	/* Cuts the fraction off; the magnitude is below 2^32. */
	return (uint32_t)magnitude_64(&decoded);
}

#if RT_BUILD_128

/*
 * Converts a signed 128-bit integer to the x87 type.
 */
long double
__floattixf(
	rt_ti value)
{
	struct rt_u128 magnitude;
	unsigned char bytes[10];
	int negative;

	/* Takes the sign and the size of the integer apart. */
	magnitude = sign_magnitude(split_signed(value), &negative);

	/* Rounds them into the bytes of the type. */
	rt_pack_x87(negative, magnitude, bytes);

	/* Reports the value. */
	return x87_from_bytes(bytes);
}

/*
 * Converts an unsigned 128-bit integer to the x87 type.
 */
long double
__floatuntixf(
	rt_tu value)
{
	unsigned char bytes[10];

	/* Rounds the integer into the bytes of the type. */
	rt_pack_x87(0, rt_u128_from_tu(value), bytes);

	/* Reports the value. */
	return x87_from_bytes(bytes);
}

/*
 * Converts the x87 type to a signed 128-bit integer, cutting off the fraction.
 */
rt_ti
__fixxfti(
	long double value)
{
	struct x87_value decoded;
	struct rt_u128 result;
	int out_of_range;

	/* Takes the value apart. */
	decoded = decode_x87(value);

	/* A number that is not a number gives zero. */
	result.low = 0;
	result.high = 0;
	if (decoded.kind == X87_NAN)
		return join_signed(result);

	/* An infinity, and a magnitude of 2^127 or more, give the end of the range of the sign. */
	out_of_range = 0;
	if (decoded.kind == X87_INFINITY)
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
 * Converts the x87 type to an unsigned 128-bit integer, cutting off the fraction.
 */
rt_tu
__fixunsxfti(
	long double value)
{
	struct x87_value decoded;
	struct rt_u128 result;
	int out_of_range;

	/* A number that is not a number gives zero, and so does every negative value. */
	decoded = decode_x87(value);
	result.low = 0;
	result.high = 0;
	if (decoded.kind == X87_NAN)
		return rt_tu_from_u128(result);
	if (decoded.negative != 0)
		return rt_tu_from_u128(result);

	/* An infinity, and a magnitude of 2^128 or more, give the largest value. */
	out_of_range = 0;
	if (decoded.kind == X87_INFINITY)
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

#endif

/*
 * Reports the x87 value held in the first ten bytes.
 */
static long double
x87_from_bytes(
	const unsigned char bytes[10])
{
	union {
		long double value;
		unsigned char bytes[sizeof(long double)];
	} holder;
	size_t index;

	/* Clears the whole storage, so the bytes after the tenth are zero. */
	for (index = 0;
	     index < sizeof(holder.bytes);
	     index++)
		holder.bytes[index] = 0;

	/* Copies the ten bytes in through a union, which the compiler may do inline or with a block copy. */
	for (index = 0;
	     index < 10;
	     index++)
		holder.bytes[index] = bytes[index];

	/* Reports the value. */
	return holder.value;
}

/*
 * Takes an x87 value apart.
 */
static struct x87_value
decode_x87(
	long double value)
{
	union {
		long double value;
		unsigned char bytes[sizeof(long double)];
	} holder;
	struct x87_value decoded;
	unsigned int sign_exponent;
	unsigned int stored_exponent;
	int index;

	/* Copies the value out through a union, which the compiler may do inline or with a block copy. */
	holder.value = value;

	/* Reads the significand from the first eight bytes, least significant first. */
	decoded.significand = 0;
	for (index = 7;
	     index >= 0;
	     index--)
		decoded.significand = (decoded.significand << 8) | holder.bytes[index];

	/* Reads the sign and the stored exponent from the next two. */
	sign_exponent = (unsigned int)holder.bytes[8] | ((unsigned int)holder.bytes[9] << 8);
	stored_exponent = sign_exponent & X87_MAX_EXPONENT;
	decoded.negative = 0;
	if ((sign_exponent & 0x8000u) != 0)
		decoded.negative = 1;
	decoded.kind = X87_FINITE;
	decoded.exponent = (int)stored_exponent - X87_BIAS;

	/* The largest stored exponent is an infinity when the fraction is zero and the leading bit is set, and a NaN otherwise. */
	if (stored_exponent == X87_MAX_EXPONENT) {
		decoded.kind = X87_NAN;
		if (decoded.significand == X87_LEADING_BIT)
			decoded.kind = X87_INFINITY;

		return decoded;
	}

	/* A zero stored exponent is a zero or a subnormal number, below one in size whatever the significand. */
	if (stored_exponent == 0) {
		decoded.exponent = -1;

		return decoded;
	}

	/* A clear leading bit with any other stored exponent is not a number the format defines. */
	if ((decoded.significand & X87_LEADING_BIT) == 0)
		decoded.kind = X87_NAN;

	/* Reports the value taken apart. */
	return decoded;
}

/*
 * Reports the size of a finite x87 value below 2^64, with the fraction cut off.
 *
 * A value below one gives zero.
 */
static uint64_t
magnitude_64(
	const struct x87_value *decoded)
{
	/* A value below one in size is cut off to zero. */
	if (decoded->exponent < 0)
		return 0;

	/* The leading bit stands for 2^63 in the significand, so a smaller exponent shifts the rest out. */
	return decoded->significand >> (63 - decoded->exponent);
}

#if RT_BUILD_128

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
 * Reports the size of a finite x87 value below 2^128, with the fraction cut off.
 */
static struct rt_u128
magnitude_128(
	const struct x87_value *decoded)
{
	struct rt_u128 result;
	int shift;

	/* A value below one in size is cut off to zero. */
	result.low = 0;
	result.high = 0;
	if (decoded->exponent < 0)
		return result;

	/* The leading bit stands for 2^63 in the significand, so the shift is the exponent less 63. */
	result.low = decoded->significand;
	shift = decoded->exponent - 63;
	if (shift >= 0)
		result = rt_u128_shl(result, (unsigned)shift);
	else
		result = rt_u128_lshr(result, (unsigned)(-shift));

	/* Reports the size. */
	return result;
}

#endif

#endif
