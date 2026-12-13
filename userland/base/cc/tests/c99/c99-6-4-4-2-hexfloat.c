/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C99 conformance: hexadecimal floating constants.
 *
 * Clauses: 6.4.4.2.
 *
 * Values referenced: a hexadecimal floating constant is the hexadecimal
 * significand times two to the power of the decimal binary exponent after
 * p, and every constant below is exactly representable in a binary format.
 */

#include <float.h>

#include "c99check.h"

/* The constant a macro hands over, whose exponent sign is part of the one preprocessing number. */
#define QUARTER 0x1p-2

/* Checks the value of constants with a binary exponent. */
static void check_values(void);

/* Checks the forms of the significand: the point, the digits and the letters. */
static void check_forms(void);

/* Checks the type that the suffix gives to a constant. */
static void check_suffixes(void);

/* Checks the constants that equal the limits of <float.h>. */
static void check_limits(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_values();
	check_forms();
	check_suffixes();
	check_limits();

	/* Reports the checks of this program. */
	status = c99_finish("c99-6-4-4-2-hexfloat");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the value of constants with a binary exponent. */
static void
check_values(void)
{
	double value;

	/* 6.4.4.2: the exponent is a power of two, so one times two to the power zero is one. */
	C99_CHECK(0x1p0 == 1.0);
	C99_CHECK(0x1p1 == 2.0);
	C99_CHECK(0x1p3 == 8.0);
	C99_CHECK(0x1p-1 == 0.5);
	C99_CHECK(0x1p-2 == 0.25);
	C99_CHECK(0x1p-4 == 0.0625);

	/* 6.4.4.2: the exponent may carry a plus sign and may be written with a capital P. */
	C99_CHECK(0x1p+4 == 16.0);
	C99_CHECK(0x1P4 == 16.0);
	C99_CHECK(0X1P+4 == 16.0);
	C99_CHECK(0x1P-3 == 0.125);

	/* 6.4.4.2: the digits after the point count in sixteenths, so .8 is a half. */
	C99_CHECK(0x1.8p0 == 1.5);
	C99_CHECK(0x1.8p1 == 3.0);
	C99_CHECK(0x1.4p0 == 1.25);
	C99_CHECK(0x1.fp1 == 3.875);
	C99_CHECK(0x1.0000000000001p0 > 1.0);

	/* 6.4.4.2: a sum of exactly representable constants is exact. */
	C99_CHECK(0x1p1 + 0x1p-1 == 2.5);
	C99_CHECK(0x1.000001p0 == 1.0 + 0x1p-24);
	C99_CHECK(0x1p-2 * 4 == 1.0);

	/* 6.4.4.2: the sign is the unary operator and is not part of the constant. */
	C99_CHECK(-0x1p2 == -4.0);
	C99_CHECK(-0x1.8p1 == -3.0);

	/* 6.4.4.2: a constant that came through a macro keeps its exponent sign. */
	value = QUARTER;
	C99_CHECK(value == 0.25);
	C99_CHECK(QUARTER + 1 == 1.25);

	/* 6.4.4.2: the plus after the digits of an exponent is not part of the preprocessing number. */
	C99_CHECK(0x1p-2+1 == 1.25);
}

/* Checks the forms of the significand: the point, the digits and the letters. */
static void
check_forms(void)
{
	/* 6.4.4.2: the digits before the point may be omitted. */
	C99_CHECK(0x.8p0 == 0.5);
	C99_CHECK(0x.1p4 == 1.0);

	/* 6.4.4.2: the digits after the point may be omitted when the point is there. */
	C99_CHECK(0x1.p3 == 8.0);
	C99_CHECK(0x10.p-4 == 1.0);

	/* 6.4.4.2: the point may be left out altogether, because the exponent makes the constant floating. */
	C99_CHECK(0x10p0 == 16.0);
	C99_CHECK(0x10p-4 == 1.0);
	C99_CHECK(0xFFp0 == 255.0);

	/* 6.4.4.2: the letters a to f in the significand are digits, in either case. */
	C99_CHECK(0xAp0 == 10.0);
	C99_CHECK(0xap0 == 10.0);
	C99_CHECK(0xa.8p0 == 10.5);
	C99_CHECK(0xA.8P0 == 10.5);
	C99_CHECK(0xC.Cp0 == 12.75);

	/* 6.4.4.2: the letter e is a digit of the significand and not the start of an exponent. */
	C99_CHECK(0x1e0p0 == 480.0);
	C99_CHECK(0xe.0p0 == 14.0);

	/* 6.4.4.2: zero has the same forms. */
	C99_CHECK(0x0p0 == 0.0);
	C99_CHECK(0x0.0p0 == 0.0);
	C99_CHECK(0x0p-1074 == 0.0);

	/* 6.4.4.2: the value is an ordinary floating value, so it converts to an integer by truncation. */
	C99_CHECK((int)0x1.8p1 == 3);
	C99_CHECK((int)0x1.fp0 == 1);
}

/* Checks the type that the suffix gives to a constant. */
static void
check_suffixes(void)
{
	/* 6.4.4.2: a constant without a suffix has the type double. */
	C99_CHECK(sizeof(0x1p0) == sizeof(double));
	C99_CHECK(sizeof(0x1.8p1) == sizeof(double));

	/* 6.4.4.2: the suffix f or F gives the type float. */
	C99_CHECK(sizeof(0x1p0f) == sizeof(float));
	C99_CHECK(sizeof(0x1p0F) == sizeof(float));
	C99_CHECK(0x1.8p1f == 3.0f);
	C99_CHECK(0x1p-2F == 0.25f);

	/* 6.4.4.2: the suffix l or L gives the type long double. */
	C99_CHECK(sizeof(0x1p0l) == sizeof(long double));
	C99_CHECK(sizeof(0x1p0L) == sizeof(long double));
	C99_CHECK(0x1.8p1L == 3.0L);
	C99_CHECK(0x1p-2l == 0.25L);

	/* 6.4.4.2: the value does not depend on the type when it is exact in every format. */
	C99_CHECK(0x1.8p1f == 0x1.8p1);
	C99_CHECK(0x1.8p1L == 0x1.8p1);
}

/* Checks the constants that equal the limits of <float.h>. */
static void
check_limits(void)
{
	/*
	 * 5.2.4.2.2: with radix 2 and 24 digits, the largest float is (1 - 2^-24) * 2^128, the smallest
	 * normalized is 2^-126 and the epsilon is 2^-23.
	 */
#if FLT_RADIX == 2 && FLT_MANT_DIG == 24 && FLT_MAX_EXP == 128 && FLT_MIN_EXP == -125
	C99_CHECK(0x1.fffffep127f == FLT_MAX);
	C99_CHECK(0x1p-126f == FLT_MIN);
	C99_CHECK(0x1p-23f == FLT_EPSILON);
#endif

	/*
	 * 5.2.4.2.2: with radix 2 and 53 digits, the largest double is (1 - 2^-53) * 2^1024, the smallest
	 * normalized is 2^-1022 and the epsilon is 2^-52.
	 */
#if FLT_RADIX == 2 && DBL_MANT_DIG == 53 && DBL_MAX_EXP == 1024 && DBL_MIN_EXP == -1021
	C99_CHECK(0x1.fffffffffffffp1023 == DBL_MAX);
	C99_CHECK(0x1p-1022 == DBL_MIN);
	C99_CHECK(0x1p-52 == DBL_EPSILON);
#endif
}
