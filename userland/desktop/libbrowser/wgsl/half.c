/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * binary16, the format of WGSL's f16: rounding a number to it, the bits of a
 * number of it, and the number some bits are.
 *
 * A binary16 number is held in a double, which holds every one exactly.  The
 * rounding compares the integer part and the rest itself, so that it does not
 * depend on the rounding mode of the machine.
 */

#include "wgsl/value.h"

#include <math.h>

/* The largest binary16 number, the exponent of the smallest quantum, and the least exponent of a normal number. */
#define HALF_MAX		65504.0
#define HALF_LEAST_QUANTUM	(-24)
#define HALF_LEAST_NORMAL	(-14)

/* The sign bit, the exponent of all ones, the mantissa, the number of its bits, its implied leading bit and the bias. */
#define HALF_SIGN		0x8000U
#define HALF_INFINITE		0x7c00U
#define HALF_MANTISSA_BITS	10
#define HALF_MANTISSA		0x3ffU
#define HALF_IMPLIED		1024.0
#define HALF_BIAS		15

/*
 * Rounds a number to the nearest binary16 number, to the even one when two
 * are as near.
 *
 * Gives 0 and the number in *result, or 1 when the number is above the
 * largest binary16 number in size, or is not finite.
 */
int
wgsl_half_round(
	double exact,
	double *result)
{
	double magnitude;
	double scaled;
	double whole;
	double rest;
	double rounded;
	int exponent;
	int quantum;
	int finite;
	int odd;

	/* A number that is not finite, or is past the largest, has no binary16 number. */
	finite = isfinite(exact);
	magnitude = fabs(exact);
	if (finite == 0 || magnitude > HALF_MAX)
		return 1;

	/* A zero keeps its sign. */
	if (magnitude == 0.0) {
		*result = exact;
		return 0;
	}

	/* Finds the place of the last bit kept: ten below the leading one, and no lower than the smallest quantum. */
	(void)frexp(magnitude, &exponent);
	quantum = exponent - 1;
	if (quantum < HALF_LEAST_NORMAL)
		quantum = HALF_LEAST_NORMAL;
	quantum -= HALF_MANTISSA_BITS;
	if (quantum < HALF_LEAST_QUANTUM)
		quantum = HALF_LEAST_QUANTUM;

	/* Splits the number into whole quanta and the rest. */
	scaled = ldexp(magnitude, -quantum);
	whole = floor(scaled);
	rest = scaled - whole;

	/* Goes up past halfway, and at halfway to the even number of quanta. */
	odd = 0;
	if (fmod(whole, 2.0) != 0.0)
		odd = 1;
	if (rest > 0.5 || (rest == 0.5 && odd))
		whole += 1.0;

	/* Puts the sign back. */
	rounded = ldexp(whole, quantum);
	*result = copysign(rounded, exact);

	/* Succeeded: the nearest binary16 number. */
	return 0;
}

/*
 * Gives the 16 bits of a number of binary16, such as wgsl_half_round gives.
 */
uint32_t
wgsl_half_bits(
	double value)
{
	double magnitude;
	uint32_t sign;
	uint32_t mantissa;
	uint32_t biased;
	int exponent;
	int negative;
	int leading;

	/* Takes the sign apart, which a zero has too. */
	sign = 0;
	negative = signbit(value);
	if (negative != 0)
		sign = HALF_SIGN;
	magnitude = fabs(value);
	if (magnitude == 0.0)
		return sign;

	/* Finds the exponent of the leading bit. */
	(void)frexp(magnitude, &exponent);
	leading = exponent - 1;

	/* A small number has no leading bit and counts the smallest quanta. */
	if (leading < HALF_LEAST_NORMAL) {
		mantissa = (uint32_t)ldexp(magnitude, -HALF_LEAST_QUANTUM);
		return sign | mantissa;
	}

	/* A normal number keeps the ten bits below its leading one, and the exponent with its bias. */
	mantissa = (uint32_t)(ldexp(magnitude, HALF_MANTISSA_BITS - leading) - HALF_IMPLIED);
	biased = (uint32_t)(leading + HALF_BIAS);

	/* Succeeded: the bits of the number. */
	return sign | (biased << HALF_MANTISSA_BITS) | mantissa;
}

/*
 * Gives the number 16 bits of binary16 are, which may be an infinity or a
 * NaN.
 */
double
wgsl_half_number(
	uint32_t bits)
{
	double magnitude;
	uint32_t biased;
	uint32_t mantissa;

	/* Takes the fields apart. */
	biased = (bits & HALF_INFINITE) >> HALF_MANTISSA_BITS;
	mantissa = bits & HALF_MANTISSA;

	/* All ones in the exponent are the infinity or a NaN, none are the smallest quanta, others a normal number. */
	if (biased == HALF_INFINITE >> HALF_MANTISSA_BITS) {
		magnitude = HUGE_VAL;
		if (mantissa != 0)
			magnitude = (double)NAN;
	} else if (biased == 0) {
		magnitude = ldexp((double)mantissa, HALF_LEAST_QUANTUM);
	} else {
		magnitude = ldexp(HALF_IMPLIED + (double)mantissa, (int)biased - HALF_BIAS - HALF_MANTISSA_BITS);
	}

	/* The sign bit negates. */
	if ((bits & HALF_SIGN) != 0)
		magnitude = -magnitude;

	/* Succeeded: the number. */
	return magnitude;
}
