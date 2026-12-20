/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: multiplicative operators.
 *
 * Clauses: 6.3.5.
 *
 * When an operand of the division or the remainder is negative, the standard
 * leaves open whether the quotient is rounded down or toward zero and what
 * sign the remainder has.  This implementation truncates toward zero, and
 * the remainder has the sign of the dividend.
 */

#include <limits.h>

#include "c90check.h"

/* Checks the multiplication of integer and floating operands. */
static void check_multiplication(void);

/* Checks the division and the remainder of signed integers. */
static void check_signed_division(void);

/* Checks the division and the remainder of unsigned integers and of mixed operands. */
static void check_unsigned_division(void);

/* Checks the division of floating operands. */
static void check_floating_division(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_multiplication();
	check_signed_division();
	check_unsigned_division();
	check_floating_division();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-3-5-mult");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the multiplication of integer and floating operands. */
static void
check_multiplication(void)
{
	int three;
	int minus_four;
	unsigned int big;
	unsigned long wide;

	/* Gives the operands values that show the sign and the wrap of the product. */
	three = 3;
	minus_four = -4;
	big = 65536U;
#if ULONG_MAX > 0xffffffffUL
	wide = 4294967296UL;
#else
	wide = 65536UL;
#endif

	/* 6.3.5: the product of two integers is their mathematical product, with the sign of the usual rule. */
	C90_CHECK(three * 4 == 12);
	C90_CHECK(three * minus_four == -12);
	C90_CHECK(minus_four * minus_four == 16);
	C90_CHECK(three * 0 == 0);
	C90_CHECK(46340 * 46340 == 2147395600);

	/* 6.3.5: the product of unsigned operands is reduced modulo one more than the maximum of the type. */
	C90_CHECK(big * big == 0U);
	C90_CHECK(big * 65537U == 65536U);
	C90_CHECK(UINT_MAX * 2U == UINT_MAX - 1U);
	C90_CHECK(wide * wide == 0UL);
	C90_CHECK(ULONG_MAX * 3UL == ULONG_MAX - 2UL);

	/* 6.3.5: the product of floating operands is the floating product of the operands. */
	C90_CHECK(1.5 * 4 == 6.0);
	C90_CHECK(0.5F * 0.5F == 0.25F);
	C90_CHECK(-2.5 * 2.0 == -5.0);
	C90_CHECK(3 * 0.5 == 1.5);
}

/* Checks the division and the remainder of signed integers. */
static void
check_signed_division(void)
{
	int dividend;
	int divisor;
	int quotient;
	int remainder;

	/* Gives the operands the sign combinations of the division. */
	dividend = 7;
	divisor = 2;

	/* 6.3.5: for non-negative operands the quotient is the integer part and the remainder is what is left. */
	C90_CHECK(7 / 2 == 3);
	C90_CHECK(7 % 2 == 1);
	C90_CHECK(8 / 2 == 4);
	C90_CHECK(8 % 2 == 0);
	C90_CHECK(1 / 2 == 0);
	C90_CHECK(1 % 2 == 1);
	C90_CHECK(dividend / divisor == 3);
	C90_CHECK(dividend % divisor == 1);

	/* 6.3.5: with a negative operand the quotient is truncated toward zero in this implementation. */
	C90_CHECK(-7 / 2 == -3);
	C90_CHECK(7 / -2 == -3);
	C90_CHECK(-7 / -2 == 3);
	C90_CHECK(-1 / 2 == 0);
	C90_CHECK(-6 / 3 == -2);

	/* 6.3.5: the remainder has the sign of the dividend in this implementation. */
	C90_CHECK(-7 % 2 == -1);
	C90_CHECK(7 % -2 == 1);
	C90_CHECK(-7 % -2 == -1);
	C90_CHECK(-6 % 3 == 0);
	C90_CHECK(-1 % 2 == -1);

	/* 6.3.5: the quotient times the divisor plus the remainder gives back the dividend, for every combination. */
	for (dividend = -10; dividend <= 10; dividend++) {
		for (divisor = -3; divisor <= 3; divisor++) {
			if (divisor == 0)
				continue;
			quotient = dividend / divisor;
			remainder = dividend % divisor;
			C90_CHECK(quotient * divisor + remainder == dividend);
		}
	}

	/* 6.3.5: the remainder is smaller than the divisor in magnitude, and has the sign of the dividend or is zero. */
	for (dividend = -10; dividend <= 10; dividend++) {
		for (divisor = -3; divisor <= 3; divisor++) {
			if (divisor == 0)
				continue;
			remainder = dividend % divisor;
			C90_CHECK(remainder < (divisor < 0 ? -divisor : divisor));
			C90_CHECK(remainder > -(divisor < 0 ? -divisor : divisor));
			C90_CHECK(remainder == 0 || (remainder < 0) == (dividend < 0));
		}
	}

	/* 6.3.5: the extreme values divide without overflow when the divisor is not minus one. */
	C90_CHECK(INT_MAX / 2 == 1073741823);
	C90_CHECK(INT_MIN / 2 == -1073741824);
	C90_CHECK(INT_MIN % 2 == 0);
	C90_CHECK(INT_MAX / INT_MAX == 1);
	C90_CHECK(INT_MIN / 1 == INT_MIN);
#if ULONG_MAX > 0xffffffffUL
	C90_CHECK(LONG_MIN / 2 == -4611686018427387904L);
#else
	C90_CHECK(LONG_MIN / 2 == -1073741824L);
#endif
	C90_CHECK(LONG_MAX % 10 == 7);
}

/* Checks the division and the remainder of unsigned integers and of mixed operands. */
static void
check_unsigned_division(void)
{
	unsigned int top;
	unsigned long wide_top;
	int negative;

	/* Gives the operands the largest unsigned values and a negative signed value. */
	top = UINT_MAX;
	wide_top = ULONG_MAX;
	negative = -2;

	/* 6.3.5: unsigned operands divide as non-negative numbers, whatever their top bit. */
	C90_CHECK(top / 2U == 2147483647U);
	C90_CHECK(top % 10U == 5U);
	C90_CHECK(top / top == 1U);
	C90_CHECK(top % top == 0U);
	C90_CHECK(2147483648U / 3U == 715827882U);
	C90_CHECK(2147483648U % 3U == 2U);
#if ULONG_MAX > 0xffffffffUL
	C90_CHECK(wide_top / 10UL == 1844674407370955161UL);
	C90_CHECK(9223372036854775808UL / 2UL == 4611686018427387904UL);
#else
	C90_CHECK(wide_top / 10UL == 429496729UL);
	C90_CHECK(2147483648UL / 2UL == 1073741824UL);
#endif
	C90_CHECK(wide_top % 10UL == 5UL);

	/* 6.3.5: a signed operand with an unsigned one is converted to unsigned first, so a negative dividend becomes large. */
	C90_CHECK(negative / 2U == 2147483647U);
	C90_CHECK(negative % 3U == 2U);
#if ULONG_MAX > 0xffffffffUL
	C90_CHECK(negative / 2UL == 9223372036854775807UL);
#else
	C90_CHECK(negative / 2UL == 2147483647UL);
#endif
	C90_CHECK(-1 % 10U == 5U);

	/* 6.3.5: a signed dividend and a larger signed divisor type keep the signed rules of the wider type. */
	C90_CHECK(-7 / 2L == -3L);
	C90_CHECK(-7L % 2 == -1L);
	C90_CHECK(sizeof(-7 / 2L) == sizeof(long));
	C90_CHECK(sizeof(7 / 2U) == sizeof(unsigned int));
}

/* Checks the division of floating operands. */
static void
check_floating_division(void)
{
	double real;
	float single;

	/* Gives the operands values that divide exactly or in a known rounded way. */
	real = 7.5;
	single = 1.0F;

	/* 6.3.5: the quotient of floating operands is the floating quotient, fraction included. */
	C90_CHECK(real / 2 == 3.75);
	C90_CHECK(7 / 2.0 == 3.5);
	C90_CHECK(7 / 2 == 3);
	C90_CHECK(-real / 2.5 == -3.0);
	C90_CHECK(single / 4 == 0.25F);
	C90_CHECK(1.0 / 8 == 0.125);

	/* 6.3.5: the result of dividing an integer operand with a floating one is of the floating type. */
	C90_CHECK(sizeof(1 / 2.0) == sizeof(double));
	C90_CHECK(sizeof(1 / 2.0F) == sizeof(float));
	C90_CHECK(sizeof(1 / 2.0L) == sizeof(long double));
}
