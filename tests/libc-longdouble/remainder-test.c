/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The exact remainders of long double encodings, of long-double-remainder.c.
 *
 * The expected values come from MPFR (oracle_fmod and oracle_remquo of
 * testlib.c), from operands built so that the remainder follows from their
 * construction, or are written here by hand from the rules of C17 7.12.10 and
 * F.10.7.
 */

#include <time.h>

#include "tests/libc-longdouble/testlib.h"
#include "src/libc/math/long-double-core.h"

/* How many random pairs of each format are divided. */
#define ROUNDS 30000

/* How many pairs of each chosen difference of exponents. */
#define DIFFERENCE_ROUNDS 200

/* How many pairs are built at a tie between two quotients. */
#define TIE_ROUNDS 3000

/* How many calls the time of the longest divisions is taken over. */
#define TIMED_CALLS 1000

/* A value no quotient of the tests has, to see that the function stores one. */
#define UNSET_QUOTIENT 12345

/*
 * One row of the hand table, for positive operands: the results of fmod and
 * of remquo, and the quotient.  A negative x turns the sign of both results,
 * and the quotient takes the sign of x / y.
 */
struct remainder_row {
	const char *x;
	const char *y;
	const char *cut;
	const char *nearest;
	int quotient;
};

/* The rows: below, at and above half, at a tie with an even and an odd quotient. */
static const struct remainder_row remainder_rows[] = {
	{ "5.5", "2", "1.5", "-0.5", 3 },
	{ "6", "2", "0", "0", 3 },
	{ "5", "2", "1", "1", 2 },
	{ "7", "2", "1", "-1", 4 },
	{ "3", "2", "1", "-1", 2 },
	{ "1", "2", "1", "1", 0 },
	{ "1.5", "2", "1.5", "-0.5", 1 },
	{ "0.75", "2", "0.75", "0.75", 0 },
	{ "2", "2", "0", "0", 1 }
};

static struct zfp_bits signed_text(const struct zfp_format *format, unsigned int sign, const char *text);
static struct zfp_bits scaled_value(const struct zfp_format *format, unsigned int sign, mpz_srcptr significand, int scale);
static void random_bits(mpz_ptr value, unsigned int count);
static void check_fmod(const struct zfp_format *format, struct zfp_bits x, struct zfp_bits y, struct zfp_bits want, unsigned int exceptions, int error);
static void check_remquo(const struct zfp_format *format, struct zfp_bits x, struct zfp_bits y, struct zfp_bits want, int want_quotient, unsigned int exceptions, int error);
static void check_oracle(const struct zfp_format *format, struct zfp_bits x, struct zfp_bits y);
static void compare_random(const struct zfp_format *format);
static void compare_differences(const struct zfp_format *format);
static void check_ties(const struct zfp_format *format);
static void check_table(const struct zfp_format *format);
static void check_range_ends(const struct zfp_format *format);
static void check_invalid(const struct zfp_format *format);
static void check_nans(const struct zfp_format *format);
static void check_x87_encodings(void);
static void time_longest(const struct zfp_format *format);

/*
 * Runs every check in both long double formats.
 */
int
main(void)
{
	unsigned int index;

	/* Both formats: the oracle, the built ties, the tables and the special operands. */
	test_start("remainder");
	for (index = 0U; index < 2U; index++) {
		compare_random(long_formats[index]);
		compare_differences(long_formats[index]);
		check_ties(long_formats[index]);
		check_table(long_formats[index]);
		check_range_ends(long_formats[index]);
		check_invalid(long_formats[index]);
		check_nans(long_formats[index]);
		time_longest(long_formats[index]);
	}

	/* The encodings only the x87 format has. */
	check_x87_encodings();

	/* The counts. */
	return test_finish();
}

/*
 * Returns the value of a text that is not negative, with a sign.
 */
static struct zfp_bits
signed_text(
	const struct zfp_format *format,
	unsigned int sign,
	const char *text)
{
	struct oracle_value value;
	struct zfp_bits bits;

	/* Reads the magnitude, which is exact in every format. */
	value = oracle_text(format, ZFP_ROUND_NEAREST, text);
	bits = value.bits;

	/* Sets the sign bit of the format. */
	if (sign != 0U) {
		if (format->precision == 113U)
			bits.high |= (uint64_t)1 << 63;
		else
			bits.high |= (uint64_t)1 << 15;
	}

	/* The signed value. */
	return bits;
}

/*
 * Returns significand * 2^scale, for a significand of 1 to P bits and a value
 * the format holds exactly.
 */
static struct zfp_bits
scaled_value(
	const struct zfp_format *format,
	unsigned int sign,
	mpz_srcptr significand,
	int scale)
{
	struct zfp_bits bits;
	mpz_t shifted;
	mpz_t upper;
	uint64_t high;
	uint64_t low;
	int length;
	int exponent;

	/* The weight of the leading bit, and emin for a value below it. */
	length = (int)mpz_sizeinbase(significand, 2);
	exponent = scale + length - 1;
	if (exponent < format->min_exponent)
		exponent = format->min_exponent;

	/* The significand in units of the last bit of that exponent; the shift is not negative. */
	mpz_init(shifted);
	mpz_init(upper);
	mpz_mul_2exp(shifted, significand, (mp_bitcnt_t)(scale - (exponent - (int)format->precision + 1)));
	low = mpz_get_ui(shifted);
	mpz_fdiv_q_2exp(upper, shifted, 64U);
	high = mpz_get_ui(upper);
	bits = make_value(format, sign, exponent, high, low);
	mpz_clear(upper);
	mpz_clear(shifted);

	/* The encoding. */
	return bits;
}

/*
 * Sets an integer to a random one of exactly count bits, count being 1 or more.
 */
static void
random_bits(
	mpz_ptr value,
	unsigned int count)
{
	unsigned int index;

	/* Takes random words enough for count bits. */
	mpz_set_ui(value, (unsigned long)random_64());
	for (index = 64U; index < count; index += 64U) {
		mpz_mul_2exp(value, value, 64U);
		mpz_add_ui(value, value, (unsigned long)random_64());
	}

	/* Cuts them to the count, with the top bit set. */
	mpz_fdiv_r_2exp(value, value, (mp_bitcnt_t)count);
	mpz_setbit(value, (mp_bitcnt_t)count - 1U);
}

/*
 * Checks fmod of one pair and its reports.
 */
static void
check_fmod(
	const struct zfp_format *format,
	struct zfp_bits x,
	struct zfp_bits y,
	struct zfp_bits want,
	unsigned int exceptions,
	int error)
{
	struct zfp_bits got;

	/* Runs the call with clean reports and compares the value and the reports. */
	zed_reset();
	got = __libm_ld_fmod(format, x, y);
	check_bits(got, want, "fmod %s x %016llx %016llx y %016llx %016llx", format_name(format),
	    (unsigned long long)x.high, (unsigned long long)x.low,
	    (unsigned long long)y.high, (unsigned long long)y.low);
	check_report(exceptions, error, "fmod report %s x %016llx %016llx y %016llx %016llx", format_name(format),
	    (unsigned long long)x.high, (unsigned long long)x.low,
	    (unsigned long long)y.high, (unsigned long long)y.low);
}

/*
 * Checks remquo of one pair, its quotient and its reports.
 */
static void
check_remquo(
	const struct zfp_format *format,
	struct zfp_bits x,
	struct zfp_bits y,
	struct zfp_bits want,
	int want_quotient,
	unsigned int exceptions,
	int error)
{
	struct zfp_bits got;
	int quotient;

	/* Runs the call with clean reports and an unset quotient. */
	zed_reset();
	quotient = UNSET_QUOTIENT;
	got = __libm_ld_remquo(format, x, y, &quotient);
	check_bits(got, want, "remquo %s x %016llx %016llx y %016llx %016llx", format_name(format),
	    (unsigned long long)x.high, (unsigned long long)x.low,
	    (unsigned long long)y.high, (unsigned long long)y.low);
	check(quotient == want_quotient, "quotient %s x %016llx %016llx y %016llx %016llx got %d want %d", format_name(format),
	    (unsigned long long)x.high, (unsigned long long)x.low,
	    (unsigned long long)y.high, (unsigned long long)y.low, quotient, want_quotient);
	check_report(exceptions, error, "remquo report %s x %016llx %016llx y %016llx %016llx", format_name(format),
	    (unsigned long long)x.high, (unsigned long long)x.low,
	    (unsigned long long)y.high, (unsigned long long)y.low);
}

/*
 * Compares both functions with the oracle for finite operands, y not zero.
 */
static void
check_oracle(
	const struct zfp_format *format,
	struct zfp_bits x,
	struct zfp_bits y)
{
	struct oracle_value cut;
	struct oracle_value nearest;
	int quotient;

	/* The oracle's remainders; neither raises anything. */
	cut = oracle_fmod(format, x, y);
	check_fmod(format, x, y, cut.bits, 0U, 0);
	nearest = oracle_remquo(format, x, y, &quotient);
	check_remquo(format, x, y, nearest.bits, quotient, 0U, 0);
}

/*
 * Divides random values from anywhere in the format.
 */
static void
compare_random(
	const struct zfp_format *format)
{
	struct zfp_bits x;
	struct zfp_bits y;
	int round;

	/* A random value is never zero, so it serves as a divisor. */
	for (round = 0; round < ROUNDS; round++) {
		x = random_any(format);
		y = random_any(format);
		check_oracle(format, x, y);
	}
}

/*
 * Divides values whose exponents differ by chosen amounts: around 0, the
 * differences the nearest quotient treats apart, around 100, and the largest.
 */
static void
compare_differences(
	const struct zfp_format *format)
{
	static const int differences[] = { -3, -2, -1, 0, 1, 2, 3, 99, 100, 101 };
	struct zfp_bits x;
	struct zfp_bits y;
	unsigned int index;
	int smallest;
	int weight;
	int round;

	/* The divisor's weight anywhere the dividend's fits, subnormal ones included. */
	smallest = format->min_exponent - (int)format->precision + 1;
	for (index = 0U; index < sizeof(differences) / sizeof(differences[0]); index++) {
		for (round = 0; round < DIFFERENCE_ROUNDS; round++) {
			weight = smallest + 3 + (int)random_below((uint64_t)(format->max_exponent - smallest - 104));
			y = random_value(format, weight, weight);
			x = random_value(format, weight + differences[index], weight + differences[index]);
			check_oracle(format, x, y);
		}
	}

	/* The longest divisions: the largest values over the smallest ones. */
	for (round = 0; round < DIFFERENCE_ROUNDS; round++) {
		x = random_value(format, format->max_exponent - 1, format->max_exponent);
		y = random_value(format, smallest, smallest + 3);
		check_oracle(format, x, y);
	}
}

/*
 * Divides x = (k + 1/2) * y, built exactly, so that the results follow from k:
 * the nearest quotient is the even one of k and k + 1.
 */
static void
check_ties(
	const struct zfp_format *format)
{
	mpz_t divisor;
	mpz_t factor;
	mpz_t k;
	mpz_t dividend;
	mpz_t low;
	struct zfp_bits x;
	struct zfp_bits y;
	struct zfp_bits half;
	struct zfp_bits negative_half;
	struct zfp_bits want;
	unsigned int divisor_bits;
	unsigned int k_bits;
	unsigned int sign_x;
	unsigned int sign_y;
	int smallest;
	int scale;
	int round;
	int quotient;
	int cut_quotient;

	/* The integers the operands are built from. */
	mpz_init(divisor);
	mpz_init(factor);
	mpz_init(k);
	mpz_init(dividend);
	mpz_init(low);
	smallest = format->min_exponent - (int)format->precision + 1;
	for (round = 0; round < TIE_ROUNDS; round++) {
		/*
		 * y = divisor * 2^scale and x = (2k + 1) * divisor * 2^(scale - 1), with
		 * the product in P bits.  Every third k is 0.
		 */
		divisor_bits = 1U + (unsigned int)random_below(format->precision - 2U);
		k_bits = 0U;
		if (round % 3 != 0)
			k_bits = 1U + (unsigned int)random_below(format->precision - divisor_bits - 1U);
		random_bits(divisor, divisor_bits);
		mpz_set_ui(k, 0U);
		if (k_bits != 0U)
			random_bits(k, k_bits);
		mpz_mul_2exp(factor, k, 1U);
		mpz_add_ui(factor, factor, 1U);
		mpz_mul(dividend, factor, divisor);
		scale = smallest + 1 + (int)random_below((uint64_t)(format->max_exponent - smallest - (int)format->precision - 1));
		sign_x = (unsigned int)round & 1U;
		sign_y = ((unsigned int)round >> 1) & 1U;
		x = scaled_value(format, sign_x, dividend, scale - 1);
		y = scaled_value(format, sign_y, divisor, scale);
		half = scaled_value(format, sign_x, divisor, scale - 1);
		negative_half = scaled_value(format, sign_x ^ 1U, divisor, scale - 1);

		/* The cut quotient is k and leaves half of y, with the sign of x. */
		check_fmod(format, x, y, half, 0U, 0);

		/* An even k stays; an odd one rounds to k + 1 and leaves minus half of y. */
		mpz_set(low, k);
		want = half;
		if (mpz_odd_p(k) != 0) {
			mpz_add_ui(low, low, 1U);
			want = negative_half;
		}

		/* The low 31 bits of n, with the sign of x / y. */
		mpz_fdiv_r_2exp(low, low, 31U);
		cut_quotient = (int)mpz_get_si(low);
		quotient = cut_quotient;
		if (sign_x != sign_y)
			quotient = -cut_quotient;
		check_remquo(format, x, y, want, quotient, 0U, 0);
	}

	/* The integers are only used here. */
	mpz_clear(low);
	mpz_clear(dividend);
	mpz_clear(k);
	mpz_clear(factor);
	mpz_clear(divisor);
}

/*
 * Runs the hand table with the four combinations of signs.
 */
static void
check_table(
	const struct zfp_format *format)
{
	const struct remainder_row *row;
	struct zfp_bits x;
	struct zfp_bits y;
	struct zfp_bits cut;
	struct zfp_bits nearest;
	unsigned int index;
	unsigned int signs;
	unsigned int sign_x;
	unsigned int sign_y;
	unsigned int sign_nearest;
	const char *magnitude;
	int quotient;

	/* Every row with every pair of signs. */
	for (index = 0U; index < sizeof(remainder_rows) / sizeof(remainder_rows[0]); index++) {
		row = &remainder_rows[index];
		for (signs = 0U; signs < 4U; signs++) {
			sign_x = signs & 1U;
			sign_y = signs >> 1;
			x = signed_text(format, sign_x, row->x);
			y = signed_text(format, sign_y, row->y);

			/* The sign of x goes to both results, and turns a negative one positive. */
			cut = signed_text(format, sign_x, row->cut);
			magnitude = row->nearest;
			sign_nearest = sign_x;
			if (magnitude[0] == '-') {
				magnitude++;
				sign_nearest = sign_x ^ 1U;
			}
			nearest = signed_text(format, sign_nearest, magnitude);

			/* The quotient has the sign of x / y. */
			quotient = row->quotient;
			if (sign_x != sign_y)
				quotient = -quotient;
			check_fmod(format, x, y, cut, 0U, 0);
			check_remquo(format, x, y, nearest, quotient, 0U, 0);
		}
	}
}

/*
 * Checks the hand values at the ends of the range, and operands that leave x as
 * it is.
 */
static void
check_range_ends(
	const struct zfp_format *format)
{
	struct zfp_bits x;
	struct zfp_bits y;
	struct zfp_bits maximum;
	struct zfp_bits smallest;
	struct zfp_bits want;
	struct zfp_bits zero;
	struct zfp_bits infinity;
	struct zfp_bits operands[4];
	const char *remainder_of_three;
	unsigned int sign_x;
	unsigned int sign_y;
	unsigned int index;

	/*
	 * 2^even is 1 modulo 3: x87's MAX is (2^64 - 1) * 2^16320 = 0, and
	 * binary128's is (2^113 - 1) * 2^16271 = 1 * 2 = 2.
	 */
	remainder_of_three = "0";
	if (format->precision == 113U)
		remainder_of_three = "2";

	/* MAX is a multiple of MIN, with a quotient whose low 31 bits are 0. */
	for (sign_x = 0U; sign_x < 2U; sign_x++) {
		for (sign_y = 0U; sign_y < 2U; sign_y++) {
			maximum = make_maximum(format, sign_x);
			y = signed_text(format, sign_y, "3");
			want = signed_text(format, sign_x, remainder_of_three);
			check_fmod(format, maximum, y, want, 0U, 0);
			check_oracle(format, maximum, y);
			smallest = make_smallest(format, sign_y);
			zero = make_zero(format, sign_x);
			check_fmod(format, maximum, smallest, zero, 0U, 0);
			check_remquo(format, maximum, smallest, zero, 0, 0U, 0);

			/* A finite x over an infinity, and a zero over anything, are x. */
			infinity = make_infinity(format, sign_y);
			operands[0] = make_maximum(format, sign_x);
			operands[1] = make_smallest(format, sign_x);
			operands[2] = signed_text(format, sign_x, "1.5");
			operands[3] = make_zero(format, sign_x);
			for (index = 0U; index < 4U; index++) {
				x = operands[index];
				check_fmod(format, x, infinity, x, 0U, 0);
				check_remquo(format, x, infinity, x, 0, 0U, 0);
			}
			x = make_zero(format, sign_x);
			y = signed_text(format, sign_y, "3");
			check_fmod(format, x, y, x, 0U, 0);
			check_remquo(format, x, y, x, 0, 0U, 0);
		}
	}
}

/*
 * Checks the domain errors: an infinite x or a zero y.
 */
static void
check_invalid(
	const struct zfp_format *format)
{
	struct zfp_bits x[4];
	struct zfp_bits y[4];
	struct zfp_bits invalid_result;
	unsigned int index;
	unsigned int signs;

	/* (inf, 1), (1, 0), (inf, inf) and (0, 0), with every pair of signs. */
	invalid_result = make_nan(format, 0U, 1, 0U);
	for (signs = 0U; signs < 4U; signs++) {
		x[0] = make_infinity(format, signs & 1U);
		y[0] = signed_text(format, signs >> 1, "1");
		x[1] = signed_text(format, signs & 1U, "1");
		y[1] = make_zero(format, signs >> 1);
		x[2] = make_infinity(format, signs & 1U);
		y[2] = make_infinity(format, signs >> 1);
		x[3] = make_zero(format, signs & 1U);
		y[3] = make_zero(format, signs >> 1);
		for (index = 0U; index < 4U; index++) {
			check_fmod(format, x[index], y[index], invalid_result, ZED_FE_INVALID, zed_edom);
			check_remquo(format, x[index], y[index], invalid_result, 0, ZED_FE_INVALID, zed_edom);
		}
	}
}

/*
 * Checks NaN operands: the first one is the result, quietly, and only a
 * signaling one raises, once.
 */
static void
check_nans(
	const struct zfp_format *format)
{
	struct zfp_bits quiet;
	struct zfp_bits signaling;
	struct zfp_bits quieted;
	struct zfp_bits others[4];
	unsigned int index;

	/* A quiet NaN and a signaling one, against numbers, zeros and infinities. */
	quiet = make_nan(format, 1U, 1, 0x1234U);
	signaling = make_nan(format, 0U, 0, 0x5678U);
	quieted = make_nan(format, 0U, 1, 0x5678U);
	others[0] = make_zero(format, 0U);
	others[1] = make_infinity(format, 0U);
	others[2] = signed_text(format, 0U, "1");
	others[3] = make_zero(format, 1U);
	for (index = 0U; index < 4U; index++) {
		check_fmod(format, quiet, others[index], quiet, 0U, 0);
		check_fmod(format, others[index], quiet, quiet, 0U, 0);
		check_remquo(format, quiet, others[index], quiet, 0, 0U, 0);
		check_remquo(format, others[index], quiet, quiet, 0, 0U, 0);
		check_fmod(format, signaling, others[index], quieted, ZED_FE_INVALID, 0);
		check_fmod(format, others[index], signaling, quieted, ZED_FE_INVALID, 0);
		check_remquo(format, signaling, others[index], quieted, 0, ZED_FE_INVALID, 0);
		check_remquo(format, others[index], signaling, quieted, 0, ZED_FE_INVALID, 0);

		/* A signaling NaN raises with one call. */
		check(zed_raise_calls == 1U, "sNaN raises once %s %u", format_name(format), zed_raise_calls);
	}

	/* Of a quiet and a signaling one, the first is the result and the exception is raised. */
	check_fmod(format, quiet, signaling, quiet, ZED_FE_INVALID, 0);
	check_remquo(format, quiet, signaling, quiet, 0, ZED_FE_INVALID, 0);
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
	struct zfp_bits one;
	struct zfp_bits smallest;
	struct zfp_bits zero;
	unsigned int index;
	unsigned int sign;

	/* An unnormal value and a pseudo-infinity give the default NaN, as either operand. */
	format = &zfp_x87_extended;
	refused[0] = make_bits(0x3fffU, (uint64_t)1 << 62);
	refused[1] = make_bits(0x7fffU, 0U);
	invalid_result = make_nan(format, 0U, 1, 0U);
	one = signed_text(format, 0U, "1");
	for (index = 0U; index < 2U; index++) {
		check_fmod(format, refused[index], one, invalid_result, ZED_FE_INVALID, 0);
		check_fmod(format, one, refused[index], invalid_result, ZED_FE_INVALID, 0);
		check_remquo(format, refused[index], one, invalid_result, 0, ZED_FE_INVALID, 0);
		check_remquo(format, one, refused[index], invalid_result, 0, ZED_FE_INVALID, 0);
	}

	/* The pseudo-denormal is 2^63 + 1 times the smallest value. */
	for (sign = 0U; sign < 2U; sign++) {
		pseudo = make_bits((uint64_t)sign << 15, ((uint64_t)1 << 63) | 1U);
		smallest = make_smallest(format, 0U);
		zero = make_zero(format, sign);
		check_fmod(format, pseudo, smallest, zero, 0U, 0);

		/* Below a larger divisor it is returned as it is. */
		check_fmod(format, pseudo, one, pseudo, 0U, 0);
		check_remquo(format, pseudo, one, pseudo, 0, 0U, 0);

		/* As a divisor, and against a divisor it must be reduced by. */
		check_oracle(format, one, pseudo);
		smallest = make_value(format, 0U, format->min_exponent, 0U, 3U);
		check_oracle(format, pseudo, smallest);
	}
}

/*
 * Times the longest divisions and prints the time; it judges nothing.  MAX is a
 * multiple of MIN, so that division ends early; it is not one of 7 * MIN, so
 * that one takes every step.
 */
static void
time_longest(
	const struct zfp_format *format)
{
	struct timespec start;
	struct timespec end;
	struct zfp_bits maximum;
	struct zfp_bits divisor[2];
	static const char *const names[2] = { "MIN", "7*MIN" };
	long microseconds;
	unsigned int index;
	int call;

	/* The largest value over the smallest and over seven times it. */
	maximum = make_maximum(format, 0U);
	divisor[0] = make_smallest(format, 0U);
	divisor[1] = make_value(format, 0U, format->min_exponent, 0U, 7U);
	for (index = 0U; index < 2U; index++) {
		(void)clock_gettime(CLOCK_MONOTONIC, &start);
		for (call = 0; call < TIMED_CALLS; call++)
			(void)__libm_ld_fmod(format, maximum, divisor[index]);
		(void)clock_gettime(CLOCK_MONOTONIC, &end);
		microseconds = (long)(end.tv_sec - start.tv_sec) * 1000000L + (end.tv_nsec - start.tv_nsec) / 1000L;
		printf("remainder: %s fmod(MAX, %s), %d calls in %ld us\n", format_name(format), names[index], TIMED_CALLS, microseconds);
	}
}
