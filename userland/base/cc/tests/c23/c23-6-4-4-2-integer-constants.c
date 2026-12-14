/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: binary constants, digit separators and the type of an
 * integer constant.
 *
 * Clauses: 6.4.4.2.
 *
 * The program assumes the LP64 model for the types of the large constants:
 * int has 32 bits and long has 64 bits.  The expected type of each constant
 * is the first type of the list of the standard that can hold its value.
 */

#include "c23check.h"

/*
 * The number each basic integer type is given by the type-code selection.
 *
 * Values referenced: [C23] 6.5.2 (the association whose type name is
 * compatible with the type of the controlling expression is selected).
 */
#define TYPE_CODE(expression) _Generic((expression), \
	int: 1, \
	unsigned int: 2, \
	long: 3, \
	unsigned long: 4, \
	long long: 5, \
	unsigned long long: 6, \
	default: 99)

/* Turns the tokens of its argument into a string literal, without expanding them. */
#define STRINGIFY(tokens) #tokens

/* How many groups of checks ran, so that a group left out of main shows. */
static int groups_run;

/* Checks the value of a binary constant. */
static void check_binary(void);

/* Checks that a digit separator is ignored in every base. */
static void check_separators(void);

/* Checks the types of the constants without a suffix. */
static void check_unsuffixed_types(void);

/* Checks the types of the constants with an integer suffix. */
static void check_suffixed_types(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_binary();
	check_separators();
	check_unsuffixed_types();
	check_suffixed_types();

	/* Confirms that every group of checks ran. */
	C23_CHECK(groups_run == 4);

	/* Reports the checks of this program. */
	status = c23_finish("c23-6-4-4-2-integer-constants");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the value of a binary constant. */
static void
check_binary(void)
{
	/* 6.4.4.2p4 and p5: a binary constant is the prefix 0b or 0B and binary digits, computed base 2. */
	C23_CHECK(0b0 == 0);
	C23_CHECK(0b1 == 1);
	C23_CHECK(0b1010 == 10);
	C23_CHECK(0B11 == 3);
	C23_CHECK(0b11111111 == 255);
	C23_CHECK(0b100000000 == 256);

	/* 6.4.4.2p5: the lexically first digit is the most significant. */
	C23_CHECK(0b10 == 2);
	C23_CHECK(0b01 == 1);

	/* 6.4.4.2p6: a binary constant that does not fit int but fits unsigned int has the type unsigned int. */
	C23_CHECK(0b10000000000000000000000000000000 == 2147483648u);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks that a digit separator is ignored in every base. */
static void
check_separators(void)
{
	/* 6.4.4.2p3 EXAMPLE 1: the separators of a binary constant are ignored. */
	C23_CHECK(0b11'10'11'01 == 0b11101101);
	C23_CHECK(0b11'10'11'01 == 237);

	/* 6.4.4.2p3 EXAMPLE 1: the separator of a decimal constant is ignored. */
	C23_CHECK(11'22 == 1122);

	/* 6.4.4.2p3 EXAMPLE 1: separators between the digits of a hexadecimal constant are ignored. */
	C23_CHECK(0x1'2'3'4AB'C'D == 0x1234ABCD);

	/* 6.4.4.2p1: the separators of an octal constant come between its digits. */
	C23_CHECK(0'7 == 7);
	C23_CHECK(01'7 == 15);

	/* 6.4.4.2p2: the separators are ignored when the value is determined, whatever the number of them. */
	C23_CHECK(1'000'000 == 1000000);
	C23_CHECK(1'0'0 == 100);
	C23_CHECK(0x1'f == 31);

	/* 6.4.4.2p1: a separator comes before the digit and a suffix follows the last digit. */
	C23_CHECK(1'0u == 10u);
	C23_CHECK(1'0ul == 10ul);

	/* 6.4.4.2p3 EXAMPLE 1: '1'2 is the character constant '1' followed by the integer constant 2. */
	C23_CHECK(STRINGIFY('1'2)[0] == '\'');
	C23_CHECK(STRINGIFY('1'2)[1] == '1');
	C23_CHECK(STRINGIFY('1'2)[2] == '\'');
	C23_CHECK(STRINGIFY('1'2)[3] == '2');
	C23_CHECK(STRINGIFY('1'2)[4] == 0);

	/* 6.4.4.2p3 EXAMPLE 1: 11'22 is one integer constant, so its text has five characters. */
	C23_CHECK(sizeof(STRINGIFY(11'22)) == 6);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the types of the constants without a suffix. */
static void
check_unsuffixed_types(void)
{
	/* 6.4.4.2p6: a decimal constant takes the first of int, long int and long long int that holds it. */
	C23_CHECK(TYPE_CODE(1) == 1);
	C23_CHECK(TYPE_CODE(2147483647) == 1);
	C23_CHECK(TYPE_CODE(2147483648) == 3);
	C23_CHECK(TYPE_CODE(4294967295) == 3);
	C23_CHECK(TYPE_CODE(9223372036854775807) == 3);

	/* 6.4.4.2p6: an octal, hexadecimal or binary constant also takes unsigned int and unsigned long int. */
	C23_CHECK(TYPE_CODE(0x7FFFFFFF) == 1);
	C23_CHECK(TYPE_CODE(0x80000000) == 2);
	C23_CHECK(TYPE_CODE(0xFFFFFFFF) == 2);
	C23_CHECK(TYPE_CODE(0x100000000) == 3);
	C23_CHECK(TYPE_CODE(0x7FFFFFFFFFFFFFFF) == 3);
	C23_CHECK(TYPE_CODE(0x8000000000000000) == 4);
	C23_CHECK(TYPE_CODE(0xFFFFFFFFFFFFFFFF) == 4);

	/* 6.4.4.2p6: the same list holds for an octal constant. */
	C23_CHECK(TYPE_CODE(017777777777) == 1);
	C23_CHECK(TYPE_CODE(020000000000) == 2);
	C23_CHECK(TYPE_CODE(037777777777) == 2);
	C23_CHECK(TYPE_CODE(040000000000) == 3);

	/* 6.4.4.2p6: the same list holds for a binary constant. */
	C23_CHECK(TYPE_CODE(0b1111111111111111111111111111111) == 1);
	C23_CHECK(TYPE_CODE(0b10000000000000000000000000000000) == 2);
	C23_CHECK(TYPE_CODE(0b11111111111111111111111111111111) == 2);
	C23_CHECK(TYPE_CODE(0b100000000000000000000000000000000) == 3);

	/* 6.4.4.2p6: a binary constant is not changed in type by a digit separator. */
	C23_CHECK(TYPE_CODE(0b1'0000'0000'0000'0000'0000'0000'0000'0000) == 3);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the types of the constants with an integer suffix. */
static void
check_suffixed_types(void)
{
	/* 6.4.4.2p6: the suffix u gives unsigned int, and unsigned long int when the value is larger. */
	C23_CHECK(TYPE_CODE(1u) == 2);
	C23_CHECK(TYPE_CODE(4294967295u) == 2);
	C23_CHECK(TYPE_CODE(4294967296u) == 4);
	C23_CHECK(TYPE_CODE(1U) == 2);
	C23_CHECK(TYPE_CODE(0b1u) == 2);

	/* 6.4.4.2p6: the suffix l gives long int, and unsigned long int for a hexadecimal constant too large for long. */
	C23_CHECK(TYPE_CODE(1l) == 3);
	C23_CHECK(TYPE_CODE(1L) == 3);
	C23_CHECK(TYPE_CODE(0x8000000000000000L) == 4);
	C23_CHECK(TYPE_CODE(0b1L) == 3);

	/* 6.4.4.2p6: u and l together give unsigned long int, in either order. */
	C23_CHECK(TYPE_CODE(1ul) == 4);
	C23_CHECK(TYPE_CODE(1lu) == 4);
	C23_CHECK(TYPE_CODE(1UL) == 4);
	C23_CHECK(TYPE_CODE(0xFFFFFFFFFFFFFFFFLU) == 4);

	/* 6.4.4.2p6: ll gives long long int. */
	C23_CHECK(TYPE_CODE(1ll) == 5);
	C23_CHECK(TYPE_CODE(1LL) == 5);
	C23_CHECK(TYPE_CODE(0b1ll) == 5);
	C23_CHECK(TYPE_CODE(0x8000000000000000ll) == 6);

	/* 6.4.4.2p6: u and ll together give unsigned long long int, in either order. */
	C23_CHECK(TYPE_CODE(1ull) == 6);
	C23_CHECK(TYPE_CODE(1llu) == 6);
	C23_CHECK(TYPE_CODE(0b1ULL) == 6);

	/* 6.4.4.2p6: the value of a constant with a suffix is the value of its digits. */
	C23_CHECK(0xFFFFFFFFFFFFFFFFull == 18446744073709551615ull);

	/* Records that this group of checks ran. */
	groups_run++;
}
