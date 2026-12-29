/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: the numerical limits of the headers limits.h and float.h.
 *
 * Clauses: 5.2.4.2.1, 5.2.4.2.2.
 */

#include <limits.h>
#include <float.h>

#include "c90check.h"

/*
 * Whether the limits macros work in a conditional directive and meet the
 * minimum values the standard demands.
 */
#if CHAR_BIT >= 8 && SCHAR_MIN <= -127 && SCHAR_MAX >= 127 && UCHAR_MAX >= 255 && \
    SHRT_MIN <= -32767 && SHRT_MAX >= 32767 && USHRT_MAX >= 65535 && \
    INT_MIN <= -32767 && INT_MAX >= 32767 && UINT_MAX >= 65535 && \
    LONG_MIN <= -2147483647L && LONG_MAX >= 2147483647L && ULONG_MAX >= 4294967295UL && \
    MB_LEN_MAX >= 1 && FLT_RADIX >= 2
#define LIMITS_USABLE_IN_IF 1
#else
#define LIMITS_USABLE_IN_IF 0
#endif

/*
 * The width of long in bits as the preprocessor sees the limits: 64 on the
 * LP64 targets, 32 on the ILP32 targets (i386, ppc32, m68k), 0 for neither.
 */
#if INT_MAX == 2147483647 && LONG_MAX == 9223372036854775807L
#define LIMITS_LONG_BITS 64
#elif INT_MAX == 2147483647 && LONG_MAX == 2147483647L
#define LIMITS_LONG_BITS 32
#else
#define LIMITS_LONG_BITS 0
#endif

/* Checks the integer limits against the minimum magnitudes the standard requires. */
static void check_integer_minimums(void);

/* Checks the integer limits against the values of this implementation. */
static void check_integer_values(void);

/* Checks that the integer limits have the types the standard gives them. */
static void check_integer_types(void);

/* Checks the floating-point limits against the minimum magnitudes the standard requires. */
static void check_float_minimums(void);

/* Checks the floating-point limits against each other and the radix and digits they derive from. */
static void check_float_values(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_integer_minimums();
	check_integer_values();
	check_integer_types();
	check_float_minimums();
	check_float_values();

	/* Reports the checks of this program. */
	status = c90_finish("c90-5-2-4-limits");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the integer limits against the minimum magnitudes the standard requires. */
static void
check_integer_minimums(void)
{
	/* 5.2.4.2.1: the macros are usable in a conditional directive and meet the minimums. */
	C90_CHECK(LIMITS_USABLE_IN_IF == 1);

	/* 5.2.4.2.1: the number of bits of a char is at least 8. */
	C90_CHECK(CHAR_BIT >= 8);

	/* 5.2.4.2.1: signed char covers at least -127 to 127, unsigned char at least 0 to 255. */
	C90_CHECK(SCHAR_MIN <= -127);
	C90_CHECK(SCHAR_MAX >= 127);
	C90_CHECK(UCHAR_MAX >= 255);

	/* 5.2.4.2.1: plain char has the range of signed char or of unsigned char. */
	C90_CHECK(CHAR_MIN == SCHAR_MIN || CHAR_MIN == 0);
	C90_CHECK(CHAR_MAX == SCHAR_MAX || CHAR_MAX == UCHAR_MAX);

	/* 5.2.4.2.1: short covers at least -32767 to 32767, unsigned short at least 0 to 65535. */
	C90_CHECK(SHRT_MIN <= -32767);
	C90_CHECK(SHRT_MAX >= 32767);
	C90_CHECK(USHRT_MAX >= 65535);

	/* 5.2.4.2.1: int covers at least -32767 to 32767, unsigned int at least 0 to 65535. */
	C90_CHECK(INT_MIN <= -32767);
	C90_CHECK(INT_MAX >= 32767);
	C90_CHECK(UINT_MAX >= 65535U);

	/* 5.2.4.2.1: long covers at least -2147483647 to 2147483647, unsigned long at least 4294967295. */
	C90_CHECK(LONG_MIN <= -2147483647L);
	C90_CHECK(LONG_MAX >= 2147483647L);
	C90_CHECK(ULONG_MAX >= 4294967295UL);

	/* 5.2.4.2.1: a multibyte character takes at least one byte. */
	C90_CHECK(MB_LEN_MAX >= 1);

	/* 5.2.4.2.1: the types grow in rank, and the limits keep the order. */
	C90_CHECK(SCHAR_MAX <= SHRT_MAX);
	C90_CHECK(SHRT_MAX <= INT_MAX);
	C90_CHECK(INT_MAX <= LONG_MAX);
	C90_CHECK(USHRT_MAX <= UINT_MAX);
	C90_CHECK(UINT_MAX <= ULONG_MAX);
}

/* Checks the integer limits against the values of this implementation. */
static void
check_integer_values(void)
{
	char plain;
	int plain_is_signed;

	/* Finds out whether plain char is signed by storing minus one. */
	plain = -1;
	plain_is_signed = 0;
	if (plain < 0)
		plain_is_signed = 1;

	/* 5.2.4.2.1: the implementation has 8 bits in a char, as the target ABIs define. */
	C90_CHECK(CHAR_BIT == 8);
	C90_CHECK(SCHAR_MIN == -128);
	C90_CHECK(SCHAR_MAX == 127);
	C90_CHECK(UCHAR_MAX == 255);

	/* 5.2.4.2.1: plain char is signed on x86_64 and unsigned on arm64 and riscv64. */
	C90_CHECK(CHAR_MIN == -128 || CHAR_MIN == 0);
	C90_CHECK(CHAR_MAX == 127 || CHAR_MAX == 255);

	/* 5.2.4.2.1: the range of plain char agrees with how a stored minus one reads back. */
	C90_CHECK((CHAR_MIN < 0) == plain_is_signed);
	C90_CHECK((CHAR_MAX == 127) == plain_is_signed);

	/* 5.2.4.2.1: short is 16 bits, int is 32 bits, and long is 64 bits on the LP64 targets and 32 bits on the ILP32 targets. */
	C90_CHECK(SHRT_MIN == -32768);
	C90_CHECK(SHRT_MAX == 32767);
	C90_CHECK(USHRT_MAX == 65535);
	C90_CHECK(INT_MAX == 2147483647);
	C90_CHECK(INT_MIN == -2147483647 - 1);
	C90_CHECK(UINT_MAX == 4294967295U);
#if ULONG_MAX > 0xffffffffUL
	C90_CHECK(LONG_MAX == 9223372036854775807L);
	C90_CHECK(LONG_MIN == -9223372036854775807L - 1L);
	C90_CHECK(ULONG_MAX == 18446744073709551615UL);
#else
	C90_CHECK(LONG_MAX == 2147483647L);
	C90_CHECK(LONG_MIN == -2147483647L - 1L);
	C90_CHECK(ULONG_MAX == 4294967295UL);
#endif

	/* 5.2.4.2.1: the preprocessor sees the same width of long as the compiler. */
	C90_CHECK(LIMITS_LONG_BITS == (int)sizeof(long) * CHAR_BIT);
}

/* Checks that the integer limits have the types the standard gives them. */
static void
check_integer_types(void)
{
	/* 5.2.4.2.1: the limits of the narrow types have the promoted type, which is int. */
	C90_CHECK(sizeof SCHAR_MAX == sizeof(int));
	C90_CHECK(sizeof UCHAR_MAX == sizeof(int));
	C90_CHECK(sizeof CHAR_MAX == sizeof(int));
	C90_CHECK(sizeof SHRT_MIN == sizeof(int));
	C90_CHECK(sizeof USHRT_MAX == sizeof(int));

	/* 5.2.4.2.1: the limits of int, unsigned int, long and unsigned long have their own types. */
	C90_CHECK(sizeof INT_MAX == sizeof(int));
	C90_CHECK(sizeof INT_MIN == sizeof(int));
	C90_CHECK(sizeof UINT_MAX == sizeof(unsigned int));
	C90_CHECK(sizeof LONG_MAX == sizeof(long));
	C90_CHECK(sizeof LONG_MIN == sizeof(long));
	C90_CHECK(sizeof ULONG_MAX == sizeof(unsigned long));

	/* 5.2.4.2.1: the unsigned limits wrap to zero when one is added, which only unsigned types do. */
	C90_CHECK(UINT_MAX + 1 == 0);
	C90_CHECK(ULONG_MAX + 1 == 0);
	C90_CHECK(UINT_MAX > 0);
	C90_CHECK(ULONG_MAX > 0);
}

/* Checks the floating-point limits against the minimum magnitudes the standard requires. */
static void
check_float_minimums(void)
{
	/* 5.2.4.2.2: the radix is a constant that is at least 2. */
	C90_CHECK(FLT_RADIX >= 2);

	/* 5.2.4.2.2: the rounding mode value is one of the five values the standard lists. */
	C90_CHECK(FLT_ROUNDS >= -1);
	C90_CHECK(FLT_ROUNDS <= 3);

	/* 5.2.4.2.2: the decimal digits that survive a round trip meet the minimums. */
	C90_CHECK(FLT_DIG >= 6);
	C90_CHECK(DBL_DIG >= 10);
	C90_CHECK(LDBL_DIG >= 10);

	/* 5.2.4.2.2: the exponent ranges in the decimal base meet the minimums. */
	C90_CHECK(FLT_MIN_10_EXP <= -37);
	C90_CHECK(DBL_MIN_10_EXP <= -37);
	C90_CHECK(LDBL_MIN_10_EXP <= -37);
	C90_CHECK(FLT_MAX_10_EXP >= 37);
	C90_CHECK(DBL_MAX_10_EXP >= 37);
	C90_CHECK(LDBL_MAX_10_EXP >= 37);

	/* 5.2.4.2.2: the largest finite values are at least 1E+37. */
	C90_CHECK(FLT_MAX >= 1E+37F);
	C90_CHECK(DBL_MAX >= 1E+37);
	C90_CHECK(LDBL_MAX >= 1E+37L);

	/* 5.2.4.2.2: the smallest normalized values are at most 1E-37. */
	C90_CHECK(FLT_MIN <= 1E-37F);
	C90_CHECK(DBL_MIN <= 1E-37);
	C90_CHECK(LDBL_MIN <= 1E-37L);

	/* 5.2.4.2.2: the differences between one and the next value are at most 1E-5 and 1E-9. */
	C90_CHECK(FLT_EPSILON <= 1E-5F);
	C90_CHECK(DBL_EPSILON <= 1E-9);
	C90_CHECK(LDBL_EPSILON <= 1E-9L);
}

/* Checks the floating-point limits against each other and the radix and digits they derive from. */
static void
check_float_values(void)
{
	float float_epsilon;
	float float_min;
	float float_max;
	float float_term;
	double double_epsilon;
	double double_min;
	double double_max;
	double double_term;
	long double long_epsilon;
	long double long_min;
	long double long_max;
	long double long_term;
	volatile float float_sum;
	volatile double double_sum;
	volatile long double long_sum;
	int index;

	/* 5.2.4.2.2: the radix of all the formats is two, as binary floating point has. */
	C90_CHECK(FLT_RADIX == 2);

	/* 5.2.4.2.2: the mantissa digits are those of the IEEE 754 binary32 and binary64 formats. */
	C90_CHECK(FLT_MANT_DIG == 24);
	C90_CHECK(DBL_MANT_DIG == 53);

	/* 5.2.4.2.2: long double is the binary64, the x87 extended or the binary128 format, by target. */
	C90_CHECK(LDBL_MANT_DIG == 53 || LDBL_MANT_DIG == 64 || LDBL_MANT_DIG == 113);
	C90_CHECK(LDBL_MANT_DIG != 53 || LDBL_DIG == 15);
	C90_CHECK(LDBL_MANT_DIG != 64 || LDBL_DIG == 18);
	C90_CHECK(LDBL_MANT_DIG != 113 || LDBL_DIG == 33);

	/* 5.2.4.2.2: the decimal digits of the standard formats. */
	C90_CHECK(FLT_DIG == 6);
	C90_CHECK(DBL_DIG == 15);

	/* 5.2.4.2.2: the binary exponent ranges of the formats. */
	C90_CHECK(FLT_MIN_EXP == -125);
	C90_CHECK(FLT_MAX_EXP == 128);
	C90_CHECK(DBL_MIN_EXP == -1021);
	C90_CHECK(DBL_MAX_EXP == 1024);
	C90_CHECK(LDBL_MANT_DIG != 53 || LDBL_MIN_EXP == -1021);
	C90_CHECK(LDBL_MANT_DIG != 53 || LDBL_MAX_EXP == 1024);
	C90_CHECK(LDBL_MANT_DIG == 53 || LDBL_MIN_EXP == -16381);
	C90_CHECK(LDBL_MANT_DIG == 53 || LDBL_MAX_EXP == 16384);

	/* 5.2.4.2.2: the decimal exponent ranges of the formats. */
	C90_CHECK(FLT_MIN_10_EXP == -37);
	C90_CHECK(FLT_MAX_10_EXP == 38);
	C90_CHECK(DBL_MIN_10_EXP == -307);
	C90_CHECK(DBL_MAX_10_EXP == 308);
	C90_CHECK(LDBL_MANT_DIG != 53 || LDBL_MIN_10_EXP == -307);
	C90_CHECK(LDBL_MANT_DIG != 53 || LDBL_MAX_10_EXP == 308);
	C90_CHECK(LDBL_MANT_DIG == 53 || LDBL_MIN_10_EXP == -4931);
	C90_CHECK(LDBL_MANT_DIG == 53 || LDBL_MAX_10_EXP == 4932);

	/* 5.2.4.2.2: in the default round-to-nearest direction, FLT_ROUNDS is 1. */
	C90_CHECK(FLT_ROUNDS == 1);

	/* Derives the epsilon of each format: radix to the power of one minus the mantissa digits. */
	float_epsilon = 1.0F;
	for (index = 1; index < FLT_MANT_DIG; index++)
		float_epsilon = float_epsilon / 2.0F;
	double_epsilon = 1.0;
	for (index = 1; index < DBL_MANT_DIG; index++)
		double_epsilon = double_epsilon / 2.0;
	long_epsilon = 1.0L;
	for (index = 1; index < LDBL_MANT_DIG; index++)
		long_epsilon = long_epsilon / 2.0L;

	/* 5.2.4.2.2: the epsilon macros equal the powers of two the formulas give. */
	C90_CHECK(FLT_EPSILON == float_epsilon);
	C90_CHECK(DBL_EPSILON == double_epsilon);
	C90_CHECK(LDBL_EPSILON == long_epsilon);

	/* 5.2.4.2.2: one plus the epsilon is the next value after one, and half of it is lost. */
	float_sum = 1.0F + FLT_EPSILON;
	C90_CHECK(float_sum != 1.0F);
	float_sum = 1.0F + FLT_EPSILON / 2.0F;
	C90_CHECK(float_sum == 1.0F);
	double_sum = 1.0 + DBL_EPSILON;
	C90_CHECK(double_sum != 1.0);
	double_sum = 1.0 + DBL_EPSILON / 2.0;
	C90_CHECK(double_sum == 1.0);
	long_sum = 1.0L + LDBL_EPSILON;
	C90_CHECK(long_sum != 1.0L);
	long_sum = 1.0L + LDBL_EPSILON / 2.0L;
	C90_CHECK(long_sum == 1.0L);

	/* Derives the smallest normalized value: radix to the power of the minimum exponent minus one. */
	float_min = 1.0F;
	for (index = 1; index < 1 - (FLT_MIN_EXP - 1); index++)
		float_min = float_min / 2.0F;
	double_min = 1.0;
	for (index = 1; index < 1 - (DBL_MIN_EXP - 1); index++)
		double_min = double_min / 2.0;
	long_min = 1.0L;
	for (index = 1; index < 1 - (LDBL_MIN_EXP - 1); index++)
		long_min = long_min / 2.0L;

	/* 5.2.4.2.2: the minimum macros equal the powers of two the formulas give. */
	C90_CHECK(FLT_MIN == float_min);
	C90_CHECK(DBL_MIN == double_min);
	C90_CHECK(LDBL_MIN == long_min);

	/* Derives the largest finite value: the mantissa of all ones times two to the maximum exponent minus one. */
	float_max = 1.0F;
	float_term = 1.0F;
	for (index = 1; index < FLT_MANT_DIG; index++) {
		float_term = float_term / 2.0F;
		float_max = float_max + float_term;
	}
	for (index = 1; index < FLT_MAX_EXP; index++)
		float_max = float_max * 2.0F;
	double_max = 1.0;
	double_term = 1.0;
	for (index = 1; index < DBL_MANT_DIG; index++) {
		double_term = double_term / 2.0;
		double_max = double_max + double_term;
	}
	for (index = 1; index < DBL_MAX_EXP; index++)
		double_max = double_max * 2.0;
	long_max = 1.0L;
	long_term = 1.0L;
	for (index = 1; index < LDBL_MANT_DIG; index++) {
		long_term = long_term / 2.0L;
		long_max = long_max + long_term;
	}
	for (index = 1; index < LDBL_MAX_EXP; index++)
		long_max = long_max * 2.0L;

	/* 5.2.4.2.2: the maximum macros equal the formulas, and exceed the minimum. */
	C90_CHECK(FLT_MAX == float_max);
	C90_CHECK(DBL_MAX == double_max);
	C90_CHECK(LDBL_MAX == long_max);
	C90_CHECK(FLT_MAX > FLT_MIN);
	C90_CHECK(DBL_MAX > DBL_MIN);
	C90_CHECK(LDBL_MAX > LDBL_MIN);

	/* 5.2.4.2.2: each macro has the type of its format. */
	C90_CHECK(sizeof FLT_MAX == sizeof(float));
	C90_CHECK(sizeof FLT_MIN == sizeof(float));
	C90_CHECK(sizeof FLT_EPSILON == sizeof(float));
	C90_CHECK(sizeof DBL_MAX == sizeof(double));
	C90_CHECK(sizeof DBL_MIN == sizeof(double));
	C90_CHECK(sizeof DBL_EPSILON == sizeof(double));
	C90_CHECK(sizeof LDBL_MAX == sizeof(long double));
	C90_CHECK(sizeof LDBL_MIN == sizeof(long double));
	C90_CHECK(sizeof LDBL_EPSILON == sizeof(long double));
}
