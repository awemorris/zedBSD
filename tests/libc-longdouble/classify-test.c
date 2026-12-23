/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The classification, sign, exponent and neighbour functions of
 * long-double-classify.c, for both long formats.
 *
 * The expected values are written from the rules of long-double-core.h for a
 * table of special operands, and come from MPFR and GMP for random ones.  The
 * neighbour of a value is checked by the property that no value of the format
 * lies between the two, on the encodings read as GMP integers.
 */

#include <limits.h>
#include <stdint.h>

#include "tests/libc-longdouble/testlib.h"
#include "src/libc/math/long-double-core.h"

/* How many random operands the exact functions of one operand are given. */
#define RANDOM_ROUNDS 50000

/* How many random scalings each direction of each format is given. */
#define SCALE_ROUNDS 50000

/* How many random pairs the comparisons and the neighbours are given. */
#define PAIR_ROUNDS 20000

/* The payload of the NaNs of the table. */
#define NAN_PAYLOAD 5U

/* The most special operands a format has. */
#define OPERAND_MAXIMUM 40U

/* The bits an operand is loaded into: more than any P. */
#define VALUE_PRECISION 256

/* What kind of operand a row of the table is, named by the test itself. */
enum operand_category {
	CATEGORY_ZERO,
	CATEGORY_SUBNORMAL,
	CATEGORY_NORMAL,
	CATEGORY_INFINITE,
	CATEGORY_QUIET,
	CATEGORY_SIGNALING,
	CATEGORY_INVALID
};

/*
 * One special operand of a format and what is known about it without the code
 * under test.  A number also has its exponent, its fraction in [0.5, 1) and
 * its canonical encoding, which only differs for a pseudo-denormal.
 */
struct operand {
	const char *name;
	struct zfp_bits bits;
	struct zfp_bits canonical;
	struct zfp_bits fraction;
	enum operand_category category;
	unsigned int sign;
	int exponent;
};

/* The special operands of one format, built when the format is tested. */
static struct operand operands[OPERAND_MAXIMUM];
static unsigned int operand_count;

static void add_special(const char *name, struct zfp_bits bits, enum operand_category category, unsigned int sign);
static void add_number(const struct zfp_format *format, const char *name, struct zfp_bits bits, enum operand_category category, unsigned int sign, int exponent, uint64_t high, uint64_t low);
static void build_operands(const struct zfp_format *format);
static struct zfp_bits with_sign(const struct zfp_format *format, struct zfp_bits bits, unsigned int sign);
static int is_nan_operand(const struct operand *operand);
static unsigned int nan_exceptions(const struct operand *operand);
static struct zfp_bits quieted(const struct zfp_format *format, const struct operand *operand);
static int leading_weight(const struct zfp_format *format, struct zfp_bits bits);
static void check_one_operand(const struct zfp_format *format, const struct operand *x);
static void check_exponent_functions(const struct zfp_format *format, const struct operand *x);
static void check_scale_operand(const struct zfp_format *format, const struct operand *x);
static void check_modf_operand(const struct zfp_format *format, const struct operand *x);
static void check_extreme_pair(const struct zfp_format *format, const struct operand *x, const struct operand *y);
static void check_next_pair(const struct zfp_format *format, const struct operand *x, const struct operand *y);
static void check_table(const struct zfp_format *format);
static void decode(const struct zfp_format *format, struct zfp_bits bits, mpz_ptr significand, mpz_ptr magnitude, unsigned int *sign, unsigned int *field);
static void check_neighbour(const struct zfp_format *format, struct zfp_bits x, struct zfp_bits y, struct zfp_bits got);
static void check_random_signs(const struct zfp_format *format);
static void check_random_frexp(const struct zfp_format *format);
static void check_random_scale(const struct zfp_format *format);
static void check_far_scale(const struct zfp_format *format);
static void check_random_exponent(const struct zfp_format *format);
static void check_random_modf(const struct zfp_format *format);
static void check_modf_samples(const struct zfp_format *format);
static void check_random_extremes(const struct zfp_format *format);
static void check_random_next(const struct zfp_format *format);
static void check_next_row(const struct zfp_format *format, const char *name, struct zfp_bits x, struct zfp_bits y, struct zfp_bits want, unsigned int status);
static void check_next_table_x87(void);
static void check_next_table_binary128(void);

/*
 * Runs every group of checks with both long formats.
 */
int
main(void)
{
	unsigned int number;
	int status;

	/* Prepares the oracle. */
	test_start("classify");

	/* The x87 format and binary128. */
	for (number = 0U; number < 2U; number++) {
		check_table(long_formats[number]);
		check_random_signs(long_formats[number]);
		check_random_frexp(long_formats[number]);
		check_random_scale(long_formats[number]);
		check_far_scale(long_formats[number]);
		check_random_exponent(long_formats[number]);
		check_random_modf(long_formats[number]);
		check_modf_samples(long_formats[number]);
		check_random_extremes(long_formats[number]);
		check_random_next(long_formats[number]);
	}

	/* The hand values of the neighbours, which are written per format. */
	check_next_table_x87();
	check_next_table_binary128();

	/* The counts. */
	status = test_finish();
	return status;
}

/* Adds an operand that is not a number to the table. */
static void
add_special(
	const char *name,
	struct zfp_bits bits,
	enum operand_category category,
	unsigned int sign)
{
	struct operand *operand;

	/* Records the row; a special operand has no exponent. */
	operand = &operands[operand_count];
	operand->name = name;
	operand->bits = bits;
	operand->canonical = bits;
	operand->fraction = bits;
	operand->category = category;
	operand->sign = sign;
	operand->exponent = 0;
	operand_count++;
}

/* Adds a number to the table; high and low are its significand with bit P - 1 set. */
static void
add_number(
	const struct zfp_format *format,
	const char *name,
	struct zfp_bits bits,
	enum operand_category category,
	unsigned int sign,
	int exponent,
	uint64_t high,
	uint64_t low)
{
	struct operand *operand;

	/* Records the row with the values its definition gives. */
	operand = &operands[operand_count];
	operand->name = name;
	operand->bits = bits;
	operand->canonical = bits;
	operand->fraction = make_value(format, sign, -1, high, low);
	operand->category = category;
	operand->sign = sign;
	operand->exponent = exponent;
	operand_count++;
}

/* Fills the table with the special operands of a format, with both signs. */
static void
build_operands(
	const struct zfp_format *format)
{
	uint64_t lead_high;
	uint64_t lead_low;
	uint64_t all_high;
	uint64_t all_low;
	uint64_t most_high;
	uint64_t most_low;
	struct zfp_bits bits;
	unsigned int sign;
	int emin;
	int smallest;

	/* The significands with the leading bit: alone, all ones, and all but the last. */
	if (format->precision == 64U) {
		lead_high = 0U;
		lead_low = UINT64_C(1) << 63;
		all_high = 0U;
		all_low = UINT64_MAX;
		most_high = 0U;
		most_low = UINT64_MAX - 1U;
	} else {
		lead_high = UINT64_C(1) << 48;
		lead_low = 0U;
		all_high = (UINT64_C(1) << 49) - 1U;
		all_low = UINT64_MAX;
		most_high = (UINT64_C(1) << 49) - 1U;
		most_low = UINT64_MAX - 1U;
	}
	emin = format->min_exponent;
	smallest = emin - (int)format->precision + 1;

	/* Every value in both signs. */
	operand_count = 0U;
	for (sign = 0U; sign < 2U; sign++) {
		bits = make_zero(format, sign);
		add_special("zero", bits, CATEGORY_ZERO, sign);
		bits = make_infinity(format, sign);
		add_special("infinity", bits, CATEGORY_INFINITE, sign);
		bits = make_nan(format, sign, 1, NAN_PAYLOAD);
		add_special("qnan", bits, CATEGORY_QUIET, sign);
		bits = make_nan(format, sign, 0, NAN_PAYLOAD);
		add_special("snan", bits, CATEGORY_SIGNALING, sign);

		/* The numbers at the ends of the ranges and one. */
		bits = make_smallest(format, sign);
		add_number(format, "smallest", bits, CATEGORY_SUBNORMAL, sign, smallest, lead_high, lead_low);
		if (format->precision == 64U)
			bits = make_value(format, sign, emin, 0U, (UINT64_C(1) << 63) - 1U);
		else
			bits = make_value(format, sign, emin, (UINT64_C(1) << 48) - 1U, UINT64_MAX);
		add_number(format, "largest subnormal", bits, CATEGORY_SUBNORMAL, sign, emin - 1, most_high, most_low);
		bits = make_smallest_normal(format, sign);
		add_number(format, "smallest normal", bits, CATEGORY_NORMAL, sign, emin, lead_high, lead_low);
		bits = make_integer(format, 1);
		bits = with_sign(format, bits, sign);
		add_number(format, "one", bits, CATEGORY_NORMAL, sign, 0, lead_high, lead_low);
		bits = make_maximum(format, sign);
		add_number(format, "maximum", bits, CATEGORY_NORMAL, sign, format->max_exponent, all_high, all_low);

		/* The encodings only the x87 format has. */
		if (format->precision != 64U)
			continue;
		bits = make_bits(((uint64_t)sign << 15) | 0x7fffU, 0U);
		add_special("pseudo-infinity", bits, CATEGORY_INVALID, sign);
		bits = make_bits(((uint64_t)sign << 15) | 0x7fffU, UINT64_C(0x4000000000000001));
		add_special("pseudo-nan", bits, CATEGORY_INVALID, sign);
		bits = make_bits(((uint64_t)sign << 15) | 0x3fffU, UINT64_C(0x4000000000000000));
		add_special("unnormal", bits, CATEGORY_INVALID, sign);
		bits = make_bits(((uint64_t)sign << 15) | 0x3fffU, 0U);
		add_special("unnormal zero", bits, CATEGORY_INVALID, sign);

		/* A pseudo-denormal reads as the normal value of field 1. */
		bits = make_bits((uint64_t)sign << 15, UINT64_C(0x8000000000000000));
		add_number(format, "pseudo-denormal", bits, CATEGORY_NORMAL, sign, emin, 0U, UINT64_C(0x8000000000000000));
		operands[operand_count - 1U].canonical = make_bits(((uint64_t)sign << 15) | 1U, UINT64_C(0x8000000000000000));
		bits = make_bits((uint64_t)sign << 15, UINT64_C(0x8000000000000001));
		add_number(format, "pseudo-denormal 1", bits, CATEGORY_NORMAL, sign, emin, 0U, UINT64_C(0x8000000000000001));
		operands[operand_count - 1U].canonical = make_bits(((uint64_t)sign << 15) | 1U, UINT64_C(0x8000000000000001));
	}
}

/* Returns an encoding with the sign bit set to sign. */
static struct zfp_bits
with_sign(
	const struct zfp_format *format,
	struct zfp_bits bits,
	unsigned int sign)
{
	unsigned int position;

	/* The sign is bit 15 of the x87 high word and bit 63 of binary128's. */
	position = 63U;
	if (format->precision == 64U)
		position = 15U;

	/* Replaces that bit alone. */
	bits.high &= ~(UINT64_C(1) << position);
	bits.high |= (uint64_t)sign << position;
	return bits;
}

/* Reports whether an operand of the table is no number. */
static int
is_nan_operand(
	const struct operand *operand)
{
	/* The NaNs and the refused encodings. */
	if (operand->category == CATEGORY_QUIET)
		return 1;
	if (operand->category == CATEGORY_SIGNALING)
		return 1;
	if (operand->category == CATEGORY_INVALID)
		return 1;

	/* A value. */
	return 0;
}

/* Returns the exceptions a NaN operand raises. */
static unsigned int
nan_exceptions(
	const struct operand *operand)
{
	/* A signaling NaN and a refused encoding are invalid. */
	if (operand->category == CATEGORY_SIGNALING)
		return ZED_FE_INVALID;
	if (operand->category == CATEGORY_INVALID)
		return ZED_FE_INVALID;

	/* A quiet NaN raises nothing. */
	return 0U;
}

/* Returns the NaN result a NaN operand gives. */
static struct zfp_bits
quieted(
	const struct zfp_format *format,
	const struct operand *operand)
{
	struct zfp_bits result;

	/* A refused encoding has no payload; a NaN keeps its own and becomes quiet. */
	if (operand->category == CATEGORY_INVALID)
		result = make_nan(format, 0U, 1, 0U);
	else
		result = make_nan(format, operand->sign, 1, NAN_PAYLOAD);
	return result;
}

/* Returns the weight of the leading bit of a finite value that is not 0, by MPFR. */
static int
leading_weight(
	const struct zfp_format *format,
	struct zfp_bits bits)
{
	mpfr_t value;
	int weight;

	/* MPFR's significand is below 1, so its exponent is one more than the weight. */
	mpfr_init2(value, VALUE_PRECISION);
	oracle_load(value, format, bits);
	weight = (int)mpfr_get_exp(value) - 1;
	mpfr_clear(value);
	return weight;
}

/* Checks the classification, sign and frexp functions with one operand. */
static void
check_one_operand(
	const struct zfp_format *format,
	const struct operand *x)
{
	struct zfp_bits got;
	struct zfp_bits want;
	unsigned int sign;
	int exponent;
	int category;
	int want_category;
	int want_exponent;
	int is_nan;

	/* Whether the operand takes the NaN path of the functions. */
	is_nan = is_nan_operand(x);

	/* The class of the value, which raises nothing for any operand. */
	want_category = zed_fp_nan;
	if (x->category == CATEGORY_ZERO)
		want_category = zed_fp_zero;
	if (x->category == CATEGORY_SUBNORMAL)
		want_category = zed_fp_subnormal;
	if (x->category == CATEGORY_NORMAL)
		want_category = zed_fp_normal;
	if (x->category == CATEGORY_INFINITE)
		want_category = zed_fp_infinite;
	zed_reset();
	category = __libm_ld_fpclassify(format, x->bits);
	check(category == want_category, "fpclassify %s, %s, sign %u: %d, want %d", x->name, format_name(format), x->sign, category, want_category);
	check_report(0U, 0, "fpclassify report %s, %s", x->name, format_name(format));

	/* The sign bit, and the two functions that only move it. */
	zed_reset();
	sign = __libm_ld_signbit(format, x->bits);
	check(sign == x->sign, "signbit %s, %s, sign %u: %u", x->name, format_name(format), x->sign, sign);
	got = __libm_ld_fabs(format, x->bits);
	want = with_sign(format, x->bits, 0U);
	check_bits(got, want, "fabs %s, %s, sign %u", x->name, format_name(format), x->sign);
	check_report(0U, 0, "signbit and fabs report %s, %s", x->name, format_name(format));

	/* frexp: a number splits, a zero and an infinity stay, a NaN propagates. */
	want = x->bits;
	want_exponent = 0;
	if (x->category == CATEGORY_SUBNORMAL || x->category == CATEGORY_NORMAL) {
		want = x->fraction;
		want_exponent = x->exponent + 1;
	}
	if (is_nan)
		want = quieted(format, x);
	exponent = 12345;
	zed_reset();
	got = __libm_ld_frexp(format, x->bits, &exponent);
	check_bits(got, want, "frexp %s, %s, sign %u", x->name, format_name(format), x->sign);
	check(exponent == want_exponent, "frexp exponent %s, %s, sign %u: %d, want %d", x->name, format_name(format), x->sign, exponent, want_exponent);
	check_report(nan_exceptions(x), 0, "frexp report %s, %s, sign %u", x->name, format_name(format), x->sign);
}

/* Checks logb and ilogb with one operand. */
static void
check_exponent_functions(
	const struct zfp_format *format,
	const struct operand *x)
{
	struct zfp_bits got;
	struct zfp_bits want;
	unsigned int exceptions;
	int want_errno;
	int got_int;
	int want_int;
	int is_nan;

	/* Whether the operand takes the NaN path of the functions. */
	is_nan = is_nan_operand(x);

	/* logb: the exponent as a value; a zero is a pole. */
	exceptions = 0U;
	want_errno = 0;
	if (x->category == CATEGORY_ZERO) {
		want = make_infinity(format, 1U);
		exceptions = ZED_FE_DIVBYZERO;
		want_errno = zed_erange;
	} else if (x->category == CATEGORY_INFINITE) {
		want = make_infinity(format, 0U);
	} else if (is_nan) {
		want = quieted(format, x);
		exceptions = nan_exceptions(x);
	} else {
		want = make_integer(format, x->exponent);
	}
	zed_reset();
	got = __libm_ld_logb(format, x->bits);
	check_bits(got, want, "logb %s, %s, sign %u", x->name, format_name(format), x->sign);
	check_report(exceptions, want_errno, "logb report %s, %s, sign %u", x->name, format_name(format), x->sign);

	/* ilogb: every operand without an exponent is a domain error, a quiet NaN too. */
	exceptions = ZED_FE_INVALID;
	want_errno = zed_edom;
	if (x->category == CATEGORY_ZERO) {
		want_int = zed_fp_ilogb0;
	} else if (x->category == CATEGORY_INFINITE) {
		want_int = INT_MAX;
	} else if (is_nan) {
		want_int = zed_fp_ilogbnan;
	} else {
		want_int = x->exponent;
		exceptions = 0U;
		want_errno = 0;
	}
	zed_reset();
	got_int = __libm_ld_ilogb(format, x->bits);
	check(got_int == want_int, "ilogb %s, %s, sign %u: %d, want %d", x->name, format_name(format), x->sign, got_int, want_int);
	check_report(exceptions, want_errno, "ilogb report %s, %s, sign %u", x->name, format_name(format), x->sign);
}

/* Checks the scaling of one operand by small distances in every direction. */
static void
check_scale_operand(
	const struct zfp_format *format,
	const struct operand *x)
{
	static const int64_t distances[] = { 0, 1, -1, 100, -100 };
	struct oracle_value value;
	struct zfp_bits got;
	struct zfp_bits want;
	unsigned int exceptions;
	unsigned int index;
	int want_errno;
	int mode;
	int is_nan;

	/* Whether the operand takes the NaN path of the function. */
	is_nan = is_nan_operand(x);

	/* Every distance in every direction. */
	for (index = 0U; index < sizeof(distances) / sizeof(distances[0]); index++) {
		for (mode = 0; mode < ZFP_MODES; mode++) {
			/* A zero and an infinity stay, a NaN propagates, a number scales. */
			want = x->bits;
			exceptions = 0U;
			want_errno = 0;
			if (is_nan) {
				want = quieted(format, x);
				exceptions = nan_exceptions(x);
			} else if (x->category == CATEGORY_SUBNORMAL || x->category == CATEGORY_NORMAL) {
				value = oracle_scale(format, mode, x->bits, distances[index]);
				want = value.bits;
				exceptions = exceptions_of(value.status);
				want_errno = errno_of(value.status);
			}
			zed_reset();
			got = __libm_ld_scale(format, mode, x->bits, distances[index]);
			check_bits(got, want, "scale %s, %s, sign %u, %s, n %lld", x->name, format_name(format), x->sign, mode_name(mode), (long long)distances[index]);
			check_report(exceptions, want_errno, "scale report %s, %s, sign %u, %s, n %lld", x->name, format_name(format), x->sign, mode_name(mode), (long long)distances[index]);
		}
	}
}

/* Checks modf with one operand. */
static void
check_modf_operand(
	const struct zfp_format *format,
	const struct operand *x)
{
	struct zfp_bits got;
	struct zfp_bits got_integral;
	struct zfp_bits want;
	struct zfp_bits want_integral;
	unsigned int exceptions;
	int is_nan;

	/* Whether the operand takes the NaN path of the function. */
	is_nan = is_nan_operand(x);

	/* The two parts by the rules for each kind of operand. */
	exceptions = 0U;
	if (x->category == CATEGORY_ZERO) {
		want = x->bits;
		want_integral = x->bits;
	} else if (x->category == CATEGORY_INFINITE) {
		want = make_zero(format, x->sign);
		want_integral = x->bits;
	} else if (is_nan) {
		want = quieted(format, x);
		want_integral = want;
		exceptions = nan_exceptions(x);
	} else if (x->exponent < 0) {
		want = x->canonical;
		want_integral = make_zero(format, x->sign);
	} else {
		/* One and the largest value are integral already. */
		want = make_zero(format, x->sign);
		want_integral = x->bits;
	}
	zed_reset();
	got_integral = make_bits(0U, 0U);
	got = __libm_ld_modf(format, x->bits, &got_integral);
	check_bits(got, want, "modf rest %s, %s, sign %u", x->name, format_name(format), x->sign);
	check_bits(got_integral, want_integral, "modf integral %s, %s, sign %u", x->name, format_name(format), x->sign);
	check_report(exceptions, 0, "modf report %s, %s, sign %u", x->name, format_name(format), x->sign);
}

/* Checks fmax, fmin and copysign with a pair of operands of the table. */
static void
check_extreme_pair(
	const struct zfp_format *format,
	const struct operand *x,
	const struct operand *y)
{
	struct zfp_bits got;
	struct zfp_bits larger;
	struct zfp_bits smaller;
	unsigned int exceptions;
	int order;
	int x_nan;
	int y_nan;

	/* copysign moves the sign of y onto x, whatever the two are. */
	zed_reset();
	got = __libm_ld_copysign(format, x->bits, y->bits);
	larger = with_sign(format, x->bits, y->sign);
	check_bits(got, larger, "copysign %s %u, %s %u, %s", x->name, x->sign, y->name, y->sign, format_name(format));
	check_report(0U, 0, "copysign report %s, %s, %s", x->name, y->name, format_name(format));

	/* The larger and the smaller by the rules of fmax and fmin. */
	x_nan = is_nan_operand(x);
	y_nan = is_nan_operand(y);
	exceptions = nan_exceptions(x) | nan_exceptions(y);
	if (x_nan && y_nan) {
		larger = quieted(format, x);
		smaller = larger;
	} else if (x_nan) {
		larger = y->bits;
		smaller = y->bits;
	} else if (y_nan) {
		larger = x->bits;
		smaller = x->bits;
	} else {
		order = oracle_compare(format, x->bits, y->bits);
		larger = x->bits;
		smaller = x->bits;
		if (order < 0)
			larger = y->bits;
		if (order > 0)
			smaller = y->bits;

		/* +0 is the larger of the two zeros. */
		if (x->category == CATEGORY_ZERO && y->category == CATEGORY_ZERO && x->sign != y->sign) {
			larger = make_zero(format, 0U);
			smaller = make_zero(format, 1U);
		}
	}
	zed_reset();
	got = __libm_ld_maximum(format, x->bits, y->bits);
	check_bits(got, larger, "maximum %s %u, %s %u, %s", x->name, x->sign, y->name, y->sign, format_name(format));
	check_report(exceptions, 0, "maximum report %s %u, %s %u, %s", x->name, x->sign, y->name, y->sign, format_name(format));
	zed_reset();
	got = __libm_ld_minimum(format, x->bits, y->bits);
	check_bits(got, smaller, "minimum %s %u, %s %u, %s", x->name, x->sign, y->name, y->sign, format_name(format));
	check_report(exceptions, 0, "minimum report %s %u, %s %u, %s", x->name, x->sign, y->name, y->sign, format_name(format));
}

/* Checks nextafter with a pair of operands of the table. */
static void
check_next_pair(
	const struct zfp_format *format,
	const struct operand *x,
	const struct operand *y)
{
	struct zfp_bits got;
	struct zfp_bits want;
	unsigned int exceptions;
	int order;
	int x_nan;
	int y_nan;

	/* The call. */
	zed_reset();
	got = __libm_ld_next(format, x->bits, y->bits);

	/* A NaN operand gives the first NaN, quiet. */
	x_nan = is_nan_operand(x);
	y_nan = is_nan_operand(y);
	if (x_nan || y_nan) {
		if (x_nan)
			want = quieted(format, x);
		else
			want = quieted(format, y);
		exceptions = nan_exceptions(x) | nan_exceptions(y);
		check_bits(got, want, "next NaN %s %u, %s %u, %s", x->name, x->sign, y->name, y->sign, format_name(format));
		check_report(exceptions, 0, "next NaN report %s %u, %s %u, %s", x->name, x->sign, y->name, y->sign, format_name(format));
		return;
	}

	/* Equal values give y, without any report. */
	order = oracle_compare(format, x->bits, y->bits);
	if (order == 0) {
		check_bits(got, y->canonical, "next equal %s %u, %s %u, %s", x->name, x->sign, y->name, y->sign, format_name(format));
		check_report(0U, 0, "next equal report %s %u, %s %u, %s", x->name, x->sign, y->name, y->sign, format_name(format));
		return;
	}

	/* Otherwise the neighbour of x on the side of y. */
	check_neighbour(format, x->bits, y->bits, got);
}

/* Runs every function over the table of special operands. */
static void
check_table(
	const struct zfp_format *format)
{
	unsigned int first;
	unsigned int second;

	/* The operands of this format. */
	build_operands(format);

	/* The functions of one operand, then those of two. */
	for (first = 0U; first < operand_count; first++) {
		check_one_operand(format, &operands[first]);
		check_exponent_functions(format, &operands[first]);
		check_scale_operand(format, &operands[first]);
		check_modf_operand(format, &operands[first]);
		for (second = 0U; second < operand_count; second++) {
			check_extreme_pair(format, &operands[first], &operands[second]);
			check_next_pair(format, &operands[first], &operands[second]);
		}
	}
}

/*
 * Reads an encoding that is not a NaN as integers: its significand with the
 * leading bit, its magnitude in units of the smallest subnormal value (an
 * infinity is one step past the largest value), its sign and its field.
 */
static void
decode(
	const struct zfp_format *format,
	struct zfp_bits bits,
	mpz_ptr significand,
	mpz_ptr magnitude,
	unsigned int *sign,
	unsigned int *field)
{
	mpz_t low;
	uint64_t high;

	/* The sign, the field and the significand of each format. */
	mpz_init_set_ui(low, (unsigned long)bits.low);
	if (format->precision == 64U) {
		*sign = (unsigned int)(bits.high >> 15) & 1U;
		*field = (unsigned int)(bits.high & 0x7fffU);
		mpz_set(significand, low);
	} else {
		*sign = (unsigned int)(bits.high >> 63);
		*field = (unsigned int)(bits.high >> 48) & 0x7fffU;
		high = bits.high & ((UINT64_C(1) << 48) - 1U);
		if (*field != 0U)
			high |= UINT64_C(1) << 48;
		mpz_set_ui(significand, (unsigned long)high);
		mpz_mul_2exp(significand, significand, 64U);
		mpz_add(significand, significand, low);
	}
	mpz_clear(low);

	/* Fields 0 and 1 weigh the same. */
	mpz_set(magnitude, significand);
	if (*field > 1U)
		mpz_mul_2exp(magnitude, magnitude, *field - 1U);
}

/*
 * Checks that got is the value next to x towards y, x and y being different
 * values: one step of x's last place (half a step down from a power of two),
 * on the right side, canonical, with the reports of a range error.
 */
static void
check_neighbour(
	const struct zfp_format *format,
	struct zfp_bits x,
	struct zfp_bits y,
	struct zfp_bits got)
{
	mpz_t significand;
	mpz_t magnitude;
	mpz_t got_significand;
	mpz_t got_magnitude;
	mpz_t expected;
	mpz_t step;
	mpz_t leading;
	mpz_t infinite;
	unsigned int sign;
	unsigned int field;
	unsigned int got_sign;
	unsigned int got_field;
	unsigned int expected_sign;
	unsigned int shift;
	unsigned int ignored_sign;
	unsigned int ignored_field;
	unsigned int leading_stored;
	int order;
	int power_order;
	int increase;
	int past_end;
	int below_normal;
	int magnitude_sign;

	/* Reads x, and builds 2^(P - 1) and the magnitude that stands for infinity. */
	mpz_inits(significand, magnitude, got_significand, got_magnitude, expected, step, leading, infinite, (mpz_ptr)0);
	decode(format, x, significand, magnitude, &sign, &field);
	mpz_setbit(leading, format->precision - 1U);
	mpz_mul_2exp(infinite, leading, 0x7ffeU);
	order = oracle_compare(format, y, x);

	/* From a zero the neighbour is one unit on the side of y. */
	magnitude_sign = mpz_sgn(magnitude);
	if (magnitude_sign == 0) {
		decode(format, y, got_significand, got_magnitude, &ignored_sign, &ignored_field);
		mpz_set_ui(expected, 1U);
		expected_sign = ignored_sign;
	} else {
		increase = 0;
		if (sign == 0U && order > 0)
			increase = 1;
		if (sign != 0U && order < 0)
			increase = 1;

		/* One unit of the last place of x, and half of it below a power of two. */
		shift = 0U;
		if (field > 1U)
			shift = field - 1U;
		power_order = mpz_cmp(significand, leading);
		if (increase == 0 && shift >= 1U && power_order == 0)
			shift--;
		mpz_set_ui(step, 1U);
		mpz_mul_2exp(step, step, shift);
		if (increase != 0)
			mpz_add(expected, magnitude, step);
		else
			mpz_sub(expected, magnitude, step);
		expected_sign = sign;
	}

	/* The result: its magnitude, its sign and its canonical form. */
	decode(format, got, got_significand, got_magnitude, &got_sign, &got_field);
	check(mpz_cmp(got_magnitude, expected) == 0, "next magnitude %s: x %016llx %016llx, y %016llx %016llx, got %016llx %016llx", format_name(format),
	    (unsigned long long)x.high, (unsigned long long)x.low, (unsigned long long)y.high, (unsigned long long)y.low,
	    (unsigned long long)got.high, (unsigned long long)got.low);
	check(got_sign == expected_sign, "next sign %s: x %016llx %016llx, y %016llx %016llx", format_name(format),
	    (unsigned long long)x.high, (unsigned long long)x.low, (unsigned long long)y.high, (unsigned long long)y.low);
	if (format->precision == 64U) {
		leading_stored = (unsigned int)(got.low >> 63);
		check(leading_stored == (got_field != 0U), "next canonical: x %016llx %016llx, got %016llx %016llx",
		    (unsigned long long)x.high, (unsigned long long)x.low, (unsigned long long)got.high, (unsigned long long)got.low);
	}

	/* A range error past the largest value or below the smallest normal one. */
	past_end = mpz_cmp(expected, infinite);
	below_normal = mpz_cmp(expected, leading);
	if (past_end == 0) {
		check_report(ZED_FE_OVERFLOW | ZED_FE_INEXACT, zed_erange, "next overflow report %s", format_name(format));
	} else if (below_normal < 0) {
		check_report(ZED_FE_UNDERFLOW | ZED_FE_INEXACT, zed_erange, "next underflow report %s: x %016llx %016llx", format_name(format),
		    (unsigned long long)x.high, (unsigned long long)x.low);
	} else {
		check_report(0U, 0, "next report %s: x %016llx %016llx", format_name(format), (unsigned long long)x.high, (unsigned long long)x.low);
	}
	mpz_clears(significand, magnitude, got_significand, got_magnitude, expected, step, leading, infinite, (mpz_ptr)0);
}

/* Checks signbit, fabs, copysign and fpclassify with random values. */
static void
check_random_signs(
	const struct zfp_format *format)
{
	struct zfp_bits x;
	struct zfp_bits y;
	struct zfp_bits got;
	struct zfp_bits want;
	unsigned int sign;
	unsigned int y_sign;
	int weight;
	int category;
	int want_category;
	int index;

	/* The sign of a random value is the one its weight and MPFR report. */
	for (index = 0; index < RANDOM_ROUNDS; index++) {
		x = random_any(format);
		y = random_any(format);
		zed_reset();
		sign = __libm_ld_signbit(format, x);
		want = with_sign(format, x, sign);
		check_bits(want, x, "signbit random %s", format_name(format));
		got = __libm_ld_fabs(format, x);
		want = with_sign(format, x, 0U);
		check_bits(got, want, "fabs random %s", format_name(format));
		y_sign = __libm_ld_signbit(format, y);
		got = __libm_ld_copysign(format, x, y);
		want = with_sign(format, x, y_sign);
		check_bits(got, want, "copysign random %s", format_name(format));

		/* A value below 2^emin is subnormal. */
		weight = leading_weight(format, x);
		want_category = zed_fp_normal;
		if (weight < format->min_exponent)
			want_category = zed_fp_subnormal;
		category = __libm_ld_fpclassify(format, x);
		check(category == want_category, "fpclassify random %s: %d, want %d", format_name(format), category, want_category);
		check_report(0U, 0, "sign report random %s", format_name(format));
	}
}

/* Checks frexp with random values, and that scaling the fraction gives x back. */
static void
check_random_frexp(
	const struct zfp_format *format)
{
	struct oracle_value value;
	struct zfp_bits x;
	struct zfp_bits fraction;
	struct zfp_bits back;
	int exponent;
	int weight;
	int mode;
	int index;

	/* Round trips over the whole range. */
	for (index = 0; index < RANDOM_ROUNDS; index++) {
		x = random_any(format);
		zed_reset();
		fraction = __libm_ld_frexp(format, x, &exponent);
		check_report(0U, 0, "frexp report random %s", format_name(format));
		value = oracle_scale(format, ZFP_ROUND_NEAREST, x, -(int64_t)exponent);
		check_bits(fraction, value.bits, "frexp random %s, x %016llx %016llx", format_name(format), (unsigned long long)x.high, (unsigned long long)x.low);
		weight = leading_weight(format, fraction);
		check(weight == -1, "frexp weight %s: %d", format_name(format), weight);
		mode = (int)random_below(ZFP_MODES);
		zed_reset();
		back = __libm_ld_scale(format, mode, fraction, exponent);
		check_bits(back, x, "frexp round trip %s, %s", format_name(format), mode_name(mode));
		check_report(0U, 0, "frexp round trip report %s", format_name(format));
	}
}

/* Checks scaling against MPFR, often near the two ends of the range. */
static void
check_random_scale(
	const struct zfp_format *format)
{
	struct oracle_value value;
	struct zfp_bits x;
	struct zfp_bits got;
	uint64_t where;
	int64_t n;
	int64_t target;
	int weight;
	int mode;
	int index;

	/* Every direction. */
	for (mode = 0; mode < ZFP_MODES; mode++) {
		for (index = 0; index < SCALE_ROUNDS; index++) {
			x = random_any(format);
			weight = leading_weight(format, x);

			/* A distance that lands near the bottom, near the top, or anywhere. */
			where = random_below(3U);
			if (where == 0U) {
				target = (int64_t)format->min_exponent - (int64_t)format->precision - 3 + (int64_t)random_below(format->precision + 7U);
				n = target - weight;
			} else if (where == 1U) {
				target = (int64_t)format->max_exponent - 3 + (int64_t)random_below(7U);
				n = target - weight;
			} else {
				n = (int64_t)random_below(70001U) - 35000;
			}
			value = oracle_scale(format, mode, x, n);
			zed_reset();
			got = __libm_ld_scale(format, mode, x, n);
			check_bits(got, value.bits, "scale random %s, %s, x %016llx %016llx, n %lld", format_name(format), mode_name(mode),
			    (unsigned long long)x.high, (unsigned long long)x.low, (long long)n);
			check_report(exceptions_of(value.status), errno_of(value.status), "scale random report %s, %s, n %lld", format_name(format), mode_name(mode), (long long)n);
		}
	}
}

/* Checks distances far beyond the range, and an exact subnormal result. */
static void
check_far_scale(
	const struct zfp_format *format)
{
	static const int64_t distances[] = { INT64_MIN, -40001, 40001, INT64_MAX };
	struct zfp_bits values[4];
	struct zfp_bits x;
	struct zfp_bits got;
	struct zfp_bits want;
	unsigned int index;
	unsigned int number;
	unsigned int sign;
	unsigned int status;
	unsigned int bit;
	int away;
	int mode;

	/* The values scaled, which leave the range in every case. */
	values[0] = make_integer(format, 1);
	values[1] = make_maximum(format, 0U);
	values[2] = make_smallest(format, 0U);
	values[3] = make_smallest_normal(format, 0U);
	for (index = 0U; index < sizeof(distances) / sizeof(distances[0]); index++) {
		for (number = 0U; number < 4U; number++) {
			for (sign = 0U; sign < 2U; sign++) {
				for (mode = 0; mode < ZFP_MODES; mode++) {
					x = with_sign(format, values[number], sign);

					/*
					 * Overflow gives the infinity or MAX, and a value far below
					 * the smallest one gives 0 or that one, by the direction.
					 */
					away = 0;
					if (mode == ZFP_ROUND_UPWARD && sign == 0U)
						away = 1;
					if (mode == ZFP_ROUND_DOWNWARD && sign == 1U)
						away = 1;
					if (distances[index] > 0) {
						if (mode == ZFP_ROUND_NEAREST)
							away = 1;
						want = make_maximum(format, sign);
						if (away)
							want = make_infinity(format, sign);
						status = ZFP_OVERFLOW | ZFP_INEXACT;
					} else {
						want = make_zero(format, sign);
						if (away)
							want = make_smallest(format, sign);
						status = ZFP_UNDERFLOW | ZFP_INEXACT;
					}
					zed_reset();
					got = __libm_ld_scale(format, mode, x, distances[index]);
					check_bits(got, want, "far scale %s, %s, value %u, sign %u, n %lld", format_name(format), mode_name(mode), number, sign, (long long)distances[index]);
					check_report(exceptions_of(status), zed_erange, "far scale report %s, %s, value %u, sign %u, n %lld", format_name(format), mode_name(mode), number, sign, (long long)distances[index]);
				}
			}
		}
	}

	/* ldexp(1, -16400) is a subnormal value held exactly: nothing is reported. */
	bit = format->precision - 1U - (unsigned int)(format->min_exponent + 16400);
	if (bit >= 64U)
		want = make_value(format, 0U, format->min_exponent, UINT64_C(1) << (bit - 64U), 0U);
	else
		want = make_value(format, 0U, format->min_exponent, 0U, UINT64_C(1) << bit);
	zed_reset();
	x = make_integer(format, 1);
	got = __libm_ld_scale(format, ZFP_ROUND_NEAREST, x, -16400);
	check_bits(got, want, "scale to a subnormal, %s", format_name(format));
	check_report(0U, 0, "scale to a subnormal report, %s", format_name(format));
}

/* Checks logb and ilogb with random values, subnormal ones often. */
static void
check_random_exponent(
	const struct zfp_format *format)
{
	struct zfp_bits x;
	struct zfp_bits got;
	struct zfp_bits want;
	int weight;
	int got_int;
	int index;

	/* The weight of the leading bit as MPFR sees it. */
	for (index = 0; index < RANDOM_ROUNDS; index++) {
		x = random_any(format);
		if (index % 4 == 0)
			x = random_value(format, format->min_exponent - (int)format->precision, format->min_exponent);
		weight = leading_weight(format, x);
		want = make_integer(format, weight);
		zed_reset();
		got = __libm_ld_logb(format, x);
		check_bits(got, want, "logb random %s, weight %d", format_name(format), weight);
		got_int = __libm_ld_ilogb(format, x);
		check(got_int == weight, "ilogb random %s: %d, want %d", format_name(format), got_int, weight);
		check_report(0U, 0, "exponent report random %s", format_name(format));
	}
}

/* Checks modf against truncation and subtraction by MPFR. */
static void
check_random_modf(
	const struct zfp_format *format)
{
	struct oracle_value whole;
	struct oracle_value rest;
	struct zfp_bits x;
	struct zfp_bits got;
	struct zfp_bits got_integral;
	struct zfp_bits magnitude;
	unsigned int sign;
	int index;

	/* Values that have both parts, and values from anywhere. */
	for (index = 0; index < RANDOM_ROUNDS; index++) {
		x = random_any(format);
		if (index % 2 == 0)
			x = random_value(format, -3, (int)format->precision + 2);
		whole = oracle_integral(format, ZFP_ROUND_TOWARDZERO, x);
		rest = oracle_subtract(format, ZFP_ROUND_NEAREST, x, whole.bits);

		/* A zero rest has the sign of x. */
		magnitude = with_sign(format, rest.bits, 0U);
		if (magnitude.high == 0U && magnitude.low == 0U) {
			sign = __libm_ld_signbit(format, x);
			rest.bits = make_zero(format, sign);
		}
		zed_reset();
		got = __libm_ld_modf(format, x, &got_integral);
		check_bits(got_integral, whole.bits, "modf random integral %s, x %016llx %016llx", format_name(format), (unsigned long long)x.high, (unsigned long long)x.low);
		check_bits(got, rest.bits, "modf random rest %s, x %016llx %016llx", format_name(format), (unsigned long long)x.high, (unsigned long long)x.low);
		check_report(0U, 0, "modf random report %s", format_name(format));
	}
}

/* Checks the three values of modf written by hand: -1.5, -2 and -0.25. */
static void
check_modf_samples(
	const struct zfp_format *format)
{
	struct zfp_bits x;
	struct zfp_bits got;
	struct zfp_bits got_integral;
	struct zfp_bits want;
	struct zfp_bits want_integral;
	uint64_t lead_high;
	uint64_t lead_low;
	uint64_t half_high;
	uint64_t half_low;

	/* The leading bit and the bit below it. */
	if (format->precision == 64U) {
		lead_high = 0U;
		lead_low = UINT64_C(1) << 63;
		half_high = 0U;
		half_low = UINT64_C(3) << 62;
	} else {
		lead_high = UINT64_C(1) << 48;
		lead_low = 0U;
		half_high = UINT64_C(3) << 47;
		half_low = 0U;
	}

	/* -1.5 gives -1 and -0.5. */
	x = make_value(format, 1U, 0, half_high, half_low);
	want_integral = make_value(format, 1U, 0, lead_high, lead_low);
	want = make_value(format, 1U, -1, lead_high, lead_low);
	zed_reset();
	got = __libm_ld_modf(format, x, &got_integral);
	check_bits(got_integral, want_integral, "modf -1.5 integral, %s", format_name(format));
	check_bits(got, want, "modf -1.5 rest, %s", format_name(format));
	check_report(0U, 0, "modf -1.5 report, %s", format_name(format));

	/* -2 gives -2 and -0. */
	x = make_value(format, 1U, 1, lead_high, lead_low);
	want = make_zero(format, 1U);
	zed_reset();
	got = __libm_ld_modf(format, x, &got_integral);
	check_bits(got_integral, x, "modf -2 integral, %s", format_name(format));
	check_bits(got, want, "modf -2 rest, %s", format_name(format));
	check_report(0U, 0, "modf -2 report, %s", format_name(format));

	/* -0.25 gives -0 and -0.25. */
	x = make_value(format, 1U, -2, lead_high, lead_low);
	want_integral = make_zero(format, 1U);
	zed_reset();
	got = __libm_ld_modf(format, x, &got_integral);
	check_bits(got_integral, want_integral, "modf -0.25 integral, %s", format_name(format));
	check_bits(got, x, "modf -0.25 rest, %s", format_name(format));
	check_report(0U, 0, "modf -0.25 report, %s", format_name(format));
}

/* Checks fmax and fmin against MPFR's order with random pairs. */
static void
check_random_extremes(
	const struct zfp_format *format)
{
	struct zfp_bits x;
	struct zfp_bits y;
	struct zfp_bits got;
	struct zfp_bits larger;
	struct zfp_bits smaller;
	int order;
	int index;

	/* Pairs of any values, with equal and opposite ones often. */
	for (index = 0; index < PAIR_ROUNDS; index++) {
		x = random_any(format);
		y = random_any(format);
		if (index % 8 == 0)
			y = x;
		if (index % 8 == 1)
			y = with_sign(format, x, (unsigned int)random_below(2U));
		order = oracle_compare(format, x, y);
		larger = x;
		smaller = x;
		if (order < 0)
			larger = y;
		if (order > 0)
			smaller = y;
		zed_reset();
		got = __libm_ld_maximum(format, x, y);
		check_bits(got, larger, "maximum random %s", format_name(format));
		got = __libm_ld_minimum(format, x, y);
		check_bits(got, smaller, "minimum random %s", format_name(format));
		check_report(0U, 0, "extreme report random %s", format_name(format));
	}
}

/* Checks neighbours of random values, and that a step and a step back agree. */
static void
check_random_next(
	const struct zfp_format *format)
{
	struct zfp_bits x;
	struct zfp_bits y;
	struct zfp_bits got;
	struct zfp_bits up;
	struct zfp_bits back;
	struct zfp_bits above;
	struct zfp_bits below;
	uint64_t where;
	int order;
	int index;

	/* The two ends a step and a step back go towards. */
	above = make_infinity(format, 0U);
	below = make_infinity(format, 1U);

	/* x anywhere or at the ends, and y of either side, infinite ones too. */
	for (index = 0; index < PAIR_ROUNDS; index++) {
		x = random_any(format);
		if (index % 4 == 0)
			x = random_value(format, format->min_exponent - 3, format->min_exponent + 3);
		if (index % 16 == 1)
			x = random_value(format, format->max_exponent - 1, format->max_exponent);
		where = random_below(4U);
		y = random_any(format);
		if (where == 0U)
			y = above;
		if (where == 1U)
			y = below;
		if (where == 2U)
			y = with_sign(format, x, (unsigned int)random_below(2U));
		order = oracle_compare(format, x, y);
		zed_reset();
		got = __libm_ld_next(format, x, y);
		if (order == 0) {
			check_bits(got, y, "next of equal values %s", format_name(format));
			check_report(0U, 0, "next of equal values report %s", format_name(format));
		} else {
			check_neighbour(format, x, y, got);
		}

		/* One step up and one back give x again. */
		up = __libm_ld_next(format, x, above);
		back = __libm_ld_next(format, up, below);
		check_bits(back, x, "next there and back %s, x %016llx %016llx", format_name(format), (unsigned long long)x.high, (unsigned long long)x.low);
	}
}

/* Checks one neighbour written by hand, with its status as ZFP_ bits. */
static void
check_next_row(
	const struct zfp_format *format,
	const char *name,
	struct zfp_bits x,
	struct zfp_bits y,
	struct zfp_bits want,
	unsigned int status)
{
	struct zfp_bits got;

	/* The value and what it reports. */
	zed_reset();
	got = __libm_ld_next(format, x, y);
	check_bits(got, want, "next hand %s, %s", name, format_name(format));
	check_report(exceptions_of(status), errno_of(status), "next hand report %s, %s", name, format_name(format));
}

/* The neighbours of the x87 format written by hand, as (sign and field, significand). */
static void
check_next_table_x87(void)
{
	const struct zfp_format *format;
	struct zfp_bits zero;
	struct zfp_bits minus_zero;
	struct zfp_bits one;
	struct zfp_bits two;
	struct zfp_bits maximum;
	struct zfp_bits infinity;
	struct zfp_bits smallest;
	struct zfp_bits last_subnormal;
	struct zfp_bits first_normal;
	struct zfp_bits pseudo;
	const unsigned int overflow = ZFP_OVERFLOW | ZFP_INEXACT;
	const unsigned int underflow = ZFP_UNDERFLOW | ZFP_INEXACT;

	/* The operands, from the layout of the format. */
	format = &zfp_x87_extended;
	zero = make_bits(0U, 0U);
	minus_zero = make_bits(0x8000U, 0U);
	one = make_bits(0x3fffU, UINT64_C(0x8000000000000000));
	two = make_bits(0x4000U, UINT64_C(0x8000000000000000));
	maximum = make_bits(0x7ffeU, UINT64_MAX);
	infinity = make_bits(0x7fffU, UINT64_C(0x8000000000000000));
	smallest = make_bits(0U, 1U);
	last_subnormal = make_bits(0U, UINT64_C(0x7fffffffffffffff));
	first_normal = make_bits(1U, UINT64_C(0x8000000000000000));
	pseudo = make_bits(0U, UINT64_C(0x8000000000000000));

	/* Steps at one, at both ends of the range, around the subnormals and zeros. */
	check_next_row(format, "1 to 2", one, two, make_bits(0x3fffU, UINT64_C(0x8000000000000001)), 0U);
	check_next_row(format, "1 to 0", one, zero, make_bits(0x3ffeU, UINT64_MAX), 0U);
	check_next_row(format, "MAX to inf", maximum, infinity, infinity, overflow);
	check_next_row(format, "inf to MAX", infinity, maximum, maximum, 0U);
	check_next_row(format, "inf to 0", infinity, zero, maximum, 0U);
	check_next_row(format, "MIN to 0", smallest, zero, zero, underflow);
	check_next_row(format, "-MIN to 0", make_bits(0x8000U, 1U), zero, minus_zero, underflow);
	check_next_row(format, "last subnormal up", last_subnormal, one, first_normal, 0U);
	check_next_row(format, "first normal down", first_normal, zero, last_subnormal, underflow);
	check_next_row(format, "pseudo-denormal up", pseudo, one, make_bits(1U, UINT64_C(0x8000000000000001)), 0U);
	check_next_row(format, "pseudo-denormal down", pseudo, zero, last_subnormal, underflow);
	check_next_row(format, "first normal to pseudo-denormal", first_normal, pseudo, first_normal, 0U);
	check_next_row(format, "-0 to +0", minus_zero, zero, zero, 0U);
	check_next_row(format, "+0 to -0", zero, minus_zero, minus_zero, 0U);
	check_next_row(format, "0 up", zero, infinity, smallest, underflow);
	check_next_row(format, "0 down", zero, make_bits(0xbfffU, UINT64_C(0x8000000000000000)), make_bits(0x8000U, 1U), underflow);
}

/* The neighbours of binary128 written by hand, as its two halves. */
static void
check_next_table_binary128(void)
{
	const struct zfp_format *format;
	struct zfp_bits zero;
	struct zfp_bits minus_zero;
	struct zfp_bits one;
	struct zfp_bits two;
	struct zfp_bits maximum;
	struct zfp_bits infinity;
	struct zfp_bits smallest;
	struct zfp_bits last_subnormal;
	struct zfp_bits first_normal;
	const unsigned int overflow = ZFP_OVERFLOW | ZFP_INEXACT;
	const unsigned int underflow = ZFP_UNDERFLOW | ZFP_INEXACT;

	/* The operands, from the layout of the format. */
	format = &zfp_binary128;
	zero = make_bits(0U, 0U);
	minus_zero = make_bits(UINT64_C(0x8000000000000000), 0U);
	one = make_bits(UINT64_C(0x3fff000000000000), 0U);
	two = make_bits(UINT64_C(0x4000000000000000), 0U);
	maximum = make_bits(UINT64_C(0x7ffeffffffffffff), UINT64_MAX);
	infinity = make_bits(UINT64_C(0x7fff000000000000), 0U);
	smallest = make_bits(0U, 1U);
	last_subnormal = make_bits(UINT64_C(0x0000ffffffffffff), UINT64_MAX);
	first_normal = make_bits(UINT64_C(0x0001000000000000), 0U);

	/* The same steps as for x87, without the pseudo-denormal ones. */
	check_next_row(format, "1 to 2", one, two, make_bits(UINT64_C(0x3fff000000000000), 1U), 0U);
	check_next_row(format, "1 to 0", one, zero, make_bits(UINT64_C(0x3ffeffffffffffff), UINT64_MAX), 0U);
	check_next_row(format, "MAX to inf", maximum, infinity, infinity, overflow);
	check_next_row(format, "inf to MAX", infinity, maximum, maximum, 0U);
	check_next_row(format, "MIN to 0", smallest, zero, zero, underflow);
	check_next_row(format, "-MIN to 0", make_bits(UINT64_C(0x8000000000000000), 1U), zero, minus_zero, underflow);
	check_next_row(format, "last subnormal up", last_subnormal, one, first_normal, 0U);
	check_next_row(format, "first normal down", first_normal, zero, last_subnormal, underflow);
	check_next_row(format, "-0 to +0", minus_zero, zero, zero, 0U);
	check_next_row(format, "+0 to -0", zero, minus_zero, minus_zero, 0U);
	check_next_row(format, "0 up", zero, infinity, smallest, underflow);
}
