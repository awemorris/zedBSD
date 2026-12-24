/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks fma and fmaf of src/libc/math for the host: the value, the exceptions
 * and errno.
 *
 * The rows of the tables are worked out by hand.  The sweeps compare every
 * triple of a set of edge values, and random triples, with the functions of
 * the host's C library, and errno and the exceptions with the rules of C.
 */

#include <fenv.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "tests/libc-longdouble/stub.h"

/* How many random triples each sweep takes. */
#define RANDOM_ROUNDS 2000000

/* The number of elements of an array. */
#define COUNT(array) (sizeof(array) / sizeof((array)[0]))

/* One call and all that it must give; an errno of 0 is one that is not set. */
struct row {
	double x;
	double y;
	double z;
	double want;
	unsigned int exceptions;
	int sets_errno;
};

/* The functions under test. */
double zed_fma(double x, double y, double z);
float zed_fmaf(float x, float y, float z);

/* What a row expects of errno. */
#define KEEPS 0
#define DOMAIN 1
#define RANGE 2

/* The largest and the smallest floats, and the overflow both kinds report. */
#define FLOAT_MAX 0x1.fffffep+127
#define FLOAT_MIN 0x1p-126
#define FLOAT_TINY 0x1p-149
#define DOUBLE_MAX 0x1.fffffffffffffp+1023
#define DOUBLE_TINY 0x1p-1074
#define OVERFLOWS (ZED_FE_OVERFLOW | ZED_FE_INEXACT)
#define UNDERFLOWS (ZED_FE_UNDERFLOW | ZED_FE_INEXACT)

/* Rows that hold for both functions. */
static const struct row common_rows[] = {
	/* A finite product adds nothing to an infinity. */
	{ 1.0, 1.0, INFINITY, INFINITY, 0U, KEEPS },
	{ 1.0, 1.0, -INFINITY, -INFINITY, 0U, KEEPS },
	{ -1.5, 3.0, INFINITY, INFINITY, 0U, KEEPS },
	{ -1.5, 3.0, -INFINITY, -INFINITY, 0U, KEEPS },
	{ 0.0, 2.0, INFINITY, INFINITY, 0U, KEEPS },
	{ -0.0, 2.0, -INFINITY, -INFINITY, 0U, KEEPS },
	{ FLOAT_MAX, FLOAT_MAX, INFINITY, INFINITY, 0U, KEEPS },
	{ FLOAT_MAX, FLOAT_MAX, -INFINITY, -INFINITY, 0U, KEEPS },
	{ -FLOAT_MAX, FLOAT_MAX, INFINITY, INFINITY, 0U, KEEPS },
	{ FLOAT_TINY, FLOAT_TINY, -INFINITY, -INFINITY, 0U, KEEPS },
	/* An infinite product. */
	{ INFINITY, 2.0, 1.0, INFINITY, 0U, KEEPS },
	{ -INFINITY, 2.0, 1.0, -INFINITY, 0U, KEEPS },
	{ INFINITY, -INFINITY, -FLOAT_MAX, -INFINITY, 0U, KEEPS },
	{ INFINITY, 2.0, INFINITY, INFINITY, 0U, KEEPS },
	{ INFINITY, -2.0, -INFINITY, -INFINITY, 0U, KEEPS },
	{ INFINITY, 2.0, -INFINITY, NAN, ZED_FE_INVALID, DOMAIN },
	{ 3.0, -INFINITY, INFINITY, NAN, ZED_FE_INVALID, DOMAIN },
	/* Infinity times zero. */
	{ INFINITY, 0.0, 1.0, NAN, ZED_FE_INVALID, DOMAIN },
	{ -0.0, INFINITY, INFINITY, NAN, ZED_FE_INVALID, DOMAIN },
	{ 0.0, -INFINITY, -INFINITY, NAN, ZED_FE_INVALID, DOMAIN },
	/* A NaN passes without a report. */
	{ NAN, 1.0, 1.0, NAN, 0U, KEEPS },
	{ 1.0, NAN, INFINITY, NAN, 0U, KEEPS },
	{ 1.0, 1.0, NAN, NAN, 0U, KEEPS },
	{ FLOAT_MAX, FLOAT_MAX, NAN, NAN, 0U, KEEPS },
	{ INFINITY, 1.0, NAN, NAN, 0U, KEEPS },
	{ 0.0, 1.0, NAN, NAN, 0U, KEEPS },
	/* The sign of an exact zero. */
	{ 0.0, 1.0, 0.0, 0.0, 0U, KEEPS },
	{ -0.0, 1.0, -0.0, -0.0, 0U, KEEPS },
	{ 0.0, 1.0, -0.0, 0.0, 0U, KEEPS },
	{ 0.0, -5.0, -0.0, -0.0, 0U, KEEPS },
	{ 1.0, 1.0, -1.0, 0.0, 0U, KEEPS },
	/* A zero product or addend. */
	{ 0.0, 7.0, 3.0, 3.0, 0U, KEEPS },
	{ 0.0, 7.0, -FLOAT_MAX, -FLOAT_MAX, 0U, KEEPS },
	{ 3.0, 7.0, -0.0, 21.0, 0U, KEEPS },
	{ FLOAT_MAX, 1.0, 0.0, FLOAT_MAX, 0U, KEEPS },
	{ FLOAT_MAX, 2.0, -FLOAT_MAX, FLOAT_MAX, 0U, KEEPS },
};

/* Rows of fmaf, whose range is that of float. */
static const struct row float_rows[] = {
	{ FLOAT_MAX, FLOAT_MAX, 0.0, INFINITY, OVERFLOWS, RANGE },
	{ -FLOAT_MAX, FLOAT_MAX, FLOAT_MAX, -INFINITY, OVERFLOWS, RANGE },
	{ FLOAT_MAX, 1.0, FLOAT_MAX, INFINITY, OVERFLOWS, RANGE },
	/* Half the last bit of the largest float ties to an overflow; one step less does not. */
	{ 0x1p+102, 1.0, FLOAT_MAX, FLOAT_MAX, 0U, KEEPS },
	{ 0x1p+103, 1.0, FLOAT_MAX, INFINITY, OVERFLOWS, RANGE },
	{ FLOAT_TINY, 0.5, 0.0, 0.0, UNDERFLOWS, RANGE },
	{ FLOAT_TINY, -0.5, 0.0, -0.0, UNDERFLOWS, RANGE },
	{ FLOAT_TINY, 0.5, FLOAT_TINY, 0x1p-148, UNDERFLOWS, RANGE },
	{ FLOAT_TINY, 3.0, -FLOAT_TINY, 0x1p-148, 0U, KEEPS },
};

/* Rows of fma, whose range is that of double. */
static const struct row double_rows[] = {
	{ DOUBLE_MAX, DOUBLE_MAX, INFINITY, INFINITY, 0U, KEEPS },
	{ DOUBLE_MAX, DOUBLE_MAX, -INFINITY, -INFINITY, 0U, KEEPS },
	{ DOUBLE_MAX, DOUBLE_MAX, NAN, NAN, 0U, KEEPS },
	{ DOUBLE_MAX, DOUBLE_MAX, 0.0, INFINITY, OVERFLOWS, RANGE },
	{ -DOUBLE_MAX, DOUBLE_MAX, DOUBLE_MAX, -INFINITY, OVERFLOWS, RANGE },
	{ DOUBLE_MAX, 2.0, -DOUBLE_MAX, DOUBLE_MAX, 0U, KEEPS },
	{ DOUBLE_TINY, 0.5, 0.0, 0.0, UNDERFLOWS, RANGE },
	{ DOUBLE_TINY, DOUBLE_TINY, INFINITY, INFINITY, 0U, KEEPS },
};

/* The magnitudes of the float sweep, as encodings. */
static const uint32_t float_edges[] = {
	0x00000000U, 0x00000001U, 0x00000003U, 0x007fffffU, 0x00800000U, 0x00800001U,
	0x20000000U, 0x33000000U, 0x33800000U, 0x33800001U, 0x3effffffU, 0x3f000000U,
	0x3f7fffffU, 0x3f800000U, 0x3f800001U, 0x40000001U, 0x4b7fffffU, 0x4b800000U,
	0x5f800000U, 0x73000000U, 0x73000001U, 0x7effffffU, 0x7f000000U, 0x7f7ffffeU,
	0x7f7fffffU, 0x7f800000U, 0x7fc00000U
};

/* The magnitudes of the double sweep, as encodings. */
static const uint64_t double_edges[] = {
	UINT64_C(0x0000000000000000), UINT64_C(0x0000000000000001), UINT64_C(0x000fffffffffffff),
	UINT64_C(0x0010000000000000), UINT64_C(0x0010000000000001), UINT64_C(0x1ff0000000000000),
	UINT64_C(0x3ca0000000000000), UINT64_C(0x3cb0000000000001), UINT64_C(0x3fe0000000000000),
	UINT64_C(0x3fefffffffffffff), UINT64_C(0x3ff0000000000000), UINT64_C(0x3ff0000000000001),
	UINT64_C(0x4340000000000000), UINT64_C(0x5ff0000000000000), UINT64_C(0x7c90000000000000),
	UINT64_C(0x7fe0000000000000), UINT64_C(0x7feffffffffffffe), UINT64_C(0x7fefffffffffffff),
	UINT64_C(0x7ff0000000000000), UINT64_C(0x7ff8000000000000)
};

/* How many calls were checked and how many were wrong. */
static unsigned long checked;
static unsigned long wrong;

static void run_rows(const struct row *rows, size_t count, int is_float);
static void check_call(double x, double y, double z, double want, unsigned int exceptions, unsigned int ignored, int sets_errno, int is_float);
static void check_rule(double x, double y, double z, int is_float);
static void sweep_float(void);
static void sweep_double(void);
static int same_value(double left, double right);
static uint64_t next_random(void);
static float float_of(uint32_t bits);
static double double_of(uint64_t bits);

/*
 * Runs every table and sweep.
 */
int
main(void)
{
	/* The rows worked out by hand. */
	run_rows(common_rows, COUNT(common_rows), 0);
	run_rows(common_rows, COUNT(common_rows), 1);
	run_rows(float_rows, COUNT(float_rows), 1);
	run_rows(double_rows, COUNT(double_rows), 0);

	/* The comparisons with the host. */
	sweep_float();
	sweep_double();

	/* Reports the count. */
	printf("fma: %lu calls, %lu wrong\n", checked, wrong);
	if (wrong != 0U)
		return 1;

	/* Succeeded: every call was right. */
	return 0;
}

/* Checks the rows of one table. */
static void
run_rows(
	const struct row *rows,
	size_t count,
	int is_float)
{
	size_t index;

	/* Calls the function on each row. */
	for (index = 0; index < count; index++)
		check_call(rows[index].x, rows[index].y, rows[index].z, rows[index].want, rows[index].exceptions, 0U, rows[index].sets_errno, is_float);
}

/*
 * Makes one call and compares the value, the exceptions and errno.
 *
 * Inexact is compared only where a range error comes with it, as fmaf does not
 * record it otherwise; the exceptions in ignored may be there or not.
 */
static void
check_call(
	double x,
	double y,
	double z,
	double want,
	unsigned int exceptions,
	unsigned int ignored,
	int sets_errno,
	int is_float)
{
	double got;
	unsigned int raised;
	int want_errno;
	int same;

	/* Calls the function with nothing recorded. */
	zed_reset();
	if (is_float)
		got = (double)zed_fmaf((float)x, (float)y, (float)z);
	else
		got = zed_fma(x, y, z);
	checked++;

	/* The errno the row asks for; zed_reset leaves -77. */
	want_errno = -77;
	if (sets_errno == DOMAIN)
		want_errno = zed_edom;
	else if (sets_errno == RANGE)
		want_errno = zed_erange;

	/* An inexact result inside the range is not compared. */
	raised = zed_raised;
	if (exceptions == 0U)
		ignored |= ZED_FE_INEXACT;
	raised &= ~ignored;
	exceptions &= ~ignored;

	/* Compares all three; where underflow may be left out, so may its errno. */
	same = same_value(got, want);
	if (raised != exceptions)
		same = 0;
	if ((ignored & ZED_FE_UNDERFLOW) == 0U && zed_errno != want_errno)
		same = 0;
	if (same)
		return;

	/* Reports the first wrong calls. */
	wrong++;
	if (wrong <= 20U)
		printf("%s(%a, %a, %a) = %a, want %a; exceptions %x, want %x; errno %d, want %d\n", is_float ? "fmaf" : "fma", x, y, z, got, want, zed_raised, exceptions, zed_errno, want_errno);
}

/* Checks a call against the host's value and the rules of the reports. */
static void
check_rule(
	double x,
	double y,
	double z,
	int is_float)
{
	double want;
	double smallest;
	unsigned int exceptions;
	unsigned int ignored;
	int sets_errno;
	int inexact;

	/* The host's value, and whether it is exact. */
	feclearexcept(FE_ALL_EXCEPT);
	if (is_float) {
		want = (double)fmaf((float)x, (float)y, (float)z);
		smallest = FLOAT_MIN;
	} else {
		want = fma(x, y, z);
		smallest = 0x1p-1022;
	}
	inexact = fetestexcept(FE_INEXACT);

	/* A NaN from numbers is a domain error, an infinity from finite values an overflow. */
	exceptions = 0U;
	ignored = 0U;
	sets_errno = KEEPS;
	if (isnan(x) || isnan(y) || isnan(z)) {
		sets_errno = KEEPS;
	} else if (isnan(want)) {
		exceptions = ZED_FE_INVALID;
		sets_errno = DOMAIN;
	} else if (isinf(want)) {
		if (isfinite(x) && isfinite(y) && isfinite(z)) {
			exceptions = OVERFLOWS;
			sets_errno = RANGE;
		}
	} else if (inexact && fabs(want) < smallest) {
		exceptions = UNDERFLOWS;
		sets_errno = RANGE;
	} else if (inexact && fabs(want) == smallest) {
		/* A value rounded up to the smallest normal may count as tiny or not. */
		ignored = UNDERFLOWS;
	}

	/* Makes the call. */
	check_call(x, y, z, want, exceptions, ignored, sets_errno, is_float);
}

/* Compares fmaf with the host on edge values and on random ones. */
static void
sweep_float(void)
{
	size_t signed_count;
	size_t i;
	size_t j;
	size_t k;
	uint64_t random;
	uint32_t bits[COUNT(float_edges) * 2U];
	uint32_t last;
	long round;

	/* Every edge value with both signs. */
	signed_count = COUNT(bits);
	for (i = 0; i < COUNT(float_edges); i++) {
		bits[i * 2U] = float_edges[i];
		bits[i * 2U + 1U] = float_edges[i] | 0x80000000U;
	}

	/* Every triple of them. */
	for (i = 0; i < signed_count; i++) {
		for (j = 0; j < signed_count; j++) {
			for (k = 0; k < signed_count; k++)
				check_rule(float_of(bits[i]), float_of(bits[j]), float_of(bits[k]), 1);
		}
	}

	/* Random encodings; every fourth addend is an infinity. */
	for (round = 0; round < RANDOM_ROUNDS; round++) {
		random = next_random();
		last = (uint32_t)next_random();
		if (round % 4 == 0)
			last = (last & 0x80000000U) | 0x7f800000U;
		check_rule(float_of((uint32_t)random), float_of((uint32_t)(random >> 32)), float_of(last), 1);
	}
}

/* Compares fma with the host on edge values and on random ones. */
static void
sweep_double(void)
{
	size_t signed_count;
	size_t i;
	size_t j;
	size_t k;
	uint64_t bits[COUNT(double_edges) * 2U];
	uint64_t first;
	uint64_t second;
	uint64_t last;
	long round;

	/* Every edge value with both signs. */
	signed_count = COUNT(bits);
	for (i = 0; i < COUNT(double_edges); i++) {
		bits[i * 2U] = double_edges[i];
		bits[i * 2U + 1U] = double_edges[i] | UINT64_C(0x8000000000000000);
	}

	/* Every triple of them. */
	for (i = 0; i < signed_count; i++) {
		for (j = 0; j < signed_count; j++) {
			for (k = 0; k < signed_count; k++)
				check_rule(double_of(bits[i]), double_of(bits[j]), double_of(bits[k]), 0);
		}
	}

	/* Random encodings; every fourth addend is an infinity. */
	for (round = 0; round < RANDOM_ROUNDS; round++) {
		first = next_random();
		second = next_random();
		last = next_random();
		if (round % 4 == 0)
			last = (last & UINT64_C(0x8000000000000000)) | UINT64_C(0x7ff0000000000000);
		check_rule(double_of(first), double_of(second), double_of(last), 0);
	}
}

/* Tells whether two values are the same number with the same sign, or both NaN. */
static int
same_value(
	double left,
	double right)
{
	/* All NaNs are the same here. */
	if (isnan(left) && isnan(right))
		return 1;

	/* The sign tells the two zeros apart. */
	if (left != right)
		return 0;
	if (signbit(left) != signbit(right))
		return 0;

	/* Succeeded: the values are the same. */
	return 1;
}

/* Gives the next number of a fixed sequence (xorshift). */
static uint64_t
next_random(void)
{
	static uint64_t state = UINT64_C(0x9e3779b97f4a7c15);

	/* Steps the state. */
	state ^= state << 13;
	state ^= state >> 7;
	state ^= state << 17;
	return state;
}

/* Makes the float of an encoding. */
static float
float_of(
	uint32_t bits)
{
	float value;

	/* Copies the bits. */
	memcpy(&value, &bits, sizeof(value));
	return value;
}

/* Makes the double of an encoding. */
static double
double_of(
	uint64_t bits)
{
	double value;

	/* Copies the bits. */
	memcpy(&value, &bits, sizeof(value));
	return value;
}
