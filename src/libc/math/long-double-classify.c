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
 * direction has no part in them.
 */

#include <errno.h>
#include <fenv.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>

#include "src/libc/math/long-double-core.h"

/*
 * Classifies an encoding with the FP_ values of <math.h>.
 */
int
__libm_ld_fpclassify(
	const struct zfp_format *format,
	struct zfp_bits x)
{
	/* Not written yet: nothing calls this function. */
	(void)format;
	(void)x;
	return 0;
}

/*
 * Reports the sign bit of an encoding.
 */
unsigned int
__libm_ld_signbit(
	const struct zfp_format *format,
	struct zfp_bits x)
{
	/* Not written yet: nothing calls this function. */
	(void)format;
	(void)x;
	return 0U;
}

/*
 * Clears the sign bit of an encoding.
 */
struct zfp_bits
__libm_ld_fabs(
	const struct zfp_format *format,
	struct zfp_bits x)
{
	struct zfp_bits result;

	/* Not written yet: nothing calls this function. */
	(void)format;
	(void)x;

	/* A placeholder encoding. */
	result.high = 0U;
	result.low = 0U;
	return result;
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
	struct zfp_bits result;

	/* Not written yet: nothing calls this function. */
	(void)format;
	(void)x;
	(void)y;

	/* A placeholder encoding. */
	result.high = 0U;
	result.low = 0U;
	return result;
}

/*
 * Splits a value into a fraction in [0.5, 1) and a power of two.
 */
struct zfp_bits
__libm_ld_frexp(
	const struct zfp_format *format,
	struct zfp_bits x,
	int *exponent)
{
	struct zfp_bits result;

	/* Not written yet: nothing calls this function. */
	(void)format;
	(void)x;
	(void)exponent;

	/* A placeholder encoding. */
	result.high = 0U;
	result.low = 0U;
	return result;
}

/*
 * Returns the exponent of a value as a value of the format.
 */
struct zfp_bits
__libm_ld_logb(
	const struct zfp_format *format,
	struct zfp_bits x)
{
	struct zfp_bits result;

	/* Not written yet: nothing calls this function. */
	(void)format;
	(void)x;

	/* A placeholder encoding. */
	result.high = 0U;
	result.low = 0U;
	return result;
}

/*
 * Returns the exponent of a value as an int.
 */
int
__libm_ld_ilogb(
	const struct zfp_format *format,
	struct zfp_bits x)
{
	/* Not written yet: nothing calls this function. */
	(void)format;
	(void)x;
	return 0;
}

/*
 * Multiplies a value by a power of two, rounded once.
 */
struct zfp_bits
__libm_ld_scale(
	const struct zfp_format *format,
	int mode,
	struct zfp_bits x,
	int64_t n)
{
	struct zfp_bits result;

	/* Not written yet: nothing calls this function. */
	(void)format;
	(void)mode;
	(void)x;
	(void)n;

	/* A placeholder encoding. */
	result.high = 0U;
	result.low = 0U;
	return result;
}

/*
 * Splits a value into its integral and fractional parts.
 */
struct zfp_bits
__libm_ld_modf(
	const struct zfp_format *format,
	struct zfp_bits x,
	struct zfp_bits *integral)
{
	struct zfp_bits result;

	/* Not written yet: nothing calls this function. */
	(void)format;
	(void)x;
	(void)integral;

	/* A placeholder encoding. */
	result.high = 0U;
	result.low = 0U;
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

	/* Not written yet: nothing calls this function. */
	(void)format;
	(void)x;
	(void)y;

	/* A placeholder encoding. */
	result.high = 0U;
	result.low = 0U;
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

	/* Not written yet: nothing calls this function. */
	(void)format;
	(void)x;
	(void)y;

	/* A placeholder encoding. */
	result.high = 0U;
	result.low = 0U;
	return result;
}

/*
 * Returns the neighbour of a value in the direction of another.
 */
struct zfp_bits
__libm_ld_next(
	const struct zfp_format *format,
	struct zfp_bits x,
	struct zfp_bits y)
{
	struct zfp_bits result;

	/* Not written yet: nothing calls this function. */
	(void)format;
	(void)x;
	(void)y;

	/* A placeholder encoding. */
	result.high = 0U;
	result.low = 0U;
	return result;
}
