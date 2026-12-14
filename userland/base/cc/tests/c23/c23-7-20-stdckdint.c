/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: the checked integer operations of <stdckdint.h>.
 *
 * Clauses: 7.20, 7.20.1, 6.2.5.
 *
 * Every expected result is worked out by hand from the rule of 7.20.1: the
 * operation is done on the mathematical values, the result is converted to
 * the type of the result, and the macro gives true when the mathematical
 * value is not the converted value.  The program assumes the widths int 32,
 * long 64 and long long 64.
 */

#include <limits.h>
#include <stdckdint.h>
#include "c23check.h"

/* How many groups of checks ran, so that a group left out of main shows. */
static int groups_run;

/* Counts the evaluations of an operand, to show that a macro argument is evaluated once. */
static int operand_evaluations;

/* Returns its argument and counts the call. */
static int counted_operand(int value);

/* Checks the addition. */
static void check_add(void);

/* Checks the subtraction. */
static void check_subtract(void);

/* Checks the multiplication. */
static void check_multiply(void);

/* Checks the operands and the results of different types. */
static void check_mixed_types(void);

/* Checks the type of the macros and the evaluation of their arguments. */
static void check_macro_properties(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_add();
	check_subtract();
	check_multiply();
	check_mixed_types();
	check_macro_properties();

	/* Confirms that every group of checks ran. */
	C23_CHECK(groups_run == 5);

	/* Reports the checks of this program. */
	status = c23_finish("c23-7-20-stdckdint");

	/* Ends with the status of the checks. */
	return status;
}

/* Returns its argument and counts the call. */
static int
counted_operand(int value)
{
	/* Counts this evaluation. */
	operand_evaluations++;
	return value;
}

/* Checks the addition. */
static void
check_add(void)
{
	int result;
	unsigned int unsigned_result;
	long long wide_result;

	/* 7.20.1p5: an addition that fits is not an overflow, and the result is the sum. */
	C23_CHECK(ckd_add(&result, 2, 3) == false);
	C23_CHECK(result == 5);
	C23_CHECK(ckd_add(&result, INT_MAX - 1, 1) == false);
	C23_CHECK(result == INT_MAX);
	C23_CHECK(ckd_add(&result, INT_MIN + 1, -1) == false);
	C23_CHECK(result == INT_MIN);

	/* 7.20.1p5: INT_MAX + 1 is 2147483648, which wraps around to INT_MIN in 32 bits. */
	C23_CHECK(ckd_add(&result, INT_MAX, 1) == true);
	C23_CHECK(result == INT_MIN);

	/* 7.20.1p5: INT_MIN + -1 is -2147483649, which wraps around to INT_MAX. */
	C23_CHECK(ckd_add(&result, INT_MIN, -1) == true);
	C23_CHECK(result == INT_MAX);

	/* 7.20.1p5: INT_MAX + INT_MAX is 4294967294, which wraps around to -2. */
	C23_CHECK(ckd_add(&result, INT_MAX, INT_MAX) == true);
	C23_CHECK(result == -2);

	/* 7.20.1p5: the unsigned sum UINT_MAX + 1 is 4294967296, which wraps around to 0. */
	C23_CHECK(ckd_add(&unsigned_result, UINT_MAX, 1u) == true);
	C23_CHECK(unsigned_result == 0);
	C23_CHECK(ckd_add(&unsigned_result, UINT_MAX - 1u, 1u) == false);
	C23_CHECK(unsigned_result == UINT_MAX);

	/* 7.20.1p5: a negative sum stored in an unsigned result is wrapped around: 1 + -2 is -1, which is UINT_MAX. */
	C23_CHECK(ckd_add(&unsigned_result, 1, -2) == true);
	C23_CHECK(unsigned_result == UINT_MAX);

	/* 7.20.1p5: a sum that does not fit 32 bits but fits 64 bits is not an overflow of the wider result. */
	C23_CHECK(ckd_add(&wide_result, INT_MAX, 1) == false);
	C23_CHECK(wide_result == 2147483648LL);
	C23_CHECK(ckd_add(&wide_result, LLONG_MAX, 1) == true);
	C23_CHECK(wide_result == LLONG_MIN);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the subtraction. */
static void
check_subtract(void)
{
	int result;
	long long_result;
	unsigned int unsigned_result;
	long long wide_result;

	/* 7.20.1p5: a subtraction that fits is not an overflow. */
	C23_CHECK(ckd_sub(&result, 10, 3) == false);
	C23_CHECK(result == 7);
	C23_CHECK(ckd_sub(&result, INT_MIN + 1, 1) == false);
	C23_CHECK(result == INT_MIN);

	/* 7.20.1p5: INT_MIN - 1 is -2147483649, which wraps around to INT_MAX in 32 bits. */
	C23_CHECK(ckd_sub(&result, INT_MIN, 1) == true);
	C23_CHECK(result == INT_MAX);

	/* 7.20.1p5: INT_MAX - -1 is 2147483648, which wraps around to INT_MIN. */
	C23_CHECK(ckd_sub(&result, INT_MAX, -1) == true);
	C23_CHECK(result == INT_MIN);

	/* 7.20.1p6 EXAMPLE: the difference of two int values stored in a long is not an overflow, since long is wider. */
	C23_CHECK(ckd_sub(&long_result, INT_MIN, 1) == false);
	C23_CHECK(long_result == -2147483649L);
	C23_CHECK(ckd_sub(&long_result, INT_MAX, INT_MIN) == false);
	C23_CHECK(long_result == 4294967295L);

	/* 7.20.1p5: the unsigned difference 0 - 1 is -1, which wraps around to UINT_MAX. */
	C23_CHECK(ckd_sub(&unsigned_result, 0u, 1u) == true);
	C23_CHECK(unsigned_result == UINT_MAX);

	/* 7.20.1p5: the unsigned difference 5 - 7 is -2, which wraps around to UINT_MAX - 1. */
	C23_CHECK(ckd_sub(&unsigned_result, 5u, 7u) == true);
	C23_CHECK(unsigned_result == 4294967294u);

	/* 7.20.1p5: an unsigned difference that is not negative is not an overflow. */
	C23_CHECK(ckd_sub(&unsigned_result, 7u, 5u) == false);
	C23_CHECK(unsigned_result == 2u);

	/* 7.20.1p5: LLONG_MIN - 1 is not representable and wraps around to LLONG_MAX. */
	C23_CHECK(ckd_sub(&wide_result, LLONG_MIN, 1LL) == true);
	C23_CHECK(wide_result == LLONG_MAX);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the multiplication. */
static void
check_multiply(void)
{
	int result;
	unsigned int unsigned_result;
	long long wide_result;
	long long_result;

	/* 7.20.1p5: a product that fits is not an overflow. */
	C23_CHECK(ckd_mul(&result, 6, 7) == false);
	C23_CHECK(result == 42);
	C23_CHECK(ckd_mul(&result, -46341, 46340) == false);
	C23_CHECK(result == -2147441940);

	/* 7.20.1p5: INT_MAX * 2 is 4294967294, which wraps around to -2. */
	C23_CHECK(ckd_mul(&result, INT_MAX, 2) == true);
	C23_CHECK(result == -2);

	/* 7.20.1p5: INT_MIN * -1 is 2147483648, which wraps around to INT_MIN. */
	C23_CHECK(ckd_mul(&result, INT_MIN, -1) == true);
	C23_CHECK(result == INT_MIN);

	/* 7.20.1p5: UINT_MAX * 2 is 8589934590, which wraps around to 4294967294. */
	C23_CHECK(ckd_mul(&unsigned_result, UINT_MAX, 2u) == true);
	C23_CHECK(unsigned_result == 4294967294u);

	/* 7.20.1p5: 65536 * 65536 is 4294967296, which wraps around to 0 in 32 bits. */
	C23_CHECK(ckd_mul(&unsigned_result, 65536u, 65536u) == true);
	C23_CHECK(unsigned_result == 0u);

	/* 7.20.1p5: a product of two int values stored in a long long does not overflow. */
	C23_CHECK(ckd_mul(&wide_result, INT_MAX, INT_MAX) == false);
	C23_CHECK(wide_result == 4611686014132420609LL);

	/* 7.20.1p5: 3037000500 * 3037000500 is 9223372037000250000, above LLONG_MAX, and wraps around to -9223372036709301616. */
	C23_CHECK(ckd_mul(&wide_result, 3037000500LL, 3037000500LL) == true);
	C23_CHECK(wide_result == -9223372036709301616LL);

	/* 7.20.1p5: LLONG_MAX * 2 wraps around to -2, and LLONG_MIN * -1 wraps around to LLONG_MIN. */
	C23_CHECK(ckd_mul(&wide_result, LLONG_MAX, 2LL) == true);
	C23_CHECK(wide_result == -2LL);
	C23_CHECK(ckd_mul(&wide_result, LLONG_MIN, -1LL) == true);
	C23_CHECK(wide_result == LLONG_MIN);

	/* 7.20.1p5: a product that is zero is not an overflow, whatever the other operand. */
	C23_CHECK(ckd_mul(&long_result, LONG_MAX, 0L) == false);
	C23_CHECK(long_result == 0);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the operands and the results of different types. */
static void
check_mixed_types(void)
{
	unsigned char byte_result;
	signed char signed_result;
	short short_result;
	unsigned short unsigned_short_result;
	int int_result;
	unsigned long long wide_unsigned_result;
	long long signed_wide;

	/* 7.20.1p3: the result may be of a type narrower than the operands: 200 + 100 is 300, which wraps around to 44 in 8 bits. */
	C23_CHECK(ckd_add(&byte_result, 200, 100) == true);
	C23_CHECK(byte_result == 44);
	C23_CHECK(ckd_add(&byte_result, 100, 100) == false);
	C23_CHECK(byte_result == 200);

	/* 7.20.1p5: 16 * 8 is 128, which wraps around to -128 in a signed char. */
	C23_CHECK(ckd_mul(&signed_result, 16, 8) == true);
	C23_CHECK(signed_result == -128);
	C23_CHECK(ckd_mul(&signed_result, 16, 7) == false);
	C23_CHECK(signed_result == 112);

	/* 7.20.1p5: -1 - 32768 is -32769, which wraps around to 32767 in a short. */
	C23_CHECK(ckd_sub(&short_result, -1, 32768) == true);
	C23_CHECK(short_result == 32767);

	/* 7.20.1p5: 65535 + 1 is 65536, which wraps around to 0 in an unsigned short. */
	C23_CHECK(ckd_add(&unsigned_short_result, 65535, 1) == true);
	C23_CHECK(unsigned_short_result == 0);

	/* 7.20.1p5: the operands of mixed signedness are taken as the mathematical values: UINT_MAX + 0 does not fit an int. */
	C23_CHECK(ckd_add(&int_result, UINT_MAX, 0) == true);
	C23_CHECK(int_result == -1);

	/* 7.20.1p5: an unsigned operand and a negative signed operand: 3u + -5 is -2, which does not fit an unsigned type. */
	C23_CHECK(ckd_add(&wide_unsigned_result, 3u, -5) == true);
	C23_CHECK(wide_unsigned_result == 18446744073709551614ull);

	/* 7.20.1p5: the unsigned long long operand that is larger than LLONG_MAX added to a negative value fits when the sum does. */
	C23_CHECK(ckd_add(&wide_unsigned_result, 18446744073709551615ull, -1) == false);
	C23_CHECK(wide_unsigned_result == 18446744073709551614ull);

	/* 7.20.1p5: the mathematical value of the unsigned operand is not changed by the signed one, so 0 - ULLONG_MAX does not fit a long long. */
	signed_wide = 0;
	C23_CHECK(ckd_sub(&signed_wide, 0, 18446744073709551615ull) == true);
	C23_CHECK(signed_wide == 1);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the type of the macros and the evaluation of their arguments. */
static void
check_macro_properties(void)
{
	int result;
	int index;
	int counter_before;

	/* 7.20.1p1: each macro has the type bool. */
	C23_CHECK(_Generic(ckd_add(&result, 1, 1), bool: 1, default: 0) == 1);
	C23_CHECK(_Generic(ckd_sub(&result, 1, 1), bool: 1, default: 0) == 1);
	C23_CHECK(_Generic(ckd_mul(&result, 1, 1), bool: 1, default: 0) == 1);

	/* 7.20.1p5: the macros store the result also when they return false, and set it to the wrapped value otherwise. */
	result = 99;
	C23_CHECK(ckd_add(&result, 20, 22) == false);
	C23_CHECK(result == 42);

	/* 7.20.1p2: the result is the value of the operation, so the old value of the result is not used. */
	result = INT_MAX;
	C23_CHECK(ckd_sub(&result, 1, 1) == false);
	C23_CHECK(result == 0);

	/* 7.20.1p1: the macro is usable as a condition. */
	if (ckd_add(&result, INT_MAX, 1)) {
		index = 1;
	} else {
		index = 0;
	}
	C23_CHECK(index == 1);

	/* 7.20.1p1: an operand with a side effect is evaluated once. */
	operand_evaluations = 0;
	counter_before = operand_evaluations;
	(void)ckd_add(&result, counted_operand(4), counted_operand(5));
	C23_CHECK(operand_evaluations == counter_before + 2);
	C23_CHECK(result == 9);

	/* 7.20: the macro of the feature test is the value 202311L. */
	C23_CHECK(__STDC_VERSION_STDCKDINT_H__ == 202311L);

	/* Records that this group of checks ran. */
	groups_run++;
}
