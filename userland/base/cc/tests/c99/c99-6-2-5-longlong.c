/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C99 conformance: long long and the integer conversion rank.
 *
 * Clauses: 6.2.5, 6.4.4.1, 6.3.1.1.
 *
 * Values referenced: the minimum limits of 5.2.4.2.1 are 2^63 - 1 for
 * LLONG_MAX, 2^64 - 1 for ULLONG_MAX and the negation of 2^63 - 1 for
 * LLONG_MIN.  This implementation makes long long 64 bits wide with two's
 * complement, so the limits are met exactly; the checks of that kind say
 * so.
 */

#include <limits.h>

#include "c99check.h"

/* Checks the limits of long long and unsigned long long. */
static void check_limits(void);

/* Checks the types that the suffixes and the size of a value give to integer constants. */
static void check_constants(void);

/* Checks the usual arithmetic conversions between long long and the other types. */
static void check_conversion_rank(void);

/* Checks arithmetic that needs more than 32 bits. */
static void check_wide_arithmetic(void);

/* Checks the conversions between long long and the other arithmetic types. */
static void check_conversions(void);

/* Checks the type specifiers that spell long long, in their orders. */
static void check_specifiers(void);

/* Multiplies two long long values. */
static long long scale(long long value, long long factor);

/* Adds two unsigned long long values. */
static unsigned long long add_wrap(unsigned long long left, unsigned long long right);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_limits();
	check_constants();
	check_conversion_rank();
	check_wide_arithmetic();
	check_conversions();
	check_specifiers();

	/* Reports the checks of this program. */
	status = c99_finish("c99-6-2-5-longlong");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the limits of long long and unsigned long long. */
static void
check_limits(void)
{
	/* 5.2.4.2.1: LLONG_MAX is at least 2^63 - 1, LLONG_MIN at most -(2^63 - 1) and ULLONG_MAX at least 2^64 - 1. */
	C99_CHECK(LLONG_MAX >= 9223372036854775807LL);
	C99_CHECK(LLONG_MIN <= -9223372036854775807LL);
	C99_CHECK(ULLONG_MAX >= 18446744073709551615ULL);

	/* 5.2.4.2.1 and 6.2.5: the type is wider than 63 bits, so it holds at least 8 bytes of 8 bits. */
	C99_CHECK(sizeof(long long) * CHAR_BIT >= 64);
	C99_CHECK(sizeof(unsigned long long) == sizeof(long long));

	/* 6.2.5: the range of each smaller type is a subrange of the next one. */
	C99_CHECK(sizeof(long long) >= sizeof(long));
	C99_CHECK(sizeof(long) >= sizeof(int));
	C99_CHECK(LONG_MAX <= LLONG_MAX);
	C99_CHECK(LONG_MIN >= LLONG_MIN);
	C99_CHECK(ULONG_MAX <= ULLONG_MAX);

	/* Implementation: 64 bits and two's complement, so the limits are exactly the minimum ones. */
	C99_CHECK(sizeof(long long) == 8);
	C99_CHECK(LLONG_MAX == 9223372036854775807LL);
	C99_CHECK(LLONG_MIN == -9223372036854775807LL - 1);
	C99_CHECK(ULLONG_MAX == 18446744073709551615ULL);
	C99_CHECK(LLONG_MIN + LLONG_MAX == -1);

	/* 6.10.1: the limits may be used in a conditional inclusion, which works in the widest integer type. */
#if LLONG_MAX > 2147483647 && ULLONG_MAX > 4294967295
	C99_CHECK(1);
#else
	C99_CHECK(0);
#endif
}

/* Checks the types that the suffixes and the size of a value give to integer constants. */
static void
check_constants(void)
{
	/* 6.4.4.1: a decimal constant without a suffix is the first of int, long and long long that holds it. */
	C99_CHECK(sizeof(2147483647) == sizeof(int));
	C99_CHECK(sizeof(2147483648) > sizeof(int));
	C99_CHECK(sizeof(4294967296) > sizeof(int));
	C99_CHECK(2147483648 > 0);
	C99_CHECK(-2147483648 < 0);
	C99_CHECK(9223372036854775807 > 0);
	C99_CHECK(-9223372036854775807 - 1 < 0);

	/* 6.4.4.1: the suffix ll or LL makes the type long long. */
	C99_CHECK(sizeof(1ll) == sizeof(long long));
	C99_CHECK(sizeof(1LL) == sizeof(long long));
	C99_CHECK(-1ll < 0);
	C99_CHECK(-1LL < 0);
	C99_CHECK(2147483648LL > 0);
	C99_CHECK(4294967296LL == 65536LL * 65536LL);

	/* 6.4.4.1: with the suffix u or U the type is unsigned, in any order against ll. */
	C99_CHECK(-1ull > 0);
	C99_CHECK(-1uLL > 0);
	C99_CHECK(-1Ull > 0);
	C99_CHECK(-1ULL > 0);
	C99_CHECK(-1llu > 0);
	C99_CHECK(-1LLu > 0);
	C99_CHECK(-1LLU > 0);
	C99_CHECK(sizeof(1ULL) == sizeof(unsigned long long));
	C99_CHECK(sizeof(1LLU) == sizeof(unsigned long long));

	/* 6.4.4.1: the suffix u gives unsigned int when the value fits it, and a wider type otherwise. */
	C99_CHECK(sizeof(4294967295U) == sizeof(unsigned int));
	C99_CHECK(sizeof(4294967296U) > sizeof(int));
	C99_CHECK(-1U > 0);

	/* 6.4.4.1: a hexadecimal constant may take an unsigned type that a decimal constant would not. */
	C99_CHECK(0x7fffffffffffffff > 0);
	C99_CHECK(0x8000000000000000 > 0);
	C99_CHECK(0xFFFFFFFFFFFFFFFF == ULLONG_MAX);
	C99_CHECK(0xffffffffffffffffULL == 18446744073709551615ULL);
	C99_CHECK(0x80000000 > 0);

	/* 6.4.4.1: an octal constant follows the table of the hexadecimal one. */
	C99_CHECK(01777777777777777777777 == ULLONG_MAX);
	C99_CHECK(0777LL == 511);

	/* 6.4.4.1: the value of the constants above the 32-bit range is kept. */
	C99_CHECK(4294967296LL == 1LL << 32);
	C99_CHECK(1099511627776LL == 1LL << 40);
	C99_CHECK(9223372036854775807LL == LLONG_MAX);
}

/* Checks the usual arithmetic conversions between long long and the other types. */
static void
check_conversion_rank(void)
{
	long long minus_one;
	unsigned int zero_unsigned;
	unsigned int four_billion;
	unsigned long one_long;
	short small;
	int wide_longs;

	/* Gives the operands values that show the conversions at run time. */
	minus_one = -1;
	zero_unsigned = 0U;
	four_billion = 4000000000U;
	one_long = 1UL;
	small = -1;
	wide_longs = sizeof(long) == sizeof(long long);

	/* 6.3.1.8: long long has the greater rank, and it holds every unsigned int value, so unsigned int becomes long long. */
	C99_CHECK(minus_one < zero_unsigned);
	C99_CHECK(-1LL < 0U);
	C99_CHECK(0U - 1LL < 0);
	C99_CHECK(four_billion + 1LL == 4000000001LL);
	C99_CHECK(sizeof(0U + 1LL) == sizeof(long long));

	/* 6.3.1.8: with int the signs are not mixed, so -1 compared with unsigned int is converted to unsigned. */
	C99_CHECK(!(-1 < 0U));

	/* 6.3.1.8: the ranks are equal, so a long long operand becomes unsigned long long. */
	C99_CHECK(!(minus_one < 0ULL));
	C99_CHECK(-1LL + 0ULL == ULLONG_MAX);

	/* 6.3.1.8: unsigned long against long long becomes unsigned long long unless long long holds all of unsigned long. */
	C99_CHECK(((one_long - 2LL) > 0) == wide_longs);

	/* 6.3.1.8: unsigned int against long becomes unsigned long only where long is as wide as int. */
	C99_CHECK(((zero_unsigned - 1L) > 0) == (sizeof(long) == sizeof(int)));

	/* 6.3.1.1: types of lower rank are promoted, and the sum with a long long has the type long long. */
	C99_CHECK(small + 1LL == 0);
	C99_CHECK(sizeof(small + 1LL) == sizeof(long long));
	C99_CHECK(sizeof('a' + 1LL) == sizeof(long long));

	/* 6.3.1.1: the rank of long long is greater than the rank of long, which is greater than the rank of int. */
	C99_CHECK(sizeof(1L + 1LL) == sizeof(long long));
	C99_CHECK(sizeof(1 + 1L) == sizeof(long));
}

/* Checks arithmetic that needs more than 32 bits. */
static void
check_wide_arithmetic(void)
{
	long long value;
	long long half;
	unsigned long long all_ones;
	int count;

	/* Gives the operands values that the compiler cannot fold. */
	value = 65536;
	half = LLONG_MAX;
	all_ones = ULLONG_MAX;
	count = 40;

	/* 6.5.5: a product that exceeds 32 bits is kept in full. */
	C99_CHECK(value * value == 4294967296LL);
	C99_CHECK(value * value / value == 65536);
	C99_CHECK(3000000000LL * 3 == 9000000000LL);
	C99_CHECK(scale(3000000000LL, 3) == 9000000000LL);
	C99_CHECK(scale(-1, 2) == -2);

	/* 6.5.6: a sum that leaves the range of int is not wrapped in long long. */
	C99_CHECK(2147483647LL + 1 == 2147483648LL);
	C99_CHECK((long long)2147483647 + 2147483647 == 4294967294LL);
	C99_CHECK(half / 2 + 1 == 4611686018427387904LL);

	/* 6.5.7: a shift of a long long moves bits beyond the 32nd. */
	C99_CHECK(1LL << count == 1099511627776LL);
	C99_CHECK(1LL << 62 == 4611686018427387904LL);
	C99_CHECK(1ULL << 63 == 9223372036854775808ULL);
	C99_CHECK(1099511627776LL >> 38 == 4);

	/* 6.2.5: unsigned arithmetic is reduced modulo one more than the maximum of the type. */
	C99_CHECK(all_ones + 1 == 0);
	C99_CHECK(0ULL - 1 == ULLONG_MAX);
	C99_CHECK(add_wrap(ULLONG_MAX, 2) == 1);
	C99_CHECK(all_ones / 2 == 9223372036854775807ULL);

	/* 6.5.5: division and remainder of long long truncate toward zero. */
	C99_CHECK(-9223372036854775807LL / 2 == -4611686018427387903LL);
	C99_CHECK(-9223372036854775807LL % 2 == -1);
	C99_CHECK(9223372036854775807LL % 10 == 7);

	/* 6.5.3.3: negation and complement of a value above 32 bits. */
	C99_CHECK(-4294967296LL == -(1LL << 32));
	C99_CHECK(~0LL == -1);
	C99_CHECK(~0ULL == ULLONG_MAX);
}

/* Checks the conversions between long long and the other arithmetic types. */
static void
check_conversions(void)
{
	long long wide;
	double fraction;

	/* Gives the operands values that show the truncation. */
	wide = 4294967301LL;
	fraction = 3.9;

	/* 6.3.1.3: converting to an unsigned type reduces the value modulo one more than its maximum. */
	C99_CHECK((unsigned long long)-1 == ULLONG_MAX);
	C99_CHECK((unsigned long long)-2LL == 18446744073709551614ULL);
	C99_CHECK((unsigned int)wide == 5U);
	C99_CHECK((unsigned char)511LL == 255);

	/* 6.3.1.3: converting a value that fits keeps the value. */
	C99_CHECK((long long)(unsigned char)200 == 200);
	C99_CHECK((long long)(short)-5 == -5);
	C99_CHECK((long long)4294967295U == 4294967295LL);

	/* Implementation: converting a value that does not fit a signed type keeps the low bits. */
	C99_CHECK((int)wide == 5);
	C99_CHECK((int)4294967295LL == -1);

	/* 6.3.1.4: converting a floating value truncates toward zero. */
	C99_CHECK((long long)fraction == 3);
	C99_CHECK((long long)-fraction == -3);
	C99_CHECK((long long)4294967296.0 == 4294967296LL);
	C99_CHECK((unsigned long long)1e19 == 10000000000000000000ULL);

	/* 6.3.1.4: converting an integer to a floating type that holds it exactly keeps the value. */
	C99_CHECK((double)(1LL << 53) == 9007199254740992.0);
	C99_CHECK((float)(1LL << 40) == 1099511627776.0f);
	C99_CHECK((double)-4294967296LL == -4294967296.0);
}

/* Checks the type specifiers that spell long long, in their orders. */
static void
check_specifiers(void)
{
	long long int plain_int;
	int long long order_swapped;
	signed long long signed_form;
	long long signed signed_last;
	unsigned long long int unsigned_int;
	long unsigned long middle_unsigned;
	long long unsigned unsigned_last;
	signed long long int signed_int;

	/* Gives every object the same wide value. */
	plain_int = 4294967296LL;
	order_swapped = 4294967296LL;
	signed_form = 4294967296LL;
	signed_last = 4294967296LL;
	unsigned_int = 4294967296ULL;
	middle_unsigned = 4294967296ULL;
	unsigned_last = 4294967296ULL;
	signed_int = 4294967296LL;

	/* 6.7.2: the specifier lists of long long may be written in any order and with or without int and signed. */
	C99_CHECK(plain_int == 4294967296LL);
	C99_CHECK(order_swapped == 4294967296LL);
	C99_CHECK(signed_form == 4294967296LL);
	C99_CHECK(signed_last == 4294967296LL);
	C99_CHECK(signed_int == 4294967296LL);

	/* 6.7.2: the unsigned forms name the same unsigned type. */
	C99_CHECK(unsigned_int == 4294967296ULL);
	C99_CHECK(middle_unsigned == 4294967296ULL);
	C99_CHECK(unsigned_last == 4294967296ULL);

	/* 6.7.2: every spelling gives the same size as long long. */
	C99_CHECK(sizeof(plain_int) == sizeof(long long));
	C99_CHECK(sizeof(order_swapped) == sizeof(long long));
	C99_CHECK(sizeof(unsigned_int) == sizeof(long long));
	C99_CHECK(sizeof(middle_unsigned) == sizeof(long long));
	C99_CHECK(sizeof(unsigned_last) == sizeof(long long));

	/* 6.7.2: a plain signed form is signed, and the unsigned forms are unsigned. */
	C99_CHECK(-plain_int < 0);
	C99_CHECK(-unsigned_int > 0);
}

/* Multiplies two long long values. */
static long long
scale(
	long long value,
	long long factor)
{
	/* Hands over the product in full width. */
	return value * factor;
}

/* Adds two unsigned long long values. */
static unsigned long long
add_wrap(
	unsigned long long left,
	unsigned long long right)
{
	/* Hands over the sum reduced modulo the range of the type. */
	return left + right;
}
