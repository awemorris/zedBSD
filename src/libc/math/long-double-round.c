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

#include <errno.h>
#include <fenv.h>
#include <stdint.h>

#include "src/libc/math/long-double-core.h"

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
	struct zfp_bits result;

	/* Not written yet: nothing calls this function. */
	(void)format;
	(void)mode;
	(void)x;
	(void)raise_inexact;

	/* A placeholder encoding. */
	result.high = 0U;
	result.low = 0U;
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
	/* Not written yet: nothing calls this function. */
	(void)format;
	(void)mode;
	(void)x;
	(void)raise_inexact;
	return 0;
}
