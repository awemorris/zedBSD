/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks vm/raw-float.h's operations on the bits.  The expected values come
 * from other ways of computing them: the C library's rounding, sums and
 * products in a wider format, square roots checked by their squares, the
 * order of the numbers taken from their bits, and conversions worked out in
 * 128-bit integers.
 */

#include "vm/raw-float.h"

#include <float.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* How many random inputs each operation gets. */
#define TEST_RANDOM		1000000U

/* The formats: the bits of the fraction and of the exponent. */
#define TEST_F32_FRACTION	23
#define TEST_F32_EXPONENT	8
#define TEST_F64_FRACTION	52
#define TEST_F64_EXPONENT	11

/* The canonical NaNs without their sign. */
#define TEST_F32_CANONICAL	0x7FC00000U
#define TEST_F64_CANONICAL	0x7FF8000000000000ULL

/* The kinds of the unary and binary operations. */
enum test_unary {
	TEST_ABS,
	TEST_NEG,
	TEST_CEIL,
	TEST_FLOOR,
	TEST_TRUNC,
	TEST_NEAREST,
	TEST_SQRT
};

enum test_binary {
	TEST_ADD,
	TEST_SUB,
	TEST_MUL,
	TEST_DIV,
	TEST_MIN,
	TEST_MAX,
	TEST_COPYSIGN
};

enum test_compare {
	TEST_EQ,
	TEST_NE,
	TEST_LT,
	TEST_GT,
	TEST_LE,
	TEST_GE
};

static unsigned long test_checks;
static unsigned long test_failures;
static uint64_t test_state = 0x9E3779B97F4A7C15ULL;

/* The chosen values: zeros, halves, the ends of the formats and of the integers, NaNs. */
static uint32_t test_f32_values[128];
static unsigned test_f32_count;
static uint64_t test_f64_values[128];
static unsigned test_f64_count;
static uint64_t test_integers[64];
static unsigned test_integer_count;

static void test_check(int condition, const char *name, uint64_t first, uint64_t second, uint64_t result);
static uint64_t test_random(void);
static void test_f32_add(uint32_t bits);
static void test_f64_add(uint64_t bits);
static void test_fill_values(void);
static uint32_t test_random_f32(void);
static uint64_t test_random_f64(void);
static uint64_t test_random_integer(void);
static int test_f32_nan_of(uint32_t result, const uint32_t *inputs, unsigned count);
static int test_f64_nan_of(uint64_t result, const uint64_t *inputs, unsigned count);
static void test_unary32(enum test_unary operation, uint32_t a);
static void test_unary64(enum test_unary operation, uint64_t a);
static void test_binary32(enum test_binary operation, uint32_t a, uint32_t b);
static void test_binary64(enum test_binary operation, uint64_t a, uint64_t b);
static void test_compare32(uint32_t a, uint32_t b);
static void test_compare64(uint64_t a, uint64_t b);
static __int128 test_truncated(uint64_t bits, int fraction, int exponent, int *is_nan);
static uint64_t test_encode(int negative, unsigned __int128 magnitude, int power, int fraction, int exponent);
static void test_to_integers(uint32_t narrow, uint64_t wide);
static void test_from_integers(uint64_t value);
static void test_between(uint32_t narrow, uint64_t wide);
static void test_named(void);
static void test_group(const char *name);

/* Runs every group. */
int
main(
	void)
{
	unsigned first;
	unsigned second;
	unsigned index;
	unsigned operation;
	uint32_t a32;
	uint32_t b32;
	uint64_t a64;
	uint64_t b64;

	/* The chosen values, alone and in pairs. */
	setvbuf(stdout, NULL, _IOLBF, 0);
	test_fill_values();
	test_named();
	test_group("named examples");
	for (operation = TEST_ABS; operation <= TEST_SQRT; operation++) {
		for (first = 0; first < test_f32_count; first++)
			test_unary32((enum test_unary)operation, test_f32_values[first]);
		for (first = 0; first < test_f64_count; first++)
			test_unary64((enum test_unary)operation, test_f64_values[first]);
	}
	for (operation = TEST_ADD; operation <= TEST_COPYSIGN; operation++) {
		for (first = 0; first < test_f32_count; first++) {
			for (second = 0; second < test_f32_count; second++)
				test_binary32((enum test_binary)operation, test_f32_values[first], test_f32_values[second]);
		}
		for (first = 0; first < test_f64_count; first++) {
			for (second = 0; second < test_f64_count; second++)
				test_binary64((enum test_binary)operation, test_f64_values[first], test_f64_values[second]);
		}
	}
	for (first = 0; first < test_f32_count; first++) {
		for (second = 0; second < test_f32_count; second++)
			test_compare32(test_f32_values[first], test_f32_values[second]);
	}
	for (first = 0; first < test_f64_count; first++) {
		for (second = 0; second < test_f64_count; second++)
			test_compare64(test_f64_values[first], test_f64_values[second]);
	}
	for (first = 0; first < test_f32_count; first++)
		test_to_integers(test_f32_values[first], raw_f64_bits((double)raw_f32_value(test_f32_values[first])));
	for (first = 0; first < test_f64_count; first++)
		test_to_integers((uint32_t)test_f64_values[first], test_f64_values[first]);
	for (first = 0; first < test_integer_count; first++)
		test_from_integers(test_integers[first]);
	for (first = 0; first < test_f32_count; first++)
		test_between(test_f32_values[first], raw_f64_bits(1.0));
	for (first = 0; first < test_f64_count; first++)
		test_between(0U, test_f64_values[first]);
	test_group("chosen values");

	/* A million random inputs for each operation. */
	for (operation = TEST_ABS; operation <= TEST_SQRT; operation++) {
		for (index = 0; index < TEST_RANDOM; index++) {
			a32 = test_random_f32();
			test_unary32((enum test_unary)operation, a32);
			a64 = test_random_f64();
			test_unary64((enum test_unary)operation, a64);
		}
	}
	test_group("random unary");
	for (operation = TEST_ADD; operation <= TEST_COPYSIGN; operation++) {
		for (index = 0; index < TEST_RANDOM; index++) {
			a32 = test_random_f32();
			b32 = test_random_f32();
			if ((index & 7U) == 0U)
				b32 = a32 ^ (uint32_t)(test_random() & 0x80000001U);
			test_binary32((enum test_binary)operation, a32, b32);
			a64 = test_random_f64();
			b64 = test_random_f64();
			if ((index & 7U) == 0U)
				b64 = a64 ^ (test_random() & 0x8000000000000001ULL);
			test_binary64((enum test_binary)operation, a64, b64);
		}
	}
	test_group("random binary");
	for (index = 0; index < TEST_RANDOM; index++) {
		a32 = test_random_f32();
		b32 = test_random_f32();
		if ((index & 7U) == 0U)
			b32 = a32;
		test_compare32(a32, b32);
		a64 = test_random_f64();
		b64 = test_random_f64();
		if ((index & 7U) == 0U)
			b64 = a64;
		test_compare64(a64, b64);
	}
	test_group("random comparisons");
	for (index = 0; index < TEST_RANDOM; index++) {
		a32 = test_random_f32();
		a64 = test_random_f64();
		test_to_integers(a32, a64);
		a64 = test_random_integer();
		test_from_integers(a64);
		a32 = test_random_f32();
		a64 = test_random_f64();
		test_between(a32, a64);
	}
	test_group("random conversions");

	/* The count and the result. */
	printf("%lu checks, %lu failures\n", test_checks, test_failures);
	if (test_failures != 0)
		return 1;
	return 0;
}

/* Counts a check, and tells of the first ones that fail. */
static void
test_check(
	int condition,
	const char *name,
	uint64_t first,
	uint64_t second,
	uint64_t result)
{
	test_checks++;
	if (condition)
		return;
	test_failures++;
	if (test_failures <= 20U)
		printf("FAIL %s: %#llx %#llx gave %#llx\n", name, (unsigned long long)first, (unsigned long long)second,
		    (unsigned long long)result);
}

/* Says whether the group's checks passed. */
static void
test_group(
	const char *name)
{
	static unsigned long before;

	if (test_failures == before)
		printf("%s: ok\n", name);
	else
		printf("%s: FAILED\n", name);
	before = test_failures;
}

/* A number of a fixed sequence (xorshift). */
static uint64_t
test_random(
	void)
{
	/* The same sequence every run. */
	test_state ^= test_state << 13;
	test_state ^= test_state >> 7;
	test_state ^= test_state << 17;
	return test_state;
}

/* Adds an f32 value with its two neighbours in the bits. */
static void
test_f32_add(
	uint32_t bits)
{
	test_f32_values[test_f32_count++] = bits - 1U;
	test_f32_values[test_f32_count++] = bits;
	test_f32_values[test_f32_count++] = bits + 1U;
}

/* Adds an f64 value with its two neighbours in the bits. */
static void
test_f64_add(
	uint64_t bits)
{
	test_f64_values[test_f64_count++] = bits - 1U;
	test_f64_values[test_f64_count++] = bits;
	test_f64_values[test_f64_count++] = bits + 1U;
}

/* The chosen values. */
static void
test_fill_values(
	void)
{
	static const float narrow[] = {
		0.0f, 0.5f, 1.0f, 1.5f, 2.5f, 8388607.5f, 8388608.0f, 2147483648.0f, 4294967296.0f,
		9223372036854775808.0f, 18446744073709551616.0f
	};
	static const double wide[] = {
		0.0, 0.5, 1.0, 1.5, 2.5, 4503599627370495.5, 4503599627370496.0, 2147483647.0, 2147483648.0,
		2147483649.0, 4294967295.0, 4294967296.0, 9223372036854775808.0, 18446744073709551616.0
	};
	static const uint64_t integers[] = {
		0ULL, 1ULL, 2ULL, 0x7FFFFFFFULL, 0x80000000ULL, 0xFFFFFFFFULL, 16777216ULL, 16777217ULL, 16777219ULL,
		9007199254740992ULL, 9007199254740993ULL, 9007199254740995ULL, 0x7FFFFFFFFFFFFFFFULL,
		0x8000000000000000ULL, 0x8000000000000001ULL, 0xFFFFFFFFFFFFFFFFULL, 0xFFFFFF7FFFFFFFFFULL,
		0xFFFFFF8000000000ULL, 0x20000020000001ULL
	};
	unsigned index;

	/* The numbers of each format, both signs. */
	for (index = 0; index < sizeof(narrow) / sizeof(narrow[0]); index++) {
		test_f32_add(raw_f32_bits(narrow[index]));
		test_f32_add(raw_f32_bits(-narrow[index]));
	}
	for (index = 0; index < sizeof(wide) / sizeof(wide[0]); index++) {
		test_f64_add(raw_f64_bits(wide[index]));
		test_f64_add(raw_f64_bits(-wide[index]));
	}

	/* The smallest subnormal, the largest finite, the infinities and the NaNs: canonical, quiet with a payload, signaling. */
	test_f32_values[test_f32_count++] = 0x00000001U;
	test_f32_values[test_f32_count++] = 0x80000001U;
	test_f32_values[test_f32_count++] = 0x7F7FFFFFU;
	test_f32_values[test_f32_count++] = 0xFF7FFFFFU;
	test_f32_values[test_f32_count++] = 0x7F800000U;
	test_f32_values[test_f32_count++] = 0xFF800000U;
	test_f32_values[test_f32_count++] = 0x7FC00000U;
	test_f32_values[test_f32_count++] = 0xFFC00000U;
	test_f32_values[test_f32_count++] = 0x7FC12345U;
	test_f32_values[test_f32_count++] = 0x7F812345U;
	test_f32_values[test_f32_count++] = 0xFF800001U;
	test_f64_values[test_f64_count++] = 0x0000000000000001ULL;
	test_f64_values[test_f64_count++] = 0x8000000000000001ULL;
	test_f64_values[test_f64_count++] = 0x7FEFFFFFFFFFFFFFULL;
	test_f64_values[test_f64_count++] = 0xFFEFFFFFFFFFFFFFULL;
	test_f64_values[test_f64_count++] = 0x7FF0000000000000ULL;
	test_f64_values[test_f64_count++] = 0xFFF0000000000000ULL;
	test_f64_values[test_f64_count++] = 0x7FF8000000000000ULL;
	test_f64_values[test_f64_count++] = 0xFFF8000000000000ULL;
	test_f64_values[test_f64_count++] = 0x7FF8000012345678ULL;
	test_f64_values[test_f64_count++] = 0x7FF0000012345678ULL;
	test_f64_values[test_f64_count++] = 0xFFF0000000000001ULL;

	/* The integers, both as they are and turned negative. */
	for (index = 0; index < sizeof(integers) / sizeof(integers[0]); index++) {
		test_integers[test_integer_count++] = integers[index];
		test_integers[test_integer_count++] = 0ULL - integers[index];
	}
}

/* A random f32: any bits, a moderate exponent, a number near a whole one, or a chosen one moved. */
static uint32_t
test_random_f32(
	void)
{
	uint64_t r;
	uint32_t bits;
	float value;

	r = test_random();
	switch (r & 3U) {
	case 0U:
		bits = (uint32_t)(r >> 8);
		break;
	case 1U:
		bits = (uint32_t)((r >> 8) & 0x807FFFFFU) | ((uint32_t)(122U + (r >> 40) % 75U) << 23);
		break;
	case 2U:
		value = (float)(int64_t)((int64_t)(r >> 2) >> ((r >> 56) + 8U)) * 0.25f;
		bits = raw_f32_bits(value);
		break;
	default:
		bits = test_f32_values[(r >> 8) % test_f32_count] + (uint32_t)((r >> 40) % 5U) - 2U;
		break;
	}
	return bits;
}

/* The same for f64. */
static uint64_t
test_random_f64(
	void)
{
	uint64_t r;
	uint64_t bits;
	double value;

	r = test_random();
	switch (r & 3U) {
	case 0U:
		bits = test_random();
		break;
	case 1U:
		bits = test_random() & 0x800FFFFFFFFFFFFFULL;
		bits |= (1018ULL + (r >> 40) % 75ULL) << 52;
		break;
	case 2U:
		value = (double)((int64_t)test_random() >> (r % 62U)) * 0.25;
		bits = raw_f64_bits(value);
		break;
	default:
		bits = test_f64_values[(r >> 8) % test_f64_count] + (r >> 40) % 5U - 2U;
		break;
	}
	return bits;
}

/* A random 64-bit integer of any width. */
static uint64_t
test_random_integer(
	void)
{
	uint64_t r;
	uint64_t value;

	r = test_random();
	value = test_random() >> (r & 63U);
	if ((r & 64U) != 0U)
		value = 0ULL - value;
	if ((r & 128U) != 0U)
		value += test_integers[(r >> 8) % test_integer_count];
	return value;
}

/* Whether result is the NaN the rule asks for: quiet, and canonical when every NaN input is. */
static int
test_f32_nan_of(
	uint32_t result,
	const uint32_t *inputs,
	unsigned count)
{
	unsigned index;
	int canonical;

	canonical = 1;
	for (index = 0; index < count; index++) {
		if ((inputs[index] & 0x7FFFFFFFU) > 0x7F800000U && (inputs[index] & 0x7FFFFFFFU) != TEST_F32_CANONICAL)
			canonical = 0;
	}
	if ((result & 0x7FFFFFFFU) <= 0x7F800000U || (result & 0x00400000U) == 0U)
		return 0;
	if (canonical && (result & 0x7FFFFFFFU) != TEST_F32_CANONICAL)
		return 0;
	return 1;
}

/* The same for f64. */
static int
test_f64_nan_of(
	uint64_t result,
	const uint64_t *inputs,
	unsigned count)
{
	unsigned index;
	int canonical;

	canonical = 1;
	for (index = 0; index < count; index++) {
		if ((inputs[index] & 0x7FFFFFFFFFFFFFFFULL) > 0x7FF0000000000000ULL &&
		    (inputs[index] & 0x7FFFFFFFFFFFFFFFULL) != TEST_F64_CANONICAL)
			canonical = 0;
	}
	if ((result & 0x7FFFFFFFFFFFFFFFULL) <= 0x7FF0000000000000ULL || (result & 0x0008000000000000ULL) == 0U)
		return 0;
	if (canonical && (result & 0x7FFFFFFFFFFFFFFFULL) != TEST_F64_CANONICAL)
		return 0;
	return 1;
}

/* One unary f32 operation against its expected value. */
static void
test_unary32(
	enum test_unary operation,
	uint32_t a)
{
	uint32_t result;
	uint32_t expected;
	float value;
	float root;
	double below;
	double above;
	int is_nan;

	is_nan = (a & 0x7FFFFFFFU) > 0x7F800000U;
	value = raw_f32_value(a);
	expected = 0;
	switch (operation) {
	case TEST_ABS:
		result = raw_f32_abs(a);
		if (a >= 0x80000000U)
			test_check(result == a - 0x80000000U, "f32.abs", a, 0, result);
		else
			test_check(result == a, "f32.abs", a, 0, result);
		return;
	case TEST_NEG:
		result = raw_f32_neg(a);
		if (a >= 0x80000000U)
			test_check(result == a - 0x80000000U, "f32.neg", a, 0, result);
		else
			test_check(result == a + 0x80000000U, "f32.neg", a, 0, result);
		return;
	case TEST_CEIL:
		result = raw_f32_ceil(a);
		if (!is_nan)
			expected = raw_f32_bits(ceilf(value));
		break;
	case TEST_FLOOR:
		result = raw_f32_floor(a);
		if (!is_nan)
			expected = raw_f32_bits(floorf(value));
		break;
	case TEST_TRUNC:
		result = raw_f32_trunc(a);
		if (!is_nan)
			expected = raw_f32_bits(truncf(value));
		break;
	case TEST_NEAREST:
		result = raw_f32_nearest(a);
		if (!is_nan)
			expected = raw_f32_bits(rintf(value));
		break;
	default:
		result = raw_f32_sqrt(a);
		if (!is_nan && value < 0.0f) {
			test_check(test_f32_nan_of(result, &a, 1U), "f32.sqrt negative", a, 0, result);
			return;
		}
		if (!is_nan && value > 0.0f && a != 0x7F800000U) {
			/* The exact root is between the midpoints around the result: the squares of 25-bit numbers are exact in a double. */
			root = raw_f32_value(result);
			below = ((double)root + (double)nextafterf(root, 0.0f)) / 2.0;
			above = ((double)root + (double)nextafterf(root, INFINITY)) / 2.0;
			test_check(root > 0.0f && below * below < (double)value && (double)value < above * above, "f32.sqrt", a, 0, result);
			return;
		}
		if (!is_nan)
			expected = a;
		break;
	}
	if (is_nan)
		test_check(test_f32_nan_of(result, &a, 1U), "f32 unary NaN", a, (uint64_t)operation, result);
	else
		test_check(result == expected, "f32 unary", a, (uint64_t)operation, result);
}

/* One unary f64 operation against its expected value. */
static void
test_unary64(
	enum test_unary operation,
	uint64_t a)
{
	uint64_t result;
	uint64_t expected;
	double value;
	double root;
	__float128 below;
	__float128 above;
	int is_nan;

	is_nan = (a & 0x7FFFFFFFFFFFFFFFULL) > 0x7FF0000000000000ULL;
	value = raw_f64_value(a);
	expected = 0;
	switch (operation) {
	case TEST_ABS:
		result = raw_f64_abs(a);
		if (a >= 0x8000000000000000ULL)
			test_check(result == a - 0x8000000000000000ULL, "f64.abs", a, 0, result);
		else
			test_check(result == a, "f64.abs", a, 0, result);
		return;
	case TEST_NEG:
		result = raw_f64_neg(a);
		if (a >= 0x8000000000000000ULL)
			test_check(result == a - 0x8000000000000000ULL, "f64.neg", a, 0, result);
		else
			test_check(result == a + 0x8000000000000000ULL, "f64.neg", a, 0, result);
		return;
	case TEST_CEIL:
		result = raw_f64_ceil(a);
		if (!is_nan)
			expected = raw_f64_bits(ceil(value));
		break;
	case TEST_FLOOR:
		result = raw_f64_floor(a);
		if (!is_nan)
			expected = raw_f64_bits(floor(value));
		break;
	case TEST_TRUNC:
		result = raw_f64_trunc(a);
		if (!is_nan)
			expected = raw_f64_bits(trunc(value));
		break;
	case TEST_NEAREST:
		result = raw_f64_nearest(a);
		if (!is_nan)
			expected = raw_f64_bits(rint(value));
		break;
	default:
		result = raw_f64_sqrt(a);
		if (!is_nan && value < 0.0) {
			test_check(test_f64_nan_of(result, &a, 1U), "f64.sqrt negative", a, 0, result);
			return;
		}
		if (!is_nan && value > 0.0 && a != 0x7FF0000000000000ULL) {
			/* The squares of 54-bit numbers are exact in the 113 bits of a quad. */
			root = raw_f64_value(result);
			below = ((__float128)root + (__float128)nextafter(root, 0.0)) / 2;
			above = ((__float128)root + (__float128)nextafter(root, (double)INFINITY)) / 2;
			test_check(root > 0.0 && below * below < (__float128)value && (__float128)value < above * above, "f64.sqrt", a, 0, result);
			return;
		}
		if (!is_nan)
			expected = a;
		break;
	}
	if (is_nan)
		test_check(test_f64_nan_of(result, &a, 1U), "f64 unary NaN", a, (uint64_t)operation, result);
	else
		test_check(result == expected, "f64 unary", a, (uint64_t)operation, result);
}

/* One binary f32 operation: the sum in a double, rounded to float, is the correctly rounded one. */
static void
test_binary32(
	enum test_binary operation,
	uint32_t a,
	uint32_t b)
{
	uint32_t inputs[2];
	uint32_t result;
	uint32_t expected;
	double left;
	double right;
	float wide;
	int64_t first;
	int64_t second;
	int is_nan;

	inputs[0] = a;
	inputs[1] = b;
	is_nan = (a & 0x7FFFFFFFU) > 0x7F800000U || (b & 0x7FFFFFFFU) > 0x7F800000U;
	left = (double)raw_f32_value(a);
	right = (double)raw_f32_value(b);
	wide = 0.0f;
	switch (operation) {
	case TEST_ADD:
		result = raw_f32_add(a, b);
		wide = (float)(left + right);
		break;
	case TEST_SUB:
		result = raw_f32_sub(a, b);
		wide = (float)(left - right);
		break;
	case TEST_MUL:
		result = raw_f32_mul(a, b);
		wide = (float)(left * right);
		break;
	case TEST_DIV:
		result = raw_f32_div(a, b);
		wide = (float)(left / right);
		break;
	case TEST_MIN:
	case TEST_MAX:
		if (operation == TEST_MIN)
			result = raw_f32_min(a, b);
		else
			result = raw_f32_max(a, b);
		if (is_nan) {
			test_check(test_f32_nan_of(result, inputs, 2U), "f32 min/max NaN", a, b, result);
			return;
		}

		/* The order of the numbers, with -0 below +0, from their bits. */
		first = (int64_t)(a & 0x7FFFFFFFU);
		if (a >= 0x80000000U)
			first = -first - 1;
		second = (int64_t)(b & 0x7FFFFFFFU);
		if (b >= 0x80000000U)
			second = -second - 1;
		expected = a;
		if ((operation == TEST_MIN && second < first) || (operation == TEST_MAX && second > first))
			expected = b;
		test_check(result == expected, "f32 min/max", a, b, result);
		return;
	default:
		result = raw_f32_copysign(a, b);
		expected = a % 0x80000000U;
		if (b >= 0x80000000U)
			expected += 0x80000000U;
		test_check(result == expected, "f32.copysign", a, b, result);
		return;
	}
	if ((raw_f32_bits(wide) & 0x7FFFFFFFU) > 0x7F800000U)
		test_check(test_f32_nan_of(result, inputs, 2U), "f32 arithmetic NaN", a, b, result);
	else
		test_check(result == raw_f32_bits(wide), "f32 arithmetic", a, b, result);
}

/* One binary f64 operation: the result of a quad, rounded to double. */
static void
test_binary64(
	enum test_binary operation,
	uint64_t a,
	uint64_t b)
{
	uint64_t inputs[2];
	uint64_t result;
	uint64_t expected;
	__float128 left;
	__float128 right;
	double wide;
	__int128 first;
	__int128 second;
	int is_nan;

	inputs[0] = a;
	inputs[1] = b;
	is_nan = (a & 0x7FFFFFFFFFFFFFFFULL) > 0x7FF0000000000000ULL || (b & 0x7FFFFFFFFFFFFFFFULL) > 0x7FF0000000000000ULL;
	left = (__float128)raw_f64_value(a);
	right = (__float128)raw_f64_value(b);
	wide = 0.0;
	switch (operation) {
	case TEST_ADD:
		result = raw_f64_add(a, b);
		wide = (double)(left + right);
		break;
	case TEST_SUB:
		result = raw_f64_sub(a, b);
		wide = (double)(left - right);
		break;
	case TEST_MUL:
		result = raw_f64_mul(a, b);
		wide = (double)(left * right);
		break;
	case TEST_DIV:
		result = raw_f64_div(a, b);
		wide = (double)(left / right);
		break;
	case TEST_MIN:
	case TEST_MAX:
		if (operation == TEST_MIN)
			result = raw_f64_min(a, b);
		else
			result = raw_f64_max(a, b);
		if (is_nan) {
			test_check(test_f64_nan_of(result, inputs, 2U), "f64 min/max NaN", a, b, result);
			return;
		}
		first = (__int128)(a & 0x7FFFFFFFFFFFFFFFULL);
		if (a >= 0x8000000000000000ULL)
			first = -first - 1;
		second = (__int128)(b & 0x7FFFFFFFFFFFFFFFULL);
		if (b >= 0x8000000000000000ULL)
			second = -second - 1;
		expected = a;
		if ((operation == TEST_MIN && second < first) || (operation == TEST_MAX && second > first))
			expected = b;
		test_check(result == expected, "f64 min/max", a, b, result);
		return;
	default:
		result = raw_f64_copysign(a, b);
		expected = a % 0x8000000000000000ULL;
		if (b >= 0x8000000000000000ULL)
			expected += 0x8000000000000000ULL;
		test_check(result == expected, "f64.copysign", a, b, result);
		return;
	}
	if ((raw_f64_bits(wide) & 0x7FFFFFFFFFFFFFFFULL) > 0x7FF0000000000000ULL)
		test_check(test_f64_nan_of(result, inputs, 2U), "f64 arithmetic NaN", a, b, result);
	else
		test_check(result == raw_f64_bits(wide), "f64 arithmetic", a, b, result);
}

/* The six f32 comparisons, from the order of the bits (both zeros alike); only ne holds with a NaN. */
static void
test_compare32(
	uint32_t a,
	uint32_t b)
{
	int results[6];
	int expected[6];
	int64_t first;
	int64_t second;
	unsigned index;

	results[TEST_EQ] = raw_f32_eq(a, b);
	results[TEST_NE] = raw_f32_ne(a, b);
	results[TEST_LT] = raw_f32_lt(a, b);
	results[TEST_GT] = raw_f32_gt(a, b);
	results[TEST_LE] = raw_f32_le(a, b);
	results[TEST_GE] = raw_f32_ge(a, b);
	first = (int64_t)(a & 0x7FFFFFFFU);
	if (a >= 0x80000000U)
		first = -first;
	second = (int64_t)(b & 0x7FFFFFFFU);
	if (b >= 0x80000000U)
		second = -second;
	memset(expected, 0, sizeof(expected));
	if ((a & 0x7FFFFFFFU) > 0x7F800000U || (b & 0x7FFFFFFFU) > 0x7F800000U) {
		expected[TEST_NE] = 1;
	} else {
		expected[TEST_EQ] = first == second;
		expected[TEST_NE] = first != second;
		expected[TEST_LT] = first < second;
		expected[TEST_GT] = first > second;
		expected[TEST_LE] = first <= second;
		expected[TEST_GE] = first >= second;
	}
	for (index = 0; index < 6U; index++)
		test_check(results[index] == expected[index], "f32 compare", a, b, index);
}

/* The six f64 comparisons. */
static void
test_compare64(
	uint64_t a,
	uint64_t b)
{
	int results[6];
	int expected[6];
	__int128 first;
	__int128 second;
	unsigned index;

	results[TEST_EQ] = raw_f64_eq(a, b);
	results[TEST_NE] = raw_f64_ne(a, b);
	results[TEST_LT] = raw_f64_lt(a, b);
	results[TEST_GT] = raw_f64_gt(a, b);
	results[TEST_LE] = raw_f64_le(a, b);
	results[TEST_GE] = raw_f64_ge(a, b);
	first = (__int128)(a & 0x7FFFFFFFFFFFFFFFULL);
	if (a >= 0x8000000000000000ULL)
		first = -first;
	second = (__int128)(b & 0x7FFFFFFFFFFFFFFFULL);
	if (b >= 0x8000000000000000ULL)
		second = -second;
	memset(expected, 0, sizeof(expected));
	if ((a & 0x7FFFFFFFFFFFFFFFULL) > 0x7FF0000000000000ULL || (b & 0x7FFFFFFFFFFFFFFFULL) > 0x7FF0000000000000ULL) {
		expected[TEST_NE] = 1;
	} else {
		expected[TEST_EQ] = first == second;
		expected[TEST_NE] = first != second;
		expected[TEST_LT] = first < second;
		expected[TEST_GT] = first > second;
		expected[TEST_LE] = first <= second;
		expected[TEST_GE] = first >= second;
	}
	for (index = 0; index < 6U; index++)
		test_check(results[index] == expected[index], "f64 compare", a, b, index);
}

/* The whole number toward zero of a format's bits, far past 2^100 for an infinity or a huge one. */
static __int128
test_truncated(
	uint64_t bits,
	int fraction,
	int exponent,
	int *is_nan)
{
	uint64_t biased;
	uint64_t mantissa;
	__int128 magnitude;
	int power;
	int negative;

	negative = (int)((bits >> (fraction + exponent)) & 1U);
	biased = (bits >> fraction) & ((1ULL << exponent) - 1ULL);
	mantissa = bits & ((1ULL << fraction) - 1ULL);
	*is_nan = biased == (1ULL << exponent) - 1ULL && mantissa != 0U;
	power = (int)biased - ((1 << (exponent - 1)) - 1);
	if (biased == 0U || power < 0)
		return 0;
	mantissa |= 1ULL << fraction;
	if (power > 100)
		magnitude = (__int128)1 << 100;
	else if (power >= fraction)
		magnitude = (__int128)mantissa << (power - fraction);
	else
		magnitude = (__int128)(mantissa >> (fraction - power));
	if (negative)
		return -magnitude;
	return magnitude;
}

/* The bits of magnitude times two to the power, rounded to the nearest with ties to even. */
static uint64_t
test_encode(
	int negative,
	unsigned __int128 magnitude,
	int power,
	int fraction,
	int exponent)
{
	unsigned __int128 quotient;
	unsigned __int128 rest;
	unsigned __int128 half;
	uint64_t bits;
	uint64_t infinity;
	int bias;
	int top;
	int leading;
	int shift;
	int minimum;

	bits = 0;
	if (negative)
		bits = 1ULL << (fraction + exponent);
	if (magnitude == 0U)
		return bits;
	top = 0;
	while (top < 127 && (magnitude >> (top + 1)) != 0U)
		top++;
	bias = (1 << (exponent - 1)) - 1;
	minimum = 1 - bias;
	leading = top + power;

	/* The bits below the fraction's last place go: of a normal number, or of a subnormal one. */
	if (leading >= minimum)
		shift = top - fraction;
	else
		shift = minimum - fraction - power;
	if (shift <= 0) {
		quotient = magnitude << -shift;
	} else if (shift > 127) {
		quotient = 0;
	} else {
		quotient = magnitude >> shift;
		rest = magnitude - (quotient << shift);
		half = (unsigned __int128)1 << (shift - 1);
		if (rest > half || (rest == half && (quotient & 1U) != 0U))
			quotient++;
	}

	/* A carry of the rounding goes into the exponent by the addition; past the largest is an infinity. */
	infinity = ((1ULL << exponent) - 1ULL) << fraction;
	if (leading >= minimum) {
		if (leading > bias)
			return bits | infinity;
		quotient += (unsigned __int128)(uint64_t)(leading + bias - 1) << fraction;
	}
	if (quotient >= infinity)
		return bits | infinity;
	return bits | (uint64_t)quotient;
}

/* Every conversion to an integer, trapping and saturating, against the integer worked out from the bits. */
static void
test_to_integers(
	uint32_t narrow,
	uint64_t wide)
{
	static const __int128 least[] = { -(__int128)0x80000000LL, 0, -((__int128)1 << 63), 0 };
	static const __int128 most[] = { 0x7FFFFFFFLL, 0xFFFFFFFFLL, ((__int128)1 << 63) - 1, ((__int128)1 << 64) - 1 };
	__int128 value;
	__int128 expected;
	uint64_t result;
	uint32_t result32;
	uint64_t input;
	unsigned kind;
	unsigned source;
	int saturates;
	int is_signed;
	int is_nan;
	int status;
	int fits;

	/* The four integers (i32 s, i32 u, i64 s, i64 u) from each format, both forms. */
	for (source = 0; source < 2U; source++) {
		input = narrow;
		if (source == 1U)
			input = wide;
		if (source == 0U)
			value = test_truncated(input, TEST_F32_FRACTION, TEST_F32_EXPONENT, &is_nan);
		else
			value = test_truncated(input, TEST_F64_FRACTION, TEST_F64_EXPONENT, &is_nan);
		for (kind = 0; kind < 4U; kind++) {
			is_signed = (kind & 1U) == 0U;
			fits = !is_nan && value >= least[kind] && value <= most[kind];
			expected = value;
			if (is_nan)
				expected = 0;
			else if (value < least[kind])
				expected = least[kind];
			else if (value > most[kind])
				expected = most[kind];
			for (saturates = 0; saturates < 2; saturates++) {
				result = 0;
				result32 = 0;
				if (kind < 2U && source == 0U)
					status = raw_f32_to_i32(narrow, is_signed, saturates, &result32);
				else if (kind < 2U)
					status = raw_f64_to_i32(wide, is_signed, saturates, &result32);
				else if (source == 0U)
					status = raw_f32_to_i64(narrow, is_signed, saturates, &result);
				else
					status = raw_f64_to_i64(wide, is_signed, saturates, &result);
				if (kind < 2U)
					result = result32;
				if (!fits && saturates == 0) {
					test_check(status == -1, "trunc trap", input, kind + 4U * source, (uint64_t)status);
					continue;
				}
				if (kind < 2U)
					test_check(status == 0 && result == (uint64_t)(uint32_t)expected, "trunc i32", input, kind + 4U * source, result);
				else
					test_check(status == 0 && result == (uint64_t)expected, "trunc i64", input, kind + 4U * source, result);
			}
		}
	}
}

/* Every conversion from an integer, against the bits rounded from the integer itself. */
static void
test_from_integers(
	uint64_t value)
{
	uint32_t low;
	uint64_t magnitude32;
	uint64_t magnitude64;
	int negative32;
	int negative64;
	uint64_t expected;
	uint64_t result;

	low = (uint32_t)value;
	negative32 = (low & 0x80000000U) != 0U;
	magnitude32 = low;
	if (negative32)
		magnitude32 = 0x100000000ULL - low;
	negative64 = (value & 0x8000000000000000ULL) != 0U;
	magnitude64 = value;
	if (negative64)
		magnitude64 = 0ULL - value;

	expected = test_encode(negative32, magnitude32, 0, TEST_F32_FRACTION, TEST_F32_EXPONENT);
	result = raw_i32_to_f32(low, 1);
	test_check(result == expected, "f32.convert_i32_s", low, 0, result);
	expected = test_encode(0, low, 0, TEST_F32_FRACTION, TEST_F32_EXPONENT);
	result = raw_i32_to_f32(low, 0);
	test_check(result == expected, "f32.convert_i32_u", low, 0, result);
	expected = test_encode(negative64, magnitude64, 0, TEST_F32_FRACTION, TEST_F32_EXPONENT);
	result = raw_i64_to_f32(value, 1);
	test_check(result == expected, "f32.convert_i64_s", value, 0, result);
	expected = test_encode(0, value, 0, TEST_F32_FRACTION, TEST_F32_EXPONENT);
	result = raw_i64_to_f32(value, 0);
	test_check(result == expected, "f32.convert_i64_u", value, 0, result);
	expected = test_encode(negative32, magnitude32, 0, TEST_F64_FRACTION, TEST_F64_EXPONENT);
	result = raw_i32_to_f64(low, 1);
	test_check(result == expected, "f64.convert_i32_s", low, 0, result);
	expected = test_encode(0, low, 0, TEST_F64_FRACTION, TEST_F64_EXPONENT);
	result = raw_i32_to_f64(low, 0);
	test_check(result == expected, "f64.convert_i32_u", low, 0, result);
	expected = test_encode(negative64, magnitude64, 0, TEST_F64_FRACTION, TEST_F64_EXPONENT);
	result = raw_i64_to_f64(value, 1);
	test_check(result == expected, "f64.convert_i64_s", value, 0, result);
	expected = test_encode(0, value, 0, TEST_F64_FRACTION, TEST_F64_EXPONENT);
	result = raw_i64_to_f64(value, 0);
	test_check(result == expected, "f64.convert_i64_u", value, 0, result);
}

/* demote and promote, against the number's mantissa and power rounded to the other format. */
static void
test_between(
	uint32_t narrow,
	uint64_t wide)
{
	uint64_t biased;
	uint64_t mantissa;
	uint64_t expected;
	uint64_t result64;
	uint32_t result;
	uint32_t inputs32[1];
	uint64_t inputs64[1];
	int negative;
	int power;

	/* demote: a NaN keeps the rule, an infinity stays one. */
	result = raw_f64_demote(wide);
	negative = (int)(wide >> 63);
	biased = (wide >> 52) & 0x7FFU;
	mantissa = wide & 0x000FFFFFFFFFFFFFULL;
	inputs64[0] = wide;
	if (biased == 0x7FFU && mantissa != 0U) {
		/* Canonical in, canonical out; any other NaN gives a quiet one. */
		if ((wide & 0x7FFFFFFFFFFFFFFFULL) == TEST_F64_CANONICAL)
			test_check((result & 0x7FFFFFFFU) == TEST_F32_CANONICAL, "demote NaN canonical", wide, 0, result);
		else
			test_check((result & 0x7FC00000U) == 0x7FC00000U, "demote NaN", wide, 0, result);
	} else {
		power = -1074;
		if (biased != 0U) {
			mantissa |= 1ULL << 52;
			power = (int)biased - 1075;
		}
		expected = test_encode(negative, mantissa, power, TEST_F32_FRACTION, TEST_F32_EXPONENT);
		if (biased == 0x7FFU)
			expected = 0x7F800000U | (uint64_t)negative << 31;
		test_check(result == expected, "f32.demote_f64", wide, inputs64[0], result);
	}

	/* promote is exact. */
	result64 = raw_f32_promote(narrow);
	negative = (int)(narrow >> 31);
	biased = (narrow >> 23) & 0xFFU;
	mantissa = narrow & 0x007FFFFFU;
	inputs32[0] = narrow;
	if (biased == 0xFFU && mantissa != 0U) {
		if ((narrow & 0x7FFFFFFFU) == TEST_F32_CANONICAL)
			test_check((result64 & 0x7FFFFFFFFFFFFFFFULL) == TEST_F64_CANONICAL, "promote NaN canonical", narrow, 0, result64);
		else
			test_check((result64 & 0x7FF8000000000000ULL) == 0x7FF8000000000000ULL, "promote NaN", narrow, 0, result64);
		return;
	}
	power = -149;
	if (biased != 0U) {
		mantissa |= 1ULL << 23;
		power = (int)biased - 150;
	}
	expected = test_encode(negative, mantissa, power, TEST_F64_FRACTION, TEST_F64_EXPONENT);
	if (biased == 0xFFU)
		expected = 0x7FF0000000000000ULL | (uint64_t)negative << 63;
	test_check(result64 == expected, "f64.promote_f32", narrow, inputs32[0], result64);
}

/* The examples of the rules, written out. */
static void
test_named(
	void)
{
	uint32_t result32;
	int status;

	/* nearest(2.5) is 2.0 and nearest(-0.5) is -0.0. */
	test_check(raw_f32_nearest(0x40200000U) == 0x40000000U, "f32.nearest 2.5", 0x40200000U, 0, 0);
	test_check(raw_f32_nearest(0xBF000000U) == 0x80000000U, "f32.nearest -0.5", 0xBF000000U, 0, 0);
	test_check(raw_f64_nearest(0x4004000000000000ULL) == 0x4000000000000000ULL, "f64.nearest 2.5", 0, 0, 0);
	test_check(raw_f64_nearest(0xBFE0000000000000ULL) == 0x8000000000000000ULL, "f64.nearest -0.5", 0, 0, 0);

	/* i32.trunc_f64_s(2147483647.9) is 2147483647, and 2147483648.0 traps. */
	status = raw_f64_to_i32(raw_f64_bits(2147483647.9), 1, 0, &result32);
	test_check(status == 0 && result32 == 0x7FFFFFFFU, "trunc 2147483647.9", 0, 0, result32);
	status = raw_f64_to_i32(raw_f64_bits(2147483648.0), 1, 0, &result32);
	test_check(status == -1, "trunc 2147483648.0", 0, 0, (uint64_t)status);

	/* -0.9 as unsigned is 0. */
	status = raw_f32_to_i32(raw_f32_bits(-0.9f), 0, 0, &result32);
	test_check(status == 0 && result32 == 0U, "trunc_u -0.9", 0, 0, result32);

	/* min(-0, +0) is -0 and max(-0, +0) is +0, whichever is first. */
	test_check(raw_f32_min(0x00000000U, 0x80000000U) == 0x80000000U, "f32.min zeros", 0, 0, 0);
	test_check(raw_f32_min(0x80000000U, 0x00000000U) == 0x80000000U, "f32.min zeros", 0, 0, 0);
	test_check(raw_f64_max(0x8000000000000000ULL, 0ULL) == 0ULL, "f64.max zeros", 0, 0, 0);
	test_check(raw_f64_max(0ULL, 0x8000000000000000ULL) == 0ULL, "f64.max zeros", 0, 0, 0);

	/* A u64 rounds to f32 once: 2^53 + 2^29 + 1 is above the half of 2^53's step there. */
	test_check(raw_i64_to_f32(0x0020000020000001ULL, 0) == 0x5A000001U, "u64 to f32", 0x0020000020000001ULL, 0, 0);
}
