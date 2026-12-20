/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: floating constants.
 *
 * Clauses: 6.1.3.1.
 */

#include <float.h>

#include "c90check.h"

/* Checks the forms of floating constants: fractions, exponents and the missing parts. */
static void check_forms(void);

/* Checks the types the suffixes give to floating constants. */
static void check_suffixes(void);

/* Checks the values of constants that are exact and of constants that are rounded. */
static void check_values(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_forms();
	check_suffixes();
	check_values();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-1-3-1-float-const");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the forms of floating constants: fractions, exponents and the missing parts. */
static void
check_forms(void)
{
	double sum;

	/* Starts with a sum the constants below add to. */
	sum = 0.0;

	/* 6.1.3.1: a fractional constant with digits on both sides of the point. */
	C90_CHECK(1.5 == 3.0 / 2.0);

	/* 6.1.3.1: an exponent part makes a floating constant of a digit sequence alone. */
	C90_CHECK(1e3 == 1000.0);
	C90_CHECK(1E3 == 1000.0);
	C90_CHECK(1e+3 == 1000.0);
	C90_CHECK(125e-2 == 1.25);

	/* 6.1.3.1: the digits before the point may be omitted. */
	C90_CHECK(.5 == 0.5);
	C90_CHECK(.25e1 == 2.5);

	/* 6.1.3.1: the digits after the point may be omitted. */
	C90_CHECK(5. == 5.0);
	C90_CHECK(5.e1 == 50.0);

	/* 6.1.3.1: a constant with an exponent and a fraction. */
	C90_CHECK(2.5E+1 == 25.0);
	C90_CHECK(2.5e-1 == 0.25);

	/* 6.1.3.1: the digits of a floating constant are decimal, so a leading zero does not make it octal. */
	C90_CHECK(010.5 == 10.5);
	C90_CHECK(00.5 == 0.5);
	C90_CHECK(010e1 == 100.0);

	/* 6.1.3.1: a floating constant is a value, so it can be added and compared with an integer. */
	sum = 1.0 + 2.0 + 0.5;
	C90_CHECK(sum == 3.5);
	C90_CHECK(1.0 == 1);
	C90_CHECK((int)1e3 == 1000);
}

/* Checks the types the suffixes give to floating constants. */
static void
check_suffixes(void)
{
	/* 6.1.3.1: an unsuffixed floating constant has type double. */
	C90_CHECK(sizeof 1.0 == sizeof(double));
	C90_CHECK(sizeof 1e3 == sizeof(double));
	C90_CHECK(sizeof .5 == sizeof(double));

	/* 6.1.3.1: the suffix f or F makes the constant a float. */
	C90_CHECK(sizeof 1.0f == sizeof(float));
	C90_CHECK(sizeof 1.0F == sizeof(float));
	C90_CHECK(sizeof 1e3F == sizeof(float));
	C90_CHECK(sizeof 1.f == sizeof(float));

	/* 6.1.3.1: the suffix l or L makes the constant a long double. */
	C90_CHECK(sizeof 1.0l == sizeof(long double));
	C90_CHECK(sizeof 1.0L == sizeof(long double));
	C90_CHECK(sizeof 1e3L == sizeof(long double));
	C90_CHECK(sizeof .5L == sizeof(long double));

	/* 6.1.3.1: the three types are of the sizes of this implementation; long double is binary64 on some targets. */
	C90_CHECK(sizeof 1.0F == 4);
	C90_CHECK(sizeof 1.0 == 8);
#if LDBL_MANT_DIG == DBL_MANT_DIG
	C90_CHECK(sizeof 1.0L == 8);
#else
	C90_CHECK(sizeof 1.0L == 16);
#endif

	/* 6.1.3.1: a suffixed constant still has the exact value when it is representable. */
	C90_CHECK(1.5f == 1.5);
	C90_CHECK(1.5L == 1.5);
	C90_CHECK(1e3f == 1000.0);
}

/* Checks the values of constants that are exact and of constants that are rounded. */
static void
check_values(void)
{
	float tenth_float;
	double tenth_double;
	long double tenth_long;

	/* Stores one tenth in each type, read back as the type that holds the approximation. */
	tenth_float = 0.1f;
	tenth_double = 0.1;
	tenth_long = 0.1L;

	/* 6.1.3.1: one tenth is not a binary fraction, so each type holds a different approximation; a binary64 long double holds the one of double. */
	C90_CHECK((double)tenth_float != tenth_double);
#if LDBL_MANT_DIG > DBL_MANT_DIG
	C90_CHECK((long double)tenth_double != tenth_long);
#else
	C90_CHECK((long double)tenth_double == tenth_long);
#endif
	C90_CHECK((long double)tenth_float != tenth_long);

	/* 6.1.3.1: one tenth rounded to float, then converted to double, differs from the double one tenth by a small amount. */
	C90_CHECK((double)tenth_float > 0.1 - 1e-7);
	C90_CHECK((double)tenth_float < 0.1 + 1e-7);

	/* 6.1.3.1: a value half way between two floats is rounded to the nearest even one in this implementation. */
	C90_CHECK(16777217.0f == 16777216.0f);
	C90_CHECK(16777219.0f == 16777220.0f);

	/* 6.1.3.1: a double holds 53 bits, so adding half of the lowest bit keeps the value. */
	C90_CHECK(9007199254740993.0 == 9007199254740992.0);

	/* 6.1.3.1: a constant within the range of its type is finite and ordered by magnitude. */
	C90_CHECK(1e38f > 1e37f);
	C90_CHECK(1e308 > 1e307);
	C90_CHECK(1e-307 < 1e-306);
	C90_CHECK(1e-37f < 1e-36f);
	C90_CHECK(1e38f > 0.0f);
	C90_CHECK(1e-307 > 0.0);

	/* 6.1.3.1: a constant of the largest exponent is accepted for long double; the range of the exponent depends on its format (binary64 on some targets). */
#if LDBL_MAX_10_EXP >= 4000
	C90_CHECK(1e4000L > 1e3999L);
	C90_CHECK(1e4000L > 1e308);
#else
	C90_CHECK(1e308L > 1e307L);
	C90_CHECK(1e308L >= 1e308);
#endif
}
