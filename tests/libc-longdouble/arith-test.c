/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The fused multiply-add, the square root and the positive difference of
 * long-double-arith.c, in both long formats and all four directions.
 *
 * The expected values come from MPFR through the oracle of testlib.c, from the
 * integers of GMP, or are written here by hand from C17 and IEEE 754-2019.
 */

#include <stdlib.h>

#include "tests/libc-longdouble/testlib.h"
#include "src/libc/math/long-double-core.h"

/* How many random cases of each group, format and direction are run. */
#define FMA_RANDOM_ROUNDS 50000
#define FMA_GROUP_ROUNDS 20000
#define SQRT_RANDOM_ROUNDS 50000
#define SQRT_SQUARE_ROUNDS 20000
#define FDIM_ROUNDS 20000

/* The number of special values the sweep of fma goes through. */
#define SPECIAL_COUNT 12U

/* One operand set of fma and what every direction must give for it. */
struct fma_row {
	const char *name;
	struct zfp_bits x;
	struct zfp_bits y;
	struct zfp_bits z;
	struct zfp_bits want[ZFP_MODES];
	unsigned int exceptions;
	int range_or_domain;
};

/* What a row says about errno. */
#define NO_ERRNO 0
#define DOMAIN_ERRNO 1
#define RANGE_ERRNO 2

static unsigned int sign_of(const struct zfp_format *format, struct zfp_bits bits);
static struct zfp_bits negate(const struct zfp_format *format, struct zfp_bits bits);
static struct zfp_bits step_magnitude(const struct zfp_format *format, struct zfp_bits bits, int up);
static struct zfp_bits make_scaled(const struct zfp_format *format, unsigned int sign, mpz_srcptr integer, int scale);
static struct zfp_bits make_power(const struct zfp_format *format, unsigned int sign, int exponent);
static int same_bits(struct zfp_bits left, struct zfp_bits right);
static void expect_fma(const struct zfp_format *format, int mode, struct zfp_bits x, struct zfp_bits y, struct zfp_bits z, struct zfp_bits want, unsigned int exceptions, int want_errno, const char *name);
static void expect_sqrt(const struct zfp_format *format, int mode, struct zfp_bits x, struct zfp_bits want, unsigned int exceptions, int want_errno, const char *name);
static void expect_fdim(const struct zfp_format *format, int mode, struct zfp_bits x, struct zfp_bits y, struct zfp_bits want, unsigned int exceptions, int want_errno, const char *name);
static void check_fma(const struct zfp_format *format, int mode, struct zfp_bits x, struct zfp_bits y, struct zfp_bits z, const char *name);
static void check_sqrt(const struct zfp_format *format, int mode, struct zfp_bits x, const char *name);
static void check_fdim(const struct zfp_format *format, int mode, struct zfp_bits x, struct zfp_bits y, const char *name);
static void fma_random(const struct zfp_format *format, int mode);
static void fma_cancel(const struct zfp_format *format, int mode);
static void fma_apart_case(const struct zfp_format *format, int mode, int distance);
static void fma_apart(const struct zfp_format *format, int mode);
static void fma_edges(const struct zfp_format *format, int mode);
static void fma_special_case(const struct zfp_format *format, int mode, struct zfp_bits x, struct zfp_bits y, struct zfp_bits z);
static void fma_specials(const struct zfp_format *format, int mode);
static void fma_table(const struct zfp_format *format);
static void fma_nans(const struct zfp_format *format, int mode);
static void sqrt_random(const struct zfp_format *format, int mode);
static void sqrt_squares(const struct zfp_format *format, int mode);
static void sqrt_table(const struct zfp_format *format, int mode);
static void fdim_random(const struct zfp_format *format, int mode);
static void fdim_table(const struct zfp_format *format, int mode);
static void x87_encodings(int mode);

/*
 * Runs every group for both formats and all directions.
 */
int
main(void)
{
	const struct zfp_format *format;
	unsigned int number;
	int mode;
	int status;

	/* Names the test and prepares the oracle. */
	test_start("arith");

	/* The hand tables cover every direction on their own. */
	for (number = 0U; number < 2U; number++)
		fma_table(long_formats[number]);

	/* Every other group goes format by format and direction by direction. */
	for (number = 0U; number < 2U; number++) {
		format = long_formats[number];
		for (mode = 0; mode < ZFP_MODES; mode++) {
			fma_specials(format, mode);
			fma_nans(format, mode);
			fma_random(format, mode);
			fma_cancel(format, mode);
			fma_apart(format, mode);
			fma_edges(format, mode);
			sqrt_table(format, mode);
			sqrt_random(format, mode);
			sqrt_squares(format, mode);
			fdim_table(format, mode);
			fdim_random(format, mode);
		}
	}

	/* The encodings only the x87 format has. */
	for (mode = 0; mode < ZFP_MODES; mode++)
		x87_encodings(mode);

	/* The counts. */
	status = test_finish();
	return status;
}

/* The sign bit of a value of a long format. */
static unsigned int
sign_of(
	const struct zfp_format *format,
	struct zfp_bits bits)
{
	/* The x87 format keeps it in bit 15 of the high half. */
	if (format->precision == 64U)
		return (unsigned int)(bits.high >> 15) & 1U;

	/* binary128 in its top bit. */
	return (unsigned int)(bits.high >> 63);
}

/* The same value with the other sign. */
static struct zfp_bits
negate(
	const struct zfp_format *format,
	struct zfp_bits bits)
{
	/* Flips the sign bit where the format keeps it. */
	if (format->precision == 64U)
		bits.high ^= (uint64_t)1 << 15;
	else
		bits.high ^= (uint64_t)1 << 63;
	return bits;
}

/* The finite value one unit in the last place away from 0 (up) or towards it, of a value that is not 0. */
static struct zfp_bits
step_magnitude(
	const struct zfp_format *format,
	struct zfp_bits bits,
	int up)
{
	uint64_t field;
	uint64_t sign;
	uint64_t top;

	/* binary128 is one integer without its sign: exponents follow by the carry. */
	if (format->precision == 113U) {
		/* One more or one less, with the carry or the borrow. */
		if (up) {
			bits.low++;
			if (bits.low == 0U)
				bits.high++;
		} else {
			if (bits.low == 0U)
				bits.high--;
			bits.low--;
		}
		return bits;
	}

	/* The x87 format stores the leading bit, so the field is moved by hand. */
	top = (uint64_t)1 << 63;
	field = bits.high & 0x7fffU;
	sign = bits.high & 0x8000U;

	/* A full significand starts the next exponent, and the smallest one ends the one below. */
	if (up) {
		bits.low++;
		if (bits.low == 0U) {
			bits.low = top;
			field++;
		} else if (field == 0U && bits.low == top) {
			field = 1U;
		}
	} else if (bits.low == top && field > 1U) {
		bits.low = UINT64_MAX;
		field--;
	} else {
		if (bits.low == top)
			field = 0U;
		bits.low--;
	}
	bits.high = sign | field;
	return bits;
}

/* The value integer * 2^scale, which the format holds exactly. */
static struct zfp_bits
make_scaled(
	const struct zfp_format *format,
	unsigned int sign,
	mpz_srcptr integer,
	int scale)
{
	struct zfp_bits bits;
	mpz_t significand;
	mpz_t half;
	int length;
	int exponent;
	int shift;

	/* The weight of the leading bit, held at emin for a subnormal value. */
	length = (int)mpz_sizeinbase(integer, 2);
	exponent = scale + length - 1;
	if (exponent < format->min_exponent)
		exponent = format->min_exponent;

	/* The significand in units of the last bit of that exponent. */
	shift = scale - (exponent - (int)(format->precision - 1U));

	/* A value the format cannot hold is an error of this test. */
	if (shift < 0 || length + shift > (int)format->precision)
		abort();

	/* Splits the significand into the two halves of the builder. */
	mpz_init(significand);
	mpz_init(half);
	mpz_mul_2exp(significand, integer, (mp_bitcnt_t)shift);
	mpz_fdiv_q_2exp(half, significand, 64U);
	bits = make_value(format, sign, exponent, (uint64_t)mpz_get_ui(half), (uint64_t)mpz_get_ui(significand));
	mpz_clear(half);
	mpz_clear(significand);

	/* Succeeded: the value. */
	return bits;
}

/* The value 2^exponent. */
static struct zfp_bits
make_power(
	const struct zfp_format *format,
	unsigned int sign,
	int exponent)
{
	struct zfp_bits bits;
	mpz_t one;

	/* One, scaled. */
	mpz_init_set_ui(one, 1U);
	bits = make_scaled(format, sign, one, exponent);
	mpz_clear(one);

	/* Succeeded: the power of two. */
	return bits;
}

/* Reports whether two encodings are the same bits. */
static int
same_bits(
	struct zfp_bits left,
	struct zfp_bits right)
{
	/* The high half. */
	if (left.high != right.high)
		return 0;

	/* The low half. */
	if (left.low != right.low)
		return 0;

	/* The same. */
	return 1;
}

/* Calls fma and checks the result, the exceptions and errno. */
static void
expect_fma(
	const struct zfp_format *format,
	int mode,
	struct zfp_bits x,
	struct zfp_bits y,
	struct zfp_bits z,
	struct zfp_bits want,
	unsigned int exceptions,
	int want_errno,
	const char *name)
{
	struct zfp_bits got;

	/* Forgets what earlier calls reported, calls, and checks both. */
	zed_reset();
	got = __libm_ld_fma(format, mode, x, y, z);
	check_bits(got, want, "fma %s %s %s x=%llx:%llx y=%llx:%llx z=%llx:%llx", name, format_name(format), mode_name(mode),
	    (unsigned long long)x.high, (unsigned long long)x.low, (unsigned long long)y.high, (unsigned long long)y.low,
	    (unsigned long long)z.high, (unsigned long long)z.low);
	check_report(exceptions, want_errno, "fma report %s %s %s x=%llx:%llx y=%llx:%llx z=%llx:%llx", name, format_name(format), mode_name(mode),
	    (unsigned long long)x.high, (unsigned long long)x.low, (unsigned long long)y.high, (unsigned long long)y.low,
	    (unsigned long long)z.high, (unsigned long long)z.low);
}

/* Calls sqrt and checks the result, the exceptions and errno. */
static void
expect_sqrt(
	const struct zfp_format *format,
	int mode,
	struct zfp_bits x,
	struct zfp_bits want,
	unsigned int exceptions,
	int want_errno,
	const char *name)
{
	struct zfp_bits got;

	/* Forgets what earlier calls reported, calls, and checks both. */
	zed_reset();
	got = __libm_ld_sqrt(format, mode, x);
	check_bits(got, want, "sqrt %s %s %s x=%llx:%llx", name, format_name(format), mode_name(mode),
	    (unsigned long long)x.high, (unsigned long long)x.low);
	check_report(exceptions, want_errno, "sqrt report %s %s %s x=%llx:%llx", name, format_name(format), mode_name(mode),
	    (unsigned long long)x.high, (unsigned long long)x.low);
}

/* Calls fdim and checks the result, the exceptions and errno. */
static void
expect_fdim(
	const struct zfp_format *format,
	int mode,
	struct zfp_bits x,
	struct zfp_bits y,
	struct zfp_bits want,
	unsigned int exceptions,
	int want_errno,
	const char *name)
{
	struct zfp_bits got;

	/* Forgets what earlier calls reported, calls, and checks both. */
	zed_reset();
	got = __libm_ld_fdim(format, mode, x, y);
	check_bits(got, want, "fdim %s %s %s x=%llx:%llx y=%llx:%llx", name, format_name(format), mode_name(mode),
	    (unsigned long long)x.high, (unsigned long long)x.low, (unsigned long long)y.high, (unsigned long long)y.low);
	check_report(exceptions, want_errno, "fdim report %s %s %s x=%llx:%llx y=%llx:%llx", name, format_name(format), mode_name(mode),
	    (unsigned long long)x.high, (unsigned long long)x.low, (unsigned long long)y.high, (unsigned long long)y.low);
}

/* Compares fma of three finite values with the oracle. */
static void
check_fma(
	const struct zfp_format *format,
	int mode,
	struct zfp_bits x,
	struct zfp_bits y,
	struct zfp_bits z,
	const char *name)
{
	struct oracle_value want;
	unsigned int exceptions;
	int want_errno;

	/* The oracle gives the result and what goes with it. */
	want = oracle_fma(format, mode, x, y, z);
	exceptions = exceptions_of(want.status);
	want_errno = errno_of(want.status);
	expect_fma(format, mode, x, y, z, want.bits, exceptions, want_errno, name);
}

/* Compares sqrt of a finite value that is not negative with the oracle. */
static void
check_sqrt(
	const struct zfp_format *format,
	int mode,
	struct zfp_bits x,
	const char *name)
{
	struct oracle_value want;
	unsigned int exceptions;
	int want_errno;

	/* The oracle gives the result and what goes with it. */
	want = oracle_sqrt(format, mode, x);
	exceptions = exceptions_of(want.status);
	want_errno = errno_of(want.status);
	expect_sqrt(format, mode, x, want.bits, exceptions, want_errno, name);
}

/* Compares fdim of two finite values with the oracle: the difference when x > y, else +0. */
static void
check_fdim(
	const struct zfp_format *format,
	int mode,
	struct zfp_bits x,
	struct zfp_bits y,
	const char *name)
{
	struct oracle_value want;
	unsigned int exceptions;
	int want_errno;
	int order;

	/* There is a difference only above y; MPFR compares. */
	order = oracle_compare(format, x, y);
	if (order > 0) {
		want = oracle_subtract(format, mode, x, y);
	} else {
		want.bits = make_zero(format, 0U);
		want.status = 0U;
	}

	/* What goes with that result. */
	exceptions = exceptions_of(want.status);
	want_errno = errno_of(want.status);
	expect_fdim(format, mode, x, y, want.bits, exceptions, want_errno, name);
}

/* Three values from the whole range. */
static void
fma_random(
	const struct zfp_format *format,
	int mode)
{
	struct zfp_bits x;
	struct zfp_bits y;
	struct zfp_bits z;
	int round;

	/* Each round takes three new operands. */
	for (round = 0; round < FMA_RANDOM_ROUNDS; round++) {
		x = random_any(format);
		y = random_any(format);
		z = random_any(format);
		check_fma(format, mode, x, y, z, "random");
	}
}

/* An addend that takes away nearly all of the product: the rounded product, negated, and its neighbours. */
static void
fma_cancel(
	const struct zfp_format *format,
	int mode)
{
	struct zfp_bits x;
	struct zfp_bits y;
	struct zfp_bits zero;
	struct zfp_bits z;
	struct zfp_bits near;
	struct oracle_value product;
	unsigned int sign;
	int round;
	int reach;

	/* Each round cancels one product three ways. */
	for (round = 0; round < FMA_GROUP_ROUNDS; round++) {
		/* Factors whose product stays well inside the range. */
		reach = 100;
		if ((round & 1) != 0)
			reach = 8000;

		/* The two factors. */
		x = random_value(format, -reach, reach);
		y = random_value(format, -reach, reach);

		/* The product rounded to P bits, from the oracle, with the sign turned. */
		sign = sign_of(format, x) ^ sign_of(format, y);
		zero = make_zero(format, sign);
		product = oracle_fma(format, ZFP_ROUND_NEAREST, x, y, zero);
		z = negate(format, product.bits);

		/* The addend itself and one unit to either side of it. */
		check_fma(format, mode, x, y, z, "cancel");
		near = step_magnitude(format, z, 1);
		check_fma(format, mode, x, y, near, "cancel up");
		near = step_magnitude(format, z, 0);
		check_fma(format, mode, x, y, near, "cancel down");
	}
}

/* One case whose addend weighs "distance" bits less than the product. */
static void
fma_apart_case(
	const struct zfp_format *format,
	int mode,
	int distance)
{
	struct zfp_bits x;
	struct zfp_bits y;
	struct zfp_bits z;
	int x_exponent;
	int y_exponent;
	int z_exponent;

	/* The exponents of the factors, and that of the addend below their sum. */
	x_exponent = (int)random_below(201U) - 100;
	y_exponent = (int)random_below(201U) - 100;
	z_exponent = x_exponent + y_exponent - distance;

	/* Three values of exactly these weights. */
	x = random_value(format, x_exponent, x_exponent);
	y = random_value(format, y_exponent, y_exponent);
	z = random_value(format, z_exponent, z_exponent);
	check_fma(format, mode, x, y, z, "apart");
}

/* Weights of the product and of the addend that are chosen distances apart. */
static void
fma_apart(
	const struct zfp_format *format,
	int mode)
{
	int near;
	int round;
	int distance;

	/* Each round takes one case of each of the three distances. */
	near = (int)format->precision + 3;
	for (round = 0; round < FMA_GROUP_ROUNDS; round++) {
		/* Within the precision, either way. */
		distance = (int)random_below(2U * (unsigned int)near + 1U) - near;
		fma_apart_case(format, mode, distance);

		/* About the width of a product, either way. */
		distance = 220 + (int)random_below(11U);
		if ((round & 1) != 0)
			distance = -distance;
		fma_apart_case(format, mode, distance);

		/* About the width of the sum, either way. */
		distance = 380 + (int)random_below(11U);
		if ((round & 1) != 0)
			distance = -distance;
		fma_apart_case(format, mode, distance);
	}
}

/* Results at both ends of the range, and subnormal factors. */
static void
fma_edges(
	const struct zfp_format *format,
	int mode)
{
	struct zfp_bits x;
	struct zfp_bits y;
	struct zfp_bits z;
	unsigned int kind;
	int precision;
	int target;
	int x_exponent;
	int round;

	/* Each round takes one case at an end of the range and one with a subnormal factor. */
	precision = (int)format->precision;
	for (round = 0; round < FMA_GROUP_ROUNDS; round++) {
		/* The weight the product is aimed at. */
		if ((round & 1) != 0)
			target = format->min_exponent - precision - 3 + (int)random_below((uint64_t)precision + 7U);
		else
			target = format->max_exponent - 3 + (int)random_below(5U);

		/* Two factors that share it. */
		x_exponent = target / 2 + (int)random_below(201U) - 100;
		x = random_value(format, x_exponent, x_exponent);
		y = random_value(format, target - x_exponent, target - x_exponent);

		/* A zero, an addend of about that weight, or any. */
		kind = (unsigned int)random_below(3U);
		if (kind == 0U)
			z = make_zero(format, (unsigned int)random_below(2U));
		else if (kind == 1U)
			z = random_value(format, target - precision - 3, target + precision + 3);
		else
			z = random_any(format);
		check_fma(format, mode, x, y, z, "edge");

		/* A subnormal factor with one near 1. */
		x = random_value(format, format->min_exponent - precision, format->min_exponent);
		y = random_value(format, -precision, precision);
		z = random_value(format, format->min_exponent - precision, format->min_exponent + 2);
		check_fma(format, mode, x, y, z, "subnormal");
	}
}

/*
 * One case of the sweep of special values.  An infinity is answered by the
 * rules of IEEE 754-2019 6.1 and 7.2, written here, and everything finite by
 * the oracle.
 */
static void
fma_special_case(
	const struct zfp_format *format,
	int mode,
	struct zfp_bits x,
	struct zfp_bits y,
	struct zfp_bits z)
{
	struct zfp_bits want;
	struct zfp_bits bad;
	struct zfp_bits other;
	unsigned int sign;
	unsigned int x_sign;
	unsigned int y_sign;
	unsigned int z_sign;
	int x_infinite;
	int y_infinite;
	int z_infinite;
	int x_zero;
	int y_zero;
	int invalid;

	/* The signs of the operands. */
	x_sign = sign_of(format, x);
	y_sign = sign_of(format, y);
	z_sign = sign_of(format, z);

	/* Which are infinities, compared with those of the builders. */
	other = make_infinity(format, x_sign);
	x_infinite = same_bits(x, other);
	other = make_infinity(format, y_sign);
	y_infinite = same_bits(y, other);
	other = make_infinity(format, z_sign);
	z_infinite = same_bits(z, other);

	/* Which factors are zeros. */
	other = make_zero(format, x_sign);
	x_zero = same_bits(x, other);
	other = make_zero(format, y_sign);
	y_zero = same_bits(y, other);

	/* Finite values. */
	if (!x_infinite && !y_infinite && !z_infinite) {
		check_fma(format, mode, x, y, z, "special");
		return;
	}

	/* An infinite factor, or only an infinite addend. */
	sign = x_sign ^ y_sign;
	invalid = 0;
	want = z;
	if (x_infinite || y_infinite) {
		/* The product is infinite, unless it meets a zero or the opposite infinity. */
		want = make_infinity(format, sign);
		if (x_zero || y_zero) {
			invalid = 1;
		} else if (z_infinite && z_sign != sign) {
			invalid = 1;
		}
	}

	/* A domain error gives the default NaN. */
	if (invalid) {
		bad = make_nan(format, 0U, 1, 0U);
		expect_fma(format, mode, x, y, z, bad, ZED_FE_INVALID, zed_edom, "special invalid");
		return;
	}
	expect_fma(format, mode, x, y, z, want, 0U, 0, "special infinite");
}

/* Every triple of zeros, small and large values and infinities. */
static void
fma_specials(
	const struct zfp_format *format,
	int mode)
{
	struct zfp_bits values[SPECIAL_COUNT];
	unsigned int first;
	unsigned int second;
	unsigned int third;
	unsigned int sign;

	/* The values, each with both signs. */
	for (sign = 0U; sign < 2U; sign++) {
		values[sign] = make_zero(format, sign);
		values[2U + sign] = make_integer(format, sign == 0U ? 1 : -1);
		values[4U + sign] = make_smallest(format, sign);
		values[6U + sign] = make_maximum(format, sign);
		values[8U + sign] = make_infinity(format, sign);
		values[10U + sign] = make_smallest_normal(format, sign);
	}
	/* Every triple of them. */
	for (first = 0U; first < SPECIAL_COUNT; first++) {
		for (second = 0U; second < SPECIAL_COUNT; second++) {
			for (third = 0U; third < SPECIAL_COUNT; third++)
				fma_special_case(format, mode, values[first], values[second], values[third]);
		}
	}
}

/* The rows written by hand, in the order nearest, toward zero, downward, upward. */
static void
fma_table(
	const struct zfp_format *format)
{
	struct fma_row rows[10];
	struct zfp_bits one;
	struct zfp_bits minus_one;
	struct zfp_bits two;
	struct zfp_bits zero;
	struct zfp_bits minus_zero;
	struct zfp_bits minimum;
	struct zfp_bits minus_minimum;
	struct zfp_bits maximum;
	struct zfp_bits minus_maximum;
	struct zfp_bits infinity;
	struct zfp_bits minus_infinity;
	struct zfp_bits above;
	struct zfp_bits below;
	struct zfp_bits tiny_difference;
	struct zfp_bits bad;
	mpz_t integer;
	unsigned int count;
	unsigned int index;
	int precision;
	int mode;
	int want_errno;

	/* The values of the rows. */
	precision = (int)format->precision;
	one = make_integer(format, 1);
	minus_one = make_integer(format, -1);
	two = make_integer(format, 2);
	zero = make_zero(format, 0U);
	minus_zero = make_zero(format, 1U);
	minimum = make_smallest(format, 0U);
	minus_minimum = make_smallest(format, 1U);
	maximum = make_maximum(format, 0U);
	minus_maximum = make_maximum(format, 1U);
	infinity = make_infinity(format, 0U);
	minus_infinity = make_infinity(format, 1U);
	bad = make_nan(format, 0U, 1, 0U);

	/* 1 + 2^(1-P) and 1 - 2^(1-P), whose product is 1 - 2^(2-2P). */
	mpz_init(integer);
	mpz_ui_pow_ui(integer, 2U, (unsigned long)(precision - 1));
	mpz_add_ui(integer, integer, 1U);
	above = make_scaled(format, 0U, integer, 1 - precision);
	mpz_sub_ui(integer, integer, 2U);
	below = make_scaled(format, 0U, integer, 1 - precision);
	mpz_clear(integer);
	tiny_difference = make_power(format, 1U, 2 - 2 * precision);

	/* 1 * 1 - 1 cancels exactly: the sign of the zero follows the direction. */
	count = 0U;
	rows[count].name = "1*1-1";
	rows[count].x = one;
	rows[count].y = one;
	rows[count].z = minus_one;
	rows[count].want[ZFP_ROUND_NEAREST] = zero;
	rows[count].want[ZFP_ROUND_TOWARDZERO] = zero;
	rows[count].want[ZFP_ROUND_DOWNWARD] = minus_zero;
	rows[count].want[ZFP_ROUND_UPWARD] = zero;
	rows[count].exceptions = 0U;
	rows[count].range_or_domain = NO_ERRNO;
	count++;

	/* A positive zero product and a negative zero addend do the same. */
	rows[count] = rows[0];
	rows[count].name = "+0*1-0";
	rows[count].x = zero;
	rows[count].z = minus_zero;
	count++;

	/* Two negative zeros stay negative. */
	rows[count].name = "-0*1-0";
	rows[count].x = minus_zero;
	rows[count].y = one;
	rows[count].z = minus_zero;
	for (mode = 0; mode < ZFP_MODES; mode++)
		rows[count].want[mode] = minus_zero;
	rows[count].exceptions = 0U;
	rows[count].range_or_domain = NO_ERRNO;
	count++;

	/* A product far below the range keeps its sign. */
	rows[count].name = "-MIN*MIN+0";
	rows[count].x = minus_minimum;
	rows[count].y = minimum;
	rows[count].z = zero;
	rows[count].want[ZFP_ROUND_NEAREST] = minus_zero;
	rows[count].want[ZFP_ROUND_TOWARDZERO] = minus_zero;
	rows[count].want[ZFP_ROUND_DOWNWARD] = minus_minimum;
	rows[count].want[ZFP_ROUND_UPWARD] = minus_zero;
	rows[count].exceptions = ZED_FE_UNDERFLOW | ZED_FE_INEXACT;
	rows[count].range_or_domain = RANGE_ERRNO;
	count++;

	/* The low half of the product is all that is left. */
	rows[count].name = "(1+e)(1-e)-1";
	rows[count].x = above;
	rows[count].y = below;
	rows[count].z = minus_one;
	for (mode = 0; mode < ZFP_MODES; mode++)
		rows[count].want[mode] = tiny_difference;
	rows[count].exceptions = 0U;
	rows[count].range_or_domain = NO_ERRNO;
	count++;

	/* The two domain errors. */
	rows[count].name = "inf*0+1";
	rows[count].x = infinity;
	rows[count].y = zero;
	rows[count].z = one;
	for (mode = 0; mode < ZFP_MODES; mode++)
		rows[count].want[mode] = bad;
	rows[count].exceptions = ZED_FE_INVALID;
	rows[count].range_or_domain = DOMAIN_ERRNO;
	count++;

	rows[count] = rows[count - 1U];
	rows[count].name = "inf*1-inf";
	rows[count].y = one;
	rows[count].z = minus_infinity;
	count++;

	/* A quiet NaN addend hides the domain error. */
	rows[count].name = "inf*0+qNaN";
	rows[count].x = infinity;
	rows[count].y = zero;
	rows[count].z = make_nan(format, 1U, 1, 0x1234U);
	for (mode = 0; mode < ZFP_MODES; mode++)
		rows[count].want[mode] = rows[count].z;
	rows[count].exceptions = 0U;
	rows[count].range_or_domain = NO_ERRNO;
	count++;

	/* A product past the range is still finite before an infinity, or after MAX is taken away. */
	rows[count].name = "MAX*2-inf";
	rows[count].x = maximum;
	rows[count].y = two;
	rows[count].z = minus_infinity;
	for (mode = 0; mode < ZFP_MODES; mode++)
		rows[count].want[mode] = minus_infinity;
	rows[count].exceptions = 0U;
	rows[count].range_or_domain = NO_ERRNO;
	count++;

	rows[count] = rows[count - 1U];
	rows[count].name = "MAX*2-MAX";
	rows[count].z = minus_maximum;
	for (mode = 0; mode < ZFP_MODES; mode++)
		rows[count].want[mode] = maximum;
	count++;

	/* The largest significand squared, less a power of two, leaves a tie. */
	above = make_value(format, 0U, 0, precision == 64 ? 0U : 0x1ffffffffffffU, UINT64_MAX);
	below = make_power(format, 1U, 2);
	for (mode = 0; mode < ZFP_MODES; mode++)
		check_fma(format, mode, above, above, below, "square below a power of two");

	/* Runs every row in every direction. */
	for (index = 0U; index < count; index++) {
		want_errno = 0;
		if (rows[index].range_or_domain == DOMAIN_ERRNO)
			want_errno = zed_edom;
		if (rows[index].range_or_domain == RANGE_ERRNO)
			want_errno = zed_erange;
		for (mode = 0; mode < ZFP_MODES; mode++) {
			expect_fma(format, mode, rows[index].x, rows[index].y, rows[index].z, rows[index].want[mode],
			    rows[index].exceptions, want_errno, rows[index].name);
		}
	}
}

/* NaN operands: the first one, quieted, and FE_INVALID for a signaling one. */
static void
fma_nans(
	const struct zfp_format *format,
	int mode)
{
	struct zfp_bits one;
	struct zfp_bits first;
	struct zfp_bits second;
	struct zfp_bits third;
	struct zfp_bits signaling;
	struct zfp_bits quieted;

	/* One finite value and NaNs that can be told apart. */
	one = make_integer(format, 1);
	first = make_nan(format, 1U, 1, 11U);
	second = make_nan(format, 0U, 1, 22U);
	third = make_nan(format, 0U, 1, 33U);
	signaling = make_nan(format, 1U, 0, 44U);
	quieted = make_nan(format, 1U, 1, 44U);

	/* The three functions, with the NaN in each place. */
	expect_fma(format, mode, first, second, third, first, 0U, 0, "x NaN");
	expect_fma(format, mode, one, second, third, second, 0U, 0, "y NaN");
	expect_fma(format, mode, one, one, third, third, 0U, 0, "z NaN");
	expect_fma(format, mode, one, signaling, one, quieted, ZED_FE_INVALID, 0, "y signaling");
	expect_fma(format, mode, first, one, signaling, first, ZED_FE_INVALID, 0, "z signaling");
	expect_sqrt(format, mode, first, first, 0U, 0, "quiet");
	expect_sqrt(format, mode, signaling, quieted, ZED_FE_INVALID, 0, "signaling");
	expect_fdim(format, mode, first, second, first, 0U, 0, "x NaN");
	expect_fdim(format, mode, one, second, second, 0U, 0, "y NaN");
	expect_fdim(format, mode, one, signaling, quieted, ZED_FE_INVALID, 0, "signaling");
}

/* Positive values over the whole range, subnormal ones and both parities of the exponent. */
static void
sqrt_random(
	const struct zfp_format *format,
	int mode)
{
	struct zfp_bits x;
	int round;
	int lowest;

	/* Each round takes one value, made positive. */
	lowest = format->min_exponent - (int)format->precision;
	for (round = 0; round < SQRT_RANDOM_ROUNDS; round++) {
		/* Half of them near 1 or among the subnormal values, the rest anywhere. */
		if (round % 4 == 0)
			x = random_value(format, -4, 4);
		else if (round % 4 == 1)
			x = random_value(format, lowest, format->min_exponent + 1);
		else
			x = random_value(format, lowest, format->max_exponent);

		/* A square root needs a value that is not negative. */
		if (sign_of(format, x) != 0U)
			x = negate(format, x);
		check_sqrt(format, mode, x, "random");
	}
}

/* Exact squares of integers, and their neighbours. */
static void
sqrt_squares(
	const struct zfp_format *format,
	int mode)
{
	struct zfp_bits x;
	struct zfp_bits root;
	struct zfp_bits near;
	mpz_t integer;
	mpz_t square;
	uint64_t k;
	unsigned int width;
	int scale;
	int round;

	/* Each round takes one integer and its square. */
	mpz_init(integer);
	mpz_init(square);
	for (round = 0; round < SQRT_SQUARE_ROUNDS; round++) {
		/* k below 2^(P / 2), of any length, and an even power of two. */
		width = 1U + (unsigned int)random_below(format->precision / 2U);
		k = random_64() >> (64U - width);
		if (k == 0U)
			k = 1U;

		/* Half of them are integers, the others scaled. */
		scale = (int)random_below(8001U) - 4000;
		if (round % 2 == 0)
			scale = 0;

		/* The square and its root, from GMP. */
		mpz_set_ui(integer, (unsigned long)k);
		mpz_mul(square, integer, integer);
		x = make_scaled(format, 0U, square, 2 * scale);
		root = make_scaled(format, 0U, integer, scale);

		/* The square has its root exactly. */
		expect_sqrt(format, mode, x, root, 0U, 0, "square");

		/* Its neighbours do not. */
		near = step_magnitude(format, x, 1);
		check_sqrt(format, mode, near, "square up");
		near = step_magnitude(format, x, 0);
		check_sqrt(format, mode, near, "square down");
	}
	mpz_clear(square);
	mpz_clear(integer);
}

/* Special operands of sqrt, the ends of the range and sqrt(2). */
static void
sqrt_table(
	const struct zfp_format *format,
	int mode)
{
	struct zfp_bits bad;
	struct zfp_bits two;
	struct zfp_bits root;
	struct zfp_bits x;
	unsigned int sign;

	/* The zeros are their own roots. */
	bad = make_nan(format, 0U, 1, 0U);
	for (sign = 0U; sign < 2U; sign++) {
		x = make_zero(format, sign);
		expect_sqrt(format, mode, x, x, 0U, 0, "zero");
	}
	/* So is +infinity, and every negative value is a domain error. */
	x = make_infinity(format, 0U);
	expect_sqrt(format, mode, x, x, 0U, 0, "+inf");
	x = make_infinity(format, 1U);
	expect_sqrt(format, mode, x, bad, ZED_FE_INVALID, zed_edom, "-inf");
	x = make_integer(format, -1);
	expect_sqrt(format, mode, x, bad, ZED_FE_INVALID, zed_edom, "-1");
	x = make_smallest(format, 1U);
	expect_sqrt(format, mode, x, bad, ZED_FE_INVALID, zed_edom, "-MIN");

	/* The ends of the range and 2, by the oracle. */
	x = make_smallest(format, 0U);
	check_sqrt(format, mode, x, "MIN");
	x = make_smallest_normal(format, 0U);
	check_sqrt(format, mode, x, "smallest normal");
	x = make_maximum(format, 0U);
	check_sqrt(format, mode, x, "MAX");
	two = make_integer(format, 2);
	check_sqrt(format, mode, two, "2");

	/* sqrt(2) to nearest, written out. */
	if (mode != ZFP_ROUND_NEAREST)
		return;
	if (format->precision == 64U)
		root = make_bits(0x3fffU, 0xb504f333f9de6484U);
	else
		root = make_bits(0x3fff6a09e667f3bcU, 0xc908b2fb1366ea95U);
	expect_sqrt(format, mode, two, root, ZED_FE_INEXACT, 0, "sqrt(2)");
}

/* Pairs from the whole range, close pairs and equal ones. */
static void
fdim_random(
	const struct zfp_format *format,
	int mode)
{
	struct zfp_bits x;
	struct zfp_bits y;
	struct zfp_bits infinity;
	struct zfp_bits zero;
	int round;
	unsigned int steps;
	unsigned int step;
	int up;
	int ended;

	/* Each round takes a random pair, a close one and one near the top. */
	for (round = 0; round < FDIM_ROUNDS; round++) {
		x = random_any(format);
		y = random_any(format);
		check_fdim(format, mode, x, y, "random");
		check_fdim(format, mode, x, x, "equal");

		/* A neighbour of x, a few units away; the walk ends at a zero or an infinity. */
		up = (int)random_below(2U);
		steps = 1U + (unsigned int)random_below(3U);
		y = x;
		ended = 0;
		for (step = 0U; step < steps && !ended; step++) {
			y = step_magnitude(format, y, up);
			infinity = make_infinity(format, sign_of(format, y));
			zero = make_zero(format, sign_of(format, y));
			ended = same_bits(y, infinity);
			if (!ended)
				ended = same_bits(y, zero);
		}

		/* Both orders of the pair. */
		if (!ended) {
			check_fdim(format, mode, x, y, "close");
			check_fdim(format, mode, y, x, "close reversed");
		}

		/* Opposite signs near the top, where the sum overflows. */
		x = random_value(format, format->max_exponent - 1, format->max_exponent);
		y = random_value(format, format->max_exponent - (int)format->precision - 3, format->max_exponent);
		check_fdim(format, mode, x, y, "top");
	}
}

/* The pairs written by hand. */
static void
fdim_table(
	const struct zfp_format *format,
	int mode)
{
	struct zfp_bits one;
	struct zfp_bits three;
	struct zfp_bits two;
	struct zfp_bits minus_one;
	struct zfp_bits zero;
	struct zfp_bits minus_zero;
	struct zfp_bits maximum;
	struct zfp_bits minus_maximum;
	struct zfp_bits infinity;
	struct zfp_bits minus_infinity;
	struct zfp_bits minimum;
	struct zfp_bits triple;
	struct zfp_bits double_minimum;
	struct zfp_bits over;

	/* The values of the pairs. */
	one = make_integer(format, 1);
	two = make_integer(format, 2);
	three = make_integer(format, 3);
	minus_one = make_integer(format, -1);
	zero = make_zero(format, 0U);
	minus_zero = make_zero(format, 1U);
	maximum = make_maximum(format, 0U);
	minus_maximum = make_maximum(format, 1U);
	infinity = make_infinity(format, 0U);
	minus_infinity = make_infinity(format, 1U);
	minimum = make_smallest(format, 0U);
	triple = make_value(format, 0U, format->min_exponent, 0U, 3U);
	double_minimum = make_value(format, 0U, format->min_exponent, 0U, 2U);

	/* Small integers. */
	expect_fdim(format, mode, three, one, two, 0U, 0, "(3,1)");
	expect_fdim(format, mode, one, three, zero, 0U, 0, "(1,3)");

	/* 2 * MAX overflows: to the infinity when the direction moves away from 0. */
	over = infinity;
	if (mode == ZFP_ROUND_TOWARDZERO || mode == ZFP_ROUND_DOWNWARD)
		over = maximum;
	expect_fdim(format, mode, maximum, minus_maximum, over, ZED_FE_OVERFLOW | ZED_FE_INEXACT, zed_erange, "(MAX,-MAX)");
	expect_fdim(format, mode, minus_maximum, maximum, zero, 0U, 0, "(-MAX,MAX)");

	/* The infinities. */
	expect_fdim(format, mode, infinity, infinity, zero, 0U, 0, "(inf,inf)");
	expect_fdim(format, mode, minus_infinity, minus_infinity, zero, 0U, 0, "(-inf,-inf)");
	expect_fdim(format, mode, one, minus_infinity, infinity, 0U, 0, "(1,-inf)");
	expect_fdim(format, mode, minus_infinity, one, zero, 0U, 0, "(-inf,1)");
	expect_fdim(format, mode, infinity, one, infinity, 0U, 0, "(inf,1)");
	expect_fdim(format, mode, one, infinity, zero, 0U, 0, "(1,inf)");
	expect_fdim(format, mode, infinity, minus_infinity, infinity, 0U, 0, "(inf,-inf)");

	/* A subnormal difference, and the signs of zeros. */
	expect_fdim(format, mode, triple, minimum, double_minimum, 0U, 0, "(3MIN,MIN)");
	expect_fdim(format, mode, zero, minus_zero, zero, 0U, 0, "(+0,-0)");
	expect_fdim(format, mode, minus_zero, zero, zero, 0U, 0, "(-0,+0)");
	expect_fdim(format, mode, zero, minus_one, one, 0U, 0, "(0,-1)");
	expect_fdim(format, mode, minus_zero, minus_one, one, 0U, 0, "(-0,-1)");
	expect_fdim(format, mode, one, zero, one, 0U, 0, "(1,0)");
	expect_fdim(format, mode, one, minus_zero, one, 0U, 0, "(1,-0)");
	expect_fdim(format, mode, minus_one, zero, zero, 0U, 0, "(-1,0)");
}

/* The x87 encodings with an unusual leading bit. */
static void
x87_encodings(
	int mode)
{
	const struct zfp_format *format;
	struct zfp_bits pseudo;
	struct zfp_bits canonical;
	struct zfp_bits unnormal;
	struct oracle_value root;
	struct zfp_bits bad;
	struct zfp_bits one;
	struct zfp_bits zero;

	/* The encodings, written out. */
	format = &zfp_x87_extended;
	pseudo = make_bits(0U, 0x8000000000000001U);
	canonical = make_bits(1U, 0x8000000000000001U);
	unnormal = make_bits(0x3fffU, 0x4000000000000000U);
	bad = make_nan(format, 0U, 1, 0U);
	one = make_integer(format, 1);
	zero = make_zero(format, 0U);

	/* A pseudo-denormal is read as its value and written back canonical. */
	expect_fma(format, mode, zero, one, pseudo, canonical, 0U, 0, "pseudo-denormal addend");
	expect_fdim(format, mode, pseudo, zero, canonical, 0U, 0, "pseudo-denormal x");

	/* The same value in every other place. */
	expect_fma(format, mode, pseudo, one, zero, canonical, 0U, 0, "pseudo-denormal x");
	expect_fma(format, mode, one, pseudo, zero, canonical, 0U, 0, "pseudo-denormal y");
	expect_fdim(format, mode, zero, make_bits(0x8000U, 0x8000000000000001U), canonical, 0U, 0, "pseudo-denormal y");
	root = oracle_sqrt(format, mode, canonical);
	expect_sqrt(format, mode, pseudo, root.bits, ZED_FE_INEXACT, 0, "pseudo-denormal");

	/* An encoding the processor refuses is a signaling NaN. */
	expect_fma(format, mode, unnormal, one, one, bad, ZED_FE_INVALID, 0, "unnormal");
	expect_sqrt(format, mode, unnormal, bad, ZED_FE_INVALID, 0, "unnormal");
	expect_fdim(format, mode, one, unnormal, bad, ZED_FE_INVALID, 0, "unnormal");
}
