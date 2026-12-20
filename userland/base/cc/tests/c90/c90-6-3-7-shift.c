/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: bitwise shift operators.
 *
 * Clauses: 6.3.7.
 *
 * The right shift of a negative signed value is implementation-defined; this
 * implementation shifts arithmetically, so the sign bit is copied into the
 * vacated bits.  The shift counts are always smaller than the width of the
 * promoted left operand.
 */

#include <limits.h>

#include "c90check.h"

/* Checks the left shift. */
static void check_left_shift(void);

/* Checks the right shift of unsigned and of non-negative signed values. */
static void check_right_shift(void);

/* Checks the right shift of a negative signed value, which the implementation defines. */
static void check_negative_right_shift(void);

/* Checks the type of the result and the precedence of the operators. */
static void check_result_type(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_left_shift();
	check_right_shift();
	check_negative_right_shift();
	check_result_type();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-3-7-shift");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the left shift. */
static void
check_left_shift(void)
{
	int small;
	unsigned int word;
	unsigned long wide;
	int count;
	int power;

	/* Gives the operands values whose bits are easy to follow. */
	small = 3;
	word = 0x80000001U;
	wide = 1UL;
	count = 4;
	power = 1;

	/* 6.3.7: a left shift moves the bits toward the top, filling the vacated bits with zeros. */
	C90_CHECK((1 << 4) == 16);
	C90_CHECK((small << 2) == 12);
	C90_CHECK((small << count) == 48);
	C90_CHECK((small << 0) == 3);
	C90_CHECK((0x0f << 4) == 0xf0);

	/* 6.3.7: for an unsigned operand the result is the value times two to the count, reduced modulo the range. */
	C90_CHECK((1U << 31) == 2147483648U);
	C90_CHECK((word << 1) == 2U);
	C90_CHECK((word << 4) == 0x10U);
	C90_CHECK((0xffffffffU << 8) == 0xffffff00U);
#if ULONG_MAX > 0xffffffffUL
	C90_CHECK((wide << 63) == 9223372036854775808UL);
	C90_CHECK((wide << 40) == 1099511627776UL);
	C90_CHECK((1L << 40) == 1099511627776L);
#else
	C90_CHECK((wide << 31) == 2147483648UL);
	C90_CHECK((wide << 20) == 1048576UL);
	C90_CHECK((1L << 20) == 1048576L);
#endif

	/* 6.3.7: a left shift in a loop builds the powers of two. */
	for (count = 0; count < 10; count++) {
		C90_CHECK((1 << count) == power);
		power = power * 2;
	}

	/* 6.3.7: a left shift equals a multiplication for values that do not overflow. */
	C90_CHECK((5 << 3) == 5 * 8);
	C90_CHECK((100 << 10) == 100 * 1024);
	small <<= 3;
	C90_CHECK(small == 24);
}

/* Checks the right shift of unsigned and of non-negative signed values. */
static void
check_right_shift(void)
{
	unsigned int top;
	unsigned long wide_top;
	int positive;
	unsigned char byte;
	int count;

	/* Gives the operands values whose top bit is set or clear. */
	top = 0x80000000U;
#if ULONG_MAX > 0xffffffffUL
	wide_top = 0x8000000000000000UL;
#else
	wide_top = 0x80000000UL;
#endif
	positive = 1000;
	byte = 0xf0;
	count = 3;

	/* 6.3.7: a right shift of an unsigned value or a non-negative value fills the vacated bits with zeros. */
	C90_CHECK((top >> 31) == 1U);
	C90_CHECK((top >> 4) == 0x08000000U);
	C90_CHECK((0xffffffffU >> 28) == 15U);
#if ULONG_MAX > 0xffffffffUL
	C90_CHECK((wide_top >> 63) == 1UL);
	C90_CHECK((wide_top >> 60) == 8UL);
	C90_CHECK((0xffffffffffffffffUL >> 60) == 15UL);
#else
	C90_CHECK((wide_top >> 31) == 1UL);
	C90_CHECK((wide_top >> 28) == 8UL);
	C90_CHECK((0xffffffffUL >> 28) == 15UL);
#endif

	/* 6.3.7: the quotient of the division by a power of two is the shifted value, for a non-negative operand. */
	C90_CHECK((positive >> 1) == 500);
	C90_CHECK((positive >> count) == 125);
	C90_CHECK((positive >> 10) == 0);
	C90_CHECK((7 >> 1) == 3);
	C90_CHECK((positive >> count) == positive / 8);

	/* 6.3.7: the bits that are shifted out are lost, so the shift back does not restore the value. */
	C90_CHECK(((positive >> 3) << 3) == 1000);
	C90_CHECK(((7 >> 2) << 2) == 4);

	/* 6.3.7: a narrow operand is promoted before the shift, so the high bits are not lost by a left shift. */
	C90_CHECK((byte >> 4) == 15);
	C90_CHECK((byte << 4) == 0xf00);

	/* 6.3.7: a shift count of zero gives the operand back unchanged. */
	C90_CHECK((top >> 0) == top);
	C90_CHECK((wide_top >> 0) == wide_top);
	positive >>= 2;
	C90_CHECK(positive == 250);
}

/* Checks the right shift of a negative signed value, which the implementation defines. */
static void
check_negative_right_shift(void)
{
	int negative;
	long wide_negative;

	/* Gives the operands negative values. */
	negative = -16;
	wide_negative = -1024L;

	/* 6.3.7: the sign bit is copied into the vacated bits, so the value stays negative in this implementation. */
	C90_CHECK((negative >> 1) == -8);
	C90_CHECK((negative >> 2) == -4);
	C90_CHECK((negative >> 4) == -1);
	C90_CHECK((negative >> 10) == -1);
	C90_CHECK((-1 >> 1) == -1);
	C90_CHECK((-1 >> 31) == -1);
	C90_CHECK((INT_MIN >> 31) == -1);
	C90_CHECK((wide_negative >> 3) == -128L);
#if ULONG_MAX > 0xffffffffUL
	C90_CHECK((wide_negative >> 63) == -1L);
	C90_CHECK((-1L >> 40) == -1L);
#else
	C90_CHECK((wide_negative >> 31) == -1L);
	C90_CHECK((-1L >> 20) == -1L);
#endif
	C90_CHECK((negative >> 0) == -16);
}

/* Checks the type of the result and the precedence of the operators. */
static void
check_result_type(void)
{
	unsigned char byte;
	short small;
	long long_count;
	unsigned long unsigned_count;
	int one;

	/* Gives the operands narrow types and counts of other types. */
	byte = 1;
	small = 1;
	long_count = 2;
	unsigned_count = 2UL;
	one = 1;

	/* 6.3.7: each operand is promoted and the result has the type of the promoted left operand. */
	C90_CHECK(sizeof(byte << 1) == sizeof(int));
	C90_CHECK(sizeof(small >> 1) == sizeof(int));
	C90_CHECK(sizeof(1L << 1) == sizeof(long));
	C90_CHECK(sizeof(1U << 1) == sizeof(unsigned int));
	C90_CHECK(sizeof(1UL >> 1) == sizeof(unsigned long));

	/* 6.3.7: the type of the right operand does not change the type of the result. */
	C90_CHECK(sizeof(1 << long_count) == sizeof(int));
	C90_CHECK(sizeof(1 << unsigned_count) == sizeof(int));
	C90_CHECK(sizeof(1L << one) == sizeof(long));
	C90_CHECK((1 << long_count) == 4);
	C90_CHECK((1 << unsigned_count) == 4);

	/* 6.3.7: a shift binds looser than the additive operators and tighter than the relational ones. */
	C90_CHECK((1 + 1 << 2) == 8);
	C90_CHECK((8 >> 1 + 1) == 2);
	C90_CHECK((1 << 2 < 5) == 1);
	C90_CHECK((1 << 3 < 5) == 0);

	/* 6.3.7: the shifts group from left to right. */
	C90_CHECK((64 >> 2 >> 1) == 8);
	C90_CHECK((1 << 2 << 3) == 32);
}
