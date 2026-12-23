/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks, operands and the oracle of the long double tests.
 *
 * This file is compiled with the headers of the host.  It takes the format
 * parameters and the names from fpformat.h, and calls none of the functions
 * declared there.
 */

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "tests/libc-longdouble/testlib.h"

/* How many failures are printed; the rest is only counted. */
#define PRINTED_FAILURES 40U

/* The bits every loaded operand has room for: more than any P. */
#define LOAD_PRECISION 256

/* The formats a loop goes through. */
const struct zfp_format *const all_formats[4] = { &zfp_binary32, &zfp_binary64, &zfp_x87_extended, &zfp_binary128 };
const struct zfp_format *const long_formats[2] = { &zfp_x87_extended, &zfp_binary128 };

/* The name printed by test_finish, and the counts it prints. */
static const char *test_name = "?";
static unsigned long check_count;
static unsigned long failure_count;

/* The state of the random numbers, which every run starts with the same value. */
static uint64_t random_state = 0x9e3779b97f4a7c15U;

static void fail(const char *message, va_list arguments);
static uint64_t bit_mask(unsigned int count);
static mpfr_rnd_t mpfr_direction(int mode);
static void set_integer(mpz_ptr integer, uint64_t high, uint64_t low);
static struct zfp_bits encode_rounded(const struct zfp_format *format, mpfr_srcptr rounded);

/*
 * Prepares MPFR and names the test.
 */
void
test_start(
	const char *name)
{
	/* The name goes in front of the counts. */
	test_name = name;

	/* An exponent range no value of the tests leaves. */
	(void)mpfr_set_emin(mpfr_get_emin_min());
	(void)mpfr_set_emax(mpfr_get_emax_max());

	/* The output of a crash still shows what came before it. */
	(void)setvbuf(stdout, NULL, _IOLBF, 0);
}

/*
 * Prints the counts and chooses the exit status.
 */
int
test_finish(void)
{
	/* The line the script adds up. */
	printf("%s: %lu checks, %lu failed\n", test_name, check_count, failure_count);
	mpfr_free_cache();

	/* A test that checked nothing has not passed. */
	if (failure_count != 0U || check_count == 0U)
		return 1;

	/* Succeeded: every check held. */
	return 0;
}

/*
 * Counts a failure and prints its message, unless many have been printed.
 */
static void
fail(
	const char *message,
	va_list arguments)
{
	/* Stops printing after the first ones. */
	failure_count++;
	if (failure_count > PRINTED_FAILURES)
		return;

	/* One line for each. */
	printf("FAILED: ");
	(void)vprintf(message, arguments);
	printf("\n");
}

/*
 * Counts one check and reports it when it does not hold.
 */
void
check(
	int condition,
	const char *message,
	...)
{
	va_list arguments;

	/* A check that holds is only counted. */
	check_count++;
	if (condition)
		return;

	/* The failure. */
	va_start(arguments, message);
	fail(message, arguments);
	va_end(arguments);
}

/*
 * Checks that an encoding is the wanted one.
 */
void
check_bits(
	struct zfp_bits got,
	struct zfp_bits want,
	const char *message,
	...)
{
	va_list arguments;

	/* Equal bits are only counted. */
	check_count++;
	if (got.high == want.high && got.low == want.low)
		return;

	/* The failure, and the two encodings below it. */
	va_start(arguments, message);
	fail(message, arguments);
	va_end(arguments);
	if (failure_count <= PRINTED_FAILURES) {
		printf("        got %016llx %016llx, want %016llx %016llx\n",
		    (unsigned long long)got.high, (unsigned long long)got.low,
		    (unsigned long long)want.high, (unsigned long long)want.low);
	}
}

/*
 * Checks the exceptions and errno since the last zed_reset, and that they were
 * raised with at most one call of feraiseexcept.
 */
void
check_report(
	unsigned int want_exceptions,
	int want_errno,
	const char *message,
	...)
{
	va_list arguments;
	int want_mark;

	/* An errno that was not touched still has the mark of zed_reset. */
	want_mark = -77;
	if (want_errno != 0)
		want_mark = want_errno;

	/* All right is only counted. */
	check_count++;
	if (zed_raised == want_exceptions && zed_errno == want_mark && zed_raise_calls <= 1U)
		return;

	/* The failure, and what was reported below it. */
	va_start(arguments, message);
	fail(message, arguments);
	va_end(arguments);
	if (failure_count <= PRINTED_FAILURES) {
		printf("        raised 0x%x, want 0x%x; errno %d, want %d; %u raising calls, want 1 at most\n",
		    zed_raised, want_exceptions, zed_errno, want_mark, zed_raise_calls);
	}
}

/*
 * Translates status bits to exceptions.
 */
unsigned int
exceptions_of(
	unsigned int status)
{
	unsigned int exceptions;

	/* One exception for each bit. */
	exceptions = 0U;
	if ((status & ZFP_INEXACT) != 0U)
		exceptions |= ZED_FE_INEXACT;
	if ((status & ZFP_OVERFLOW) != 0U)
		exceptions |= ZED_FE_OVERFLOW;
	if ((status & ZFP_UNDERFLOW) != 0U)
		exceptions |= ZED_FE_UNDERFLOW;

	/* The set of them. */
	return exceptions;
}

/*
 * Tells which errno a status asks for.
 */
int
errno_of(
	unsigned int status)
{
	/* A result out of range. */
	if ((status & (ZFP_OVERFLOW | ZFP_UNDERFLOW)) != 0U)
		return zed_erange;

	/* None: errno is not touched. */
	return 0;
}

/*
 * Names a format in messages.
 */
const char *
format_name(
	const struct zfp_format *format)
{
	/* The precision tells the four apart. */
	if (format->precision == 24U)
		return "binary32";
	if (format->precision == 53U)
		return "binary64";
	if (format->precision == 64U)
		return "x87";

	/* The last one. */
	return "binary128";
}

/*
 * Names a direction in messages.
 */
const char *
mode_name(
	int mode)
{
	static const char *const names[] = { "nearest", "zero", "down", "up", "away" };

	/* The names are in the order of the values. */
	return names[mode];
}

/*
 * Puts two halves together.
 */
struct zfp_bits
make_bits(
	uint64_t high,
	uint64_t low)
{
	struct zfp_bits bits;

	/* The two halves as they are. */
	bits.high = high;
	bits.low = low;
	return bits;
}

/*
 * Returns a word with the low count bits set, count being 0 to 64.
 */
static uint64_t
bit_mask(
	unsigned int count)
{
	/* A shift by the whole width is not defined. */
	if (count >= 64U)
		return UINT64_MAX;

	/* The bits below the one at count. */
	return ((uint64_t)1 << count) - 1U;
}

/*
 * Encodes a sign, an exponent and a significand.
 *
 * Values referenced: IEEE 754-2019 3.4 (the interchange formats), Intel SDM
 * volume 1, 4.2.2 (the double extended format).
 */
struct zfp_bits
make_value(
	const struct zfp_format *format,
	unsigned int sign,
	int exponent,
	uint64_t high,
	uint64_t low)
{
	struct zfp_bits bits;
	uint64_t field;
	unsigned int leading;
	unsigned int fraction_bits;

	/* The exponent field is 0 without a leading bit, and counts from 1 at emin with it. */
	fraction_bits = format->precision - 1U;
	if (fraction_bits >= 64U)
		leading = (unsigned int)(high >> (fraction_bits - 64U)) & 1U;
	else
		leading = (unsigned int)(low >> fraction_bits) & 1U;
	field = 0U;
	if (leading != 0U)
		field = (uint64_t)(exponent - format->min_exponent + 1);

	/* A wrong use of this function is an error of the test. */
	if (leading == 0U && exponent != format->min_exponent)
		abort();
	if (exponent < format->min_exponent || exponent > format->max_exponent + 1)
		abort();

	/* The x87 format stores the leading bit and keeps the field in the high half. */
	if (format->precision == 64U)
		return make_bits(((uint64_t)sign << 15) | field, low);

	/* binary128 has 48 bits of its fraction in the high half. */
	if (format->precision == 113U)
		return make_bits(((uint64_t)sign << 63) | (field << 48) | (high & bit_mask(48U)), low);

	/* The two small formats use only the low half. */
	bits.high = 0U;
	bits.low = low & bit_mask(fraction_bits);
	bits.low |= field << fraction_bits;
	bits.low |= (uint64_t)sign << (fraction_bits + format->exponent_bits);
	return bits;
}

/*
 * Makes a zero.
 */
struct zfp_bits
make_zero(
	const struct zfp_format *format,
	unsigned int sign)
{
	/* No significand at all. */
	return make_value(format, sign, format->min_exponent, 0U, 0U);
}

/*
 * Makes an infinity: the field above emax with only the leading bit.
 */
struct zfp_bits
make_infinity(
	const struct zfp_format *format,
	unsigned int sign)
{
	/* The leading bit of binary128 is in the high half. */
	if (format->precision == 113U)
		return make_value(format, sign, format->max_exponent + 1, (uint64_t)1 << 48, 0U);

	/* In the others it is in the low half. */
	return make_value(format, sign, format->max_exponent + 1, 0U, (uint64_t)1 << (format->precision - 1U));
}

/*
 * Makes the largest finite value: P ones at emax.
 */
struct zfp_bits
make_maximum(
	const struct zfp_format *format,
	unsigned int sign)
{
	/* binary128 fills the low half and 49 bits of the high one. */
	if (format->precision == 113U)
		return make_value(format, sign, format->max_exponent, bit_mask(49U), UINT64_MAX);

	/* The others fill P bits of the low half. */
	return make_value(format, sign, format->max_exponent, 0U, bit_mask(format->precision));
}

/*
 * Makes the smallest normal value: 2^emin.
 */
struct zfp_bits
make_smallest_normal(
	const struct zfp_format *format,
	unsigned int sign)
{
	/* The leading bit of binary128 is in the high half. */
	if (format->precision == 113U)
		return make_value(format, sign, format->min_exponent, (uint64_t)1 << 48, 0U);

	/* In the others it is in the low half. */
	return make_value(format, sign, format->min_exponent, 0U, (uint64_t)1 << (format->precision - 1U));
}

/*
 * Makes the smallest subnormal value: the last bit alone.
 */
struct zfp_bits
make_smallest(
	const struct zfp_format *format,
	unsigned int sign)
{
	/* 2^(emin - P + 1). */
	return make_value(format, sign, format->min_exponent, 0U, 1U);
}

/*
 * Makes a NaN with a payload.
 */
struct zfp_bits
make_nan(
	const struct zfp_format *format,
	unsigned int sign,
	int quiet,
	uint32_t payload)
{
	struct zfp_bits bits;
	uint64_t top;

	/* An infinity with a fraction. */
	bits = make_infinity(format, sign);

	/* binary32 has 22 bits for a payload. */
	if (format->precision == 24U)
		payload &= 0x3fffffU;
	bits.low |= payload;
	if (!quiet)
		return bits;

	/* The top bit of the fraction makes it quiet. */
	if (format->precision == 113U) {
		bits.high |= (uint64_t)1 << 47;
		return bits;
	}

	/* The formats with the fraction in the low half. */
	top = (uint64_t)1 << (format->precision - 2U);
	bits.low |= top;
	return bits;
}

/*
 * Encodes a small integer.
 */
struct zfp_bits
make_integer(
	const struct zfp_format *format,
	int64_t value)
{
	struct zfp_bits bits;
	mpfr_t exact;

	/* The tests only ask for integers every format holds. */
	mpfr_init2(exact, (mpfr_prec_t)format->precision);
	if (mpfr_set_si(exact, (long)value, MPFR_RNDN) != 0)
		abort();
	bits = encode_rounded(format, exact);
	mpfr_clear(exact);

	/* Succeeded: the integer. */
	return bits;
}

/*
 * Returns the next random word.
 *
 * Values referenced: the xorshift64* generator, Vigna, "An experimental
 * exploration of Marsaglia's xorshift generators, scrambled" (2016).
 */
uint64_t
random_64(void)
{
	/* The three shifts of the generator, and the multiplier that mixes them. */
	random_state ^= random_state >> 12;
	random_state ^= random_state << 25;
	random_state ^= random_state >> 27;
	return random_state * 0x2545f4914f6cdd1dU;
}

/*
 * Returns a random number below limit, which is not 0.
 */
uint64_t
random_below(
	uint64_t limit)
{
	/* The remainder is even enough for a test. */
	return random_64() % limit;
}

/*
 * Makes a random value whose leading bit is in a range of weights.
 */
struct zfp_bits
random_value(
	const struct zfp_format *format,
	int lowest,
	int highest)
{
	uint64_t high;
	uint64_t low;
	uint64_t kind;
	unsigned int position;
	unsigned int sign;
	unsigned int index;
	int smallest;
	int weight;

	/* A weight of the range that the format has. */
	smallest = format->min_exponent - (int)format->precision + 1;
	if (lowest < smallest)
		lowest = smallest;
	if (highest > format->max_exponent)
		highest = format->max_exponent;
	weight = lowest + (int)random_below((uint64_t)(highest - lowest) + 1U);

	/* The bits below the leading one, of one of four kinds. */
	kind = random_below(4U);
	high = random_64();
	low = random_64();
	if (kind == 1U) {
		/* A few bits. */
		high = 0U;
		low = 0U;
		for (index = 0U; index < 3U; index++) {
			position = (unsigned int)random_below(format->precision);
			if (position >= 64U)
				high |= (uint64_t)1 << (position - 64U);
			else
				low |= (uint64_t)1 << position;
		}
	} else if (kind == 2U) {
		/* Ones, all but a few at the end. */
		high = UINT64_MAX;
		low = UINT64_MAX << random_below(8U);
	} else if (kind == 3U) {
		/* Zeros between the leading bit and a few at the end. */
		high = 0U;
		low = random_below(8U);
	}

	/* The leading bit goes to its place: P - 1, or lower below emin. */
	position = format->precision - 1U;
	if (weight < format->min_exponent) {
		position -= (unsigned int)(format->min_exponent - weight);
		weight = format->min_exponent;
	}
	if (position >= 64U) {
		high &= bit_mask(position - 64U);
		high |= (uint64_t)1 << (position - 64U);
	} else {
		high = 0U;
		low &= bit_mask(position);
		low |= (uint64_t)1 << position;
	}

	/* A random sign. */
	sign = (unsigned int)random_below(2U);
	return make_value(format, sign, weight, high, low);
}

/*
 * Makes a random value from anywhere in the format.
 */
struct zfp_bits
random_any(
	const struct zfp_format *format)
{
	uint64_t where;

	/* Half of them near 1, and the ends of the range more often than by chance. */
	where = random_below(8U);
	if (where == 0U)
		return random_value(format, format->min_exponent - 200, format->min_exponent + 2);
	if (where == 1U)
		return random_value(format, format->max_exponent - 2, format->max_exponent);
	if (where <= 3U)
		return random_value(format, format->min_exponent - 200, format->max_exponent);

	/* Near 1. */
	return random_value(format, -(int)format->precision - 2, (int)format->precision + 2);
}

/*
 * Returns MPFR's name of a direction.
 */
static mpfr_rnd_t
mpfr_direction(
	int mode)
{
	/* The four directions of the environment. */
	if (mode == ZFP_ROUND_TOWARDZERO)
		return MPFR_RNDZ;
	if (mode == ZFP_ROUND_DOWNWARD)
		return MPFR_RNDD;
	if (mode == ZFP_ROUND_UPWARD)
		return MPFR_RNDU;

	/* The nearest, to even. */
	return MPFR_RNDN;
}

/*
 * Sets an integer from two halves.
 */
static void
set_integer(
	mpz_ptr integer,
	uint64_t high,
	uint64_t low)
{
	/* The host's long has 64 bits. */
	mpz_set_ui(integer, (unsigned long)high);
	mpz_mul_2exp(integer, integer, 64U);
	mpz_add_ui(integer, integer, (unsigned long)low);
}

/*
 * Reads an encoding into MPFR.
 */
void
oracle_load(
	mpfr_ptr value,
	const struct zfp_format *format,
	struct zfp_bits bits)
{
	mpz_t integer;
	uint64_t field;
	uint64_t high;
	uint64_t low;
	unsigned int sign;
	int exponent;

	/* The parts of the encoding, with the leading bit the format leaves out. */
	high = 0U;
	if (format->precision == 64U) {
		sign = (unsigned int)(bits.high >> 15) & 1U;
		field = bits.high & 0x7fffU;
		low = bits.low;
	} else if (format->precision == 113U) {
		sign = (unsigned int)(bits.high >> 63);
		field = (bits.high >> 48) & 0x7fffU;
		high = bits.high & bit_mask(48U);
		if (field != 0U)
			high |= (uint64_t)1 << 48;
		low = bits.low;
	} else {
		sign = (unsigned int)(bits.low >> (format->precision - 1U + format->exponent_bits)) & 1U;
		field = (bits.low >> (format->precision - 1U)) & bit_mask(format->exponent_bits);
		low = bits.low & bit_mask(format->precision - 1U);
		if (field != 0U)
			low |= (uint64_t)1 << (format->precision - 1U);
	}

	/* The field above emax: an infinity, as no test loads a NaN. */
	if (field == bit_mask(format->exponent_bits)) {
		mpfr_set_inf(value, 1);
		if (sign != 0U)
			mpfr_neg(value, value, MPFR_RNDN);
		return;
	}

	/* The weight of the last bit; the fields 0 and 1 share it. */
	if (field == 0U)
		field = 1U;
	exponent = (int)field - 1 + format->min_exponent - (int)format->precision + 1;

	/* The value, which has at most P bits. */
	mpz_init(integer);
	set_integer(integer, high, low);
	if (mpfr_set_z_2exp(value, integer, (mpfr_exp_t)exponent, MPFR_RNDN) != 0)
		abort();
	mpz_clear(integer);

	/* A negative zero has a sign too. */
	if (sign != 0U)
		mpfr_neg(value, value, MPFR_RNDN);
}

/*
 * Encodes a value that the format holds exactly.
 */
static struct zfp_bits
encode_rounded(
	const struct zfp_format *format,
	mpfr_srcptr rounded)
{
	struct zfp_bits bits;
	mpfr_t scaled;
	mpz_t integer;
	mpz_t half;
	uint64_t high;
	uint64_t low;
	unsigned int sign;
	int exponent;

	/* The values without a leading bit. */
	sign = 0U;
	if (mpfr_signbit(rounded) != 0)
		sign = 1U;
	if (mpfr_zero_p(rounded) != 0)
		return make_zero(format, sign);
	if (mpfr_inf_p(rounded) != 0)
		return make_infinity(format, sign);

	/* MPFR's significand is below 1, so its exponent is one more than the weight. */
	exponent = (int)(mpfr_get_exp(rounded) - 1);
	if (exponent < format->min_exponent)
		exponent = format->min_exponent;

	/* The value in units of its last bit is an integer. */
	mpfr_init2(scaled, LOAD_PRECISION);
	mpz_init(integer);
	mpz_init(half);
	(void)mpfr_abs(scaled, rounded, MPFR_RNDN);
	(void)mpfr_mul_2si(scaled, scaled, (long)format->precision - 1 - exponent, MPFR_RNDN);
	if (mpfr_integer_p(scaled) == 0)
		abort();
	(void)mpfr_get_z(integer, scaled, MPFR_RNDN);

	/* Its two halves. */
	low = mpz_get_ui(integer);
	mpz_fdiv_q_2exp(half, integer, 64U);
	high = mpz_get_ui(half);
	bits = make_value(format, sign, exponent, high, low);
	mpz_clear(half);
	mpz_clear(integer);
	mpfr_clear(scaled);

	/* Succeeded: the encoding. */
	return bits;
}

/*
 * Fits a result rounded to P bits into the range of the format.
 *
 * Values referenced: IEEE 754-2019 7.4 and 7.5; the use of mpfr_check_range
 * and mpfr_subnormalize is that of the MPFR manual, "Exception related
 * functions".
 */
struct oracle_value
oracle_finish(
	const struct zfp_format *format,
	int mode,
	mpfr_ptr rounded,
	int ternary)
{
	struct oracle_value result;
	mpfr_rnd_t direction;
	mpfr_exp_t weight;
	unsigned int sign;
	int away;

	/* A zero of P bits and no range limit is an exact one. */
	direction = mpfr_direction(mode);
	result.status = 0U;
	if (mpfr_zero_p(rounded) != 0) {
		if (ternary != 0)
			abort();
		result.bits = encode_rounded(format, rounded);
		return result;
	}

	/* The weight of the leading bit decides both ends of the range. */
	sign = 0U;
	if (mpfr_signbit(rounded) != 0)
		sign = 1U;
	weight = mpfr_get_exp(rounded) - 1;

	/* Overflow: the infinity, or the largest value when the direction leads back. */
	if (weight > format->max_exponent) {
		away = 1;
		if (mode == ZFP_ROUND_TOWARDZERO)
			away = 0;
		if (mode == ZFP_ROUND_DOWNWARD && sign == 0U)
			away = 0;
		if (mode == ZFP_ROUND_UPWARD && sign == 1U)
			away = 0;
		result.bits = make_maximum(format, sign);
		if (away)
			result.bits = make_infinity(format, sign);
		result.status = ZFP_OVERFLOW | ZFP_INEXACT;
		return result;
	}

	/* A tiny value has fewer bits; MPFR rounds the exact one again. */
	if (weight < format->min_exponent) {
		(void)mpfr_set_emin((mpfr_exp_t)format->min_exponent - (mpfr_exp_t)format->precision + 2);
		ternary = mpfr_check_range(rounded, ternary, direction);
		ternary = mpfr_subnormalize(rounded, ternary, direction);
		(void)mpfr_set_emin(mpfr_get_emin_min());
		if (ternary != 0)
			result.status = ZFP_UNDERFLOW;
	}

	/* Inexact when anything was lost. */
	if (ternary != 0)
		result.status |= ZFP_INEXACT;
	result.bits = encode_rounded(format, rounded);

	/* Succeeded: the result in the format. */
	return result;
}

/*
 * Rounds (wide + d) * 2^scale, with d one half when sticky is set.
 */
struct oracle_value
oracle_pack(
	const struct zfp_format *format,
	int mode,
	unsigned int sign,
	int64_t scale,
	const struct zfp_wide *wide,
	int sticky)
{
	struct oracle_value result;
	mpfr_t rounded;
	mpz_t integer;
	unsigned int index;
	int ternary;

	/* The integer 2 * wide, and 1 more for the rest. */
	mpz_init(integer);
	for (index = ZFP_WIDE_LIMBS; index != 0U; index--) {
		mpz_mul_2exp(integer, integer, 64U);
		mpz_add_ui(integer, integer, (unsigned long)wide->limb[index - 1U]);
	}
	mpz_mul_2exp(integer, integer, 1U);
	if (sticky)
		mpz_add_ui(integer, integer, 1U);

	/* One rounding to P bits; a zero needs its sign afterwards. */
	if (sign != 0U)
		mpz_neg(integer, integer);
	mpfr_init2(rounded, (mpfr_prec_t)format->precision);
	ternary = mpfr_set_z_2exp(rounded, integer, (mpfr_exp_t)(scale - 1), mpfr_direction(mode));
	if (mpfr_zero_p(rounded) != 0 && sign != 0U)
		mpfr_set_zero(rounded, -1);
	result = oracle_finish(format, mode, rounded, ternary);
	mpfr_clear(rounded);
	mpz_clear(integer);

	/* Succeeded: the packed value. */
	return result;
}

/*
 * Reads a number as text.
 */
struct oracle_value
oracle_text(
	const struct zfp_format *format,
	int mode,
	const char *text)
{
	struct oracle_value result;
	mpfr_t rounded;
	char *end;
	int ternary;

	/* MPFR rounds the text once to P bits. */
	mpfr_init2(rounded, (mpfr_prec_t)format->precision);
	ternary = mpfr_strtofr(rounded, text, &end, 0, mpfr_direction(mode));
	if (*end != '\0' || end == text)
		abort();
	result = oracle_finish(format, mode, rounded, ternary);
	mpfr_clear(rounded);

	/* Succeeded: the value of the text. */
	return result;
}

/*
 * Computes x * y + z.
 */
struct oracle_value
oracle_fma(
	const struct zfp_format *format,
	int mode,
	struct zfp_bits x,
	struct zfp_bits y,
	struct zfp_bits z)
{
	struct oracle_value result;
	mpfr_t left;
	mpfr_t right;
	mpfr_t addend;
	mpfr_t rounded;
	int product_negative;
	int negative;
	int ternary;

	/* The operands, exactly. */
	mpfr_inits2(LOAD_PRECISION, left, right, addend, (mpfr_ptr)0);
	mpfr_init2(rounded, (mpfr_prec_t)format->precision);
	oracle_load(left, format, x);
	oracle_load(right, format, y);
	oracle_load(addend, format, z);

	/* One rounding to P bits. */
	ternary = mpfr_fma(rounded, left, right, addend, mpfr_direction(mode));

	/*
	 * The sign of an exact zero: that of the two terms when they agree, and
	 * that of the direction otherwise.
	 *
	 * Values referenced: IEEE 754-2019 6.3.
	 */
	if (mpfr_zero_p(rounded) != 0) {
		product_negative = mpfr_signbit(left) != 0;
		if (mpfr_signbit(right) != 0)
			product_negative = !product_negative;
		negative = mode == ZFP_ROUND_DOWNWARD;
		if (product_negative == (mpfr_signbit(addend) != 0))
			negative = product_negative;
		mpfr_set_zero(rounded, 1);
		if (negative)
			mpfr_set_zero(rounded, -1);
	}

	/* Fits it into the format. */
	result = oracle_finish(format, mode, rounded, ternary);
	mpfr_clears(left, right, addend, rounded, (mpfr_ptr)0);
	return result;
}

/*
 * Computes the square root of a value that is not below 0.
 */
struct oracle_value
oracle_sqrt(
	const struct zfp_format *format,
	int mode,
	struct zfp_bits x)
{
	struct oracle_value result;
	mpfr_t operand;
	mpfr_t rounded;
	int ternary;

	/* One rounding; MPFR gives -0 for -0. */
	mpfr_init2(operand, LOAD_PRECISION);
	mpfr_init2(rounded, (mpfr_prec_t)format->precision);
	oracle_load(operand, format, x);
	ternary = mpfr_sqrt(rounded, operand, mpfr_direction(mode));
	result = oracle_finish(format, mode, rounded, ternary);
	mpfr_clear(rounded);
	mpfr_clear(operand);

	/* Succeeded: the root. */
	return result;
}

/*
 * Computes x - y.
 */
struct oracle_value
oracle_subtract(
	const struct zfp_format *format,
	int mode,
	struct zfp_bits x,
	struct zfp_bits y)
{
	struct zfp_bits one;
	struct zfp_bits minus_y;

	/* The same value as x * 1 + (-y), the sign of a zero included. */
	one = make_integer(format, 1);
	minus_y = y;
	if (format->precision == 64U)
		minus_y.high ^= (uint64_t)1 << 15;
	else if (format->precision == 113U)
		minus_y.high ^= (uint64_t)1 << 63;
	else
		minus_y.low ^= (uint64_t)1 << (format->precision - 1U + format->exponent_bits);
	return oracle_fma(format, mode, x, one, minus_y);
}

/*
 * Computes x * 2^n.
 */
struct oracle_value
oracle_scale(
	const struct zfp_format *format,
	int mode,
	struct zfp_bits x,
	int64_t n)
{
	struct oracle_value result;
	mpfr_t rounded;

	/* Exact with P bits, so only the range can change it. */
	mpfr_init2(rounded, (mpfr_prec_t)format->precision);
	oracle_load(rounded, format, x);
	if (mpfr_mul_2si(rounded, rounded, (long)n, MPFR_RNDN) != 0)
		abort();
	result = oracle_finish(format, mode, rounded, 0);
	mpfr_clear(rounded);

	/* Succeeded: the scaled value. */
	return result;
}

/*
 * Rounds a value to an integral one.
 */
struct oracle_value
oracle_integral(
	const struct zfp_format *format,
	int mode,
	struct zfp_bits x)
{
	struct oracle_value result;
	mpfr_t operand;
	mpfr_t rounded;

	/* The integral value has no more bits than x or than P. */
	mpfr_init2(operand, LOAD_PRECISION);
	mpfr_init2(rounded, (mpfr_prec_t)format->precision);
	oracle_load(operand, format, x);
	if (mode == ZFP_ROUND_NEAREST_AWAY)
		(void)mpfr_round(rounded, operand);
	else
		(void)mpfr_rint(rounded, operand, mpfr_direction(mode));

	/* A zero keeps the sign of x. */
	if (mpfr_zero_p(rounded) != 0) {
		mpfr_set_zero(rounded, 1);
		if (mpfr_signbit(operand) != 0)
			mpfr_set_zero(rounded, -1);
	}

	/* Inexact when the value changed. */
	result.bits = encode_rounded(format, rounded);
	result.status = 0U;
	if (mpfr_equal_p(rounded, operand) == 0)
		result.status = ZFP_INEXACT;
	mpfr_clear(rounded);
	mpfr_clear(operand);

	/* Succeeded: the integral value. */
	return result;
}

/*
 * Computes the remainder of the quotient cut to an integer.
 */
struct oracle_value
oracle_fmod(
	const struct zfp_format *format,
	struct zfp_bits x,
	struct zfp_bits y)
{
	struct oracle_value result;
	mpfr_t dividend;
	mpfr_t divisor;
	mpfr_t remainder;
	int ternary;

	/* The remainder is exact in P bits. */
	mpfr_inits2(LOAD_PRECISION, dividend, divisor, (mpfr_ptr)0);
	mpfr_init2(remainder, (mpfr_prec_t)format->precision);
	oracle_load(dividend, format, x);
	oracle_load(divisor, format, y);
	ternary = mpfr_fmod(remainder, dividend, divisor, MPFR_RNDN);
	if (ternary != 0)
		abort();

	/* A zero has the sign of x. */
	if (mpfr_zero_p(remainder) != 0) {
		mpfr_set_zero(remainder, 1);
		if (mpfr_signbit(dividend) != 0)
			mpfr_set_zero(remainder, -1);
	}
	result.bits = encode_rounded(format, remainder);
	result.status = 0U;
	mpfr_clears(dividend, divisor, remainder, (mpfr_ptr)0);

	/* Succeeded: the remainder. */
	return result;
}

/*
 * Computes the remainder of the nearest quotient, and the quotient's low bits.
 *
 * The quotient is computed as an integer: n = (x - r) / y exactly, so that all
 * 31 bits are known to be right.
 */
struct oracle_value
oracle_remquo(
	const struct zfp_format *format,
	struct zfp_bits x,
	struct zfp_bits y,
	int *quotient)
{
	struct oracle_value result;
	mpfr_t dividend;
	mpfr_t divisor;
	mpfr_t remainder;
	mpq_t exact_dividend;
	mpq_t exact_divisor;
	mpq_t exact_remainder;
	mpq_t exact_quotient;
	mpz_t low;
	int magnitude;
	int ternary;

	/* The remainder is exact in P bits. */
	mpfr_inits2(LOAD_PRECISION, dividend, divisor, (mpfr_ptr)0);
	mpfr_init2(remainder, (mpfr_prec_t)format->precision);
	oracle_load(dividend, format, x);
	oracle_load(divisor, format, y);
	ternary = mpfr_remainder(remainder, dividend, divisor, MPFR_RNDN);
	if (ternary != 0)
		abort();

	/* The quotient as a rational number, which must be an integer. */
	mpq_inits(exact_dividend, exact_divisor, exact_remainder, exact_quotient, (mpq_ptr)0);
	mpfr_get_q(exact_dividend, dividend);
	mpfr_get_q(exact_divisor, divisor);
	mpfr_get_q(exact_remainder, remainder);
	mpq_sub(exact_quotient, exact_dividend, exact_remainder);
	mpq_div(exact_quotient, exact_quotient, exact_divisor);
	if (mpz_cmp_ui(mpq_denref(exact_quotient), 1U) != 0)
		abort();

	/* Its low 31 bits, with the sign of x / y. */
	mpz_init(low);
	mpz_abs(low, mpq_numref(exact_quotient));
	mpz_fdiv_r_2exp(low, low, 31U);
	magnitude = (int)mpz_get_si(low);
	*quotient = magnitude;
	if ((mpfr_signbit(dividend) != 0) != (mpfr_signbit(divisor) != 0))
		*quotient = -magnitude;
	mpz_clear(low);
	mpq_clears(exact_dividend, exact_divisor, exact_remainder, exact_quotient, (mpq_ptr)0);

	/* A zero has the sign of x. */
	if (mpfr_zero_p(remainder) != 0) {
		mpfr_set_zero(remainder, 1);
		if (mpfr_signbit(dividend) != 0)
			mpfr_set_zero(remainder, -1);
	}
	result.bits = encode_rounded(format, remainder);
	result.status = 0U;
	mpfr_clears(dividend, divisor, remainder, (mpfr_ptr)0);

	/* Succeeded: the remainder. */
	return result;
}

/*
 * Prints a value.
 */
int
oracle_print(
	char *output,
	size_t size,
	const struct zfp_format *format,
	int mode,
	struct zfp_bits x,
	char conversion,
	int precision)
{
	mpfr_t value;
	char style[8];
	int length;

	/* MPFR's printf takes the direction as an argument in place of the *. */
	(void)snprintf(style, sizeof(style), "%%.*R*%c", conversion);
	mpfr_init2(value, LOAD_PRECISION);
	oracle_load(value, format, x);
	length = mpfr_snprintf(output, size, style, precision, mpfr_direction(mode), value);
	mpfr_clear(value);
	if (length < 0 || (size_t)length >= size)
		abort();

	/* Succeeded: the length of the text. */
	return length;
}

/*
 * Orders two values.
 */
int
oracle_compare(
	const struct zfp_format *format,
	struct zfp_bits x,
	struct zfp_bits y)
{
	mpfr_t left;
	mpfr_t right;
	int order;

	/* MPFR orders infinities and equal zeros as numbers. */
	mpfr_inits2(LOAD_PRECISION, left, right, (mpfr_ptr)0);
	oracle_load(left, format, x);
	oracle_load(right, format, y);
	order = mpfr_cmp(left, right);
	mpfr_clears(left, right, (mpfr_ptr)0);

	/* The sign alone. */
	if (order < 0)
		return -1;
	if (order > 0)
		return 1;

	/* Equal. */
	return 0;
}
