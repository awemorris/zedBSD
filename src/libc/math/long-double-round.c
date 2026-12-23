/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Rounding of long double encodings to integral values and to integers.
 *
 * The bits below the unit are cut off and compared with one half, and
 * zfp_round_increment decides, as it does for every other rounding.
 */

#include <fenv.h>
#include <float.h>
#include <stdint.h>

#include "src/libc/math/long-double-core.h"

/* Where long double is double, these functions are not built. */
#if LDBL_MANT_DIG != 53

static void ld_split(const struct zfp_format *format, const struct zfp_unpacked *unpacked, uint64_t *whole, int *rest);
static void ld_round_whole(int mode, unsigned int sign, int rest, uint64_t *whole);

/*
 * Rounds a value to an integral value of the format.
 */
struct zfp_bits
__libm_ld_round_integral(
	const struct zfp_format *format,
	int mode,
	struct zfp_bits x,
	int raise_inexact)
{
	struct zfp_unpacked unpacked;
	struct zfp_wide wide;
	struct zfp_bits result;
	uint64_t whole[ZFP_SIGNIFICAND_LIMBS];
	int handled;
	int rest;

	/* A NaN operand, or one the processor refuses, decides the result. */
	handled = __libm_ld_propagate(format, &x, 1U, &result);
	if (handled != 0)
		return result;

	/* Takes the value apart to look at its exponent. */
	zfp_unpack(format, x, &unpacked);

	/* A zero and an infinity have no fraction to round. */
	if (unpacked.kind == ZFP_KIND_ZERO)
		return x;
	if (unpacked.kind == ZFP_KIND_INFINITE)
		return x;

	/* Nor has a value whose last bit already weighs one or more. */
	if (unpacked.exponent >= (int)format->precision - 1)
		return x;

	/* Cuts below the unit and asks the direction whether to step away from zero. */
	ld_split(format, &unpacked, whole, &rest);
	ld_round_whole(mode, unpacked.sign, rest, whole);

	/* The whole number fits in P bits, so the packing is exact; 0 is the zero of the sign. */
	wide.limb[0] = whole[0];
	wide.limb[1] = whole[1];
	wide.limb[2] = 0U;
	wide.limb[3] = 0U;
	result = __libm_ld_finish(format, ZFP_ROUND_NEAREST, unpacked.sign, 0, &wide, 0);

	/* Reports that the value changed, when the caller asks for it. */
	if (raise_inexact != 0 && rest != ZFP_REST_ZERO)
		(void)feraiseexcept(FE_INEXACT);

	/* Succeeded: the integral value. */
	return result;
}

/*
 * Rounds a value to a 64-bit integer, or reports that it does not fit.
 */
int64_t
__libm_ld_to_int64(
	const struct zfp_format *format,
	int mode,
	struct zfp_bits x,
	int raise_inexact)
{
	struct zfp_unpacked unpacked;
	uint64_t whole[ZFP_SIGNIFICAND_LIMBS];
	uint64_t limit;
	unsigned int distance;
	int rest;

	/* Takes the value apart. */
	zfp_unpack(format, x, &unpacked);

	/* A NaN, an encoding the processor refuses and an infinity have no integer. */
	if (unpacked.kind == ZFP_KIND_NAN ||
	    unpacked.kind == ZFP_KIND_INVALID ||
	    unpacked.kind == ZFP_KIND_INFINITE) {
		(void)__libm_ld_invalid(format);
		return INT64_MIN;
	}

	/* A zero is 0. */
	if (unpacked.kind == ZFP_KIND_ZERO)
		return 0;

	/* A value of 2^64 or more is out of range for any sign. */
	if (unpacked.exponent >= 64) {
		(void)__libm_ld_invalid(format);
		return INT64_MIN;
	}

	/*
	 * A value with no fraction is its significand moved up; any other value is
	 * cut below the unit and rounded.
	 */
	if (unpacked.exponent >= (int)format->precision - 1) {
		/* Only the x87 exponent 63, which is P - 1, gets here (binary128 has P - 1 = 112): the distance is 0. */
		distance = (unsigned int)(unpacked.exponent - ((int)format->precision - 1));
		whole[0] = unpacked.significand[0];
		whole[1] = unpacked.significand[1];
		zfp_limbs_shift_left(whole, ZFP_SIGNIFICAND_LIMBS, distance);
		rest = ZFP_REST_ZERO;
	} else {
		ld_split(format, &unpacked, whole, &rest);
		ld_round_whole(mode, unpacked.sign, rest, whole);
	}

	/* The largest magnitude the sign allows: 2^63 - 1 when positive, 2^63 when negative. */
	limit = (uint64_t)INT64_MAX;
	if (unpacked.sign != 0U)
		limit++;

	/* The rounded magnitude decides whether the value fits; a failure raises no inexact. */
	if (whole[1] != 0U || whole[0] > limit) {
		(void)__libm_ld_invalid(format);
		return INT64_MIN;
	}

	/* Reports that the value changed, when the caller asks for it. */
	if (raise_inexact != 0 && rest != ZFP_REST_ZERO)
		(void)feraiseexcept(FE_INEXACT);

	/* A negative value is taken in unsigned arithmetic, so that 2^63 becomes INT64_MIN. */
	if (unpacked.sign != 0U)
		return (int64_t)(0U - whole[0]);

	/* Succeeded: the positive integer. */
	return (int64_t)whole[0];
}

/*
 * Splits a value below 2^(P - 1) into its whole number (two limbs) and the
 * ZFP_REST_ value of the fraction that was dropped.
 */
static void
ld_split(
	const struct zfp_format *format,
	const struct zfp_unpacked *unpacked,
	uint64_t *whole,
	int *rest)
{
	uint64_t half;
	unsigned int fraction_bits;
	int lost;

	/* The unit weighs as much as this many bits above the end of the significand. */
	fraction_bits = (unsigned int)((int)format->precision - 1 - unpacked->exponent);
	whole[0] = unpacked->significand[0];
	whole[1] = unpacked->significand[1];

	/* Drops all but the highest of the fraction bits, and notes whether they held anything. */
	lost = zfp_limbs_shift_right(whole, ZFP_SIGNIFICAND_LIMBS, fraction_bits - 1U);

	/* The highest fraction bit is worth one half of the unit. */
	half = whole[0] & 1U;
	(void)zfp_limbs_shift_right(whole, ZFP_SIGNIFICAND_LIMBS, 1U);

	/* Names the rest by the half bit and by whether anything lies below it. */
	if (half != 0U && lost != 0) {
		*rest = ZFP_REST_ABOVE_HALF;
	} else if (half != 0U) {
		*rest = ZFP_REST_HALF;
	} else if (lost != 0) {
		*rest = ZFP_REST_BELOW_HALF;
	} else {
		*rest = ZFP_REST_ZERO;
	}
}

/*
 * Adds one to a whole number (two limbs) when the direction asks for it.
 */
static void
ld_round_whole(
	int mode,
	unsigned int sign,
	int rest,
	uint64_t *whole)
{
	uint64_t one[ZFP_SIGNIFICAND_LIMBS];
	int increment;

	/* Asks the direction whether the dropped fraction moves the value away from zero. */
	increment = zfp_round_increment(mode, sign, rest, (int)(whole[0] & 1U));
	if (increment == 0)
		return;

	/* Adds one unit; the carry can reach the second limb. */
	one[0] = 1U;
	one[1] = 0U;
	(void)zfp_limbs_add(whole, one, ZFP_SIGNIFICAND_LIMBS);
}

#endif
