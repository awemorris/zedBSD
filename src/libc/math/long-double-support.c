/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the exact functions of long double share: domain errors and poles, NaN
 * operands, and the rounding that reports range errors in errno.
 */

#include <errno.h>
#include <fenv.h>
#include <stdint.h>

#include "src/libc/math/long-double-core.h"

/*
 * Reports a domain error and returns the quiet NaN that stands for it.
 */
struct zfp_bits
__libm_ld_invalid(
	const struct zfp_format *format)
{
	struct zfp_bits result;

	/* Not written yet: nothing calls this function. */
	(void)format;

	/* A placeholder encoding. */
	result.high = 0U;
	result.low = 0U;
	return result;
}

/*
 * Reports a pole and returns the infinity of the given sign.
 */
struct zfp_bits
__libm_ld_pole(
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
 * Chooses the NaN result of a function with a NaN operand.
 */
int
__libm_ld_propagate(
	const struct zfp_format *format,
	const struct zfp_bits *operands,
	unsigned int count,
	struct zfp_bits *result)
{
	/* Not written yet: nothing calls this function. */
	(void)format;
	(void)operands;
	(void)count;
	(void)result;
	return 0;
}

/*
 * Rounds an exact value and reports a range error in errno.
 */
struct zfp_bits
__libm_ld_finish(
	const struct zfp_format *format,
	int mode,
	unsigned int sign,
	int64_t scale,
	const struct zfp_wide *wide,
	int sticky)
{
	struct zfp_bits result;

	/* Not written yet: nothing calls this function. */
	(void)format;
	(void)mode;
	(void)sign;
	(void)scale;
	(void)wide;
	(void)sticky;

	/* A placeholder encoding. */
	result.high = 0U;
	result.low = 0U;
	return result;
}
