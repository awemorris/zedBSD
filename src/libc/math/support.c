/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Error reporting and exact packing shared by the mathematical library.
 *
 * math_errhandling promises both errno and the exception flags, so every
 * error path goes through one of these helpers and reports both.
 */

#include <errno.h>
#include <fenv.h>
#include <math.h>
#include <stdint.h>

#include "src/libc/math/math-internal.h"

/* The encoding of the default quiet NaN. */
#define LIBM_QUIET_NAN UINT64_C(0x7ff8000000000000)

/* The encoding of the largest finite positive binary64 value. */
#define LIBM_DOUBLE_MAX UINT64_C(0x7fefffffffffffff)

/* The magnitude of the smallest normal binary64 value. */
#define LIBM_DOUBLE_MIN_NORMAL UINT64_C(0x0010000000000000)

/* The binary64 encoding of FLT_MIN (2^-126). */
#define LIBM_DOUBLE_FLT_MIN UINT64_C(0x3810000000000000)

/* The binary64 encoding of 2^128, the binary32 overflow threshold. */
#define LIBM_DOUBLE_FLOAT_LIMIT UINT64_C(0x47f0000000000000)

/* The magnitude of the smallest normal binary32 value. */
#define LIBM_FLOAT_MIN_NORMAL UINT32_C(0x00800000)

/* The magnitude of twice the smallest normal binary32 value. */
#define LIBM_FLOAT_TWO_MIN_NORMAL UINT32_C(0x01000000)

static double libm_overflow_value(int mode, unsigned int sign);
static double libm_underflow_value(int mode, unsigned int sign);
static int libm_should_round_up(int mode, unsigned int sign, uint64_t kept, uint64_t dropped, unsigned int shift);
static int libm_is_tiny_after_rounding(int mode, unsigned int sign, int biased, uint64_t significand);

/*
 * Reports a domain error and returns the quiet NaN that stands for it.
 */
double
__libm_invalid(void)
{
	/* Records the domain error in both places math_errhandling names. */
	errno = EDOM;
	(void)feraiseexcept(FE_INVALID);

	/* The result of a domain error is a quiet NaN. */
	return libm_from_bits(LIBM_QUIET_NAN);
}

/*
 * Reports a pole and returns the infinity of the given sign.
 */
double
__libm_pole(
	unsigned int sign)
{
	/* An exact infinite result from finite input is a division by zero. */
	errno = ERANGE;
	(void)feraiseexcept(FE_DIVBYZERO);

	/* Builds the infinity whose sign the caller chose. */
	return libm_from_bits(((uint64_t)sign << 63) | LIBM_DOUBLE_INFINITY);
}

/*
 * Reports an overflow and returns the rounded value for the active rounding mode.
 */
double
__libm_overflow(
	unsigned int sign)
{
	int mode;

	/* A finite result too large to represent sets ERANGE and overflow flags. */
	errno = ERANGE;
	(void)feraiseexcept(FE_OVERFLOW | FE_INEXACT);

	/* Chooses infinity or the largest finite value according to the rounding mode. */
	mode = __libm_round_mode();
	return libm_overflow_value(mode, sign);
}

/*
 * Reports an underflow and returns the rounded value for the active rounding mode.
 */
double
__libm_underflow(
	unsigned int sign)
{
	int mode;

	/* A nonzero result below half the smallest subnormal sets ERANGE and underflow flags. */
	errno = ERANGE;
	(void)feraiseexcept(FE_UNDERFLOW | FE_INEXACT);

	/* Chooses zero or the smallest subnormal according to the rounding mode. */
	mode = __libm_round_mode();
	return libm_underflow_value(mode, sign);
}

/*
 * Reports an underflow when an inexact result is tiny.
 *
 * The caller has already rounded the result and knows it is inexact; a
 * subnormal or zero result is then an underflow.
 */
double
__libm_check_underflow(
	double value)
{
	uint64_t magnitude;

	/* A normal result is not tiny. */
	magnitude = libm_bits(value) & LIBM_DOUBLE_MAGNITUDE;
	if (magnitude >= LIBM_DOUBLE_MIN_NORMAL)
		return value;

	/* Records the range error. */
	errno = ERANGE;
	(void)feraiseexcept(FE_UNDERFLOW | FE_INEXACT);

	/* The rounded value itself is the result. */
	return value;
}

/*
 * Rounds an inexact binary64 result to binary32 and reports range errors.
 *
 * The functions of float compute in double and round once here, so the
 * range of float is only checked at this point.
 */
float
__libm_narrow(
	double value)
{
	float narrowed;
	float doubled;
	uint32_t magnitude;
	uint32_t doubled_magnitude;
	uint64_t source_magnitude;

	/* Rounds to float in the active rounding direction. */
	narrowed = (float)value;
	magnitude = libm_float_bits(narrowed) & LIBM_FLOAT_MAGNITUDE;
	source_magnitude = libm_bits(value) & LIBM_DOUBLE_MAGNITUDE;

	/*
	 * A finite value of magnitude at least 2^128 overflows binary32 even
	 * when directed rounding keeps the narrowed result at FLT_MAX.
	 */
	if (source_magnitude < LIBM_DOUBLE_INFINITY &&
	    (magnitude == LIBM_FLOAT_INFINITY ||
	     source_magnitude >= LIBM_DOUBLE_FLOAT_LIMIT)) {
		errno = ERANGE;
		(void)feraiseexcept(FE_OVERFLOW | FE_INEXACT);
		return narrowed;
	}

	/* Above FLT_MIN the value is normal and inside range. */
	if (magnitude > LIBM_FLOAT_MIN_NORMAL)
		return narrowed;

	/*
	 * A value below FLT_MIN that rounded up to +-FLT_MIN is tiny after
	 * rounding only if rounding 2*value in a normal binade stays below
	 * 2*FLT_MIN.
	 */
	if (magnitude == LIBM_FLOAT_MIN_NORMAL) {
		if (source_magnitude >= LIBM_DOUBLE_FLT_MIN)
			return narrowed;

		/* Doubles the input exactly so 24-bit rounding has unbounded exponent. */
		doubled = (float)(2.0 * value);
		doubled_magnitude = libm_float_bits(doubled) & LIBM_FLOAT_MAGNITUDE;
		if (doubled_magnitude < LIBM_FLOAT_TWO_MIN_NORMAL) {
			errno = ERANGE;
			(void)feraiseexcept(FE_UNDERFLOW | FE_INEXACT);
		}

		/* Returns the narrowed boundary value. */
		return narrowed;
	}

	/* A tiny float that lost bits underflowed. */
	if ((double)narrowed != value) {
		errno = ERANGE;
		(void)feraiseexcept(FE_UNDERFLOW | FE_INEXACT);
	}

	/* Succeeded: the rounded float is the result. */
	return narrowed;
}

/*
 * Rounds sign * significand * 2^(exponent - 63) to the nearest binary64.
 *
 * The significand must have its bit 63 set; its low bits carry everything
 * the caller computed below the result's precision, with any further lost
 * bits folded into bit 0 as a sticky bit.  Ties go to the even value, a
 * result past the range overflows, and an inexact tiny result underflows.
 */
double
__libm_pack(
	unsigned int sign,
	int exponent,
	uint64_t significand)
{
	int biased;
	int mode;
	int round_up;
	int tiny;
	unsigned int shift;
	uint64_t kept;
	uint64_t dropped;
	uint64_t field;
	uint64_t bits;
	double result;

	/*
	 * A normal result keeps the top 53 bits.  A subnormal one keeps fewer,
	 * because its last bit is always worth 2^-1074.
	 */
	biased = exponent + LIBM_DOUBLE_BIAS;
	shift = 11U;

	/* A leading bit past the largest finite binade overflows before rounding. */
	if (biased > 2046)
		return __libm_overflow(sign);
	if (biased < 1) {
		/*
		 * Past this distance the value is below 2^-1075, half the
		 * smallest subnormal, and rounds to zero or TRUE_MIN.
		 */
		if (biased < -52)
			return __libm_underflow(sign);

		/* Each binade below the normal range drops one more bit. */
		shift = (unsigned int)(11 + 1 - biased);
	}

	/* Splits the significand into the kept bits and the dropped ones. */
	if (shift == 64U) {
		kept = 0U;
		dropped = significand;
	} else {
		kept = significand >> shift;
		dropped = significand & ((UINT64_C(1) << shift) - 1U);
	}

	/* Rounds according to the active rounding direction. */
	mode = __libm_round_mode();
	round_up = libm_should_round_up(mode, sign, kept, dropped, shift);
	if (round_up != 0)
		kept++;

	/*
	 * The exponent field is one less than the biased exponent because the
	 * leading bit of the kept significand adds one to it.  A carry out of
	 * rounding therefore moves the exponent up by itself, and a subnormal
	 * that rounds up to 2^-1022 becomes the smallest normal.
	 */
	field = 0U;
	if (biased >= 1)
		field = (uint64_t)(biased - 1);
	bits = (field << 52) + kept;

	/* An exponent past the largest finite binade is an overflow. */
	if (bits >= LIBM_DOUBLE_INFINITY)
		return __libm_overflow(sign);

	/* Assembles the rounded value. */
	result = libm_from_bits(bits | ((uint64_t)sign << 63));

	/* An exact result raises nothing. */
	if (dropped == 0U)
		return result;

	/* Checks after-rounding tininess when the result lost bits. */
	tiny = libm_is_tiny_after_rounding(mode, sign, biased, significand);
	if (tiny != 0) {
		errno = ERANGE;
		(void)feraiseexcept(FE_UNDERFLOW | FE_INEXACT);
		return result;
	}

	/* Succeeded: the result is inexact but inside the range. */
	(void)feraiseexcept(FE_INEXACT);
	return result;
}

/*
 * Splits a finite nonzero binary64 value into sign, exponent and a
 * normalized 53-bit significand.
 */
void
__libm_unpack(
	double value,
	struct libm_unpacked *unpacked)
{
	uint64_t bits;
	int field;
	uint64_t fraction;

	/* Separates the three fields. */
	bits = libm_bits(value);
	unpacked->sign = (unsigned int)(bits >> 63);
	field = (int)((bits >> 52) & 0x7ffU);
	fraction = bits & LIBM_DOUBLE_FRACTION;

	/* A normal value has the hidden bit and needs no shifting. */
	if (field != 0) {
		unpacked->significand = fraction | LIBM_DOUBLE_HIDDEN;
		unpacked->exponent = field - LIBM_DOUBLE_BIAS - 52;
		return;
	}

	/* A subnormal value is shifted up until its leading bit is the hidden one. */
	unpacked->exponent = 1 - LIBM_DOUBLE_BIAS - 52;
	while ((fraction & LIBM_DOUBLE_HIDDEN) == 0U) {
		fraction <<= 1;
		unpacked->exponent--;
	}

	/* The shifted fraction now carries its leading bit where the hidden bit is. */
	unpacked->significand = fraction;
}

/*
 * Returns (value.high + value.low) * 2^exponent rounded once.
 *
 * The value is a nonzero double-double near one, the result of a kernel
 * that works on a reduced argument.  A normal result is the rounded pair
 * with its exponent moved, which is exact.  A subnormal result has fewer
 * bits, and rounding the pair first would round twice; instead the pair
 * is lifted into [0, 1) and added to one, whose binade has the same last
 * bit as the subnormal range, so the one rounding lands on the right grid.
 */
double
__libm_scale(
	struct libm_dd value,
	int exponent)
{
	struct libm_dd lifted;
	struct libm_dd sum;
	double rounded;
	double factor;
	double anchor;
	double result;
	uint64_t bits;
	unsigned int sign;
	int binade;

	/* Rounds the pair and reads the binade of the rounded value. */
	rounded = value.high + value.low;
	bits = libm_bits(rounded);
	sign = (unsigned int)(bits >> 63);
	binade = (int)((bits >> 52) & 0x7ffU) - LIBM_DOUBLE_BIAS;

	/* Past the largest finite binade the result overflows. */
	if (binade + exponent > LIBM_DOUBLE_BIAS)
		return __libm_overflow(sign);

	/* Inside the normal range moving the exponent is exact. */
	if (binade + exponent >= 1 - LIBM_DOUBLE_BIAS)
		return libm_from_bits(bits + ((uint64_t)exponent << 52));

	/* Far below the subnormal range the result is zero. */
	if (binade + exponent < -1080)
		return __libm_underflow(sign);

	/* Lifts the pair by 2^(exponent + 1022), which keeps both parts exact. */
	factor = libm_from_bits((uint64_t)(exponent + 1022 + LIBM_DOUBLE_BIAS) << 52);
	lifted.high = value.high * factor;
	lifted.low = value.low * factor;

	/*
	 * Adds the lifted pair to one of its sign.  The sum lies in [1, 2),
	 * whose last bit is worth 2^-52, as 2^-1074 is in the subnormal range
	 * lifted by 2^1022; the addition of the low parts rounds once.
	 */
	anchor = 1.0;
	if (sign != 0U)
		anchor = -1.0;
	sum = libm_two_sum(anchor, lifted.high);
	sum.low += lifted.low;
	rounded = sum.high + sum.low;

	/*
	 * Takes the one away again, exactly, and lowers the result back.  A
	 * result that rounded to zero keeps the sign of the value.
	 */
	result = (rounded - anchor) * 2.2250738585072014e-308;
	if (result == 0.0)
		result = libm_from_bits((uint64_t)sign << 63);

	/* A sum that needed no rounding is an exact subnormal. */
	if (sum.low == 0.0)
		return result;

	/* An inexact tiny result is an underflow. */
	result = __libm_check_underflow(result);

	/* Succeeded: the subnormal or zero result. */
	return result;
}

/*
 * Enters round-to-nearest mode while saving the caller's environment.
 *
 * Returns 0 immediately when the caller is already in round-to-nearest.
 */
int
__libm_guard_enter(
	struct libm_guard *guard)
{
	int mode;

	/* Leaves round-to-nearest on the fast path without saving state. */
	mode = __libm_round_mode();
	guard->mode = mode;
	if (mode == FE_TONEAREST)
		return 0;

	/* Saves the environment and switches the core to round-to-nearest. */
	(void)feholdexcept(&guard->env);
	(void)fesetround(FE_TONEAREST);

	/* Tells the caller that __libm_guard_leave must restore the state. */
	return 1;
}

/*
 * Restores the caller's environment, adjusts overflow or underflow values
 * for the caller's rounding direction, and merges raised exception flags.
 */
double
__libm_guard_leave(
	struct libm_guard *guard,
	double result)
{
	int raised;
	uint64_t bits;
	uint64_t magnitude;
	unsigned int sign;

	/* Captures exceptions raised by the core and restores the saved state. */
	raised = fetestexcept(FE_ALL_EXCEPT);
	(void)fesetenv(&guard->env);

	/* Maps an overflowed infinity or underflowed zero to the caller's mode. */
	bits = libm_bits(result);
	sign = (unsigned int)(bits >> 63);
	magnitude = bits & LIBM_DOUBLE_MAGNITUDE;
	if (magnitude == LIBM_DOUBLE_INFINITY && (raised & FE_OVERFLOW) != 0) {
		result = libm_overflow_value(guard->mode, sign);
	} else if (magnitude == 0U && (raised & FE_UNDERFLOW) != 0) {
		result = libm_underflow_value(guard->mode, sign);
	}

	/* Merges the exceptions raised by the core into the caller's flags. */
	if (raised != 0)
		(void)feraiseexcept(raised);

	/* Reports the adjusted result. */
	return result;
}

/*
 * Restores the caller's environment and merges raised exception flags without
 * adjusting the returned values.
 */
void
__libm_guard_leave_env(
	struct libm_guard *guard)
{
	int raised;

	/* Captures exceptions raised by the core and restores the saved state. */
	raised = fetestexcept(FE_ALL_EXCEPT);
	(void)fesetenv(&guard->env);

	/* Merges the exceptions raised by the core into the caller's flags. */
	if (raised != 0)
		(void)feraiseexcept(raised);
}

/* Returns the overflow result for a rounding mode and sign. */
static double
libm_overflow_value(
	int mode,
	unsigned int sign)
{
	uint64_t sign_bit;
	uint64_t magnitude;

	/* Normalizes the sign to bit 63. */
	sign_bit = 0U;
	if (sign != 0U)
		sign_bit = LIBM_DOUBLE_SIGN;

	/* Uses DBL_MAX when directed rounding pulls away from infinity. */
	magnitude = LIBM_DOUBLE_INFINITY;
#ifdef __ZED_FENV_HARDWARE
	if (mode == FE_TOWARDZERO) {
		magnitude = LIBM_DOUBLE_MAX;
	} else if (mode == FE_UPWARD && sign != 0U) {
		magnitude = LIBM_DOUBLE_MAX;
	} else if (mode == FE_DOWNWARD && sign == 0U) {
		magnitude = LIBM_DOUBLE_MAX;
	}
#else
	(void)mode;
#endif

	/* Builds the signed infinity or maximum finite value. */
	return libm_from_bits(sign_bit | magnitude);
}

/* Returns the underflow result for a rounding mode and sign. */
static double
libm_underflow_value(
	int mode,
	unsigned int sign)
{
	uint64_t sign_bit;
	uint64_t magnitude;

	/* Normalizes the sign to bit 63. */
	sign_bit = 0U;
	if (sign != 0U)
		sign_bit = LIBM_DOUBLE_SIGN;

	/* Returns +-TRUE_MIN when directed rounding pushes away from zero. */
	magnitude = 0U;
#ifdef __ZED_FENV_HARDWARE
	if (mode == FE_UPWARD && sign == 0U) {
		magnitude = UINT64_C(1);
	} else if (mode == FE_DOWNWARD && sign != 0U) {
		magnitude = UINT64_C(1);
	}
#else
	(void)mode;
#endif

	/* Builds the signed zero or smallest subnormal. */
	return libm_from_bits(sign_bit | magnitude);
}

/* Reports whether to increment the kept significand bits for the active mode. */
static int
libm_should_round_up(
	int mode,
	unsigned int sign,
	uint64_t kept,
	uint64_t dropped,
	unsigned int shift)
{
	uint64_t half;

	/* An exact value never increments. */
	if (dropped == 0U)
		return 0;

	/* Directed rounding increments when rounding away from zero. */
#ifdef __ZED_FENV_HARDWARE
	if (mode == FE_TOWARDZERO)
		return 0;
	if (mode == FE_UPWARD) {
		if (sign == 0U)
			return 1;
		return 0;
	}
	if (mode == FE_DOWNWARD) {
		if (sign != 0U)
			return 1;
		return 0;
	}
#else
	(void)mode;
	(void)sign;
#endif

	/* Round-to-nearest sends a tie to the even neighbour. */
	half = UINT64_C(1) << (shift - 1U);
	if (dropped > half)
		return 1;
	if (dropped == half && (kept & 1U) != 0U)
		return 1;

	/* Leaves the kept bits unchanged. */
	return 0;
}

/* Reports whether a rounded value is tiny using after-rounding tininess. */
static int
libm_is_tiny_after_rounding(
	int mode,
	unsigned int sign,
	int biased,
	uint64_t significand)
{
	uint64_t normal_kept;
	uint64_t normal_dropped;
	int carry;

	/* A normal pre-rounding exponent stays normal after rounding. */
	if (biased >= 1)
		return 0;

	/* Anything below 2^-1023 cannot reach 2^-1022 even if rounded up. */
	if (biased < 0)
		return 1;

	/*
	 * At biased == 0 the value is in [2^-1023, 2^-1022); it is not tiny
	 * if 53-bit rounding with unbounded exponent carries to 2^-1022.
	 */
	normal_kept = significand >> 11U;
	normal_dropped = significand & ((UINT64_C(1) << 11U) - 1U);
	carry = libm_should_round_up(mode, sign, normal_kept, normal_dropped, 11U);
	if (carry != 0 && normal_kept == UINT64_C(0x001fffffffffffff))
		return 0;

	/* Stays strictly below 2^-1022 after 53-bit rounding. */
	return 1;
}
