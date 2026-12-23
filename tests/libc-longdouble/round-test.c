/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rounding of long double encodings to integral values and to 64-bit
 * integers, of long-double-round.c.
 *
 * The expected values come from MPFR (oracle_integral of testlib.c), or are
 * written here by hand from the rules of C17 7.12.9 and IEEE 754-2019 5.9.
 */

#include "tests/libc-longdouble/testlib.h"
#include "src/libc/math/long-double-core.h"

/* How many random operands are rounded, by format, direction and flag. */
#define ROUNDS 30000

/* The columns of the hand tables: the five directions. */
#define COLUMNS 5

/* The bits an oracle value is loaded into: more than any P. */
#define VALUE_PRECISION 256

/* The order of the columns of the hand tables. */
static const int table_modes[COLUMNS] = {
	ZFP_ROUND_NEAREST, ZFP_ROUND_UPWARD, ZFP_ROUND_DOWNWARD,
	ZFP_ROUND_TOWARDZERO, ZFP_ROUND_NEAREST_AWAY
};

/* The values of the hand table of rounding to an integral value. */
enum integral_input {
	/* 2.5 */
	INPUT_TWO_AND_HALF,
	/* 0.5 */
	INPUT_HALF,
	/* The largest value below 0.5. */
	INPUT_BELOW_HALF,
	/* 2^(P - 2) + 0.5, whose results are 2^(P - 2) plus the table value. */
	INPUT_BIG_AND_HALF,
	/* The smallest subnormal value. */
	INPUT_SMALLEST
};

/*
 * One row of the hand table of rounding to an integral value: the sign of the
 * input, which every result keeps, and the magnitude of each column.
 */
struct integral_row {
	enum integral_input input;
	unsigned int sign;
	int magnitude[COLUMNS];
};

/* The rows of the table, in the order nearest, up, down, zero, away. */
static const struct integral_row integral_rows[] = {
	{ INPUT_TWO_AND_HALF, 0U, { 2, 3, 2, 2, 3 } },
	{ INPUT_TWO_AND_HALF, 1U, { 2, 2, 3, 2, 3 } },
	{ INPUT_HALF, 0U, { 0, 1, 0, 0, 1 } },
	{ INPUT_HALF, 1U, { 0, 0, 1, 0, 1 } },
	{ INPUT_BELOW_HALF, 0U, { 0, 1, 0, 0, 0 } },
	{ INPUT_BELOW_HALF, 1U, { 0, 0, 1, 0, 0 } },
	{ INPUT_BIG_AND_HALF, 0U, { 0, 1, 0, 0, 1 } },
	{ INPUT_BIG_AND_HALF, 1U, { 0, 0, 1, 0, 1 } },
	{ INPUT_SMALLEST, 0U, { 0, 1, 0, 0, 0 } },
	{ INPUT_SMALLEST, 1U, { 0, 0, 1, 0, 0 } }
};

/* The values of the hand table of the limits of int64_t. */
enum limit_input {
	/* 2^63 - 0.5 */
	LIMIT_BELOW_HALF,
	/* 2^63 + 0.5 */
	LIMIT_ABOVE_HALF,
	/* 2^63 - 1 */
	LIMIT_LAST,
	/* 2^63 */
	LIMIT_POWER,
	/* 2^63 + 1 */
	LIMIT_PAST
};

/*
 * One row of the limits of int64_t: whether each column fits and its value,
 * whether only binary128 holds the input, and whether rounding changes it.
 */
struct limit_row {
	enum limit_input input;
	unsigned int sign;
	int fits[COLUMNS];
	int64_t value[COLUMNS];
	int only_binary128;
	int inexact;
};

/* The rows of the limits, in the order nearest, up, down, zero, away. */
static const struct limit_row limit_rows[] = {
	{ LIMIT_BELOW_HALF, 0U, { 0, 0, 1, 1, 0 }, { 0, 0, INT64_MAX, INT64_MAX, 0 }, 0, 1 },
	{ LIMIT_BELOW_HALF, 1U, { 1, 1, 1, 1, 1 }, { INT64_MIN, -INT64_MAX, INT64_MIN, -INT64_MAX, INT64_MIN }, 0, 1 },
	{ LIMIT_ABOVE_HALF, 0U, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 1, 1 },
	{ LIMIT_ABOVE_HALF, 1U, { 1, 1, 0, 1, 0 }, { INT64_MIN, INT64_MIN, 0, INT64_MIN, 0 }, 1, 1 },
	{ LIMIT_LAST, 0U, { 1, 1, 1, 1, 1 }, { INT64_MAX, INT64_MAX, INT64_MAX, INT64_MAX, INT64_MAX }, 0, 0 },
	{ LIMIT_LAST, 1U, { 1, 1, 1, 1, 1 }, { -INT64_MAX, -INT64_MAX, -INT64_MAX, -INT64_MAX, -INT64_MAX }, 0, 0 },
	{ LIMIT_POWER, 0U, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 0, 0 },
	{ LIMIT_POWER, 1U, { 1, 1, 1, 1, 1 }, { INT64_MIN, INT64_MIN, INT64_MIN, INT64_MIN, INT64_MIN }, 0, 0 },
	{ LIMIT_PAST, 0U, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 1, 0 },
	{ LIMIT_PAST, 1U, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 1, 0 }
};

static struct zfp_bits half_value(const struct zfp_format *format, int step);
static struct zfp_bits near_limit(const struct zfp_format *format);
static struct zfp_bits random_operand(const struct zfp_format *format);
static struct zfp_bits power_value(const struct zfp_format *format, unsigned int sign, int exponent, uint64_t low_bits);
static struct zfp_bits small_value(const struct zfp_format *format, unsigned int sign, int magnitude);
static void compare_integral(const struct zfp_format *format);
static void compare_int64(const struct zfp_format *format);
static void check_integral(const struct zfp_format *format, int mode, struct zfp_bits x, int raise_inexact, struct zfp_bits want, unsigned int exceptions, int error);
static void check_int64(const struct zfp_format *format, int mode, struct zfp_bits x, int raise_inexact, int fits, int64_t want, int inexact);
static struct zfp_bits integral_operand(const struct zfp_format *format, enum integral_input input, unsigned int sign);
static void check_integral_table(const struct zfp_format *format);
static void check_limit_table(const struct zfp_format *format);
static void check_special(const struct zfp_format *format);
static void check_x87_encodings(void);
static void check_exact_values(const struct zfp_format *format);

/*
 * Runs every check in both long double formats.
 */
int
main(void)
{
	unsigned int index;

	/* Both formats: the oracle, the hand tables and the special values. */
	test_start("round");
	for (index = 0U; index < 2U; index++) {
		compare_integral(long_formats[index]);
		compare_int64(long_formats[index]);
		check_integral_table(long_formats[index]);
		check_limit_table(long_formats[index]);
		check_special(long_formats[index]);
		check_exact_values(long_formats[index]);
	}

	/* The encodings only the x87 format has. */
	check_x87_encodings();

	/* The counts. */
	return test_finish();
}

/*
 * Returns k + 0.5 for a random k, or its neighbor below (step -1) or above
 * (step 1), with a random sign.
 */
static struct zfp_bits
half_value(
	const struct zfp_format *format,
	int step)
{
	struct oracle_value encoded;
	mpfr_t value;
	mpz_t whole;
	uint64_t bits;
	uint64_t negative;

	/* A k of up to P - 2 bits, so that k + 0.5 has at most P - 1 bits. */
	bits = random_below((uint64_t)format->precision - 1U);
	mpz_init(whole);
	mpz_set_ui(whole, (unsigned long)random_64());
	mpz_mul_2exp(whole, whole, 64U);
	mpz_add_ui(whole, whole, (unsigned long)random_64());
	mpz_fdiv_r_2exp(whole, whole, (mp_bitcnt_t)bits);

	/* The value k + 0.5 is exact, and its neighbors are those of P bits. */
	mpfr_init2(value, (mpfr_prec_t)format->precision);
	(void)mpfr_set_z(value, whole, MPFR_RNDN);
	(void)mpfr_add_d(value, value, 0.5, MPFR_RNDN);
	if (step > 0)
		mpfr_nextabove(value);
	if (step < 0)
		mpfr_nextbelow(value);

	/* A random sign. */
	negative = random_below(2U);
	if (negative != 0U)
		(void)mpfr_neg(value, value, MPFR_RNDN);
	encoded = oracle_finish(format, ZFP_ROUND_NEAREST, value, 0);
	mpfr_clear(value);
	mpz_clear(whole);

	/* The encoding. */
	return encoded.bits;
}

/*
 * Returns a value within 3 of 2^63, rounded to P bits, with a random sign.
 */
static struct zfp_bits
near_limit(
	const struct zfp_format *format)
{
	struct oracle_value encoded;
	mpfr_t value;
	uint64_t halves;
	uint64_t negative;
	double offset;

	/* Halves from -3 to +3 around the limit of int64_t. */
	halves = random_below(13U);
	offset = ((double)halves - 6.0) / 2.0;
	mpfr_init2(value, (mpfr_prec_t)format->precision);
	(void)mpfr_set_ui_2exp(value, 1UL, 63, MPFR_RNDN);
	(void)mpfr_add_d(value, value, offset, MPFR_RNDN);

	/* A random sign. */
	negative = random_below(2U);
	if (negative != 0U)
		(void)mpfr_neg(value, value, MPFR_RNDN);
	encoded = oracle_finish(format, ZFP_ROUND_NEAREST, value, 0);
	mpfr_clear(value);

	/* The encoding. */
	return encoded.bits;
}

/*
 * Returns an operand of the random comparisons: any value, one around the
 * unit and P, one at a half or next to it, or one near the limits of int64_t.
 */
static struct zfp_bits
random_operand(
	const struct zfp_format *format)
{
	uint64_t which;
	struct zfp_bits bits;

	/* Picks the kind of the operand by the share of each. */
	which = random_below(10U);
	if (which == 0U) {
		bits = random_any(format);
	} else if (which <= 2U) {
		bits = random_value(format, -3, (int)format->precision + 2);
	} else if (which == 3U) {
		bits = half_value(format, 0);
	} else if (which == 4U) {
		bits = half_value(format, 1);
	} else if (which == 5U) {
		bits = half_value(format, -1);
	} else if (which <= 7U) {
		bits = random_value(format, 60, 66);
	} else {
		bits = near_limit(format);
	}

	/* The operand. */
	return bits;
}

/*
 * Makes 2^exponent with more bits set at the bottom of its significand.
 */
static struct zfp_bits
power_value(
	const struct zfp_format *format,
	unsigned int sign,
	int exponent,
	uint64_t low_bits)
{
	struct zfp_bits bits;

	/* The leading bit of binary128 is in the high half. */
	if (format->precision == 113U) {
		bits = make_value(format, sign, exponent, (uint64_t)1 << 48, low_bits);
	} else {
		bits = make_value(format, sign, exponent, 0U, ((uint64_t)1 << 63) | low_bits);
	}

	/* The value. */
	return bits;
}

/*
 * Makes a small integer of a sign, the zero of that sign included.
 */
static struct zfp_bits
small_value(
	const struct zfp_format *format,
	unsigned int sign,
	int magnitude)
{
	struct zfp_bits bits;
	int64_t value;

	/* A zero keeps the sign. */
	if (magnitude == 0) {
		bits = make_zero(format, sign);
		return bits;
	}

	/* The other values are integers. */
	value = magnitude;
	if (sign != 0U)
		value = -value;
	bits = make_integer(format, value);

	/* The integer. */
	return bits;
}

/*
 * Compares the rounding to an integral value with the oracle, with and without
 * the report of an inexact result.
 */
static void
compare_integral(
	const struct zfp_format *format)
{
	struct oracle_value want;
	struct zfp_bits x;
	unsigned int exceptions;
	int mode;
	int raise_inexact;
	int round;

	/* Every direction, with and without the flag. */
	for (mode = ZFP_ROUND_NEAREST; mode <= ZFP_ROUND_NEAREST_AWAY; mode++) {
		for (raise_inexact = 0; raise_inexact < 2; raise_inexact++) {
			for (round = 0; round < ROUNDS; round++) {
				x = random_operand(format);
				want = oracle_integral(format, mode, x);

				/* Only an asked-for report of a changed value raises. */
				exceptions = 0U;
				if (raise_inexact != 0 && (want.status & ZFP_INEXACT) != 0U)
					exceptions = ZED_FE_INEXACT;
				check_integral(format, mode, x, raise_inexact, want.bits, exceptions, 0);
			}
		}
	}
}

/*
 * Compares the rounding to int64_t with the integral value of the oracle.
 */
static void
compare_int64(
	const struct zfp_format *format)
{
	struct oracle_value integral;
	struct zfp_bits x;
	mpfr_t value;
	int64_t want;
	int mode;
	int raise_inexact;
	int round;
	int fits;
	int inexact;

	/* Every direction, with and without the flag. */
	mpfr_init2(value, VALUE_PRECISION);
	for (mode = ZFP_ROUND_NEAREST; mode <= ZFP_ROUND_NEAREST_AWAY; mode++) {
		for (raise_inexact = 0; raise_inexact < 2; raise_inexact++) {
			for (round = 0; round < ROUNDS; round++) {
				x = random_operand(format);
				integral = oracle_integral(format, mode, x);
				oracle_load(value, format, integral.bits);

				/* The integral value is out of range for int64_t or it is the answer. */
				fits = mpfr_fits_slong_p(value, MPFR_RNDZ);
				want = INT64_MIN;
				if (fits != 0)
					want = (int64_t)mpfr_get_si(value, MPFR_RNDZ);
				inexact = 0;
				if ((integral.status & ZFP_INEXACT) != 0U)
					inexact = 1;
				check_int64(format, mode, x, raise_inexact, fits, want, inexact);
			}
		}
	}

	/* The value is only used here. */
	mpfr_clear(value);
}

/*
 * Checks one rounding to an integral value and its reports.
 */
static void
check_integral(
	const struct zfp_format *format,
	int mode,
	struct zfp_bits x,
	int raise_inexact,
	struct zfp_bits want,
	unsigned int exceptions,
	int error)
{
	struct zfp_bits got;

	/* Runs the call with clean reports and compares the value and the reports. */
	zed_reset();
	got = __libm_ld_round_integral(format, mode, x, raise_inexact);
	check_bits(got, want, "integral %s %s raise %d x %016llx %016llx",
	    format_name(format), mode_name(mode), raise_inexact,
	    (unsigned long long)x.high, (unsigned long long)x.low);
	check_report(exceptions, error, "integral report %s %s raise %d x %016llx %016llx",
	    format_name(format), mode_name(mode), raise_inexact,
	    (unsigned long long)x.high, (unsigned long long)x.low);
}

/*
 * Checks one rounding to int64_t: its value, and EDOM with FE_INVALID alone
 * when it does not fit.
 */
static void
check_int64(
	const struct zfp_format *format,
	int mode,
	struct zfp_bits x,
	int raise_inexact,
	int fits,
	int64_t want,
	int inexact)
{
	int64_t got;
	unsigned int exceptions;
	int error;

	/* The reports that go with the expected answer. */
	exceptions = 0U;
	error = 0;
	if (fits == 0) {
		exceptions = ZED_FE_INVALID;
		error = zed_edom;
		want = INT64_MIN;
	} else if (raise_inexact != 0 && inexact != 0) {
		exceptions = ZED_FE_INEXACT;
	}

	/* Runs the call with clean reports and compares the value and the reports. */
	zed_reset();
	got = __libm_ld_to_int64(format, mode, x, raise_inexact);
	check(got == want, "int64 %s %s raise %d x %016llx %016llx got %lld want %lld",
	    format_name(format), mode_name(mode), raise_inexact,
	    (unsigned long long)x.high, (unsigned long long)x.low,
	    (long long)got, (long long)want);
	check_report(exceptions, error, "int64 report %s %s raise %d x %016llx %016llx",
	    format_name(format), mode_name(mode), raise_inexact,
	    (unsigned long long)x.high, (unsigned long long)x.low);
}

/*
 * Builds the input of one row of the integral table.
 */
static struct zfp_bits
integral_operand(
	const struct zfp_format *format,
	enum integral_input input,
	unsigned int sign)
{
	struct zfp_bits bits;
	uint64_t high;

	/* Each name is built from its definition. */
	switch (input) {
	case INPUT_TWO_AND_HALF:
		/* 5 * 2^-1: the leading bit weighs 2^1. */
		if (format->precision == 113U)
			bits = make_value(format, sign, 1, ((uint64_t)1 << 48) | ((uint64_t)1 << 46), 0U);
		else
			bits = make_value(format, sign, 1, 0U, (uint64_t)5 << 61);
		break;
	case INPUT_HALF:
		bits = power_value(format, sign, -1, 0U);
		break;
	case INPUT_BELOW_HALF:
		/* P ones below 2^-1. */
		high = 0U;
		if (format->precision == 113U)
			high = ((uint64_t)1 << 49) - 1U;
		bits = make_value(format, sign, -2, high, UINT64_MAX);
		break;
	case INPUT_BIG_AND_HALF:
		/* The last bit of 2^(P - 2) weighs 2^-1. */
		bits = power_value(format, sign, (int)format->precision - 2, 1U);
		break;
	default:
		bits = make_smallest(format, sign);
		break;
	}

	/* The input. */
	return bits;
}

/*
 * Runs the hand table of rounding to an integral value in every column.
 */
static void
check_integral_table(
	const struct zfp_format *format)
{
	const struct integral_row *row;
	struct zfp_bits x;
	struct zfp_bits want;
	unsigned int index;
	unsigned int exceptions;
	uint64_t low_bits;
	int column;
	int raise_inexact;
	int magnitude;
	int64_t big;

	/* Every row has a fraction, so every result is inexact. */
	for (index = 0U; index < sizeof(integral_rows) / sizeof(integral_rows[0]); index++) {
		row = &integral_rows[index];
		x = integral_operand(format, row->input, row->sign);
		for (column = 0; column < COLUMNS; column++) {
			magnitude = row->magnitude[column];
			if (row->input == INPUT_BIG_AND_HALF) {
				/* The table value is added to 2^(P - 2), whose last bit weighs 2^-1. */
				low_bits = (uint64_t)magnitude << 1;
				want = power_value(format, row->sign, (int)format->precision - 2, low_bits);
			} else {
				want = small_value(format, row->sign, magnitude);
			}
			for (raise_inexact = 0; raise_inexact < 2; raise_inexact++) {
				exceptions = 0U;
				if (raise_inexact != 0)
					exceptions = ZED_FE_INEXACT;
				check_integral(format, table_modes[column], x, raise_inexact, want, exceptions, 0);
			}
		}

		/* The same rows as integers: 2^62 fits in int64_t, 2^111 does not. */
		for (column = 0; column < COLUMNS; column++) {
			magnitude = row->magnitude[column];
			big = magnitude;
			if (row->input == INPUT_BIG_AND_HALF)
				big = ((int64_t)1 << 62) + magnitude;
			if (row->sign != 0U)
				big = -big;
			for (raise_inexact = 0; raise_inexact < 2; raise_inexact++) {
				if (row->input == INPUT_BIG_AND_HALF && format->precision == 113U)
					check_int64(format, table_modes[column], x, raise_inexact, 0, 0, 0);
				else
					check_int64(format, table_modes[column], x, raise_inexact, 1, big, 1);
			}
		}
	}
}

/*
 * Runs the hand table of the limits of int64_t.
 */
static void
check_limit_table(
	const struct zfp_format *format)
{
	const struct limit_row *row;
	struct zfp_bits x;
	unsigned int index;
	int column;
	int raise_inexact;

	/* Every row, in the formats that hold its input. */
	for (index = 0U; index < sizeof(limit_rows) / sizeof(limit_rows[0]); index++) {
		row = &limit_rows[index];
		if (row->only_binary128 != 0 && format->precision != 113U)
			continue;

		/* The inputs, from the weights of the bits of each format. */
		switch (row->input) {
		case LIMIT_BELOW_HALF:
			if (format->precision == 113U)
				x = make_value(format, row->sign, 62, ((uint64_t)1 << 49) - 1U, UINT64_MAX << 49);
			else
				x = make_value(format, row->sign, 62, 0U, UINT64_MAX);
			break;
		case LIMIT_ABOVE_HALF:
			/* Bit 48 weighs 2^-1. */
			x = power_value(format, row->sign, 63, (uint64_t)1 << 48);
			break;
		case LIMIT_LAST:
			if (format->precision == 113U)
				x = make_value(format, row->sign, 62, ((uint64_t)1 << 49) - 1U, UINT64_MAX << 50);
			else
				x = make_value(format, row->sign, 62, 0U, UINT64_MAX << 1);
			break;
		case LIMIT_POWER:
			x = power_value(format, row->sign, 63, 0U);
			break;
		default:
			/* Bit 49 weighs 2^0. */
			x = power_value(format, row->sign, 63, (uint64_t)1 << 49);
			break;
		}
		for (column = 0; column < COLUMNS; column++) {
			for (raise_inexact = 0; raise_inexact < 2; raise_inexact++)
				check_int64(format, table_modes[column], x, raise_inexact, row->fits[column], row->value[column], row->inexact);
		}
	}
}

/*
 * Checks infinities and NaNs in every direction.
 */
static void
check_special(
	const struct zfp_format *format)
{
	struct zfp_bits infinity;
	struct zfp_bits quiet;
	struct zfp_bits signaling;
	struct zfp_bits quieted;
	unsigned int sign;
	int mode;

	/* Both signs, every direction. */
	for (sign = 0U; sign < 2U; sign++) {
		infinity = make_infinity(format, sign);
		quiet = make_nan(format, sign, 1, 0x1234U);
		signaling = make_nan(format, sign, 0, 0x5678U);
		quieted = make_nan(format, sign, 1, 0x5678U);
		for (mode = ZFP_ROUND_NEAREST; mode <= ZFP_ROUND_NEAREST_AWAY; mode++) {
			check_integral(format, mode, infinity, 1, infinity, 0U, 0);
			check_integral(format, mode, quiet, 1, quiet, 0U, 0);
			check_integral(format, mode, signaling, 1, quieted, ZED_FE_INVALID, 0);

			/* A signaling NaN raises with one call. */
			check(zed_raise_calls == 1U, "integral sNaN raises once %s %u", format_name(format), zed_raise_calls);

			/* None of them has an integer. */
			check_int64(format, mode, infinity, 1, 0, 0, 0);
			check_int64(format, mode, quiet, 1, 0, 0, 0);
			check_int64(format, mode, signaling, 1, 0, 0, 0);

			/* The integer form raises with one call too. */
			check(zed_raise_calls == 1U, "int64 sNaN raises once %s %u", format_name(format), zed_raise_calls);
		}
	}
}

/*
 * Checks values that need no rounding: they come back as they are and raise
 * nothing.
 */
static void
check_exact_values(
	const struct zfp_format *format)
{
	static const int64_t integers[] = { 1, -1, 7, -12345, (int64_t)1 << 40, -((int64_t)1 << 62) };
	static const int past_exponents[] = { 64, 127, 128 };
	struct zfp_bits power;
	struct zfp_bits x;
	struct zfp_bits large;
	struct zfp_bits largest;
	unsigned int index;
	unsigned int sign;
	int mode;

	/* Small integers. */
	for (index = 0U; index < sizeof(integers) / sizeof(integers[0]); index++) {
		x = make_integer(format, integers[index]);
		for (mode = ZFP_ROUND_NEAREST; mode <= ZFP_ROUND_NEAREST_AWAY; mode++) {
			check_integral(format, mode, x, 1, x, 0U, 0);
			check_int64(format, mode, x, 1, 1, integers[index], 0);
		}
	}

	/* Zeros, an odd value past every fraction and the largest value. */
	for (sign = 0U; sign < 2U; sign++) {
		x = make_zero(format, sign);
		large = power_value(format, sign, (int)format->precision - 1, 1U);
		largest = make_maximum(format, sign);
		for (mode = ZFP_ROUND_NEAREST; mode <= ZFP_ROUND_NEAREST_AWAY; mode++) {
			check_integral(format, mode, x, 1, x, 0U, 0);
			check_int64(format, mode, x, 1, 1, 0, 0);
			check_integral(format, mode, large, 1, large, 0U, 0);
			check_int64(format, mode, large, 1, 0, 0, 0);
			check_integral(format, mode, largest, 1, largest, 0U, 0);
			check_int64(format, mode, largest, 1, 0, 0, 0);

			/* Nor has a power of two at or past 2^64, whose low 64 bits can all be 0. */
			for (index = 0U; index < sizeof(past_exponents) / sizeof(past_exponents[0]); index++) {
				power = power_value(format, sign, past_exponents[index], 0U);
				check_int64(format, mode, power, 1, 0, 0, 0);
			}
		}
	}
}

/*
 * Checks the encodings the x87 processor refuses and the pseudo-denormal,
 * which is read as its value.
 */
static void
check_x87_encodings(void)
{
	const struct zfp_format *format;
	struct zfp_bits refused[2];
	struct zfp_bits invalid_result;
	struct zfp_bits pseudo;
	struct zfp_bits want;
	unsigned int index;
	unsigned int sign;
	int column;
	int magnitude;

	/* An unnormal value and a pseudo-infinity give the default NaN. */
	format = &zfp_x87_extended;
	refused[0] = make_bits(0x3fffU, (uint64_t)1 << 62);
	refused[1] = make_bits(0x7fffU, 0U);
	invalid_result = make_nan(format, 0U, 1, 0U);
	for (index = 0U; index < 2U; index++) {
		for (column = 0; column < COLUMNS; column++) {
			check_integral(format, table_modes[column], refused[index], 1, invalid_result, ZED_FE_INVALID, 0);
			check_int64(format, table_modes[column], refused[index], 1, 0, 0, 0);
		}
	}

	/* The pseudo-denormal is tiny, as the smallest value is. */
	for (sign = 0U; sign < 2U; sign++) {
		pseudo = make_bits((uint64_t)sign << 15, ((uint64_t)1 << 63) | 1U);
		for (column = 0; column < COLUMNS; column++) {
			magnitude = 0;
			if (sign == 0U && table_modes[column] == ZFP_ROUND_UPWARD)
				magnitude = 1;
			if (sign == 1U && table_modes[column] == ZFP_ROUND_DOWNWARD)
				magnitude = 1;
			want = small_value(format, sign, magnitude);
			check_integral(format, table_modes[column], pseudo, 1, want, ZED_FE_INEXACT, 0);
			if (sign != 0U)
				magnitude = -magnitude;
			check_int64(format, table_modes[column], pseudo, 1, 1, magnitude, 1);
		}
	}
}
