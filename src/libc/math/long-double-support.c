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
#include <float.h>
#include <stdint.h>

#include "src/libc/math/long-double-core.h"

/* Where long double is double, the functions that use this file are not built. */
#if LDBL_MANT_DIG != 53

/*
 * Reports a domain error and returns the quiet NaN that stands for it.
 */
struct zfp_bits
__libm_ld_invalid(
	const struct zfp_format *format)
{
	struct zfp_bits result;

	/* Reports the error both ways (C17 7.12.1). */
	errno = EDOM;
	(void)feraiseexcept(FE_INVALID);

	/* Succeeded: the default NaN. */
	result = zfp_quiet_nan(format, 0U);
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

	/* Reports the error both ways (C17 7.12.1). */
	errno = ERANGE;
	(void)feraiseexcept(FE_DIVBYZERO);

	/* Succeeded: the infinity of the sign. */
	result = zfp_infinity(format, sign);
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
	struct zfp_unpacked unpacked;
	struct zfp_bits chosen;
	enum zfp_kind first_kind;
	unsigned int first;
	unsigned int index;
	unsigned int position;
	int found;
	int signaling;

	/* Looks at every operand: the first NaN gives the result, and a signaling one raises. */
	found = 0;
	signaling = 0;
	first = 0U;
	first_kind = ZFP_KIND_NAN;
	for (index = 0U; index < count; index++) {
		zfp_unpack(format, operands[index], &unpacked);

		/* Only a NaN and an encoding the processor refuses matter here. */
		if (unpacked.kind != ZFP_KIND_NAN && unpacked.kind != ZFP_KIND_INVALID)
			continue;

		/* Remembers the first of them. */
		if (found == 0) {
			found = 1;
			first = index;
			first_kind = unpacked.kind;
		}

		/* A signaling NaN and an invalid encoding are not quiet. */
		if (unpacked.quiet == 0)
			signaling = 1;
	}

	/* No operand asks for a NaN result. */
	if (found == 0)
		return 0;

	/* Raises the exception once, however many operands were signaling. */
	if (signaling != 0)
		(void)feraiseexcept(FE_INVALID);

	/* An invalid encoding has no payload to keep; a NaN becomes quiet. */
	if (first_kind == ZFP_KIND_INVALID) {
		chosen = zfp_quiet_nan(format, 0U);
	} else {
		chosen = operands[first];

		/* The quiet bit is the top bit of the fraction, bit P - 2. */
		position = format->precision - 2U;
		if (position >= 64U) {
			chosen.high |= (uint64_t)1 << (position - 64U);
		} else {
			chosen.low |= (uint64_t)1 << position;
		}
	}

	/* Succeeded: the result of the function is this NaN. */
	*result = chosen;
	return 1;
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
	unsigned int status;

	/* Rounds once, which raises the exceptions. */
	result = zfp_round_pack(format, mode, sign, scale, wide, sticky, &status);

	/* An overflow and an underflow are range errors (C17 7.12.1). */
	if ((status & (ZFP_OVERFLOW | ZFP_UNDERFLOW)) != 0U)
		errno = ERANGE;

	/* Succeeded: the rounded value. */
	return result;
}

#endif
