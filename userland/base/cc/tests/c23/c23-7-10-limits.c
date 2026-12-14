/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: the width macros and BITINT_MAXWIDTH of <limits.h>.
 *
 * Clauses: 5.2.5.3.2, 7.10.
 *
 * The widths are checked against the minimum values that the standard gives
 * and against the relations between them, so no value of one implementation
 * is assumed.  BITINT_MAXWIDTH is only checked to be at least ULLONG_WIDTH:
 * an implementation is free to support a much larger width.
 */

#include <limits.h>
#include "c23check.h"

/* 5.2.5.3.2p1: the macros are suitable for use in conditional inclusion, so each of these is a test in #if. */
#if BOOL_WIDTH != 1
#error "BOOL_WIDTH is not 1"
#endif
#if CHAR_WIDTH != CHAR_BIT || SCHAR_WIDTH != CHAR_BIT || UCHAR_WIDTH != CHAR_BIT
#error "the character widths differ from CHAR_BIT"
#endif
#if BITINT_MAXWIDTH < ULLONG_WIDTH
#error "BITINT_MAXWIDTH is less than ULLONG_WIDTH"
#endif

/* An unsigned bit-precise type of the width ULLONG_WIDTH, allowed because BITINT_MAXWIDTH is at least that. */
static unsigned _BitInt(ULLONG_WIDTH) widest_bit_precise;

/* How many groups of checks ran, so that a group left out of main shows. */
static int groups_run;

/* Checks the widths of the types for the minimum values. */
static void check_minimum_widths(void);

/* Checks that each signed width is the unsigned width of the same type. */
static void check_equal_widths(void);

/* Checks the relation between the widths and the maximum values. */
static void check_maximum_values(void);

/* Checks BITINT_MAXWIDTH. */
static void check_bit_precise_width(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_minimum_widths();
	check_equal_widths();
	check_maximum_values();
	check_bit_precise_width();

	/* Confirms that every group of checks ran. */
	C23_CHECK(groups_run == 4);

	/* Reports the checks of this program. */
	status = c23_finish("c23-7-10-limits");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the widths of the types for the minimum values. */
static void
check_minimum_widths(void)
{
	/* 5.2.5.3.2p1: the width of bool is exactly 1. */
	C23_CHECK(BOOL_WIDTH == 1);

	/* 5.2.5.3.2p1: the number of bits of the smallest object that is not a bit-field is at least 8. */
	C23_CHECK(CHAR_BIT >= 8);

	/* 5.2.5.3.2p1: the widths of the unsigned types are at least 16, 16, 32 and 64 bits. */
	C23_CHECK(USHRT_WIDTH >= 16);
	C23_CHECK(UINT_WIDTH >= 16);
	C23_CHECK(ULONG_WIDTH >= 32);
	C23_CHECK(ULLONG_WIDTH >= 64);

	/* 5.2.5.3.2p1: the widths are the macros of the unsigned types, which are constant expressions. */
	static_assert(UINT_WIDTH >= 16);
	static_assert(ULLONG_WIDTH >= 64);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks that each signed width is the unsigned width of the same type. */
static void
check_equal_widths(void)
{
	/* 5.2.5.3.2p1: CHAR_WIDTH, SCHAR_WIDTH and UCHAR_WIDTH have the value of CHAR_BIT. */
	C23_CHECK(CHAR_WIDTH == CHAR_BIT);
	C23_CHECK(SCHAR_WIDTH == CHAR_BIT);
	C23_CHECK(UCHAR_WIDTH == CHAR_BIT);

	/* 5.2.5.3.2p1: SHRT_WIDTH, INT_WIDTH, LONG_WIDTH and LLONG_WIDTH have the value of the unsigned ones. */
	C23_CHECK(SHRT_WIDTH == USHRT_WIDTH);
	C23_CHECK(INT_WIDTH == UINT_WIDTH);
	C23_CHECK(LONG_WIDTH == ULONG_WIDTH);
	C23_CHECK(LLONG_WIDTH == ULLONG_WIDTH);

	/* 5.2.5.3.2p1: a type of greater rank is at least as wide as the types of smaller rank. */
	C23_CHECK(USHRT_WIDTH <= UINT_WIDTH);
	C23_CHECK(UINT_WIDTH <= ULONG_WIDTH);
	C23_CHECK(ULONG_WIDTH <= ULLONG_WIDTH);
	C23_CHECK(UCHAR_WIDTH <= USHRT_WIDTH);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the relation between the widths and the maximum values. */
static void
check_maximum_values(void)
{
	/* 5.2.5.3.2p2: the maximum of an unsigned type is 2^N - 1, so it shifted right by N - 1 is 1 and by N is 0. */
	C23_CHECK((UCHAR_MAX >> (UCHAR_WIDTH - 1)) == 1);
	C23_CHECK((USHRT_MAX >> (USHRT_WIDTH - 1)) == 1);
	C23_CHECK((UINT_MAX >> (UINT_WIDTH - 1)) == 1);
	C23_CHECK((ULONG_MAX >> (ULONG_WIDTH - 1)) == 1);
	C23_CHECK((ULLONG_MAX >> (ULLONG_WIDTH - 1)) == 1);
	C23_CHECK((UINT_MAX >> 1 >> (UINT_WIDTH - 2)) == 1);

	/* 5.2.5.3.2p3: the maximum of a signed type is 2^(N-1) - 1, so it shifted right by N - 2 is 1. */
	C23_CHECK((SCHAR_MAX >> (SCHAR_WIDTH - 2)) == 1);
	C23_CHECK((SHRT_MAX >> (SHRT_WIDTH - 2)) == 1);
	C23_CHECK((INT_MAX >> (INT_WIDTH - 2)) == 1);
	C23_CHECK((LONG_MAX >> (LONG_WIDTH - 2)) == 1);
	C23_CHECK((LLONG_MAX >> (LLONG_WIDTH - 2)) == 1);

	/* 5.2.5.3.2p3: the minimum of a signed type is -2^(N-1), one less than the negative maximum. */
	C23_CHECK(SCHAR_MIN == -SCHAR_MAX - 1);
	C23_CHECK(SHRT_MIN == -SHRT_MAX - 1);
	C23_CHECK(INT_MIN == -INT_MAX - 1);
	C23_CHECK(LONG_MIN == -LONG_MAX - 1);
	C23_CHECK(LLONG_MIN == -LLONG_MAX - 1);

	/* 5.2.5.3.2p4: when char can hold negative values CHAR_MIN is SCHAR_MIN, and otherwise it is 0 with CHAR_MAX the UCHAR_MAX. */
	if (CHAR_MIN < 0) {
		C23_CHECK(CHAR_MIN == SCHAR_MIN);
		C23_CHECK(CHAR_MAX == SCHAR_MAX);
	} else {
		C23_CHECK(CHAR_MIN == 0);
		C23_CHECK(CHAR_MAX == UCHAR_MAX);
	}

	/* 6.2.6.2: the widths exclude the padding bits, so an object has at least as many bits as the width. */
	C23_CHECK(sizeof(int) * CHAR_BIT >= INT_WIDTH);
	C23_CHECK(sizeof(long) * CHAR_BIT >= LONG_WIDTH);
	C23_CHECK(sizeof(long long) * CHAR_BIT >= LLONG_WIDTH);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks BITINT_MAXWIDTH. */
static void
check_bit_precise_width(void)
{
	/* 5.2.5.3.2p1: BITINT_MAXWIDTH is at least the value of ULLONG_WIDTH. */
	C23_CHECK(BITINT_MAXWIDTH >= ULLONG_WIDTH);
	C23_CHECK(BITINT_MAXWIDTH >= 64);

	/* 5.2.5.3.2p1: an unsigned bit-precise type of the width ULLONG_WIDTH can be declared and holds its maximum. */
	widest_bit_precise = (unsigned _BitInt(ULLONG_WIDTH))-1;
	C23_CHECK(widest_bit_precise == ULLONG_MAX);
	widest_bit_precise = widest_bit_precise + (unsigned _BitInt(ULLONG_WIDTH))1;
	C23_CHECK(widest_bit_precise == 0);

	/* 5.2.5.3.2p1: the macro is usable as the width of a type. */
	C23_CHECK(sizeof(unsigned _BitInt(ULLONG_WIDTH)) * CHAR_BIT >= ULLONG_WIDTH);

	/* Records that this group of checks ran. */
	groups_run++;
}
