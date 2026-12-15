/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: the usual arithmetic conversions.
 *
 * Clauses: 6.2.1.5.
 *
 * The expected results depend on whether long can represent every value of
 * unsigned int.  It can where long is wider than int (the LP64 targets); where
 * long and int have the same width (the ILP32 targets) the operands are
 * converted to unsigned long instead, so those checks compare against
 * sizeof(long) == sizeof(int).
 */

#include <limits.h>

#include "c90check.h"

/* Checks the conversions between the floating types and the integer types. */
static void check_floating_operands(void);

/* Checks the conversions between the integer types of different signedness and rank. */
static void check_integer_operands(void);

/* Checks that the narrow types are promoted before the conversions are chosen. */
static void check_narrow_operands(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_floating_operands();
	check_integer_operands();
	check_narrow_operands();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-2-1-5-usual");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the conversions between the floating types and the integer types. */
static void
check_floating_operands(void)
{
	int integer;
	unsigned long unsigned_value;
	float single;
	float tenth;
	double decimal_tenth;
	double real;
	long double extended;

	/* Gives the operands values whose arithmetic shows the type chosen. */
	integer = 3;
	tenth = 0.1F;
	decimal_tenth = 0.1;
	unsigned_value = 7;
	single = 0.5F;
	real = 0.5;
	extended = 0.5L;

	/* 6.2.1.5: when one operand is long double the other is converted to it, so the result is long double. */
	C90_CHECK(sizeof(extended + integer) == sizeof(long double));
	C90_CHECK(sizeof(extended + real) == sizeof(long double));
	C90_CHECK(sizeof(extended * single) == sizeof(long double));

	/* 6.2.1.5: otherwise when one operand is double the other is converted to it. */
	C90_CHECK(sizeof(real + integer) == sizeof(double));
	C90_CHECK(sizeof(real + single) == sizeof(double));
	C90_CHECK(sizeof(real * unsigned_value) == sizeof(double));

	/* 6.2.1.5: otherwise when one operand is float the other is converted to float. */
	C90_CHECK(sizeof(single + integer) == sizeof(float));
	C90_CHECK(sizeof(single + single) == sizeof(float));
	C90_CHECK(sizeof(single * unsigned_value) == sizeof(float));

	/* 6.2.1.5: an integer operand with a floating one is converted to the floating type, so no fraction is lost. */
	C90_CHECK(integer + 0.5 == 3.5);
	C90_CHECK(integer / 2 == 1);
	C90_CHECK(integer / 2.0 == 1.5);
	C90_CHECK(integer / 2.0F == 1.5F);
	C90_CHECK(unsigned_value / 2.0 == 3.5);

	/* 6.2.1.5: a float operand with a double one is converted to double, so a tenth is the double approximation of float. */
	C90_CHECK(0.5F == 0.5);
	C90_CHECK(tenth != decimal_tenth);
	C90_CHECK(single + real == 1.0);
	C90_CHECK(extended + real == 1.0L);
}

/* Checks the conversions between the integer types of different signedness and rank. */
static void
check_integer_operands(void)
{
	int minus_one;
	unsigned int one_unsigned;
	long long_minus_one;
	unsigned long one_unsigned_long;
	int negative_seven;

	/* Gives the operands values whose comparison shows the type chosen. */
	minus_one = -1;
	one_unsigned = 1U;
	long_minus_one = -1L;
	one_unsigned_long = 1UL;
	negative_seven = -7;

	/* 6.2.1.5: when one operand is unsigned int and the other int, the int is converted to unsigned int. */
	C90_CHECK(sizeof(minus_one + one_unsigned) == sizeof(unsigned int));
	C90_CHECK(!(minus_one < 0U));
	C90_CHECK(minus_one > one_unsigned);
	C90_CHECK(minus_one + 0U == UINT_MAX);
	C90_CHECK(negative_seven / 2U == 2147483644U);

	/* 6.2.1.5: when one operand is long and the other unsigned int, long is used if it holds all the unsigned int values; otherwise both become unsigned long. */
	C90_CHECK(sizeof(long_minus_one + one_unsigned) == sizeof(long));
	C90_CHECK((long_minus_one < one_unsigned) == (sizeof(long) > sizeof(int)));
	C90_CHECK((-1L < 1U) == (sizeof(long) > sizeof(int)));
	C90_CHECK(long_minus_one + one_unsigned == 0L);
	C90_CHECK(((long_minus_one + 0U) < 0) == (sizeof(long) > sizeof(int)));

	/* 6.2.1.5: when one operand is unsigned long the other is converted to unsigned long. */
	C90_CHECK(sizeof(minus_one + one_unsigned_long) == sizeof(unsigned long));
	C90_CHECK(sizeof(long_minus_one + one_unsigned_long) == sizeof(unsigned long));
	C90_CHECK(!(long_minus_one < one_unsigned_long));
	C90_CHECK(minus_one + 0UL == ULONG_MAX);
	C90_CHECK(long_minus_one + 0UL == ULONG_MAX);

	/* 6.2.1.5: when both are signed the larger rank is used, and the result is signed. */
	C90_CHECK(sizeof(minus_one + long_minus_one) == sizeof(long));
	C90_CHECK(minus_one + long_minus_one == -2L);

	/* 6.2.1.5: an operand of lower rank does not make a signed comparison unsigned unless the rank rules say so. */
	C90_CHECK(minus_one < 1);
	C90_CHECK(minus_one < 1L);
	C90_CHECK(!(minus_one < 1U));
	C90_CHECK(!(minus_one < 1UL));

	/* 6.2.1.5: the result of a relational or equality operator is an int whatever the operand types. */
	C90_CHECK(sizeof(one_unsigned_long < 3UL) == sizeof(int));
	C90_CHECK(sizeof(minus_one == 1U) == sizeof(int));
}

/* Checks that the narrow types are promoted before the conversions are chosen. */
static void
check_narrow_operands(void)
{
	char plain;
	unsigned char byte;
	signed char negative_byte;
	unsigned short half;

	/* Gives the operands values at the ends of their ranges. */
	plain = 'a';
	byte = 200;
	negative_byte = -1;
	half = 60000;

	/* 6.2.1.5: two narrow operands are promoted to int, so the result is int and the sum does not wrap. */
	C90_CHECK(sizeof(plain + plain) == sizeof(int));
	C90_CHECK(sizeof(byte + byte) == sizeof(int));
	C90_CHECK(byte + byte == 400);
	C90_CHECK(half + half == 120000);

	/* 6.2.1.5: an unsigned char and a signed char compare as ints, so 200 is greater than -1. */
	C90_CHECK(byte > negative_byte);

	/* 6.2.1.5: an unsigned short with an unsigned int becomes unsigned int, since the short is promoted to int first. */
	C90_CHECK(sizeof(half + 1U) == sizeof(unsigned int));
	C90_CHECK(negative_byte + 0U == UINT_MAX);
	C90_CHECK(!(negative_byte < 0U));

	/* 6.2.1.5: a narrow type with a long is converted to long, signed or not. */
	C90_CHECK(sizeof(half + 1L) == sizeof(long));
	C90_CHECK(byte - 201L == -1L);
}
