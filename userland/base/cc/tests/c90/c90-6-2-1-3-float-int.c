/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: conversions between floating and integer types, and between floating types.
 *
 * Clauses: 6.2.1.3, 6.2.1.4.
 *
 * The values that are not exactly representable are rounded to the nearest
 * value, and to the even one when two are equally near; this implementation
 * defines the direction that way.  The values are compared, never printed.
 */

#include <limits.h>

#include "c90check.h"

/* Checks the conversion of a floating value to an integer type, which discards the fraction. */
static void check_float_to_integer(void);

/* Checks the conversion of an integer value to a floating type. */
static void check_integer_to_float(void);

/* Checks the conversions between the floating types. */
static void check_float_to_float(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_float_to_integer();
	check_integer_to_float();
	check_float_to_float();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-2-1-3-float-int");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the conversion of a floating value to an integer type, which discards the fraction. */
static void
check_float_to_integer(void)
{
	double positive;
	double negative;
	float single;
	long double extended;

	/* Gives the variables values with a fraction. */
	positive = 2.9;
	negative = -2.9;
	single = 7.75F;
	extended = 123456.5L;

	/* 6.2.1.3: the fractional part is discarded, so the value is truncated toward zero. */
	C90_CHECK((int)positive == 2);
	C90_CHECK((int)negative == -2);
	C90_CHECK((int)0.9 == 0);
	C90_CHECK((int)-0.9 == 0);
	C90_CHECK((int)single == 7);
	C90_CHECK((long)extended == 123456L);

	/* 6.2.1.3: an integral value is converted without change. */
	C90_CHECK((int)3.0 == 3);
	C90_CHECK((int)-3.0 == -3);
#if ULONG_MAX > 0xffffffffUL
	C90_CHECK((long)1e10 == 10000000000L);
	C90_CHECK((long)-1e10 == -10000000000L);
#else
	C90_CHECK((long)1e9 == 1000000000L);
	C90_CHECK((long)-1e9 == -1000000000L);
#endif

	/* 6.2.1.3: the conversion to an unsigned type of a value in its range truncates the same way. */
	C90_CHECK((unsigned int)3.99 == 3U);
	C90_CHECK((unsigned int)4294967295.0 == 4294967295U);
	C90_CHECK((unsigned char)255.9 == 255);
#if ULONG_MAX > 0xffffffffUL
	C90_CHECK((unsigned long)1e19 == 10000000000000000000UL);
	C90_CHECK((unsigned long)18446744073709549568.0 == 18446744073709549568UL);
#else
	C90_CHECK((unsigned long)4e9 == 4000000000UL);
	C90_CHECK((unsigned long)4294967295.0 == 4294967295UL);
#endif

	/* 6.2.1.3: the conversion to a narrow signed type of a value in its range is exact. */
	C90_CHECK((signed char)-127.5 == -127);
	C90_CHECK((short)32767.9 == 32767);
	C90_CHECK((short)-32768.9 == -32768);
}

/* Checks the conversion of an integer value to a floating type. */
static void
check_integer_to_float(void)
{
	int small;
	long large;
	unsigned int unsigned_large;
	unsigned long unsigned_wide;

	/* Gives the variables values that are exact and values that are not exactly representable. */
	small = -12;
#if ULONG_MAX > 0xffffffffUL
	large = 9007199254740993L;
	unsigned_wide = 18446744073709551615UL;
#else
	large = 16777217L;
	unsigned_wide = 4294967295UL;
#endif
	unsigned_large = 4000000000U;

	/* 6.2.1.3: an integer that the floating type can hold is converted exactly. */
	C90_CHECK((double)small == -12.0);
	C90_CHECK((float)small == -12.0F);
	C90_CHECK((double)unsigned_large == 4000000000.0);
	C90_CHECK((long double)unsigned_large == 4000000000.0L);
	C90_CHECK((double)2147483647 == 2147483647.0);
	C90_CHECK((double)-2147483647 == -2147483647.0);

	/* 6.2.1.3: an integer that does not fit exactly is rounded to a neighbor, the nearest one in this implementation. */
	C90_CHECK((float)16777217 == 16777216.0F);
	C90_CHECK((float)16777219 == 16777220.0F);
	C90_CHECK((float)16777218 == 16777218.0F);
	C90_CHECK((float)-16777217 == -16777216.0F);
#if ULONG_MAX > 0xffffffffUL
	C90_CHECK((double)large == 9007199254740992.0);
	C90_CHECK((double)9007199254740995L == 9007199254740996.0);
#else
	C90_CHECK((float)large == 16777216.0F);
	C90_CHECK((float)16777219L == 16777220.0F);
#endif

	/* 6.2.1.3: an unsigned value of the full width is converted by its unsigned value, not as a negative number. */
	C90_CHECK((double)unsigned_wide > 0.0);
	C90_CHECK((float)unsigned_large > 0.0F);
#if ULONG_MAX > 0xffffffffUL
	C90_CHECK((double)unsigned_wide == 18446744073709551616.0);
	C90_CHECK((long double)unsigned_wide == 18446744073709551615.0L);
#else
	C90_CHECK((double)unsigned_wide == 4294967295.0);
	C90_CHECK((float)unsigned_wide == 4294967296.0F);
	C90_CHECK((long double)unsigned_wide == 4294967295.0L);
#endif

	/* 6.2.1.3: a small integer converts to every floating type and compares equal to it. */
	C90_CHECK((float)1 == 1.0F);
	C90_CHECK((double)0 == 0.0);
	C90_CHECK((long double)100 == 100.0L);
}

/* Checks the conversions between the floating types. */
static void
check_float_to_float(void)
{
	float single;
	double narrow_from_double;
	double wide_from_float;
	long double extended;

	/* Gives the variables values that are exact in float and values that are not. */
	single = 1.5F;
	narrow_from_double = 0.1;
	wide_from_float = 0.1F;
	extended = 2.25L;

	/* 6.2.1.4: promoting a float to double or long double leaves its value unchanged. */
	C90_CHECK((double)single == 1.5);
	C90_CHECK((long double)single == 1.5L);
	C90_CHECK((long double)(double)0.375 == 0.375L);
	C90_CHECK(wide_from_float == (double)0.1F);

	/* 6.2.1.4: the float approximation of a tenth, widened, is not the double approximation of it. */
	C90_CHECK(wide_from_float != narrow_from_double);
	C90_CHECK(wide_from_float > 0.0999999);
	C90_CHECK(wide_from_float < 0.1000001);

	/* 6.2.1.4: demoting a value the narrower type holds exactly leaves it unchanged. */
	C90_CHECK((float)extended == 2.25F);
	C90_CHECK((double)extended == 2.25);
	C90_CHECK((float)1024.0 == 1024.0F);
	C90_CHECK((float)0.5 == 0.5F);

	/* 6.2.1.4: demoting a value the narrower type cannot hold gives the nearest representable value. */
	C90_CHECK((float)narrow_from_double == 0.1F);
	C90_CHECK((float)16777217.0 == 16777216.0F);
	C90_CHECK((float)16777219.0 == 16777220.0F);
	C90_CHECK((float)1e10 == 1e10F);
	C90_CHECK((double)0.1L == 0.1);
	C90_CHECK((double)125.0L == 125.0);

	/* 6.2.1.4: a demotion keeps the sign and the order of the values. */
	C90_CHECK((float)-narrow_from_double == -0.1F);
	C90_CHECK((float)0.3 > (float)0.1);
}
