/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: conversions between signed and unsigned integers and between integer widths.
 *
 * Clauses: 6.2.1.2.
 *
 * Where a value does not fit the signed type it is converted to, the result
 * is implementation-defined; this implementation uses the two's complement
 * bits of the low-order part of the value, which wraps around.
 */

#include <limits.h>

#include "c90check.h"

/* Checks the conversion of signed values to unsigned types, which is defined by the standard. */
static void check_to_unsigned(void);

/* Checks the conversion of unsigned values that do not fit a signed type, which the implementation defines. */
static void check_to_signed(void);

/* Checks the conversions that make an integer narrower or wider. */
static void check_widths(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_to_unsigned();
	check_to_signed();
	check_widths();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-2-1-2-signed-unsigned");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the conversion of signed values to unsigned types, which is defined by the standard. */
static void
check_to_unsigned(void)
{
	int minus_one;
	long long_minus_one;
	signed char char_minus_one;

	/* Gives the variables the value that converts to the top of each unsigned range. */
	minus_one = -1;
	long_minus_one = -1L;
	char_minus_one = -1;

	/* 6.2.1.2: a negative value converted to unsigned is the value plus one more than the maximum of the type. */
	C90_CHECK((unsigned int)minus_one == UINT_MAX);
	C90_CHECK((unsigned int)-1 == 4294967295U);
	C90_CHECK((unsigned long)minus_one == ULONG_MAX);
	C90_CHECK((unsigned long)long_minus_one == ULONG_MAX);
	C90_CHECK((unsigned char)minus_one == UCHAR_MAX);
	C90_CHECK((unsigned short)minus_one == USHRT_MAX);

	/* 6.2.1.2: the value is first converted by its own type to the width, then reduced, so -5 is the top minus four. */
	C90_CHECK((unsigned int)-5 == UINT_MAX - 4U);
	C90_CHECK((unsigned char)-5 == 251);
	C90_CHECK((unsigned short)-5 == 65531);

	/* 6.2.1.2: a signed char is widened by its value, so its negative value gives the large unsigned one. */
	C90_CHECK((unsigned int)char_minus_one == UINT_MAX);
	C90_CHECK((unsigned long)char_minus_one == ULONG_MAX);
	C90_CHECK((unsigned long)(unsigned int)minus_one == 4294967295UL);

	/* 6.2.1.2: a positive value that fits is unchanged. */
	C90_CHECK((unsigned int)7 == 7U);
	C90_CHECK((unsigned char)200 == 200);

	/* 6.2.1.2: a value too big for the unsigned type is reduced modulo one more than its maximum. */
	C90_CHECK((unsigned char)256 == 0);
	C90_CHECK((unsigned char)257 == 1);
	C90_CHECK((unsigned short)65536L == 0);
#if ULONG_MAX > 0xffffffffUL
	C90_CHECK((unsigned int)4294967296L == 0);
	C90_CHECK((unsigned int)4294967297L == 1);
#else
	C90_CHECK((unsigned short)65537L == 1);
#endif
}

/* Checks the conversion of unsigned values that do not fit a signed type, which the implementation defines. */
static void
check_to_signed(void)
{
	unsigned int big;
	unsigned long wide;
	unsigned char byte;

	/* Gives the variables values above the top of the signed type of the same size. */
	big = 4000000000U;
#if ULONG_MAX > 0xffffffffUL
	wide = 18446744073709551615UL;
#else
	wide = 4294967295UL;
#endif
	byte = 200;

	/* 6.2.1.2: a value that fits the signed type keeps its value. */
	C90_CHECK((int)7U == 7);
	C90_CHECK((int)2147483647U == INT_MAX);
#if ULONG_MAX > 0xffffffffUL
	C90_CHECK((long)9223372036854775807UL == LONG_MAX);
#else
	C90_CHECK((long)2147483647UL == LONG_MAX);
#endif
	C90_CHECK((signed char)127 == 127);

	/* 6.2.1.2: a value that does not fit is converted to the two's complement bits of the same width. */
	C90_CHECK((int)big == -294967296);
	C90_CHECK((int)2147483648U == INT_MIN);
	C90_CHECK((int)4294967295U == -1);
	C90_CHECK((long)wide == -1L);
#if ULONG_MAX > 0xffffffffUL
	C90_CHECK((long)9223372036854775808UL == LONG_MIN);
#else
	C90_CHECK((long)2147483648UL == LONG_MIN);
#endif
	C90_CHECK((signed char)byte == -56);
	C90_CHECK((signed char)128 == -128);
	C90_CHECK((signed char)255 == -1);
	C90_CHECK((short)40000 == -25536);
	C90_CHECK((short)65535U == -1);
}

/* Checks the conversions that make an integer narrower or wider. */
static void
check_widths(void)
{
	long value;
	long negative;
	int small;
	unsigned long unsigned_value;

	/* Gives the variables values that use more bits than the narrower types hold (than int where long is wider, than short where long is as wide as int). */
#if ULONG_MAX > 0xffffffffUL
	value = 0x123456789L;
	negative = -0x123456789L;
	unsigned_value = 0xfedcba9876543210UL;
#else
	value = 0x12345678L;
	negative = -0x12345678L;
	unsigned_value = 0xfedcba98UL;
#endif
	small = -5;

	/* 6.2.1.2: a narrower unsigned type keeps the low-order bits of the value. */
	C90_CHECK((unsigned char)0x1234 == 0x34);
#if ULONG_MAX > 0xffffffffUL
	C90_CHECK((unsigned short)value == 0x6789);
	C90_CHECK((unsigned int)value == 0x23456789U);
	C90_CHECK((unsigned int)unsigned_value == 0x76543210U);
	C90_CHECK((unsigned short)unsigned_value == 0x3210);
#else
	C90_CHECK((unsigned short)value == 0x5678);
	C90_CHECK((unsigned char)value == 0x78);
	C90_CHECK((unsigned short)unsigned_value == 0xba98);
	C90_CHECK((unsigned char)unsigned_value == 0x98);
#endif

	/* 6.2.1.2: a narrower signed type keeps the same bits interpreted as two's complement. */
#if ULONG_MAX > 0xffffffffUL
	C90_CHECK((int)0x1ffffffffL == -1);
	C90_CHECK((int)value == 0x23456789);
	C90_CHECK((int)negative == -0x23456789);
#else
	C90_CHECK((short)0x1ffffL == -1);
	C90_CHECK((short)value == 0x5678);
	C90_CHECK((short)negative == -0x5678);
#endif
	C90_CHECK((short)0x18000 == -32768);
	C90_CHECK((signed char)0x1ff == -1);

	/* 6.2.1.2: a signed value widened to a signed type keeps its value, with the sign extended. */
	C90_CHECK((long)small == -5L);
	C90_CHECK((long)INT_MIN == -2147483647L - 1L);
	C90_CHECK((short)small == -5);
	C90_CHECK((long)(signed char)-128 == -128L);

	/* 6.2.1.2: an unsigned value widened to a signed type keeps its value when it fits; where long is as wide as int, it does not fit and wraps as for int. */
	C90_CHECK((int)(unsigned char)200 == 200);
#if ULONG_MAX > 0xffffffffUL
	C90_CHECK((long)4000000000U == 4000000000L);
	C90_CHECK((long)(unsigned int)small == 4294967291L);
#else
	C90_CHECK((long)4000000000U == -294967296L);
	C90_CHECK((long)(unsigned int)small == -5L);
#endif

	/* 6.2.1.2: a signed value widened to an unsigned type is converted by value, not by bit pattern of the narrow type. */
	C90_CHECK((unsigned long)small == ULONG_MAX - 4UL);
#if ULONG_MAX > 0xffffffffUL
	C90_CHECK((unsigned long)(int)small == 18446744073709551611UL);
#else
	C90_CHECK((unsigned long)(int)small == 4294967291UL);
#endif
	C90_CHECK((unsigned long)(unsigned int)small == 4294967291UL);
}
