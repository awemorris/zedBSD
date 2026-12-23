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

#include <stdint.h>

#include "src/libc/math/long-double-core.h"

/*
 * Returns the remainder with the quotient cut towards zero.
 */
struct zfp_bits
__libm_ld_fmod(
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
 * Returns the remainder with the quotient rounded to nearest even, and the low bits of that quotient.
 */
struct zfp_bits
__libm_ld_remquo(
	const struct zfp_format *format,
	struct zfp_bits x,
	struct zfp_bits y,
	int *quotient)
{
	struct zfp_bits result;

	/* Not written yet: nothing calls this function. */
	(void)format;
	(void)x;
	(void)y;
	(void)quotient;

	/* A placeholder encoding. */
	result.high = 0U;
	result.low = 0U;
	return result;
}
