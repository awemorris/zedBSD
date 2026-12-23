/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The fused multiply-add, the square root and the positive difference of long
 * double encodings, each computed exactly in integers and rounded once.
 */

#include <stdint.h>

#include "src/libc/math/long-double-core.h"

/*
 * Returns x * y + z rounded once.
 */
struct zfp_bits
__libm_ld_fma(
	const struct zfp_format *format,
	int mode,
	struct zfp_bits x,
	struct zfp_bits y,
	struct zfp_bits z)
{
	struct zfp_bits result;

	/* Not written yet: nothing calls this function. */
	(void)format;
	(void)mode;
	(void)x;
	(void)y;
	(void)z;

	/* A placeholder encoding. */
	result.high = 0U;
	result.low = 0U;
	return result;
}

/*
 * Returns the square root of a value, correctly rounded.
 */
struct zfp_bits
__libm_ld_sqrt(
	const struct zfp_format *format,
	int mode,
	struct zfp_bits x)
{
	struct zfp_bits result;

	/* Not written yet: nothing calls this function. */
	(void)format;
	(void)mode;
	(void)x;

	/* A placeholder encoding. */
	result.high = 0U;
	result.low = 0U;
	return result;
}

/*
 * Returns the positive difference of two values, rounded once.
 */
struct zfp_bits
__libm_ld_fdim(
	const struct zfp_format *format,
	int mode,
	struct zfp_bits x,
	struct zfp_bits y)
{
	struct zfp_bits result;

	/* Not written yet: nothing calls this function. */
	(void)format;
	(void)mode;
	(void)x;
	(void)y;

	/* A placeholder encoding. */
	result.high = 0U;
	result.low = 0U;
	return result;
}
