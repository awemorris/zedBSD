/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: digit separators in floating constants.
 *
 * Clauses: 6.4.4.3, 6.4.4.2.
 *
 * Every constant is compared with the same number written without the
 * separators.  The numbers are chosen so that each one is exactly
 * representable in binary, so the comparison is an equality and not a
 * tolerance.
 */

#include "c23check.h"

/* Turns the tokens of its argument into a string literal, without expanding them. */
#define STRINGIFY(tokens) #tokens

/* How many groups of checks ran, so that a group left out of main shows. */
static int groups_run;

/* Checks the separators in the whole-number part and the fraction part. */
static void check_decimal_parts(void);

/* Checks the separators in the exponent part. */
static void check_exponent(void);

/* Checks the separators in a hexadecimal floating constant. */
static void check_hexadecimal(void);

/* Checks that a separator changes neither the type nor the suffix. */
static void check_types(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_decimal_parts();
	check_exponent();
	check_hexadecimal();
	check_types();

	/* Confirms that every group of checks ran. */
	C23_CHECK(groups_run == 4);

	/* Reports the checks of this program. */
	status = c23_finish("c23-6-4-4-3-floating-separators");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the separators in the whole-number part and the fraction part. */
static void
check_decimal_parts(void)
{
	/* 6.4.4.3p3: separators in the whole-number part are ignored when the value is determined. */
	C23_CHECK(1'000.5 == 1000.5);
	C23_CHECK(1'0'0.25 == 100.25);
	C23_CHECK(1'000'000.0 == 1000000.0);

	/* 6.4.4.3p3: separators in the fraction part are ignored. */
	C23_CHECK(0.1'25 == 0.125);
	C23_CHECK(1.0'6'25 == 1.0625);
	C23_CHECK(0.0'625 == 0.0625);

	/* 6.4.4.3p1: a whole-number part followed by a period and no fraction part has separators too. */
	C23_CHECK(1'0. == 10.0);

	/* 6.4.4.3p1: the whole-number part may be absent when the fraction part is present. */
	C23_CHECK(.2'5 == 0.25);

	/* 6.4.4.3p3: separators in both parts together. */
	C23_CHECK(1'2.2'5 == 12.25);

	/* 6.4.4.3p3: a constant with several groups of separators has the value of its digits. */
	C23_CHECK(8'192.0 == 8192.0);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the separators in the exponent part. */
static void
check_exponent(void)
{
	/* 6.4.4.3p1: the digit sequence of the exponent part may hold separators. */
	C23_CHECK(1e1'0 == 1e10);
	C23_CHECK(1E0'2 == 1E02);
	C23_CHECK(1.5e0'1 == 15.0);

	/* 6.4.4.3p1: the exponent may be signed. */
	C23_CHECK(25e-0'1 == 2.5);
	C23_CHECK(2.5e+0'1 == 25.0);

	/* 6.4.4.3p3: a constant with only an exponent part and separators in the digits before it. */
	C23_CHECK(2'5e-1 == 2.5);
	C23_CHECK(1'0e0 == 10.0);

	/* 6.4.4.3p4: a decimal exponent scales by a power of 10, the value of this one is exact. */
	C23_CHECK(1'0e2 == 1000.0);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the separators in a hexadecimal floating constant. */
static void
check_hexadecimal(void)
{
	/* 6.4.4.3p1: the hexadecimal digit sequences of a hexadecimal floating constant may hold separators. */
	C23_CHECK(0xA'B.Cp0 == 171.75);
	C23_CHECK(0x1'0.8p0 == 16.5);
	C23_CHECK(0x1.8'0p1 == 3.0);

	/* 6.4.4.3p1: a hexadecimal significand without a period may hold separators. */
	C23_CHECK(0x1'8p-1 == 12.0);
	C23_CHECK(0x1'0p0 == 16.0);

	/* 6.4.4.3p1: the binary exponent holds decimal digits that may be separated. */
	C23_CHECK(0x1p1'0 == 1024.0);
	C23_CHECK(0x1p-1'0 == 0.0009765625);

	/* 6.4.4.3p4: the exponent of a hexadecimal constant is a power of 2. */
	C23_CHECK(0x1p3 == 8.0);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks that a separator changes neither the type nor the suffix. */
static void
check_types(void)
{
	/* 6.4.4.3p5: an unsuffixed floating constant has type double, with or without separators. */
	C23_CHECK(_Generic(1'0.5, double: 1, default: 0) == 1);
	C23_CHECK(_Generic(1'0.5e1'0, double: 1, default: 0) == 1);

	/* 6.4.4.3p5: the suffix f gives float and l gives long double. */
	C23_CHECK(_Generic(1'0.5f, float: 1, default: 0) == 1);
	C23_CHECK(_Generic(1'0.5F, float: 1, default: 0) == 1);
	C23_CHECK(_Generic(1'0.5l, long double: 1, default: 0) == 1);
	C23_CHECK(_Generic(1'0.5L, long double: 1, default: 0) == 1);
	C23_CHECK(_Generic(0x1'0p0f, float: 1, default: 0) == 1);

	/* 6.4.4.3p3: a suffixed constant has the value of its digits. */
	C23_CHECK(1'0.5f == 10.5f);
	C23_CHECK(1'0.5L == 10.5L);

	/* 6.4.4.2p3: the text of a floating constant with a separator is one preprocessing number. */
	C23_CHECK(sizeof(STRINGIFY(1'000.5)) == 8);

	/* Records that this group of checks ran. */
	groups_run++;
}
