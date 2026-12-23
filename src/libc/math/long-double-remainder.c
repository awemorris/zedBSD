/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Exact remainders of long double encodings.
 *
 * The dividend is reduced modulo the divisor by long division on the integer
 * significands, one bit of the quotient at a time.  The partial remainder stays
 * below the divisor, so nothing is rounded.
 */

#include <float.h>
#include <stdint.h>

#include "src/libc/math/long-double-core.h"

/* Where long double is double, these functions are not built. */
#if LDBL_MANT_DIG != 53

static int ld_special(const struct zfp_format *format, struct zfp_bits x, struct zfp_bits y, struct zfp_unpacked *dividend, struct zfp_unpacked *divisor, struct zfp_bits *result);
static uint32_t ld_divide(const struct zfp_unpacked *dividend, const struct zfp_unpacked *divisor, uint64_t *remainder);
static struct zfp_bits ld_pack(const struct zfp_format *format, unsigned int sign, int exponent, const uint64_t *remainder);

/*
 * Returns the remainder with the quotient cut towards zero.
 */
struct zfp_bits
__libm_ld_fmod(
	const struct zfp_format *format,
	struct zfp_bits x,
	struct zfp_bits y)
{
	struct zfp_unpacked dividend;
	struct zfp_unpacked divisor;
	struct zfp_bits result;
	uint64_t remainder[ZFP_SIGNIFICAND_LIMBS];
	int decided;

	/* NaNs, infinities and zeros give the result without a division. */
	decided = ld_special(format, x, y, &dividend, &divisor, &result);
	if (decided != 0)
		return result;

	/* A dividend with a lower exponent is smaller than the divisor: it is the remainder. */
	if (dividend.exponent < divisor.exponent)
		return x;

	/* Reduces the dividend; the remainder keeps the sign of x, a zero too. */
	(void)ld_divide(&dividend, &divisor, remainder);
	result = ld_pack(format, dividend.sign, divisor.exponent, remainder);

	/* Succeeded: the exact remainder. */
	return result;
}

/*
 * Returns the remainder with the quotient rounded to nearest even, and the low
 * bits of that quotient.
 */
struct zfp_bits
__libm_ld_remquo(
	const struct zfp_format *format,
	struct zfp_bits x,
	struct zfp_bits y,
	int *quotient)
{
	struct zfp_unpacked dividend;
	struct zfp_unpacked divisor;
	struct zfp_bits result;
	uint64_t remainder[ZFP_SIGNIFICAND_LIMBS];
	uint64_t twice[ZFP_SIGNIFICAND_LIMBS];
	uint32_t low_quotient;
	unsigned int sign;
	int decided;
	int difference;
	int exponent;
	int order;
	int away;
	int magnitude;

	/* The quotient of a NaN, a domain error and a result that is x is 0. */
	*quotient = 0;

	/* NaNs, infinities and zeros give the result without a division. */
	decided = ld_special(format, x, y, &dividend, &divisor, &result);
	if (decided != 0)
		return result;

	/* Below half of the divisor the nearest quotient is 0. */
	difference = dividend.exponent - divisor.exponent;
	if (difference < -1)
		return x;

	/*
	 * One exponent below the divisor, the dividend is more than half of it
	 * only when its significand is the larger one; a tie keeps the even
	 * quotient 0.  Otherwise the division finds the quotient cut to an
	 * integer.
	 */
	if (difference == -1) {
		order = zfp_limbs_compare(dividend.significand, divisor.significand, ZFP_SIGNIFICAND_LIMBS);
		if (order <= 0)
			return x;

		/* The quotient is 1, and y - x in units of x's last bit is 2 * sy - sx. */
		remainder[0] = divisor.significand[0];
		remainder[1] = divisor.significand[1];
		zfp_limbs_shift_left(remainder, ZFP_SIGNIFICAND_LIMBS, 1U);
		(void)zfp_limbs_subtract(remainder, dividend.significand, ZFP_SIGNIFICAND_LIMBS);
		low_quotient = 1U;
		sign = dividend.sign ^ 1U;
		exponent = dividend.exponent;
	} else {
		low_quotient = ld_divide(&dividend, &divisor, remainder);
		sign = dividend.sign;
		exponent = divisor.exponent;

		/* Compares twice the remainder with the divisor. */
		twice[0] = remainder[0];
		twice[1] = remainder[1];
		zfp_limbs_shift_left(twice, ZFP_SIGNIFICAND_LIMBS, 1U);
		order = zfp_limbs_compare(twice, divisor.significand, ZFP_SIGNIFICAND_LIMBS);

		/* The nearer multiple is the next one above half, and at half when the quotient is odd. */
		away = 0;
		if (order > 0) {
			away = 1;
		} else if (order == 0 && (low_quotient & 1U) != 0U) {
			away = 1;
		}

		/* Takes the next multiple: the remainder turns into the rest up to the divisor, with the other sign. */
		if (away != 0) {
			twice[0] = divisor.significand[0];
			twice[1] = divisor.significand[1];
			(void)zfp_limbs_subtract(twice, remainder, ZFP_SIGNIFICAND_LIMBS);
			remainder[0] = twice[0];
			remainder[1] = twice[1];
			low_quotient++;
			sign ^= 1U;
		}
	}

	/* Packs the exact remainder. */
	result = ld_pack(format, sign, exponent, remainder);

	/* The low 31 bits of the quotient, with the sign of x / y. */
	magnitude = (int)(low_quotient & 0x7fffffffU);
	if (dividend.sign != divisor.sign)
		magnitude = -magnitude;
	*quotient = magnitude;

	/* Succeeded: the exact remainder. */
	return result;
}

/*
 * Takes the operands apart and handles those that need no division.  Returns 1
 * with *result set, or 0 with both operands taken apart and finite, not zero.
 */
static int
ld_special(
	const struct zfp_format *format,
	struct zfp_bits x,
	struct zfp_bits y,
	struct zfp_unpacked *dividend,
	struct zfp_unpacked *divisor,
	struct zfp_bits *result)
{
	struct zfp_bits operands[2];
	int handled;

	/* A NaN operand, or one the processor refuses, decides the result. */
	operands[0] = x;
	operands[1] = y;
	handled = __libm_ld_propagate(format, operands, 2U, result);
	if (handled != 0)
		return 1;

	/* Takes both operands apart. */
	zfp_unpack(format, x, dividend);
	zfp_unpack(format, y, divisor);

	/* An infinite dividend and a zero divisor are domain errors. */
	if (dividend->kind == ZFP_KIND_INFINITE || divisor->kind == ZFP_KIND_ZERO) {
		*result = __libm_ld_invalid(format);
		return 1;
	}

	/* An infinite divisor and a zero dividend leave the dividend as it is. */
	if (divisor->kind == ZFP_KIND_INFINITE || dividend->kind == ZFP_KIND_ZERO) {
		*result = x;
		return 1;
	}

	/* The division is needed. */
	return 0;
}

/*
 * Reduces the significand of the dividend by that of the divisor, one power of
 * two at a time, for a dividend exponent that is not below the divisor's.
 * Stores the remainder in units of the divisor's last bit and returns the low
 * 32 bits of the quotient.
 */
static uint32_t
ld_divide(
	const struct zfp_unpacked *dividend,
	const struct zfp_unpacked *divisor,
	uint64_t *remainder)
{
	uint32_t quotient;
	unsigned int remaining;
	int order;

	/* The first bit of the quotient, from the two significands as they are. */
	remainder[0] = dividend->significand[0];
	remainder[1] = dividend->significand[1];
	quotient = 0U;
	order = zfp_limbs_compare(remainder, divisor->significand, ZFP_SIGNIFICAND_LIMBS);
	if (order >= 0) {
		(void)zfp_limbs_subtract(remainder, divisor->significand, ZFP_SIGNIFICAND_LIMBS);
		quotient = 1U;
	}

	/*
	 * One more bit for every power of two between the exponents.  The
	 * remainder stays below the divisor, so twice it fits in two limbs.
	 */
	for (remaining = (unsigned int)(dividend->exponent - divisor->exponent);
	     remaining != 0U;
	     remaining--) {
		/* A remainder of 0 leaves only zero bits of the quotient. */
		if (remainder[0] == 0U && remainder[1] == 0U)
			break;

		/* Brings down the next power of two and takes the divisor away when it fits. */
		zfp_limbs_shift_left(remainder, ZFP_SIGNIFICAND_LIMBS, 1U);
		quotient <<= 1;
		order = zfp_limbs_compare(remainder, divisor->significand, ZFP_SIGNIFICAND_LIMBS);
		if (order >= 0) {
			(void)zfp_limbs_subtract(remainder, divisor->significand, ZFP_SIGNIFICAND_LIMBS);
			quotient |= 1U;
		}
	}

	/* Appends the zero bits left over; 32 or more push every bit out. */
	if (remaining >= 32U) {
		quotient = 0U;
	} else {
		quotient <<= remaining;
	}

	/* The low bits of the quotient. */
	return quotient;
}

/*
 * Encodes a remainder given in units of the last bit of a value of the
 * exponent; the result is exact, and 0 is the zero of the sign.
 */
static struct zfp_bits
ld_pack(
	const struct zfp_format *format,
	unsigned int sign,
	int exponent,
	const uint64_t *remainder)
{
	struct zfp_wide wide;
	struct zfp_bits result;
	int64_t scale;

	/* The remainder is the whole integer part. */
	wide.limb[0] = remainder[0];
	wide.limb[1] = remainder[1];
	wide.limb[2] = 0U;
	wide.limb[3] = 0U;
	scale = (int64_t)exponent - (int64_t)(format->precision - 1U);

	/* The value is a multiple of the smallest subnormal one, so nothing is rounded. */
	result = __libm_ld_finish(format, ZFP_ROUND_NEAREST, sign, scale, &wide, 0);

	/* The encoded remainder. */
	return result;
}

#endif
