/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C99 conformance: integer division truncating toward zero.
 *
 * Clauses: 6.5.5.
 *
 * Procedure referenced: when integers are divided, the result of the / operator
 * is the algebraic quotient with any fractional part discarded, and the
 * result of the % operator is what is left, so that (a / b) * b + a % b
 * equals a whenever a / b is representable.  Hence the quotient is rounded
 * toward zero, and a nonzero remainder has the sign of the dividend.
 * The loop of the exhaustive check builds its expected values from the
 * division of non-negative numbers only, which does not depend on the rule
 * for negative ones.
 */

#include <limits.h>

#include "c99check.h"

/* Checks the four sign combinations of constant operands. */
static void check_signs(void);

/* Checks the same operands when they are known only at run time. */
static void check_run_time(void);

/* Checks the operands at the limits of the types. */
static void check_limits(void);

/* Checks the identity of the quotient and the remainder on a range of operands, against a reference. */
static void check_identity_range(void);

/* Checks the types of the operands: narrow types, mixed signs, long and long long. */
static void check_types(void);

/* Checks the constant expressions, which the compiler may evaluate. */
static void check_constant_expressions(void);

/* Returns the quotient of two ints at run time. */
static int divide(int dividend, int divisor);

/* Returns the remainder of two ints at run time. */
static int remainder_of(int dividend, int divisor);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_signs();
	check_run_time();
	check_limits();
	check_identity_range();
	check_types();
	check_constant_expressions();

	/* Reports the checks of this program. */
	status = c99_finish("c99-6-5-integer-division");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the four sign combinations of constant operands. */
static void
check_signs(void)
{
	/* 6.5.5p6: the quotient of 7 by 2 is 3, and the remainder is 1. */
	C99_CHECK(7 / 2 == 3);
	C99_CHECK(7 % 2 == 1);

	/* 6.5.5p6: the quotient of -7 by 2 is -3, not -4, and the remainder is -1, which has the sign of the dividend. */
	C99_CHECK(-7 / 2 == -3);
	C99_CHECK(-7 % 2 == -1);

	/* 6.5.5p6: the quotient of 7 by -2 is -3, and the remainder is 1, which has the sign of the dividend. */
	C99_CHECK(7 / -2 == -3);
	C99_CHECK(7 % -2 == 1);

	/* 6.5.5p6: the quotient of -7 by -2 is 3, and the remainder is -1. */
	C99_CHECK(-7 / -2 == 3);
	C99_CHECK(-7 % -2 == -1);

	/* 6.5.5p6: a quotient between -1 and 1 is zero, and the remainder is the dividend. */
	C99_CHECK(1 / 2 == 0);
	C99_CHECK(-1 / 2 == 0);
	C99_CHECK(-1 % 2 == -1);
	C99_CHECK(5 / -7 == 0);
	C99_CHECK(5 % -7 == 5);
	C99_CHECK(-5 / 7 == 0);
	C99_CHECK(-5 % 7 == -5);

	/* 6.5.5p6: the result of a division that has no remainder does not depend on the rounding. */
	C99_CHECK(-9 / 3 == -3);
	C99_CHECK(-9 % 3 == 0);
	C99_CHECK(9 / -3 == -3);
	C99_CHECK(0 / -5 == 0);
	C99_CHECK(0 % -5 == 0);

	/* 6.5.5p6: the other quotients that a rounding toward minus infinity would change. */
	C99_CHECK(-8 / 3 == -2);
	C99_CHECK(-8 % 3 == -2);
	C99_CHECK(8 / -3 == -2);
	C99_CHECK(8 % -3 == 2);
	C99_CHECK(-6 / 4 == -1);
	C99_CHECK(-6 % 4 == -2);
}

/* Checks the same operands when they are known only at run time. */
static void
check_run_time(void)
{
	/* 6.5.5p6: the rule is the same when the values are not known when the program is translated. */
	C99_CHECK(divide(7, 2) == 3);
	C99_CHECK(remainder_of(7, 2) == 1);
	C99_CHECK(divide(-7, 2) == -3);
	C99_CHECK(remainder_of(-7, 2) == -1);
	C99_CHECK(divide(7, -2) == -3);
	C99_CHECK(remainder_of(7, -2) == 1);
	C99_CHECK(divide(-7, -2) == 3);
	C99_CHECK(remainder_of(-7, -2) == -1);
	C99_CHECK(divide(-1, 2) == 0);
	C99_CHECK(remainder_of(-1, 2) == -1);
	C99_CHECK(divide(-8, 3) == -2);
	C99_CHECK(remainder_of(-8, 3) == -2);
	C99_CHECK(divide(8, -3) == -2);
	C99_CHECK(remainder_of(8, -3) == 2);

	/* 6.5.5p6: the identity of the quotient and the remainder holds. */
	C99_CHECK(divide(-7, 2) * 2 + remainder_of(-7, 2) == -7);
	C99_CHECK(divide(7, -2) * -2 + remainder_of(7, -2) == 7);
}

/* Checks the operands at the limits of the types. */
static void
check_limits(void)
{
	int minimum;
	int maximum;

	/* Gives the operands the limits at run time. */
	minimum = INT_MIN;
	maximum = INT_MAX;

	/* 6.5.5p6: 2^31 is 3 times 715827882 and 2 more, so the quotient of INT_MIN by 3 is -715827882 and the remainder is -2. */
	C99_CHECK(minimum / 3 == -715827882);
	C99_CHECK(minimum % 3 == -2);

	/* 6.5.5p6: the quotient of INT_MIN by 2 is -2^30 and the remainder is zero. */
	C99_CHECK(minimum / 2 == -1073741824);
	C99_CHECK(minimum % 2 == 0);

	/* 6.5.5p6: the quotient of INT_MAX by -2 is -1073741823, discarding the half, and the remainder is 1. */
	C99_CHECK(maximum / -2 == -1073741823);
	C99_CHECK(maximum % -2 == 1);

	/* 6.5.5p6: dividing by -1 negates the value, and it is representable for INT_MAX. */
	C99_CHECK(maximum / -1 == -INT_MAX);
	C99_CHECK(maximum % -1 == 0);

	/* 6.5.5p6: the same for long long, where the quotient of -(2^63 - 1) by 2 is -(2^62 - 1). */
	C99_CHECK(-9223372036854775807LL / 2 == -4611686018427387903LL);
	C99_CHECK(-9223372036854775807LL % 2 == -1);

	/* 6.5.5p6: 2^63 is 3 times a number and 2 more, so the remainder of LLONG_MIN by 3 is -2, and that of -(2^63 - 1) is -1. */
	C99_CHECK((-9223372036854775807LL - 1) % 3 == -2);
	C99_CHECK(-9223372036854775807LL % 3 == -1);
	C99_CHECK((-9223372036854775807LL - 1) / 2 == -4611686018427387904LL);
}

/* Checks the identity of the quotient and the remainder on a range of operands, against a reference. */
static void
check_identity_range(void)
{
	int dividend;
	int divisor;
	int quotient;
	int remainder;
	int dividend_size;
	int divisor_size;
	int expected_quotient;
	int expected_remainder;
	int bad_identity;
	int bad_range;
	int bad_quotient;
	int bad_remainder;
	int magnitude;
	int checked;

	/* Walks the dividends -20 to 20 and the divisors -7 to 7 except zero, using values that the compiler cannot fold. */
	bad_identity = 0;
	bad_range = 0;
	bad_quotient = 0;
	bad_remainder = 0;
	checked = 0;
	for (dividend = -20; dividend <= 20; dividend++) {
		for (divisor = -7; divisor <= 7; divisor++) {
			if (divisor == 0)
				continue;

			/* Takes the quotient and the remainder at run time. */
			quotient = divide(dividend, divisor);
			remainder = remainder_of(dividend, divisor);

			/* 6.5.5p6: the quotient times the divisor plus the remainder is the dividend. */
			if (quotient * divisor + remainder != dividend)
				bad_identity++;

			/* 6.5.5p6: the remainder is smaller than the divisor in magnitude. */
			magnitude = divisor < 0 ? -divisor : divisor;
			if (remainder >= magnitude || remainder <= -magnitude)
				bad_range++;

			/* Builds the expected values from the magnitudes, which are divided as non-negative numbers. */
			dividend_size = dividend < 0 ? -dividend : dividend;
			divisor_size = magnitude;
			expected_quotient = dividend_size / divisor_size;
			expected_remainder = dividend_size % divisor_size;
			if ((dividend < 0) != (divisor < 0))
				expected_quotient = -expected_quotient;
			if (dividend < 0)
				expected_remainder = -expected_remainder;

			/* 6.5.5p6: the quotient has the sign of the algebraic quotient and the magnitude with the fraction dropped. */
			if (quotient != expected_quotient)
				bad_quotient++;

			/* 6.5.5p6: the remainder has the sign of the dividend. */
			if (remainder != expected_remainder)
				bad_remainder++;
			checked++;
		}
	}

	/* 6.5.5p6: none of the pairs failed any of the four rules. */
	C99_CHECK(checked == 41 * 14);
	C99_CHECK(bad_identity == 0);
	C99_CHECK(bad_range == 0);
	C99_CHECK(bad_quotient == 0);
	C99_CHECK(bad_remainder == 0);
}

/* Checks the types of the operands: narrow types, mixed signs, long and long long. */
static void
check_types(void)
{
	signed char byte;
	short half;
	long wide;
	long long widest;
	int two;
	unsigned int unsigned_two;

	/* Gives the operands values that show the conversions. */
	byte = -7;
	half = -7;
	wide = -7L;
	widest = -7LL;
	two = 2;
	unsigned_two = 2U;

	/* 6.3.1.1 and 6.5.5p6: the narrow types are promoted to int, and the division of the promoted values truncates. */
	C99_CHECK(byte / two == -3);
	C99_CHECK(byte % two == -1);
	C99_CHECK(half / two == -3);
	C99_CHECK(half % two == -1);

	/* 6.5.5p6: the same for long and long long. */
	C99_CHECK(wide / 2 == -3);
	C99_CHECK(wide % 2 == -1);
	C99_CHECK(widest / 2 == -3);
	C99_CHECK(widest % 2 == -1);
	C99_CHECK(widest / -2 == 3);
	C99_CHECK(widest % -2 == -1);

	/* 6.3.1.8: with an unsigned operand of the same rank, -7 is converted to 4294967289, and the division is of unsigned values. */
	C99_CHECK(-7 / unsigned_two == 2147483644U);
	C99_CHECK(-7 % unsigned_two == 1U);

	/* 6.3.1.8: with a long operand, which holds all the values of int, -7 stays -7. */
	C99_CHECK(-7 / 2L == -3);
	C99_CHECK(-7 % 2L == -1);

	/* 6.5.5p6: unsigned division has no negative values, so it is the plain quotient. */
	C99_CHECK(7U / 2U == 3U);
	C99_CHECK(7U % 2U == 1U);
	C99_CHECK(4294967295U / 2U == 2147483647U);
	C99_CHECK(4294967295U % 2U == 1U);

	/* 6.5.5: the result of the division has the type of the converted operands. */
	C99_CHECK(sizeof(byte / two) == sizeof(int));
	C99_CHECK(sizeof(widest / two) == sizeof(long long));
}

/* Checks the constant expressions, which the compiler may evaluate. */
static void
check_constant_expressions(void)
{
	int in_if;

	/* 6.10.1: a conditional inclusion divides in the widest integer type, with the same rule. */
	in_if = 0;
#if (-7 / 2) == -3
	in_if += 1;
#endif
#if (-7 % 2) == -1
	in_if += 2;
#endif
#if (7 / -2) == -3 && (7 % -2) == 1
	in_if += 4;
#endif
#if (-7 / -2) == 3 && (-7 % -2) == -1
	in_if += 8;
#endif
	C99_CHECK(in_if == 15);

	/* 6.6: an integer constant expression of the size of an array divides with the same rule. */
	C99_CHECK(sizeof(char[-7 / 2 + 4]) == 1);
	C99_CHECK(sizeof(char[7 % -2 + 3]) == 4);
	C99_CHECK(sizeof(char[-7 % 2 + 5]) == 4);
}

/* Returns the quotient of two ints at run time. */
static int
divide(
	int dividend,
	int divisor)
{
	/* Divides the two values. */
	return dividend / divisor;
}

/* Returns the remainder of two ints at run time. */
static int
remainder_of(
	int dividend,
	int divisor)
{
	/* Takes the remainder of the two values. */
	return dividend % divisor;
}
