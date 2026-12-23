/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Classification, signs, exponents and neighbours of long double encodings.
 *
 * Every result except that of __libm_ld_scale is exact, so the rounding
 * direction has no part in them.  Where a value is built from an integer
 * significand, zfp_round_pack is asked for it: the value fits the format, so
 * nothing is rounded and no exception is raised.
 */

#include <errno.h>
#include <fenv.h>
#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>

#include "src/libc/math/long-double-core.h"

/* Where long double is double, nothing calls these functions. */
#if LDBL_MANT_DIG != 53

/*
 * The largest scaling distance that can matter.
 *
 * The exponents of both long formats, subnormal values included, lie between
 * -16494 and 16383, so a distance of 40000 already takes every finite nonzero
 * value past the end of the range.  Clamping the distance to it keeps the
 * sum with an exponent far from any overflow of the integer.
 */
#define LD_SCALE_LIMIT 40000

/*
 * The exponent field and the stored leading bit of the x87 format.
 *
 * Values referenced: Intel SDM volume 1, 4.2.2 (the double extended format:
 * a 15-bit exponent field, and the integer bit J at bit 63 of the
 * significand).
 */
#define LD_X87_FIELD_MASK UINT64_C(0x7fff)
#define LD_X87_LEADING_BIT UINT64_C(0x8000000000000000)

static uint64_t ld_sign_mask(const struct zfp_format *format);
static struct zfp_bits ld_pack_exact(const struct zfp_format *format, unsigned int sign, int64_t scale, const uint64_t *significand);
static struct zfp_bits ld_pack_integer(const struct zfp_format *format, int number);
static int ld_is_not_a_number(const struct zfp_unpacked *unpacked);
static int ld_order_exponent(const struct zfp_unpacked *unpacked);
static int ld_compare(const struct zfp_unpacked *left, const struct zfp_unpacked *right);
static struct zfp_bits ld_extreme(const struct zfp_format *format, struct zfp_bits x, struct zfp_bits y, int larger);
static struct zfp_bits ld_canonical(const struct zfp_format *format, struct zfp_bits bits);
static struct zfp_bits ld_step_x87(const struct zfp_format *format, struct zfp_bits x, int increase);
static struct zfp_bits ld_step_binary128(const struct zfp_format *format, struct zfp_bits x, int increase);

/*
 * Classifies an encoding with the FP_ values of <math.h>.
 */
int
__libm_ld_fpclassify(
	const struct zfp_format *format,
	struct zfp_bits x)
{
	struct zfp_unpacked unpacked;
	int category;

	/* Takes the encoding apart, which raises nothing. */
	zfp_unpack(format, x, &unpacked);

	/* Names the kind; a refused encoding counts as a NaN. */
	switch (unpacked.kind) {
	case ZFP_KIND_ZERO:
		category = FP_ZERO;
		break;
	case ZFP_KIND_SUBNORMAL:
		category = FP_SUBNORMAL;
		break;
	case ZFP_KIND_NORMAL:
		category = FP_NORMAL;
		break;
	case ZFP_KIND_INFINITE:
		category = FP_INFINITE;
		break;
	default:
		category = FP_NAN;
		break;
	}

	/* Succeeded: the class of the value. */
	return category;
}

/*
 * Reports the sign bit of an encoding.
 */
unsigned int
__libm_ld_signbit(
	const struct zfp_format *format,
	struct zfp_bits x)
{
	uint64_t mask;
	unsigned int sign;

	/* Finds where the format keeps the sign. */
	mask = ld_sign_mask(format);

	/* Reads that one bit of any encoding. */
	sign = 0U;
	if ((x.high & mask) != 0U)
		sign = 1U;

	/* Succeeded: 1 for a negative value. */
	return sign;
}

/*
 * Clears the sign bit of an encoding.
 */
struct zfp_bits
__libm_ld_fabs(
	const struct zfp_format *format,
	struct zfp_bits x)
{
	uint64_t mask;

	/* Removes the sign and keeps every other bit, a payload included. */
	mask = ld_sign_mask(format);
	x.high &= ~mask;

	/* Succeeded: the magnitude. */
	return x;
}

/*
 * Gives an encoding the sign bit of another.
 */
struct zfp_bits
__libm_ld_copysign(
	const struct zfp_format *format,
	struct zfp_bits x,
	struct zfp_bits y)
{
	uint64_t mask;

	/* Replaces the sign of x by that of y, whatever kind the two are. */
	mask = ld_sign_mask(format);
	x.high &= ~mask;
	x.high |= y.high & mask;

	/* Succeeded: x with the sign of y. */
	return x;
}

/*
 * Splits a value into a fraction in [0.5, 1) and a power of two.
 *
 * Values referenced: C17 7.12.6.4 and F.10.3.4.
 */
struct zfp_bits
__libm_ld_frexp(
	const struct zfp_format *format,
	struct zfp_bits x,
	int *exponent)
{
	struct zfp_unpacked unpacked;
	struct zfp_bits result;
	int is_nan;

	/* Only a number with a nonzero magnitude has an exponent to report. */
	*exponent = 0;

	/* A NaN operand gives the NaN result. */
	is_nan = __libm_ld_propagate(format, &x, 1U, &result);
	if (is_nan != 0)
		return result;

	/* A zero and an infinity are returned as they are. */
	zfp_unpack(format, x, &unpacked);
	if (unpacked.kind == ZFP_KIND_ZERO)
		return x;
	if (unpacked.kind == ZFP_KIND_INFINITE)
		return x;

	/* Moves the leading bit to weight -1, which puts the fraction in [0.5, 1). */
	*exponent = unpacked.exponent + 1;
	result = ld_pack_exact(format, unpacked.sign, -(int64_t)format->precision, unpacked.significand);

	/* Succeeded: the fraction. */
	return result;
}

/*
 * Returns the exponent of a value as a value of the format.
 *
 * Values referenced: C17 7.12.6.11 and F.10.3.11.
 */
struct zfp_bits
__libm_ld_logb(
	const struct zfp_format *format,
	struct zfp_bits x)
{
	struct zfp_unpacked unpacked;
	struct zfp_bits result;
	int is_nan;

	/* A NaN operand gives the NaN result. */
	is_nan = __libm_ld_propagate(format, &x, 1U, &result);
	if (is_nan != 0)
		return result;

	/* A zero is a pole whose result is -infinity. */
	zfp_unpack(format, x, &unpacked);
	if (unpacked.kind == ZFP_KIND_ZERO) {
		result = __libm_ld_pole(format, 1U);
		return result;
	}

	/* An infinity has the exponent +infinity. */
	if (unpacked.kind == ZFP_KIND_INFINITE) {
		result = zfp_infinity(format, 0U);
		return result;
	}

	/* A number has the exponent of its leading bit, subnormal ones included. */
	result = ld_pack_integer(format, unpacked.exponent);

	/* Succeeded: the exponent as a value. */
	return result;
}

/*
 * Returns the exponent of a value as an int.
 *
 * Values referenced: C17 7.12.6.5 and F.10.3.5.
 */
int
__libm_ld_ilogb(
	const struct zfp_format *format,
	struct zfp_bits x)
{
	struct zfp_unpacked unpacked;
	int exponent;
	int domain;

	/* Takes the value apart; an operand without an exponent is a domain error. */
	zfp_unpack(format, x, &unpacked);
	domain = 0;
	switch (unpacked.kind) {
	case ZFP_KIND_NORMAL:
	case ZFP_KIND_SUBNORMAL:
		exponent = unpacked.exponent;
		break;
	case ZFP_KIND_ZERO:
		exponent = FP_ILOGB0;
		domain = 1;
		break;
	case ZFP_KIND_INFINITE:
		exponent = INT_MAX;
		domain = 1;
		break;
	default:
		exponent = FP_ILOGBNAN;
		domain = 1;
		break;
	}

	/* Reports the error; the NaN that stands for it is not a result here. */
	if (domain != 0)
		(void)__libm_ld_invalid(format);

	/* Succeeded: the exponent, or the value C assigns to the operand without one. */
	return exponent;
}

/*
 * Multiplies a value by a power of two, rounded once.
 *
 * Values referenced: C17 7.12.6.6 and 7.12.6.13.
 */
struct zfp_bits
__libm_ld_scale(
	const struct zfp_format *format,
	int mode,
	struct zfp_bits x,
	int64_t n)
{
	struct zfp_unpacked unpacked;
	struct zfp_wide wide;
	struct zfp_bits result;
	int64_t distance;
	int64_t scale;
	int is_nan;

	/* A NaN operand gives the NaN result. */
	is_nan = __libm_ld_propagate(format, &x, 1U, &result);
	if (is_nan != 0)
		return result;

	/* A zero and an infinity are returned as they are. */
	zfp_unpack(format, x, &unpacked);
	if (unpacked.kind == ZFP_KIND_ZERO)
		return x;
	if (unpacked.kind == ZFP_KIND_INFINITE)
		return x;

	/* Cuts a huge distance to one that already leaves the range. */
	distance = n;
	if (distance > LD_SCALE_LIMIT)
		distance = LD_SCALE_LIMIT;
	if (distance < -LD_SCALE_LIMIT)
		distance = -LD_SCALE_LIMIT;

	/* Takes the significand as an integer and weighs its last bit. */
	zfp_limbs_clear(wide.limb, ZFP_WIDE_LIMBS);
	wide.limb[0] = unpacked.significand[0];
	wide.limb[1] = unpacked.significand[1];
	scale = (int64_t)unpacked.exponent - (int64_t)(format->precision - 1U) + distance;

	/* Rounds the exact product once, which reports a range error. */
	result = __libm_ld_finish(format, mode, unpacked.sign, scale, &wide, 0);

	/* Succeeded: x * 2^n. */
	return result;
}

/*
 * Splits a value into its integral and fractional parts.
 *
 * Values referenced: C17 7.12.6.12 and F.10.3.12.
 */
struct zfp_bits
__libm_ld_modf(
	const struct zfp_format *format,
	struct zfp_bits x,
	struct zfp_bits *integral)
{
	uint64_t whole[ZFP_SIGNIFICAND_LIMBS];
	uint64_t fraction[ZFP_SIGNIFICAND_LIMBS];
	struct zfp_unpacked unpacked;
	struct zfp_bits zero;
	struct zfp_bits result;
	unsigned int fraction_bits;
	int64_t scale;
	int is_nan;

	/* A NaN operand gives the NaN result in both places. */
	is_nan = __libm_ld_propagate(format, &x, 1U, &result);
	if (is_nan != 0) {
		*integral = result;
		return result;
	}

	/* A zero is its own integral part and its own rest. */
	zfp_unpack(format, x, &unpacked);
	if (unpacked.kind == ZFP_KIND_ZERO) {
		*integral = x;
		return x;
	}

	/* An infinity, and a value with no bit below weight 0, leave no rest. */
	zero = zfp_zero(format, unpacked.sign);
	if (unpacked.kind == ZFP_KIND_INFINITE ||
	    unpacked.exponent >= (int)format->precision - 1) {
		*integral = x;
		return zero;
	}

	/* The weight of the last bit of the significand. */
	scale = (int64_t)unpacked.exponent - (int64_t)(format->precision - 1U);

	/* A magnitude below 1 is all rest, and written in its canonical form. */
	if (unpacked.exponent < 0) {
		*integral = zero;
		result = ld_pack_exact(format, unpacked.sign, scale, unpacked.significand);
		return result;
	}

	/* The bits below weight 0 are the rest; the ones above it are the integral part. */
	fraction_bits = format->precision - 1U - (unsigned int)unpacked.exponent;
	whole[0] = unpacked.significand[0];
	whole[1] = unpacked.significand[1];
	(void)zfp_limbs_shift_right(whole, ZFP_SIGNIFICAND_LIMBS, fraction_bits);
	zfp_limbs_shift_left(whole, ZFP_SIGNIFICAND_LIMBS, fraction_bits);
	fraction[0] = unpacked.significand[0];
	fraction[1] = unpacked.significand[1];
	(void)zfp_limbs_subtract(fraction, whole, ZFP_SIGNIFICAND_LIMBS);

	/* Builds both parts, a zero rest taking the sign of x. */
	*integral = ld_pack_exact(format, unpacked.sign, scale, whole);
	result = ld_pack_exact(format, unpacked.sign, scale, fraction);

	/* Succeeded: the rest. */
	return result;
}

/*
 * Returns the larger of two values, ignoring a single NaN.
 */
struct zfp_bits
__libm_ld_maximum(
	const struct zfp_format *format,
	struct zfp_bits x,
	struct zfp_bits y)
{
	struct zfp_bits result;

	/* Picks the larger of the two. */
	result = ld_extreme(format, x, y, 1);

	/* Succeeded: the maximum. */
	return result;
}

/*
 * Returns the smaller of two values, ignoring a single NaN.
 */
struct zfp_bits
__libm_ld_minimum(
	const struct zfp_format *format,
	struct zfp_bits x,
	struct zfp_bits y)
{
	struct zfp_bits result;

	/* Picks the smaller of the two. */
	result = ld_extreme(format, x, y, 0);

	/* Succeeded: the minimum. */
	return result;
}

/*
 * Returns the neighbour of a value in the direction of another.
 *
 * The step is made on the encoding read as an integer, so the rounding
 * direction has no part in it.
 *
 * Values referenced: C17 7.12.11.3 and F.10.8.3.
 */
struct zfp_bits
__libm_ld_next(
	const struct zfp_format *format,
	struct zfp_bits x,
	struct zfp_bits y)
{
	struct zfp_bits operands[2];
	struct zfp_unpacked from;
	struct zfp_unpacked toward;
	struct zfp_unpacked produced;
	struct zfp_bits result;
	int increase;
	int order;
	int is_nan;

	/* A NaN operand gives the NaN result. */
	operands[0] = x;
	operands[1] = y;
	is_nan = __libm_ld_propagate(format, operands, 2U, &result);
	if (is_nan != 0)
		return result;

	/* Equal values give y itself, the sign of a zero included. */
	zfp_unpack(format, x, &from);
	zfp_unpack(format, y, &toward);
	order = ld_compare(&from, &toward);
	if (order == 0) {
		result = ld_canonical(format, y);
		return result;
	}

	/*
	 * From a zero the neighbour is the smallest value on the side of y.  From
	 * any other value the magnitude grows when y is further from zero on the
	 * same side, and shrinks otherwise.
	 */
	if (from.kind == ZFP_KIND_ZERO) {
		result = zfp_smallest(format, toward.sign);
	} else {
		increase = 0;
		if (from.sign == 0U && order < 0)
			increase = 1;
		else if (from.sign != 0U && order > 0)
			increase = 1;

		/* The two long formats lay out their bits differently. */
		if (format->explicit_integer_bit) {
			result = ld_step_x87(format, x, increase);
		} else {
			result = ld_step_binary128(format, x, increase);
		}
	}

	/* A step past the range, or into the subnormal values, is a range error. */
	zfp_unpack(format, result, &produced);
	if (produced.kind == ZFP_KIND_INFINITE) {
		errno = ERANGE;
		(void)feraiseexcept(FE_OVERFLOW | FE_INEXACT);
	} else if (produced.kind == ZFP_KIND_SUBNORMAL || produced.kind == ZFP_KIND_ZERO) {
		errno = ERANGE;
		(void)feraiseexcept(FE_UNDERFLOW | FE_INEXACT);
	}

	/* Succeeded: the neighbour of x. */
	return result;
}

/* Returns the bit of the high word that holds the sign. */
static uint64_t
ld_sign_mask(
	const struct zfp_format *format)
{
	/* The x87 format keeps the sign right above its 15-bit field. */
	if (format->explicit_integer_bit)
		return UINT64_C(1) << 15;

	/* binary128 keeps it at the top of the high half. */
	return UINT64_C(1) << 63;
}

/* Builds significand * 2^scale, which the format holds exactly. */
static struct zfp_bits
ld_pack_exact(
	const struct zfp_format *format,
	unsigned int sign,
	int64_t scale,
	const uint64_t *significand)
{
	struct zfp_wide wide;
	struct zfp_bits result;
	unsigned int status;

	/* Takes the significand as the integer of the value. */
	zfp_limbs_clear(wide.limb, ZFP_WIDE_LIMBS);
	wide.limb[0] = significand[0];
	wide.limb[1] = significand[1];

	/* Nothing is rounded, so the status is 0 and the direction is not used. */
	result = zfp_round_pack(format, ZFP_ROUND_NEAREST, sign, scale, &wide, 0, &status);

	/* Succeeded: the value. */
	return result;
}

/* Builds the value of a small integer. */
static struct zfp_bits
ld_pack_integer(
	const struct zfp_format *format,
	int number)
{
	uint64_t magnitude[ZFP_SIGNIFICAND_LIMBS];
	struct zfp_bits result;
	unsigned int sign;
	int64_t wide_number;

	/* Splits the number into its sign and magnitude, in a type that holds both ends. */
	wide_number = number;
	sign = 0U;
	if (wide_number < 0) {
		sign = 1U;
		wide_number = -wide_number;
	}

	/* The magnitude is the integer itself, and 0 is +0. */
	magnitude[0] = (uint64_t)wide_number;
	magnitude[1] = 0U;
	result = ld_pack_exact(format, sign, 0, magnitude);

	/* Succeeded: the integer. */
	return result;
}

/* Reports whether an operand is a NaN or an encoding the processor refuses. */
static int
ld_is_not_a_number(
	const struct zfp_unpacked *unpacked)
{
	/* Both of them take the NaN path of a function. */
	if (unpacked->kind == ZFP_KIND_NAN)
		return 1;
	if (unpacked->kind == ZFP_KIND_INVALID)
		return 1;

	/* A number, a zero or an infinity. */
	return 0;
}

/* Returns the exponent an operand is ordered by. */
static int
ld_order_exponent(
	const struct zfp_unpacked *unpacked)
{
	/* A zero is below every number and an infinity above every one. */
	if (unpacked->kind == ZFP_KIND_ZERO)
		return INT_MIN;
	if (unpacked->kind == ZFP_KIND_INFINITE)
		return INT_MAX;

	/* A number is ordered by the weight of its leading bit. */
	return unpacked->exponent;
}

/* Orders two values that are not NaNs: -1, 0 or 1, the two zeros being equal. */
static int
ld_compare(
	const struct zfp_unpacked *left,
	const struct zfp_unpacked *right)
{
	int left_exponent;
	int right_exponent;
	int magnitude;

	/* Zeros are equal whatever their signs are. */
	if (left->kind == ZFP_KIND_ZERO && right->kind == ZFP_KIND_ZERO)
		return 0;

	/* Values of different signs are ordered by the sign. */
	if (left->sign != right->sign) {
		if (left->sign != 0U)
			return -1;
		return 1;
	}

	/* The magnitudes are ordered by the exponent, and then by the significand. */
	left_exponent = ld_order_exponent(left);
	right_exponent = ld_order_exponent(right);
	if (left_exponent < right_exponent) {
		magnitude = -1;
	} else if (left_exponent > right_exponent) {
		magnitude = 1;
	} else {
		magnitude = zfp_limbs_compare(left->significand, right->significand, ZFP_SIGNIFICAND_LIMBS);
	}

	/* Of two negative values the larger magnitude is the smaller value. */
	if (left->sign != 0U)
		magnitude = -magnitude;

	/* Succeeded: the order of the values. */
	return magnitude;
}

/*
 * Picks the larger of two values when larger is not 0, and the smaller one
 * otherwise (C17 F.10.9.2: a single NaN is ignored, and the zeros are ordered
 * -0 below +0).
 */
static struct zfp_bits
ld_extreme(
	const struct zfp_format *format,
	struct zfp_bits x,
	struct zfp_bits y,
	int larger)
{
	struct zfp_bits operands[2];
	struct zfp_unpacked left;
	struct zfp_unpacked right;
	struct zfp_bits result;
	unsigned int sign;
	int left_nan;
	int right_nan;
	int order;

	/* Takes both operands apart and finds which of them are no numbers. */
	zfp_unpack(format, x, &left);
	zfp_unpack(format, y, &right);
	left_nan = ld_is_not_a_number(&left);
	right_nan = ld_is_not_a_number(&right);

	/* A signaling NaN raises; a single NaN is replaced by the other operand. */
	if (left_nan != 0 || right_nan != 0) {
		operands[0] = x;
		operands[1] = y;
		(void)__libm_ld_propagate(format, operands, 2U, &result);
		if (left_nan == 0)
			result = x;
		else if (right_nan == 0)
			result = y;

		/* The other operand, or the NaN result of two NaNs. */
		return result;
	}

	/* Turns the order so that a positive one means x is wanted. */
	order = ld_compare(&left, &right);
	if (larger == 0)
		order = -order;

	/* Returns the operand that is wanted when they differ. */
	if (order > 0)
		return x;
	if (order < 0)
		return y;

	/* Two zeros of different signs: +0 is the larger one. */
	if (left.kind == ZFP_KIND_ZERO && left.sign != right.sign) {
		sign = 1U;
		if (larger != 0)
			sign = 0U;
		result = zfp_zero(format, sign);
		return result;
	}

	/* Equal values: the first one. */
	return x;
}

/* Writes an x87 pseudo-denormal as the normal value of field 1 it stands for. */
static struct zfp_bits
ld_canonical(
	const struct zfp_format *format,
	struct zfp_bits bits)
{
	/* Only the x87 format has the pseudo-denormals: field 0 with J set. */
	if (format->explicit_integer_bit &&
	    (bits.high & LD_X87_FIELD_MASK) == 0U &&
	    (bits.low & LD_X87_LEADING_BIT) != 0U)
		bits.high |= 1U;

	/* Succeeded: the same value in its canonical form. */
	return bits;
}

/* Moves the magnitude of a nonzero x87 value one step up or down. */
static struct zfp_bits
ld_step_x87(
	const struct zfp_format *format,
	struct zfp_bits x,
	int increase)
{
	struct zfp_bits result;
	uint64_t sign;
	uint64_t field;
	uint64_t significand;
	uint64_t mask;

	/* Starts from the canonical form, split into its parts. */
	result = ld_canonical(format, x);
	mask = ld_sign_mask(format);
	sign = result.high & mask;
	field = result.high & LD_X87_FIELD_MASK;
	significand = result.low;

	/* Counts on the significand, carrying into the field at the ends of it. */
	if (increase != 0) {
		if (significand == UINT64_MAX) {
			field++;
			significand = LD_X87_LEADING_BIT;
		} else if (field == 0U && significand == LD_X87_LEADING_BIT - 1U) {
			field = 1U;
			significand = LD_X87_LEADING_BIT;
		} else {
			significand++;
		}
	} else {
		if (significand == LD_X87_LEADING_BIT) {
			/* Below the leading bit the next value is one exponent down. */
			if (field >= 2U) {
				field--;
				significand = UINT64_MAX;
			} else {
				field = 0U;
				significand = LD_X87_LEADING_BIT - 1U;
			}
		} else {
			significand--;
		}
	}

	/* Succeeded: the neighbour, with the sign of x. */
	result.high = sign | field;
	result.low = significand;
	return result;
}

/* Moves the magnitude of a nonzero binary128 value one step up or down. */
static struct zfp_bits
ld_step_binary128(
	const struct zfp_format *format,
	struct zfp_bits x,
	int increase)
{
	struct zfp_bits result;
	uint64_t mask;
	uint64_t high;
	uint64_t low;

	/* The magnitude is one 127-bit integer below the sign. */
	mask = ld_sign_mask(format);
	high = x.high & ~mask;
	low = x.low;

	/* Adds or takes one, carrying between the halves. */
	if (increase != 0) {
		low++;
		if (low == 0U)
			high++;
	} else {
		if (low == 0U)
			high--;
		low--;
	}

	/* Succeeded: the neighbour, with the sign of x. */
	result.high = high | (x.high & mask);
	result.low = low;
	return result;
}

#endif
