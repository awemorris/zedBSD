/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Rounding and packing of the binary floating-point formats.
 *
 * Everything is integer arithmetic on 64-bit limbs, without a 128-bit type of
 * the compiler.  Exceptions are raised only by zfp_round_pack, through
 * feraiseexcept, so the code reaches the environment in the same way whether
 * the environment is kept in software or in the processor.
 */

#include <fenv.h>
#include <stdint.h>

#include "src/libc/fpformat.h"

/*
 * binary32: 24 bits of precision, 8 exponent bits, exponents -126 to 127.
 *
 * Values referenced: IEEE 754-2019 table 3.5.
 */
const struct zfp_format zfp_binary32 = { 24U, 8U, -126, 127, 0 };

/*
 * binary64: 53 bits of precision, 11 exponent bits, exponents -1022 to 1023.
 *
 * Values referenced: IEEE 754-2019 table 3.5.
 */
const struct zfp_format zfp_binary64 = { 53U, 11U, -1022, 1023, 0 };

/*
 * The x87 double extended format: 64 bits of precision with the leading bit
 * stored, 15 exponent bits, exponents -16382 to 16383.
 *
 * Values referenced: Intel SDM volume 1, 4.2.2, table 4-3.
 */
const struct zfp_format zfp_x87_extended = { 64U, 15U, -16382, 16383, 1 };

/*
 * binary128: 113 bits of precision, 15 exponent bits, exponents -16382 to
 * 16383.
 *
 * Values referenced: IEEE 754-2019 table 3.5.
 */
const struct zfp_format zfp_binary128 = { 113U, 15U, -16382, 16383, 0 };

/*
 * Decides whether a rounding adds one to the magnitude it keeps.
 */
int
zfp_round_increment(
	int mode,
	unsigned int sign,
	int rest,
	int last_odd)
{
	/* Not written yet: nothing calls this function. */
	(void)mode;
	(void)sign;
	(void)rest;
	(void)last_odd;
	return 0;
}

/*
 * Reads the rounding direction of the environment as a ZFP_ROUND_ value.
 */
int
zfp_current_round(void)
{
	/* Not written yet: nothing calls this function. */
	return 0;
}

/*
 * Takes an encoding apart into kind, sign, exponent and significand.
 */
void
zfp_unpack(
	const struct zfp_format *format,
	struct zfp_bits bits,
	struct zfp_unpacked *unpacked)
{
	/* Not written yet: nothing calls this function. */
	(void)format;
	(void)bits;
	(void)unpacked;
}

/*
 * Rounds an exact value once and encodes the result.
 */
struct zfp_bits
zfp_round_pack(
	const struct zfp_format *format,
	int mode,
	unsigned int sign,
	int64_t scale,
	const struct zfp_wide *wide,
	int sticky,
	unsigned int *status)
{
	struct zfp_bits result;

	/* Not written yet: nothing calls this function. */
	(void)format;
	(void)mode;
	(void)sign;
	(void)scale;
	(void)wide;
	(void)sticky;
	(void)status;

	/* A placeholder encoding. */
	result.high = 0U;
	result.low = 0U;
	return result;
}

/*
 * Builds the zero of a sign.
 */
struct zfp_bits
zfp_zero(
	const struct zfp_format *format,
	unsigned int sign)
{
	struct zfp_bits result;

	/* Not written yet: nothing calls this function. */
	(void)format;
	(void)sign;

	/* A placeholder encoding. */
	result.high = 0U;
	result.low = 0U;
	return result;
}

/*
 * Builds the infinity of a sign.
 */
struct zfp_bits
zfp_infinity(
	const struct zfp_format *format,
	unsigned int sign)
{
	struct zfp_bits result;

	/* Not written yet: nothing calls this function. */
	(void)format;
	(void)sign;

	/* A placeholder encoding. */
	result.high = 0U;
	result.low = 0U;
	return result;
}

/*
 * Builds the largest finite value of a sign.
 */
struct zfp_bits
zfp_maximum(
	const struct zfp_format *format,
	unsigned int sign)
{
	struct zfp_bits result;

	/* Not written yet: nothing calls this function. */
	(void)format;
	(void)sign;

	/* A placeholder encoding. */
	result.high = 0U;
	result.low = 0U;
	return result;
}

/*
 * Builds the smallest subnormal value of a sign.
 */
struct zfp_bits
zfp_smallest(
	const struct zfp_format *format,
	unsigned int sign)
{
	struct zfp_bits result;

	/* Not written yet: nothing calls this function. */
	(void)format;
	(void)sign;

	/* A placeholder encoding. */
	result.high = 0U;
	result.low = 0U;
	return result;
}

/*
 * Builds the default quiet NaN of a sign.
 */
struct zfp_bits
zfp_quiet_nan(
	const struct zfp_format *format,
	unsigned int sign)
{
	struct zfp_bits result;

	/* Not written yet: nothing calls this function. */
	(void)format;
	(void)sign;

	/* A placeholder encoding. */
	result.high = 0U;
	result.low = 0U;
	return result;
}

/*
 * Sets an integer to 0.
 */
void
zfp_limbs_clear(
	uint64_t *limbs,
	unsigned int count)
{
	/* Not written yet: nothing calls this function. */
	(void)limbs;
	(void)count;
}

/*
 * Counts the bits of an integer up to its highest one that is set.
 */
unsigned int
zfp_limbs_bit_length(
	const uint64_t *limbs,
	unsigned int count)
{
	/* Not written yet: nothing calls this function. */
	(void)limbs;
	(void)count;
	return 0U;
}

/*
 * Orders two integers.
 */
int
zfp_limbs_compare(
	const uint64_t *left,
	const uint64_t *right,
	unsigned int count)
{
	/* Not written yet: nothing calls this function. */
	(void)left;
	(void)right;
	(void)count;
	return 0;
}

/*
 * Adds one integer to another and reports the carry.
 */
unsigned int
zfp_limbs_add(
	uint64_t *sum,
	const uint64_t *addend,
	unsigned int count)
{
	/* Not written yet: nothing calls this function. */
	(void)sum;
	(void)addend;
	(void)count;
	return 0U;
}

/*
 * Subtracts one integer from another and reports the borrow.
 */
unsigned int
zfp_limbs_subtract(
	uint64_t *difference,
	const uint64_t *subtrahend,
	unsigned int count)
{
	/* Not written yet: nothing calls this function. */
	(void)difference;
	(void)subtrahend;
	(void)count;
	return 0U;
}

/*
 * Shifts an integer left.
 */
void
zfp_limbs_shift_left(
	uint64_t *limbs,
	unsigned int count,
	unsigned int distance)
{
	/* Not written yet: nothing calls this function. */
	(void)limbs;
	(void)count;
	(void)distance;
}

/*
 * Shifts an integer right and reports whether a set bit was lost.
 */
int
zfp_limbs_shift_right(
	uint64_t *limbs,
	unsigned int count,
	unsigned int distance)
{
	/* Not written yet: nothing calls this function. */
	(void)limbs;
	(void)count;
	(void)distance;
	return 0;
}

/*
 * Multiplies two integers exactly.
 */
void
zfp_limbs_multiply(
	uint64_t *product,
	const uint64_t *left,
	const uint64_t *right,
	unsigned int count)
{
	/* Not written yet: nothing calls this function. */
	(void)product;
	(void)left;
	(void)right;
	(void)count;
}
