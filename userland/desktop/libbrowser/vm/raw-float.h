/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * WebAssembly's floating-point operations and conversions on the bits of the
 * values, for the loop of the code units (vm/raw.c).  An f32 is the 32 bits
 * of an IEEE 754 single, an f64 the 64 bits of a double.
 *
 * An operation that changes only the sign (abs, neg, copysign) keeps every
 * other bit, a NaN's too.  Every other operation that gives a NaN gives the
 * canonical one with the sign clear, whatever NaNs went in, so that every
 * machine, compiler and copy of the interpreter gives the same bits.
 * Rounding is to the nearest, ties to even, one operation at a time.  A NaN of
 * a value is told by its bits, so that no compiler's rule about comparisons
 * matters; only the check of a result just computed (raw_f32_result and
 * raw_f64_result) compares it with itself, which the machine does in its
 * floating-point registers (this code is never built to assume there is no
 * NaN).
 */

#ifndef KEILAND_BROWSER_VM_RAW_FLOAT_H
#define KEILAND_BROWSER_VM_RAW_FLOAT_H

#include "userland/desktop/portable.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

/* The sign bits, and the bits of each infinity (a NaN's value without the sign is above it). */
#define RAW_F32_SIGN		0x80000000U
#define RAW_F32_INFINITY	0x7F800000U
#define RAW_F64_SIGN		0x8000000000000000ULL
#define RAW_F64_INFINITY	0x7FF0000000000000ULL

/* The one NaN an operation gives: positive, quiet, with no other bit of the payload. */
#define RAW_F32_CANONICAL	0x7FC00000U
#define RAW_F64_CANONICAL	0x7FF8000000000000ULL

static __inline float raw_f32_value(uint32_t bits);
static __inline uint32_t raw_f32_bits(float value);
static __inline double raw_f64_value(uint64_t bits);
static __inline uint64_t raw_f64_bits(double value);
static __inline int raw_f32_is_nan(uint32_t bits);
static __inline int raw_f64_is_nan(uint64_t bits);
static PORTABLE_NOINLINE float raw_f32_canonical(void);
static PORTABLE_NOINLINE double raw_f64_canonical(void);
static __inline uint32_t raw_f32_result(float value);
static __inline uint64_t raw_f64_result(double value);
static __inline uint32_t raw_f32_abs(uint32_t bits);
static __inline uint32_t raw_f32_neg(uint32_t bits);
static __inline uint32_t raw_f32_copysign(uint32_t bits, uint32_t sign);
static __inline uint32_t raw_f32_trunc(uint32_t bits);
static __inline uint32_t raw_f32_floor(uint32_t bits);
static __inline uint32_t raw_f32_ceil(uint32_t bits);
static __inline uint32_t raw_f32_nearest(uint32_t bits);
static __inline uint32_t raw_f32_sqrt(uint32_t bits);
static __inline uint32_t raw_f32_add(uint32_t left, uint32_t right);
static __inline uint32_t raw_f32_sub(uint32_t left, uint32_t right);
static __inline uint32_t raw_f32_mul(uint32_t left, uint32_t right);
static __inline uint32_t raw_f32_div(uint32_t left, uint32_t right);
static __inline uint32_t raw_f32_min(uint32_t left, uint32_t right);
static __inline uint32_t raw_f32_max(uint32_t left, uint32_t right);
static __inline int raw_f32_eq(uint32_t left, uint32_t right);
static __inline int raw_f32_ne(uint32_t left, uint32_t right);
static __inline int raw_f32_lt(uint32_t left, uint32_t right);
static __inline int raw_f32_gt(uint32_t left, uint32_t right);
static __inline int raw_f32_le(uint32_t left, uint32_t right);
static __inline int raw_f32_ge(uint32_t left, uint32_t right);
static __inline uint64_t raw_f64_abs(uint64_t bits);
static __inline uint64_t raw_f64_neg(uint64_t bits);
static __inline uint64_t raw_f64_copysign(uint64_t bits, uint64_t sign);
static __inline uint64_t raw_f64_trunc(uint64_t bits);
static __inline uint64_t raw_f64_floor(uint64_t bits);
static __inline uint64_t raw_f64_ceil(uint64_t bits);
static __inline uint64_t raw_f64_nearest(uint64_t bits);
static __inline uint64_t raw_f64_sqrt(uint64_t bits);
static __inline uint64_t raw_f64_add(uint64_t left, uint64_t right);
static __inline uint64_t raw_f64_sub(uint64_t left, uint64_t right);
static __inline uint64_t raw_f64_mul(uint64_t left, uint64_t right);
static __inline uint64_t raw_f64_div(uint64_t left, uint64_t right);
static __inline uint64_t raw_f64_min(uint64_t left, uint64_t right);
static __inline uint64_t raw_f64_max(uint64_t left, uint64_t right);
static __inline int raw_f64_eq(uint64_t left, uint64_t right);
static __inline int raw_f64_ne(uint64_t left, uint64_t right);
static __inline int raw_f64_lt(uint64_t left, uint64_t right);
static __inline int raw_f64_gt(uint64_t left, uint64_t right);
static __inline int raw_f64_le(uint64_t left, uint64_t right);
static __inline int raw_f64_ge(uint64_t left, uint64_t right);
static __inline int raw_f32_to_i32(uint32_t bits, int is_signed, int saturates, uint32_t *result);
static __inline int raw_f32_to_i64(uint32_t bits, int is_signed, int saturates, uint64_t *result);
static __inline int raw_f64_to_i32(uint64_t bits, int is_signed, int saturates, uint32_t *result);
static __inline int raw_f64_to_i64(uint64_t bits, int is_signed, int saturates, uint64_t *result);
static __inline uint32_t raw_i32_to_f32(uint32_t value, int is_signed);
static __inline uint32_t raw_i64_to_f32(uint64_t value, int is_signed);
static __inline uint64_t raw_i32_to_f64(uint32_t value, int is_signed);
static __inline uint64_t raw_i64_to_f64(uint64_t value, int is_signed);
static __inline uint32_t raw_f64_demote(uint64_t bits);
static __inline uint64_t raw_f32_promote(uint32_t bits);

/* The float of the bits. */
static __inline float
raw_f32_value(
	uint32_t bits)
{
	float value;

	/* The bytes are the same. */
	memcpy(&value, &bits, sizeof(value));
	return value;
}

/* The bits of the float. */
static __inline uint32_t
raw_f32_bits(
	float value)
{
	uint32_t bits;

	/* The bytes are the same. */
	memcpy(&bits, &value, sizeof(bits));
	return bits;
}

/* The double of the bits. */
static __inline double
raw_f64_value(
	uint64_t bits)
{
	double value;

	/* The bytes are the same. */
	memcpy(&value, &bits, sizeof(value));
	return value;
}

/* The bits of the double. */
static __inline uint64_t
raw_f64_bits(
	double value)
{
	uint64_t bits;

	/* The bytes are the same. */
	memcpy(&bits, &value, sizeof(bits));
	return bits;
}

/* Whether the bits are a NaN's. */
static __inline int
raw_f32_is_nan(
	uint32_t bits)
{
	/* Above an infinity, whatever the sign. */
	return (bits & ~RAW_F32_SIGN) > RAW_F32_INFINITY;
}

/* Whether the bits are a NaN's. */
static __inline int
raw_f64_is_nan(
	uint64_t bits)
{
	/* Above an infinity, whatever the sign. */
	return (bits & ~RAW_F64_SIGN) > RAW_F64_INFINITY;
}

/*
 * The canonical NaN as a float.  It is a function of its own, never inlined,
 * so that the check of a result stays a branch that is seldom taken: written
 * as a choice between two values, the compiler makes it a conditional move,
 * which slows the interpreter's floating-point operations.
 */
static PORTABLE_NOINLINE float
raw_f32_canonical(
	void)
{
	/* The bits, as a float. */
	return raw_f32_value(RAW_F32_CANONICAL);
}

/* The same for a double. */
static PORTABLE_NOINLINE double
raw_f64_canonical(
	void)
{
	/* The bits, as a double. */
	return raw_f64_value(RAW_F64_CANONICAL);
}

/* The bits an operation gives for its float: the canonical NaN for any NaN. */
static __inline uint32_t
raw_f32_result(
	float value)
{
	/* The machine's NaN may have any sign and payload; only a NaN is unequal to itself. */
	if (value != value)
		value = raw_f32_canonical();

	/* Succeeded: a number's bits are what they are. */
	return raw_f32_bits(value);
}

/* The same for a double. */
static __inline uint64_t
raw_f64_result(
	double value)
{
	/* The machine's NaN may have any sign and payload; only a NaN is unequal to itself. */
	if (value != value)
		value = raw_f64_canonical();

	/* Succeeded: a number's bits are what they are. */
	return raw_f64_bits(value);
}

/* f32.abs: the sign cleared. */
static __inline uint32_t
raw_f32_abs(
	uint32_t bits)
{
	/* Every other bit stays. */
	return bits & ~RAW_F32_SIGN;
}

/* f32.neg: the sign turned. */
static __inline uint32_t
raw_f32_neg(
	uint32_t bits)
{
	/* Every other bit stays. */
	return bits ^ RAW_F32_SIGN;
}

/* f32.copysign: the first's bits with the second's sign. */
static __inline uint32_t
raw_f32_copysign(
	uint32_t bits,
	uint32_t sign)
{
	/* Only the sign comes from the second. */
	return (bits & ~RAW_F32_SIGN) | (sign & RAW_F32_SIGN);
}

/* f32.trunc: the fraction's bits cleared, which the exponent tells. */
static __inline uint32_t
raw_f32_trunc(
	uint32_t bits)
{
	int exponent;
	int is_nan;
	uint32_t fraction;

	/* A number of 2^23 or more has no fraction; an infinity is itself and a NaN is the canonical one. */
	exponent = (int)((bits >> 23) & 0xFFU) - 127;
	if (exponent >= 23) {
		is_nan = raw_f32_is_nan(bits);
		if (!is_nan)
			return bits;
		return RAW_F32_CANONICAL;
	}

	/* Below one, only the sign stays. */
	if (exponent < 0)
		return bits & RAW_F32_SIGN;

	/* The bits below the units. */
	fraction = 0x007FFFFFU >> exponent;
	return bits & ~fraction;
}

/* f32.floor: the truncation, one less where it went up. */
static __inline uint32_t
raw_f32_floor(
	uint32_t bits)
{
	uint32_t truncated;
	float value;
	float whole;
	int is_nan;

	/* A NaN's truncation is the canonical one. */
	truncated = raw_f32_trunc(bits);
	is_nan = raw_f32_is_nan(bits);
	if (is_nan)
		return truncated;

	/* A negative number with a fraction was truncated upwards. */
	value = raw_f32_value(bits);
	whole = raw_f32_value(truncated);
	if (whole > value)
		whole -= 1.0f;

	/* The sign is the input's, of a zero too. */
	return raw_f32_copysign(raw_f32_bits(whole), bits);
}

/* f32.ceil: the truncation, one more where it went down. */
static __inline uint32_t
raw_f32_ceil(
	uint32_t bits)
{
	uint32_t truncated;
	float value;
	float whole;
	int is_nan;

	/* A NaN's truncation is the canonical one. */
	truncated = raw_f32_trunc(bits);
	is_nan = raw_f32_is_nan(bits);
	if (is_nan)
		return truncated;

	/* A positive number with a fraction was truncated downwards. */
	value = raw_f32_value(bits);
	whole = raw_f32_value(truncated);
	if (whole < value)
		whole += 1.0f;

	/* The sign is the input's: a number just below zero gives -0. */
	return raw_f32_copysign(raw_f32_bits(whole), bits);
}

/* f32.nearest: the nearest whole number, a half to the even one. */
static __inline uint32_t
raw_f32_nearest(
	uint32_t bits)
{
	float magnitude;
	float shift;
	int is_nan;

	/* A number of 2^23 or more has no fraction (and an infinity); a NaN is the canonical one. */
	magnitude = raw_f32_value(raw_f32_abs(bits));
	is_nan = raw_f32_is_nan(bits);
	if (is_nan)
		return RAW_F32_CANONICAL;
	shift = 8388608.0f;
	if (magnitude >= shift)
		return bits;

	/* Adding 2^23 leaves no bit for a fraction, so the addition rounds as wanted. */
	magnitude = (magnitude + shift) - shift;
	return raw_f32_copysign(raw_f32_bits(magnitude), bits);
}

/* f32.sqrt. */
static __inline uint32_t
raw_f32_sqrt(
	uint32_t bits)
{
	float value;

	/* The processor's square root: -0 is -0, a negative number's is a NaN. */
	value = raw_f32_value(bits);
	return raw_f32_result(sqrtf(value));
}

/* f32.add. */
static __inline uint32_t
raw_f32_add(
	uint32_t left,
	uint32_t right)
{
	/* Rounded once. */
	return raw_f32_result(raw_f32_value(left) + raw_f32_value(right));
}

/* f32.sub. */
static __inline uint32_t
raw_f32_sub(
	uint32_t left,
	uint32_t right)
{
	/* Rounded once. */
	return raw_f32_result(raw_f32_value(left) - raw_f32_value(right));
}

/* f32.mul. */
static __inline uint32_t
raw_f32_mul(
	uint32_t left,
	uint32_t right)
{
	/* Rounded once. */
	return raw_f32_result(raw_f32_value(left) * raw_f32_value(right));
}

/* f32.div: by zero is an infinity, or a NaN for zero by zero. */
static __inline uint32_t
raw_f32_div(
	uint32_t left,
	uint32_t right)
{
	/* Rounded once. */
	return raw_f32_result(raw_f32_value(left) / raw_f32_value(right));
}

/* f32.min: a NaN if either is one, and -0 below +0. */
static __inline uint32_t
raw_f32_min(
	uint32_t left,
	uint32_t right)
{
	float first;
	float second;
	int first_nan;
	int second_nan;

	/* A NaN on either side gives the canonical one. */
	first = raw_f32_value(left);
	second = raw_f32_value(right);
	first_nan = raw_f32_is_nan(left);
	second_nan = raw_f32_is_nan(right);
	if (first_nan || second_nan)
		return RAW_F32_CANONICAL;

	/* Equal numbers have equal bits but for the zeros, where -0 is the smaller. */
	if (first == second)
		return left | right;
	if (first < second)
		return left;
	return right;
}

/* f32.max: a NaN if either is one, and +0 above -0. */
static __inline uint32_t
raw_f32_max(
	uint32_t left,
	uint32_t right)
{
	float first;
	float second;
	int first_nan;
	int second_nan;

	/* A NaN on either side gives the canonical one. */
	first = raw_f32_value(left);
	second = raw_f32_value(right);
	first_nan = raw_f32_is_nan(left);
	second_nan = raw_f32_is_nan(right);
	if (first_nan || second_nan)
		return RAW_F32_CANONICAL;

	/* Equal numbers have equal bits but for the zeros, where +0 is the larger. */
	if (first == second)
		return left & right;
	if (first > second)
		return left;
	return right;
}

/* f32.eq: false with a NaN. */
static __inline int
raw_f32_eq(
	uint32_t left,
	uint32_t right)
{
	/* C's comparison. */
	return raw_f32_value(left) == raw_f32_value(right);
}

/* f32.ne: true with a NaN. */
static __inline int
raw_f32_ne(
	uint32_t left,
	uint32_t right)
{
	/* C's comparison. */
	return raw_f32_value(left) != raw_f32_value(right);
}

/* f32.lt: false with a NaN. */
static __inline int
raw_f32_lt(
	uint32_t left,
	uint32_t right)
{
	/* C's comparison. */
	return raw_f32_value(left) < raw_f32_value(right);
}

/* f32.gt: false with a NaN. */
static __inline int
raw_f32_gt(
	uint32_t left,
	uint32_t right)
{
	/* C's comparison. */
	return raw_f32_value(left) > raw_f32_value(right);
}

/* f32.le: false with a NaN. */
static __inline int
raw_f32_le(
	uint32_t left,
	uint32_t right)
{
	/* C's comparison. */
	return raw_f32_value(left) <= raw_f32_value(right);
}

/* f32.ge: false with a NaN. */
static __inline int
raw_f32_ge(
	uint32_t left,
	uint32_t right)
{
	/* C's comparison. */
	return raw_f32_value(left) >= raw_f32_value(right);
}

/* f64.abs: the sign cleared. */
static __inline uint64_t
raw_f64_abs(
	uint64_t bits)
{
	/* Every other bit stays. */
	return bits & ~RAW_F64_SIGN;
}

/* f64.neg: the sign turned. */
static __inline uint64_t
raw_f64_neg(
	uint64_t bits)
{
	/* Every other bit stays. */
	return bits ^ RAW_F64_SIGN;
}

/* f64.copysign: the first's bits with the second's sign. */
static __inline uint64_t
raw_f64_copysign(
	uint64_t bits,
	uint64_t sign)
{
	/* Only the sign comes from the second. */
	return (bits & ~RAW_F64_SIGN) | (sign & RAW_F64_SIGN);
}

/* f64.trunc: the fraction's bits cleared, which the exponent tells. */
static __inline uint64_t
raw_f64_trunc(
	uint64_t bits)
{
	int exponent;
	int is_nan;
	uint64_t fraction;

	/* A number of 2^52 or more has no fraction; an infinity is itself and a NaN is the canonical one. */
	exponent = (int)((bits >> 52) & 0x7FFU) - 1023;
	if (exponent >= 52) {
		is_nan = raw_f64_is_nan(bits);
		if (!is_nan)
			return bits;
		return RAW_F64_CANONICAL;
	}

	/* Below one, only the sign stays. */
	if (exponent < 0)
		return bits & RAW_F64_SIGN;

	/* The bits below the units. */
	fraction = 0x000FFFFFFFFFFFFFULL >> exponent;
	return bits & ~fraction;
}

/* f64.floor: the truncation, one less where it went up. */
static __inline uint64_t
raw_f64_floor(
	uint64_t bits)
{
	uint64_t truncated;
	double value;
	double whole;
	int is_nan;

	/* A NaN's truncation is the canonical one. */
	truncated = raw_f64_trunc(bits);
	is_nan = raw_f64_is_nan(bits);
	if (is_nan)
		return truncated;

	/* A negative number with a fraction was truncated upwards. */
	value = raw_f64_value(bits);
	whole = raw_f64_value(truncated);
	if (whole > value)
		whole -= 1.0;

	/* The sign is the input's, of a zero too. */
	return raw_f64_copysign(raw_f64_bits(whole), bits);
}

/* f64.ceil: the truncation, one more where it went down. */
static __inline uint64_t
raw_f64_ceil(
	uint64_t bits)
{
	uint64_t truncated;
	double value;
	double whole;
	int is_nan;

	/* A NaN's truncation is the canonical one. */
	truncated = raw_f64_trunc(bits);
	is_nan = raw_f64_is_nan(bits);
	if (is_nan)
		return truncated;

	/* A positive number with a fraction was truncated downwards. */
	value = raw_f64_value(bits);
	whole = raw_f64_value(truncated);
	if (whole < value)
		whole += 1.0;

	/* The sign is the input's: a number just below zero gives -0. */
	return raw_f64_copysign(raw_f64_bits(whole), bits);
}

/* f64.nearest: the nearest whole number, a half to the even one. */
static __inline uint64_t
raw_f64_nearest(
	uint64_t bits)
{
	double magnitude;
	double shift;
	int is_nan;

	/* A number of 2^52 or more has no fraction (and an infinity); a NaN is the canonical one. */
	magnitude = raw_f64_value(raw_f64_abs(bits));
	is_nan = raw_f64_is_nan(bits);
	if (is_nan)
		return RAW_F64_CANONICAL;
	shift = 4503599627370496.0;
	if (magnitude >= shift)
		return bits;

	/* Adding 2^52 leaves no bit for a fraction, so the addition rounds as wanted. */
	magnitude = (magnitude + shift) - shift;
	return raw_f64_copysign(raw_f64_bits(magnitude), bits);
}

/* f64.sqrt. */
static __inline uint64_t
raw_f64_sqrt(
	uint64_t bits)
{
	double value;

	/* The processor's square root: -0 is -0, a negative number's is a NaN. */
	value = raw_f64_value(bits);
	return raw_f64_result(sqrt(value));
}

/* f64.add. */
static __inline uint64_t
raw_f64_add(
	uint64_t left,
	uint64_t right)
{
	/* Rounded once. */
	return raw_f64_result(raw_f64_value(left) + raw_f64_value(right));
}

/* f64.sub. */
static __inline uint64_t
raw_f64_sub(
	uint64_t left,
	uint64_t right)
{
	/* Rounded once. */
	return raw_f64_result(raw_f64_value(left) - raw_f64_value(right));
}

/* f64.mul. */
static __inline uint64_t
raw_f64_mul(
	uint64_t left,
	uint64_t right)
{
	/* Rounded once. */
	return raw_f64_result(raw_f64_value(left) * raw_f64_value(right));
}

/* f64.div: by zero is an infinity, or a NaN for zero by zero. */
static __inline uint64_t
raw_f64_div(
	uint64_t left,
	uint64_t right)
{
	/* Rounded once. */
	return raw_f64_result(raw_f64_value(left) / raw_f64_value(right));
}

/* f64.min: a NaN if either is one, and -0 below +0. */
static __inline uint64_t
raw_f64_min(
	uint64_t left,
	uint64_t right)
{
	double first;
	double second;
	int first_nan;
	int second_nan;

	/* A NaN on either side gives the canonical one. */
	first = raw_f64_value(left);
	second = raw_f64_value(right);
	first_nan = raw_f64_is_nan(left);
	second_nan = raw_f64_is_nan(right);
	if (first_nan || second_nan)
		return RAW_F64_CANONICAL;

	/* Equal numbers have equal bits but for the zeros, where -0 is the smaller. */
	if (first == second)
		return left | right;
	if (first < second)
		return left;
	return right;
}

/* f64.max: a NaN if either is one, and +0 above -0. */
static __inline uint64_t
raw_f64_max(
	uint64_t left,
	uint64_t right)
{
	double first;
	double second;
	int first_nan;
	int second_nan;

	/* A NaN on either side gives the canonical one. */
	first = raw_f64_value(left);
	second = raw_f64_value(right);
	first_nan = raw_f64_is_nan(left);
	second_nan = raw_f64_is_nan(right);
	if (first_nan || second_nan)
		return RAW_F64_CANONICAL;

	/* Equal numbers have equal bits but for the zeros, where +0 is the larger. */
	if (first == second)
		return left & right;
	if (first > second)
		return left;
	return right;
}

/* f64.eq: false with a NaN. */
static __inline int
raw_f64_eq(
	uint64_t left,
	uint64_t right)
{
	/* C's comparison. */
	return raw_f64_value(left) == raw_f64_value(right);
}

/* f64.ne: true with a NaN. */
static __inline int
raw_f64_ne(
	uint64_t left,
	uint64_t right)
{
	/* C's comparison. */
	return raw_f64_value(left) != raw_f64_value(right);
}

/* f64.lt: false with a NaN. */
static __inline int
raw_f64_lt(
	uint64_t left,
	uint64_t right)
{
	/* C's comparison. */
	return raw_f64_value(left) < raw_f64_value(right);
}

/* f64.gt: false with a NaN. */
static __inline int
raw_f64_gt(
	uint64_t left,
	uint64_t right)
{
	/* C's comparison. */
	return raw_f64_value(left) > raw_f64_value(right);
}

/* f64.le: false with a NaN. */
static __inline int
raw_f64_le(
	uint64_t left,
	uint64_t right)
{
	/* C's comparison. */
	return raw_f64_value(left) <= raw_f64_value(right);
}

/* f64.ge: false with a NaN. */
static __inline int
raw_f64_ge(
	uint64_t left,
	uint64_t right)
{
	/* C's comparison. */
	return raw_f64_value(left) >= raw_f64_value(right);
}

/*
 * i32.trunc_f32_s and _u and their saturating forms: toward zero.  0 with
 * the i32 in *result, or -1 for a NaN or a number that does not fit when the
 * form does not saturate; a saturating one gives 0 for a NaN and the nearest
 * end of the range else.
 */
static __inline int
raw_f32_to_i32(
	uint32_t bits,
	int is_signed,
	int saturates,
	uint32_t *result)
{
	float value;
	int is_nan;

	/* What fits, compared before the conversion, which C leaves undefined past it. */
	value = raw_f32_value(bits);
	if (is_signed && value >= -2147483648.0f && value < 2147483648.0f) {
		*result = (uint32_t)(int32_t)value;
		return 0;
	}
	if (!is_signed && value > -1.0f && value < 4294967296.0f) {
		*result = (uint32_t)value;
		return 0;
	}

	/* The rest traps, or saturates. */
	if (!saturates)
		return -1;
	is_nan = raw_f32_is_nan(bits);
	*result = 0U;
	if (!is_nan && (bits & RAW_F32_SIGN) == 0U && is_signed)
		*result = 0x7FFFFFFFU;
	if (!is_nan && (bits & RAW_F32_SIGN) == 0U && !is_signed)
		*result = UINT32_MAX;
	if (!is_nan && (bits & RAW_F32_SIGN) != 0U && is_signed)
		*result = 0x80000000U;
	return 0;
}

/* The same for i64 from an f32. */
static __inline int
raw_f32_to_i64(
	uint32_t bits,
	int is_signed,
	int saturates,
	uint64_t *result)
{
	float value;
	int is_nan;

	/* What fits, compared before the conversion. */
	value = raw_f32_value(bits);
	if (is_signed && value >= -9223372036854775808.0f && value < 9223372036854775808.0f) {
		*result = (uint64_t)(int64_t)value;
		return 0;
	}
	if (!is_signed && value > -1.0f && value < 18446744073709551616.0f) {
		*result = (uint64_t)value;
		return 0;
	}

	/* The rest traps, or saturates. */
	if (!saturates)
		return -1;
	is_nan = raw_f32_is_nan(bits);
	*result = 0U;
	if (!is_nan && (bits & RAW_F32_SIGN) == 0U && is_signed)
		*result = 0x7FFFFFFFFFFFFFFFULL;
	if (!is_nan && (bits & RAW_F32_SIGN) == 0U && !is_signed)
		*result = UINT64_MAX;
	if (!is_nan && (bits & RAW_F32_SIGN) != 0U && is_signed)
		*result = 0x8000000000000000ULL;
	return 0;
}

/* The same for i32 from an f64, whose range ends are exact. */
static __inline int
raw_f64_to_i32(
	uint64_t bits,
	int is_signed,
	int saturates,
	uint32_t *result)
{
	double value;
	int is_nan;

	/* What fits, compared before the conversion. */
	value = raw_f64_value(bits);
	if (is_signed && value > -2147483649.0 && value < 2147483648.0) {
		*result = (uint32_t)(int32_t)value;
		return 0;
	}
	if (!is_signed && value > -1.0 && value < 4294967296.0) {
		*result = (uint32_t)value;
		return 0;
	}

	/* The rest traps, or saturates. */
	if (!saturates)
		return -1;
	is_nan = raw_f64_is_nan(bits);
	*result = 0U;
	if (!is_nan && (bits & RAW_F64_SIGN) == 0U && is_signed)
		*result = 0x7FFFFFFFU;
	if (!is_nan && (bits & RAW_F64_SIGN) == 0U && !is_signed)
		*result = UINT32_MAX;
	if (!is_nan && (bits & RAW_F64_SIGN) != 0U && is_signed)
		*result = 0x80000000U;
	return 0;
}

/* The same for i64 from an f64. */
static __inline int
raw_f64_to_i64(
	uint64_t bits,
	int is_signed,
	int saturates,
	uint64_t *result)
{
	double value;
	int is_nan;

	/* What fits, compared before the conversion. */
	value = raw_f64_value(bits);
	if (is_signed && value >= -9223372036854775808.0 && value < 9223372036854775808.0) {
		*result = (uint64_t)(int64_t)value;
		return 0;
	}
	if (!is_signed && value > -1.0 && value < 18446744073709551616.0) {
		*result = (uint64_t)value;
		return 0;
	}

	/* The rest traps, or saturates. */
	if (!saturates)
		return -1;
	is_nan = raw_f64_is_nan(bits);
	*result = 0U;
	if (!is_nan && (bits & RAW_F64_SIGN) == 0U && is_signed)
		*result = 0x7FFFFFFFFFFFFFFFULL;
	if (!is_nan && (bits & RAW_F64_SIGN) == 0U && !is_signed)
		*result = UINT64_MAX;
	if (!is_nan && (bits & RAW_F64_SIGN) != 0U && is_signed)
		*result = 0x8000000000000000ULL;
	return 0;
}

/* f32.convert_i32_s and _u, rounded once. */
static __inline uint32_t
raw_i32_to_f32(
	uint32_t value,
	int is_signed)
{
	/* The signed or the unsigned number of the bits. */
	if (is_signed)
		return raw_f32_bits((float)(int32_t)value);
	return raw_f32_bits((float)value);
}

/* f32.convert_i64_s and _u, rounded once (not through a double). */
static __inline uint32_t
raw_i64_to_f32(
	uint64_t value,
	int is_signed)
{
	/* The signed or the unsigned number of the bits. */
	if (is_signed)
		return raw_f32_bits((float)(int64_t)value);
	return raw_f32_bits((float)value);
}

/* f64.convert_i32_s and _u, which are exact. */
static __inline uint64_t
raw_i32_to_f64(
	uint32_t value,
	int is_signed)
{
	/* The signed or the unsigned number of the bits. */
	if (is_signed)
		return raw_f64_bits((double)(int32_t)value);
	return raw_f64_bits((double)value);
}

/* f64.convert_i64_s and _u, rounded once. */
static __inline uint64_t
raw_i64_to_f64(
	uint64_t value,
	int is_signed)
{
	/* The signed or the unsigned number of the bits. */
	if (is_signed)
		return raw_f64_bits((double)(int64_t)value);
	return raw_f64_bits((double)value);
}

/* f32.demote_f64: rounded, and a NaN the canonical one. */
static __inline uint32_t
raw_f64_demote(
	uint64_t bits)
{
	/* The processor's conversion, whose NaN keeps the input's payload, made canonical. */
	return raw_f32_result((float)raw_f64_value(bits));
}

/* f64.promote_f32: exact, and a NaN the canonical one. */
static __inline uint64_t
raw_f32_promote(
	uint32_t bits)
{
	/* The processor's conversion, its NaN made canonical. */
	return raw_f64_result((double)raw_f32_value(bits));
}

#endif
