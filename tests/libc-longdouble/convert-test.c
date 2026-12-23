/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text-to-number conversion of float-parse.c: float_parse_text in every
 * format and direction, and strtof, strtod and strtold.
 *
 * The expected values come from MPFR's reading of the same text, from exact
 * integers of GMP, or are written here by hand from the rules of C17 7.22.1.3
 * and IEEE 754-2019.
 */

#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "tests/libc-longdouble/testlib.h"
#include "src/libc/float-parse.h"

/* How many random decimal and hexadecimal texts each format and direction reads. */
#define RANDOM_ROUNDS 20000

/* How many random values of each format are printed long and read back. */
#define PRINTED_ROUNDS 400

/* The room for a random text and for a printed value. */
#define TEXT_SIZE 256U
#define PRINTED_SIZE 512U

/* The zeros put between a midpoint and a last 1: more than any kept digit. */
#define FAR_ZEROS 12000U

/* The nines put after a digit that was lowered by one. */
#define NINES 50U

/* How many random numbers around the word division each format and direction reads. */
#define WORD_ROUNDS 3000

/* The room of the longest input, more than 2^16 digits. */
#define LONG_SIZE 131072U

/* The library's functions that a program calls, under the names of the test. */
float zed_strtof(const char *string, char **end);
double zed_strtod(const char *string, char **end);
long double zed_strtold(const char *string, char **end);

/* What a text of the syntax table stands for. */
enum meaning {
	MEANING_NUMBER,
	MEANING_NOTHING,
	MEANING_INFINITY,
	MEANING_NAN
};

/* One text of the syntax table: how much of it is taken, and what that is. */
struct syntax_row {
	const char *text;
	size_t end;
	enum meaning meaning;

	/* For a number, the same value written plainly. */
	const char *same;

	/* For an infinity and a NaN, the sign. */
	unsigned int sign;
};

/*
 * The syntax and the end of the text, written by hand from C17 7.22.1.3: the
 * longest beginning that has the expected form is taken.
 */
static const struct syntax_row syntax_rows[] = {
	{ "  +12.5e3xyz", 9, MEANING_NUMBER, "12500", 0 },
	{ "\t\n\v\f\r 1", 7, MEANING_NUMBER, "1", 0 },
	{ "1e", 1, MEANING_NUMBER, "1", 0 },
	{ "1e+", 1, MEANING_NUMBER, "1", 0 },
	{ "1e-x", 1, MEANING_NUMBER, "1", 0 },
	{ "1.e2", 4, MEANING_NUMBER, "100", 0 },
	{ "1E5", 3, MEANING_NUMBER, "100000", 0 },
	{ "5E-1", 4, MEANING_NUMBER, "0.5", 0 },
	{ ".5", 2, MEANING_NUMBER, "0.5", 0 },
	{ "-.5", 3, MEANING_NUMBER, "-0.5", 0 },
	{ "1..2", 2, MEANING_NUMBER, "1", 0 },
	{ "007", 3, MEANING_NUMBER, "7", 0 },
	{ "0x", 1, MEANING_NUMBER, "0", 0 },
	{ "0x.", 1, MEANING_NUMBER, "0", 0 },
	{ "0x.p1", 1, MEANING_NUMBER, "0", 0 },
	{ "-0x", 2, MEANING_NUMBER, "-0", 0 },
	{ "0xg", 1, MEANING_NUMBER, "0", 0 },
	{ "0x1p", 3, MEANING_NUMBER, "1", 0 },
	{ "0x1p+", 3, MEANING_NUMBER, "1", 0 },
	{ "0x1.8p1", 7, MEANING_NUMBER, "3", 0 },
	{ "0X1P-1", 6, MEANING_NUMBER, "0.5", 0 },
	{ "0x.8", 4, MEANING_NUMBER, "0.5", 0 },
	{ "0x10", 4, MEANING_NUMBER, "16", 0 },
	{ "0xAb.cDp4z", 9, MEANING_NUMBER, "0xabcdp-4", 0 },
	{ ".", 0, MEANING_NOTHING, NULL, 0 },
	{ "+", 0, MEANING_NOTHING, NULL, 0 },
	{ "-", 0, MEANING_NOTHING, NULL, 0 },
	{ "", 0, MEANING_NOTHING, NULL, 0 },
	{ "  ", 0, MEANING_NOTHING, NULL, 0 },
	{ "- 1", 0, MEANING_NOTHING, NULL, 0 },
	{ "+-1", 0, MEANING_NOTHING, NULL, 0 },
	{ "-abc", 0, MEANING_NOTHING, NULL, 0 },
	{ "e5", 0, MEANING_NOTHING, NULL, 0 },
	{ "-.e5", 0, MEANING_NOTHING, NULL, 0 },
	{ "in", 0, MEANING_NOTHING, NULL, 0 },
	{ "na", 0, MEANING_NOTHING, NULL, 0 },
	{ "\b1", 0, MEANING_NOTHING, NULL, 0 },
	{ "\x0e" "1", 0, MEANING_NOTHING, NULL, 0 },
	{ "inf", 3, MEANING_INFINITY, NULL, 0 },
	{ "-inf", 4, MEANING_INFINITY, NULL, 1 },
	{ "infinit", 3, MEANING_INFINITY, NULL, 0 },
	{ "INFINITY", 8, MEANING_INFINITY, NULL, 0 },
	{ " +InFiNiTyx", 10, MEANING_INFINITY, NULL, 0 },
	{ "nan", 3, MEANING_NAN, NULL, 0 },
	{ "-nan", 4, MEANING_NAN, NULL, 1 },
	{ "NaN()", 5, MEANING_NAN, NULL, 0 },
	{ "nan(12_a)", 9, MEANING_NAN, NULL, 0 },
	{ "nan(AZ)", 7, MEANING_NAN, NULL, 0 },
	{ "nan(12", 3, MEANING_NAN, NULL, 0 },
	{ "nan(1-2)", 3, MEANING_NAN, NULL, 0 }
};

/* The rows of a range table: the text, and whether it is only for binary64. */
struct range_row {
	const char *text;
	int overflow;
	int binary64_only;
};

/*
 * Numbers far outside the range of the formats they are read in.
 *
 * The answers of every direction follow from IEEE 754-2019 7.4 and 7.5.
 */
static const struct range_row range_rows[] = {
	{ "1e5000", 1, 0 },
	{ "0x1p99999", 1, 0 },
	{ "1e99999999999999999999", 1, 0 },
	{ "0x1p99999999999999999999", 1, 0 },
	{ "1e576460752303423489", 1, 0 },
	{ "1e400", 1, 1 },
	{ "1e-6000", 0, 0 },
	{ "0x1p-99999", 0, 0 },
	{ "1e-99999999999999999999", 0, 0 },
	{ "0x1p-99999999999999999999", 0, 0 },
	{ "1e-576460752303423489", 0, 0 },
	{ "1e-400", 0, 1 }
};

/*
 * Numbers whose integers have 63 and 64 bits after they are aligned, on both
 * sides of the division on words, with and without a power of five.
 */
static const char *const word_texts[] = {
	"9223372036854775807",
	"9223372036854775808",
	"18446744073709551615",
	"18446744073709551616",
	"1844674407370955161e1",
	"1844674407370955162e1",
	"9223372036854775807e-1",
	"9223372036854775808e-1",
	"1e-27",
	"1e-28",
	"3e-27",
	"123456789e-27",
	"9223372036854775807e-27",
	"9223372036854775808e-27",
	"18446744073709551615e-27",
	"9007199254740993",
	"0.3",
	"3.141592653589793"
};

/*
 * Two formats that no type of C has, so that the division takes 64 and 65 steps
 * (P + 5): the four formats of the library take 29, 58, 69 and 118.  They fit
 * in the low half of an encoding.  The conversion reads their decimal numbers
 * with the limits of binary128.
 */
static const struct zfp_format step_64_format = { 59U, 5U, -14, 15, 0 };
static const struct zfp_format step_65_format = { 60U, 4U, -6, 7, 0 };

/* The workspaces, of exactly the size the two kinds of precision ask for. */
static uint32_t workspace_double[2U * FLOAT_PARSE_LIMBS_DOUBLE];
static uint32_t workspace_long[2U * FLOAT_PARSE_LIMBS_LONG_DOUBLE];

static struct zfp_bits read_text(const struct zfp_format *format, int mode, const char *text, char **end);
static void expect(const struct zfp_format *format, int mode, const char *text, size_t length, struct zfp_bits want, unsigned int status);
static void expect_oracle(const struct zfp_format *format, int mode, const char *text);
static void expect_oracle_all(const struct zfp_format *format, const char *text);
static void make_decimal(const struct zfp_format *format, char *text);
static void make_hexadecimal(const struct zfp_format *format, char *text);
static void check_random(const struct zfp_format *format);
static void check_printed(const struct zfp_format *format);
static struct zfp_bits make_from_integer(const struct zfp_format *format, unsigned int sign, mpz_srcptr significand, int exponent);
static char *make_number(unsigned int sign, mpz_srcptr digits, size_t zeros, const char *tail, size_t nines, long exponent);
static void exact_decimal(mpz_ptr digits, long *exponent, mpz_srcptr odd, long binary_exponent);
static void check_near(const struct zfp_format *format, const char *text, unsigned int sign, mpz_srcptr significand, int exponent);
static void check_midpoint(const struct zfp_format *format, mpz_srcptr significand, int exponent);
static void check_midpoints(const struct zfp_format *format);
static void check_tiny_boundary(const struct zfp_format *format);
static void check_range_row(const struct zfp_format *format, const struct range_row *row);
static void check_range(const struct zfp_format *format);
static void check_errno(const struct zfp_format *format);
static void check_syntax(const struct zfp_format *format);
static void check_page_end(const struct zfp_format *format);
static void check_word_division(const struct zfp_format *format);
static void check_long_inputs(const struct zfp_format *format);
static void check_famous(void);
static void check_public(void);

/*
 * Runs every check of the conversion.
 */
int
main(void)
{
	unsigned int index;

	test_start("convert");

	/* Every check that goes over the formats. */
	for (index = 0U; index < 4U; index++) {
		check_random(all_formats[index]);
		check_printed(all_formats[index]);
		check_midpoints(all_formats[index]);
		check_tiny_boundary(all_formats[index]);
		check_range(all_formats[index]);
		check_errno(all_formats[index]);
		check_syntax(all_formats[index]);
		check_long_inputs(all_formats[index]);
		check_page_end(all_formats[index]);
		check_word_division(all_formats[index]);
	}

	/* The two step counts at the border of the division on words. */
	check_word_division(&step_64_format);
	check_word_division(&step_65_format);

	/* The values with a history, and the functions a program calls. */
	check_famous();
	check_public();

	/* The counts decide the exit status. */
	return test_finish();
}

/*
 * Calls float_parse_text with the workspace of the format, after clearing what
 * the library reports.
 */
static struct zfp_bits
read_text(
	const struct zfp_format *format,
	int mode,
	const char *text,
	char **end)
{
	struct zfp_bits bits;

	/* The two sizes of workspace go with the two sizes of precision. */
	zed_reset();
	if (format->precision > 53U) {
		bits = float_parse_text(format, mode, text, end, workspace_long, FLOAT_PARSE_LIMBS_LONG_DOUBLE);
	} else {
		bits = float_parse_text(format, mode, text, end, workspace_double, FLOAT_PARSE_LIMBS_DOUBLE);
	}

	/* The encoding the library gave. */
	return bits;
}

/*
 * Checks the value, the end, the exceptions and errno of one conversion.
 */
static void
expect(
	const struct zfp_format *format,
	int mode,
	const char *text,
	size_t length,
	struct zfp_bits want,
	unsigned int status)
{
	struct zfp_bits got;
	char *end;

	/* A text never ends past its end. */
	end = NULL;
	got = read_text(format, mode, text, &end);
	check_bits(got, want, "%s %s \"%.60s\"", format_name(format), mode_name(mode), text);
	check_report(exceptions_of(status), errno_of(status), "%s %s \"%.60s\"", format_name(format), mode_name(mode), text);
	check(end == text + length, "%s %s \"%.60s\": end %ld, want %zu", format_name(format), mode_name(mode), text,
	    end == NULL ? -1L : (long)(end - text), length);
}

/* Checks a number that takes the whole text against MPFR. */
static void
expect_oracle(
	const struct zfp_format *format,
	int mode,
	const char *text)
{
	struct oracle_value want;

	/* MPFR reads the same text. */
	want = oracle_text(format, mode, text);
	expect(format, mode, text, strlen(text), want.bits, want.status);
}

/* Checks a number against MPFR in the four directions. */
static void
expect_oracle_all(
	const struct zfp_format *format,
	const char *text)
{
	int mode;

	/* One conversion in each direction. */
	for (mode = 0; mode < ZFP_MODES; mode++)
		expect_oracle(format, mode, text);
}

/*
 * Writes a random decimal number: up to 45 digits, a point anywhere or none,
 * and an exponent that goes past both ends of the range.
 */
static void
make_decimal(
	const struct zfp_format *format,
	char *text)
{
	static const char *const signs[] = { "", "-", "+" };
	unsigned int count;
	unsigned int point;
	unsigned int index;
	unsigned int kind;
	long low;
	long high;
	long exponent;
	char *next;
	char digit;

	/* The decimal exponents a little past the two ends of the format. */
	low = -60;
	high = 50;
	if (format->precision == 53U) {
		low = -370;
		high = 330;
	} else if (format->precision > 53U) {
		low = -5030;
		high = 4960;
	}

	/* The long formats take the far ends less often, as they cost more. */
	if (format->precision > 53U) {
		if (random_below(32U) != 0U) {
			low = -40;
			high = 40;
			if (random_below(8U) == 0U) {
				low = -400;
				high = 400;
			}
		}
	} else if (random_below(2U) == 0U) {
		low = -30;
		high = 30;
	}

	/* The sign, then the digits with the point among them. */
	next = text + sprintf(text, "%s", signs[random_below(3U)]);
	count = 1U + (unsigned int)random_below(45U);
	point = (unsigned int)random_below(count + 2U);
	kind = (unsigned int)random_below(4U);
	for (index = 0U; index < count; index++) {
		if (index == point)
			*next++ = '.';

		/* Any digits, or long runs of one digit after or before them. */
		digit = (char)('0' + random_below(10U));
		if (kind == 1U && index > 2U)
			digit = '0';
		if (kind == 2U && index > 2U)
			digit = '9';
		if (kind == 3U && index < 3U)
			digit = '0';
		*next++ = digit;
	}
	if (point == count)
		*next++ = '.';

	/* The exponent. */
	exponent = low + (long)random_below((uint64_t)(high - low) + 1U);
	(void)sprintf(next, "e%ld", exponent);
}

/* Writes a random hexadecimal number of up to 40 nibbles. */
static void
make_hexadecimal(
	const struct zfp_format *format,
	char *text)
{
	static const char digits[] = "0123456789abcdefABCDEF";
	unsigned int count;
	unsigned int point;
	unsigned int index;
	unsigned int kind;
	long limit;
	long exponent;
	char *next;
	char digit;

	/* The binary exponents a little past the two ends of the format. */
	limit = 200;
	if (format->precision == 53U)
		limit = 1200;
	else if (format->precision > 53U)
		limit = 16700;
	if (random_below(2U) == 0U)
		limit = 40;

	/* The prefix, then the nibbles with the point among them. */
	next = text;
	if (random_below(2U) != 0U)
		*next++ = '-';
	*next++ = '0';
	*next++ = 'x';
	count = 1U + (unsigned int)random_below(40U);
	point = (unsigned int)random_below(count + 2U);
	kind = (unsigned int)random_below(4U);
	for (index = 0U; index < count; index++) {
		if (index == point)
			*next++ = '.';

		/* Any nibbles, or runs that make ties and carries. */
		digit = digits[random_below(sizeof(digits) - 1U)];
		if (kind == 1U && index > 2U)
			digit = '0';
		if (kind == 2U && index > 2U)
			digit = 'f';
		if (kind == 3U && index > 2U && index + 2U < count)
			digit = '8';
		*next++ = digit;
	}

	/* The exponent, around the weight the nibbles leave. */
	exponent = (long)random_below((uint64_t)(2 * limit) + 1U) - limit - 2 * (long)count;
	(void)sprintf(next, "p%ld", exponent);
}

/* Random texts of both forms, against MPFR. */
static void
check_random(
	const struct zfp_format *format)
{
	char text[TEXT_SIZE];
	unsigned int round;
	int mode;

	/* One text of each form in every round. */
	for (mode = 0; mode < ZFP_MODES; mode++) {
		for (round = 0U; round < RANDOM_ROUNDS; round++) {
			make_decimal(format, text);
			expect_oracle(format, mode, text);
			make_hexadecimal(format, text);
			expect_oracle(format, mode, text);
		}
	}
}

/* Values of the format printed with more digits than they need, read back. */
static void
check_printed(
	const struct zfp_format *format)
{
	char text[PRINTED_SIZE];
	struct zfp_bits bits;
	unsigned int round;
	int precision;

	/* A fifth more digits than the format has bits. */
	precision = (int)(format->precision * 6U / 5U);
	for (round = 0U; round < PRINTED_ROUNDS; round++) {
		bits = random_any(format);
		(void)oracle_print(text, sizeof(text), format, (int)random_below(ZFP_MODES), bits, 'e', precision);
		expect_oracle_all(format, text);
	}
}

/* Encodes significand * 2^exponent, which the format holds or rounds to infinity. */
static struct zfp_bits
make_from_integer(
	const struct zfp_format *format,
	unsigned int sign,
	mpz_srcptr significand,
	int exponent)
{
	mpz_t shifted;
	mpz_t upper;
	long length;
	long weight;
	long shift;
	uint64_t high;
	uint64_t low;

	if (mpz_sgn(significand) == 0)
		return make_zero(format, sign);

	/* The weight of the leading bit, held at emin for a subnormal value. */
	length = (long)mpz_sizeinbase(significand, 2);
	weight = exponent + length - 1;
	shift = (long)format->precision - length;
	if (weight < format->min_exponent) {
		weight = format->min_exponent;
		shift = exponent - ((long)format->min_exponent - (long)format->precision + 1);
	}
	if (weight > format->max_exponent)
		return make_infinity(format, sign);

	/* A significand of P + 1 bits is a power of two, so nothing is lost. */
	mpz_init(shifted);
	mpz_init(upper);
	if (shift >= 0)
		mpz_mul_2exp(shifted, significand, (mp_bitcnt_t)shift);
	else
		mpz_tdiv_q_2exp(shifted, significand, (mp_bitcnt_t)-shift);
	low = mpz_get_ui(shifted);
	mpz_tdiv_q_2exp(upper, shifted, 64U);
	high = mpz_get_ui(upper);
	mpz_clear(upper);
	mpz_clear(shifted);

	/* The encoding of the two halves. */
	return make_value(format, sign, (int)weight, high, low);
}

/*
 * Writes "[-]<digits><zeros 0s><tail><nines 9s>e<exponent>" into new memory,
 * where exponent is that of the digits and is lowered by what is put after.
 */
static char *
make_number(
	unsigned int sign,
	mpz_srcptr digits,
	size_t zeros,
	const char *tail,
	size_t nines,
	long exponent)
{
	size_t size;
	char *text;
	char *next;

	/* Room for the sign, the digits, what follows them and the exponent. */
	size = mpz_sizeinbase(digits, 10) + zeros + strlen(tail) + nines + 64U;
	text = malloc(size);
	if (text == NULL)
		abort();
	/* The parts in the order they stand in the text. */
	next = text;
	if (sign != 0U)
		*next++ = '-';
	(void)mpz_get_str(next, 10, digits);
	next += strlen(next);
	memset(next, '0', zeros);
	next += zeros;
	(void)strcpy(next, tail);
	next += strlen(next);
	memset(next, '9', nines);
	next += nines;
	(void)sprintf(next, "e%ld", exponent - (long)(zeros + strlen(tail) + nines));

	/* The caller frees it. */
	return text;
}

/* The decimal digits and exponent of odd * 2^binary_exponent, exactly. */
static void
exact_decimal(
	mpz_ptr digits,
	long *exponent,
	mpz_srcptr odd,
	long binary_exponent)
{
	mpz_t power;

	/* A value that is an integer is written as it is. */
	if (binary_exponent >= 0) {
		mpz_mul_2exp(digits, odd, (mp_bitcnt_t)binary_exponent);
		*exponent = 0;
		return;
	}

	/* 2^-k is 5^k * 10^-k. */
	mpz_init(power);
	mpz_ui_pow_ui(power, 5U, (unsigned long)-binary_exponent);
	mpz_mul(digits, odd, power);
	mpz_clear(power);
	*exponent = binary_exponent;
}

/*
 * Checks a text next to a midpoint in the four directions: to nearest it must
 * give significand * 2^exponent, and the others follow MPFR.
 */
static void
check_near(
	const struct zfp_format *format,
	const char *text,
	unsigned int sign,
	mpz_srcptr significand,
	int exponent)
{
	struct oracle_value want;
	struct zfp_bits nearest;
	int mode;

	/* MPFR gives the status, and the values of the directed roundings. */
	for (mode = 0; mode < ZFP_MODES; mode++) {
		want = oracle_text(format, mode, text);
		if (mode == ZFP_ROUND_NEAREST) {
			nearest = make_from_integer(format, sign, significand, exponent);
			expect(format, mode, text, strlen(text), nearest, want.status);
		} else {
			expect(format, mode, text, strlen(text), want.bits, want.status);
		}
	}
}

/*
 * The midpoint between significand * 2^exponent and the next value, exactly and
 * a hair on each side of it, with both signs.
 */
static void
check_midpoint(
	const struct zfp_format *format,
	mpz_srcptr significand,
	int exponent)
{
	mpz_t odd;
	mpz_t digits;
	mpz_t lower;
	mpz_t even;
	mpz_t above;
	long decimal;
	unsigned int sign;
	char *text;

	/* The integers of this midpoint. */
	mpz_init(odd);
	mpz_init(digits);
	mpz_init(lower);
	mpz_init(even);
	mpz_init(above);

	/* The midpoint is (2 * significand + 1) * 2^(exponent - 1). */
	mpz_mul_2exp(odd, significand, 1U);
	mpz_add_ui(odd, odd, 1U);
	exact_decimal(digits, &decimal, odd, (long)exponent - 1);
	mpz_sub_ui(lower, digits, 1U);

	/* The neighbor above, and the one of the two that is even. */
	mpz_add_ui(above, significand, 1U);
	mpz_set(even, significand);
	if (mpz_odd_p(significand) != 0)
		mpz_set(even, above);

	/* The midpoint and its neighbors, with both signs. */
	for (sign = 0U; sign < 2U; sign++) {
		/* The tie itself. */
		text = make_number(sign, digits, 0U, "", 0U, decimal);
		check_near(format, text, sign, even, exponent);
		free(text);

		/* A 1 right after it, and a 1 far after it. */
		text = make_number(sign, digits, 0U, "1", 0U, decimal);
		check_near(format, text, sign, above, exponent);
		free(text);
		text = make_number(sign, digits, FAR_ZEROS, "1", 0U, decimal);
		check_near(format, text, sign, above, exponent);
		free(text);

		/* The last digit lowered and nines after it. */
		text = make_number(sign, lower, 0U, "", NINES, decimal);
		check_near(format, text, sign, significand, exponent);
		free(text);
	}

	/* Releases the integers. */
	mpz_clear(above);
	mpz_clear(even);
	mpz_clear(lower);
	mpz_clear(digits);
	mpz_clear(odd);
}

/* Midpoints over the range: the subnormal values, their border, and the top. */
static void
check_midpoints(
	const struct zfp_format *format)
{
	mpz_t significand;
	mpz_t leading;
	mpz_t random;
	int lowest;
	int exponent;
	unsigned int precision;
	unsigned int round;

	/* The weight of the last bit of the subnormal values, and 2^(P - 1). */
	precision = format->precision;
	lowest = format->min_exponent - (int)precision + 1;
	mpz_init(significand);
	mpz_init(leading);
	mpz_init(random);
	mpz_setbit(leading, precision - 1U);

	/* Half of the smallest value, and the smallest values. */
	for (round = 0U; round < 3U; round++) {
		mpz_set_ui(significand, round);
		check_midpoint(format, significand, lowest);
	}

	/* The largest subnormal value, the smallest normal one and the one above. */
	mpz_sub_ui(significand, leading, 1U);
	check_midpoint(format, significand, lowest);
	check_midpoint(format, leading, lowest);
	mpz_add_ui(significand, leading, 1U);
	check_midpoint(format, significand, lowest);

	/* The end of the first binade, where the increment carries. */
	mpz_mul_2exp(significand, leading, 1U);
	mpz_sub_ui(significand, significand, 1U);
	check_midpoint(format, significand, lowest);

	/* Random values: subnormal ones, ones near 1 and ones just below the top. */
	for (round = 0U; round < 4U; round++) {
		mpz_set_ui(random, (unsigned long)random_64());
		mpz_mul_2exp(random, random, 64U);
		mpz_add_ui(random, random, (unsigned long)random_64());

		mpz_fdiv_r_2exp(significand, random, precision - 1U);
		check_midpoint(format, significand, lowest);

		/* The same bits below a leading one, near 1 and near the top. */
		mpz_add(significand, significand, leading);
		exponent = -(int)precision + (int)random_below(64U) - 32;
		check_midpoint(format, significand, exponent);
		exponent = format->max_exponent - (int)precision - (int)random_below(3U);
		check_midpoint(format, significand, exponent);
	}

	/* Releases the integers. */
	mpz_clear(random);
	mpz_clear(leading);
	mpz_clear(significand);
}

/*
 * The threshold of tininess after rounding, 2^emin - 2^(emin - P - 1): to
 * nearest it rounds to the smallest normal value without underflow, and a hair
 * below it underflows with the same value.
 */
static void
check_tiny_boundary(
	const struct zfp_format *format)
{
	mpz_t odd;
	mpz_t digits;
	mpz_t lower;
	long decimal;
	unsigned int sign;
	struct zfp_bits smallest;
	char *text;
	int mode;

	/* The integers of the threshold. */
	mpz_init(odd);
	mpz_init(digits);
	mpz_init(lower);

	/* (2^(P + 1) - 1) * 2^(emin - P - 1). */
	mpz_setbit(odd, format->precision + 1U);
	mpz_sub_ui(odd, odd, 1U);
	exact_decimal(digits, &decimal, odd, (long)format->min_exponent - (long)format->precision - 1);
	mpz_sub_ui(lower, digits, 1U);

	/* The threshold itself, and just below it, with both signs. */
	for (sign = 0U; sign < 2U; sign++) {
		smallest = make_smallest_normal(format, sign);

		text = make_number(sign, digits, 0U, "", 0U, decimal);
		expect(format, ZFP_ROUND_NEAREST, text, strlen(text), smallest, ZFP_INEXACT);
		for (mode = 1; mode < ZFP_MODES; mode++)
			expect_oracle(format, mode, text);
		free(text);

		text = make_number(sign, lower, 0U, "", NINES, decimal);
		expect(format, ZFP_ROUND_NEAREST, text, strlen(text), smallest, ZFP_UNDERFLOW | ZFP_INEXACT);
		for (mode = 1; mode < ZFP_MODES; mode++)
			expect_oracle(format, mode, text);
		free(text);
	}

	/* Releases the integers. */
	mpz_clear(lower);
	mpz_clear(digits);
	mpz_clear(odd);
}

/* One number far outside the range, with both signs in the four directions. */
static void
check_range_row(
	const struct zfp_format *format,
	const struct range_row *row)
{
	char text[64];
	struct zfp_bits want;
	unsigned int status;
	unsigned int sign;
	int away;
	int mode;

	/* The number and its negation. */
	for (sign = 0U; sign < 2U; sign++) {
		(void)snprintf(text, sizeof(text), "%s%s", sign != 0U ? "-" : "", row->text);
		for (mode = 0; mode < ZFP_MODES; mode++) {
			/*
			 * To nearest a large value goes to the infinity and a tiny one to
			 * zero; upward and downward go away from zero on their own side.
			 */
			away = 0;
			if (mode == ZFP_ROUND_UPWARD && sign == 0U)
				away = 1;
			if (mode == ZFP_ROUND_DOWNWARD && sign == 1U)
				away = 1;
			if (row->overflow) {
				if (mode == ZFP_ROUND_NEAREST)
					away = 1;
				want = away ? make_infinity(format, sign) : make_maximum(format, sign);
				status = ZFP_OVERFLOW | ZFP_INEXACT;
			} else {
				want = away ? make_smallest(format, sign) : make_zero(format, sign);
				status = ZFP_UNDERFLOW | ZFP_INEXACT;
			}
			expect(format, mode, text, strlen(text), want, status);
		}
	}
}

/*
 * The table of the far numbers, and the numbers around the two weights of ten
 * at which the conversion stops computing.
 */
static void
check_range(
	const struct zfp_format *format)
{
	long too_large;
	long too_small;
	long exponent;
	char text[64];
	size_t index;
	int step;

	/* The rows that are outside the range of this format. */
	for (index = 0U; index < sizeof(range_rows) / sizeof(range_rows[0]); index++) {
		if (range_rows[index].binary64_only && format->precision != 53U)
			continue;
		check_range_row(format, &range_rows[index]);
	}

	/* The weights of the four formats. */
	too_large = 4933;
	too_small = -4967;
	if (format->precision == 24U) {
		too_large = 39;
		too_small = -47;
	} else if (format->precision == 53U) {
		too_large = 309;
		too_small = -325;
	} else if (format->precision == 64U) {
		too_small = -4952;
	}

	/* One below each weight, the weight and one above. */
	for (step = -1; step <= 1; step++) {
		exponent = too_large + step;
		(void)snprintf(text, sizeof(text), "1e%ld", exponent);
		expect_oracle_all(format, text);
		(void)snprintf(text, sizeof(text), "-9.9999999999e%ld", exponent);
		expect_oracle_all(format, text);

		exponent = too_small + step;
		(void)snprintf(text, sizeof(text), "1e%ld", exponent);
		expect_oracle_all(format, text);
		(void)snprintf(text, sizeof(text), "-9.9999999999e%ld", exponent);
		expect_oracle_all(format, text);
	}
}

/*
 * The conversions that leave errno alone, and the inexact subnormal values that
 * set it.
 */
static void
check_errno(
	const struct zfp_format *format)
{
	long lowest;
	char text[64];
	struct oracle_value want;
	int mode;

	/* Every direction leaves these exact. */
	for (mode = 0; mode < ZFP_MODES; mode++) {
		/* Zeros, whatever their exponent. */
		expect(format, mode, "0e99999", 7U, make_zero(format, 0U), 0U);
		expect(format, mode, "-0.0e-99999", 11U, make_zero(format, 1U), 0U);
		expect(format, mode, "0x0p99999", 9U, make_zero(format, 0U), 0U);
		expect(format, mode, "0e99999999999999999999", 22U, make_zero(format, 0U), 0U);

		/* The special values and no number. */
		expect(format, mode, "inf", 3U, make_infinity(format, 0U), 0U);
		expect(format, mode, "nan", 3U, make_nan(format, 0U, 1, 0U), 0U);
		expect(format, mode, "abc", 0U, make_zero(format, 0U), 0U);
	}

	/* The smallest value, written exactly, is an exact subnormal value. */
	lowest = (long)format->min_exponent - (long)format->precision + 1;
	(void)snprintf(text, sizeof(text), "0x1p%ld", lowest);
	for (mode = 0; mode < ZFP_MODES; mode++)
		expect(format, mode, text, strlen(text), make_smallest(format, 0U), 0U);

	/* One and a half of it is inexact and tiny. */
	(void)snprintf(text, sizeof(text), "0x1.8p%ld", lowest);
	for (mode = 0; mode < ZFP_MODES; mode++) {
		want = oracle_text(format, mode, text);
		check(want.status == (ZFP_UNDERFLOW | ZFP_INEXACT), "%s %s \"%s\": oracle status %u", format_name(format), mode_name(mode), text, want.status);
		expect(format, mode, text, strlen(text), want.bits, ZFP_UNDERFLOW | ZFP_INEXACT);
	}

	/* A large number that the wider formats hold. */
	if (format->precision >= 53U)
		expect_oracle_all(format, "1e300");
}

/* The table of the syntax, in the four directions. */
static void
check_syntax(
	const struct zfp_format *format)
{
	const struct syntax_row *row;
	struct oracle_value number;
	struct zfp_bits want;
	struct zfp_bits got;
	size_t index;
	int mode;

	/* Every row in every direction. */
	for (index = 0U; index < sizeof(syntax_rows) / sizeof(syntax_rows[0]); index++) {
		row = &syntax_rows[index];
		for (mode = 0; mode < ZFP_MODES; mode++) {
			/* What the row stands for. */
			want = make_zero(format, 0U);
			if (row->meaning == MEANING_NUMBER) {
				number = oracle_text(format, mode, row->same);
				want = number.bits;
			} else if (row->meaning == MEANING_INFINITY) {
				want = make_infinity(format, row->sign);
			} else if (row->meaning == MEANING_NAN) {
				want = make_nan(format, row->sign, 1, 0U);
			}
			expect(format, mode, row->text, row->end, want, 0U);

			/* Without a place for the end. */
			got = read_text(format, mode, row->text, NULL);
			check_bits(got, want, "%s %s \"%s\" without end", format_name(format), mode_name(mode), row->text);
		}
	}
}

/* Texts much longer than the digits that matter. */
static void
check_long_inputs(
	const struct zfp_format *format)
{
	static char text[LONG_SIZE];
	char *next;

	/* Zeros before the number. */
	memset(text, '0', 20000U);
	(void)strcpy(text + 20000, "1e-0");
	expect_oracle_all(format, text);

	/* Zeros after the point, brought back by the exponent. */
	(void)strcpy(text, "0.");
	memset(text + 2, '0', 5000U);
	(void)strcpy(text + 5002, "1e5001");
	expect_oracle_all(format, text);

	/* Zeros past the kept digits, which lose nothing. */
	text[0] = '1';
	memset(text + 1, '0', 20000U);
	(void)strcpy(text + 20001, "e-20000");
	expect_oracle_all(format, text);

	/* A 1 far past the kept digits, which makes the value inexact. */
	(void)strcpy(text, "1.");
	memset(text + 2, '0', 20000U);
	(void)strcpy(text + 20002, "1");
	expect_oracle_all(format, text);

	/* Many nines. */
	memset(text, '9', 20000U);
	(void)strcpy(text + 20000, "e-20000");
	expect_oracle_all(format, text);

	/* A nibble far past the kept ones, in a number near 1. */
	next = text + sprintf(text, "0x1");
	memset(next, '0', 1999U);
	(void)strcpy(next + 1999, "1p-8000");
	expect_oracle_all(format, text);

	/* Many nibbles of ones. */
	(void)strcpy(text, "-0x");
	memset(text + 3, 'f', 2001U);
	(void)strcpy(text + 2004, "p-8004");
	expect_oracle_all(format, text);

	/* The same after the point. */
	(void)strcpy(text, "0x.");
	memset(text + 3, '0', 2000U);
	(void)strcpy(text + 2003, "8p8001");
	expect_oracle_all(format, text);

	/* Places past 2^16: after the point, and before it. */
	(void)strcpy(text, "0.");
	memset(text + 2, '0', 70000U);
	(void)strcpy(text + 70002, "1e70001");
	expect_oracle_all(format, text);
	text[0] = '1';
	memset(text + 1, '0', 70000U);
	(void)strcpy(text + 70001, "e-70000");
	expect_oracle_all(format, text);

	/* The same for the nibbles. */
	(void)strcpy(text, "0x0.");
	memset(text + 4, '0', 70000U);
	(void)strcpy(text + 70004, "1p280004");
	expect_oracle_all(format, text);
	(void)strcpy(text, "0x1");
	memset(text + 3, '0', 70000U);
	(void)strcpy(text + 70003, "p-280000");
	expect_oracle_all(format, text);
}

/*
 * The rows of the syntax table placed at the end of a page that no byte can be
 * read after, so that a conversion that reads past the NUL faults.
 */
static void
check_page_end(
	const struct zfp_format *format)
{
	const struct syntax_row *row;
	struct oracle_value number;
	struct zfp_bits want;
	char *pages;
	char *text;
	size_t page;
	size_t length;
	size_t index;
	int mode;
	int error;

	/* Two pages, of which the second is closed. */
	page = (size_t)sysconf(_SC_PAGESIZE);
	pages = mmap(NULL, 2U * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (pages == MAP_FAILED)
		abort();
	error = mprotect(pages + page, page, PROT_NONE);
	if (error != 0)
		abort();

	/* Every row, ending at the last byte of the open page. */
	for (index = 0U; index < sizeof(syntax_rows) / sizeof(syntax_rows[0]); index++) {
		row = &syntax_rows[index];
		length = strlen(row->text);
		text = pages + page - length - 1U;
		memcpy(text, row->text, length + 1U);
		for (mode = 0; mode < ZFP_MODES; mode++) {
			/* What the row stands for. */
			want = make_zero(format, 0U);
			if (row->meaning == MEANING_NUMBER) {
				number = oracle_text(format, mode, row->same);
				want = number.bits;
			} else if (row->meaning == MEANING_INFINITY) {
				want = make_infinity(format, row->sign);
			} else if (row->meaning == MEANING_NAN) {
				want = make_nan(format, row->sign, 1, 0U);
			}
			expect(format, mode, text, row->end, want, 0U);
		}
	}

	/* Releases the pages. */
	(void)munmap(pages, 2U * page);
}

/*
 * The numbers at the border of the division on words, and random ones around
 * it, against MPFR in the four directions.  The names printed for the two
 * made-up formats are that of binary128.
 */
static void
check_word_division(
	const struct zfp_format *format)
{
	char text[TEXT_SIZE];
	uint64_t significand;
	unsigned int round;
	size_t index;
	size_t digits;
	long exponent;
	int mode;

	/* The chosen numbers, with both signs. */
	for (index = 0U; index < sizeof(word_texts) / sizeof(word_texts[0]); index++) {
		expect_oracle_all(format, word_texts[index]);
		(void)snprintf(text, sizeof(text), "-%s", word_texts[index]);
		expect_oracle_all(format, text);
	}

	/*
	 * Random integers of up to 64 bits, scaled either by a power of ten down
	 * to 10^-30 or to a value near 1, which the made-up formats hold.
	 */
	for (mode = 0; mode < ZFP_MODES; mode++) {
		for (round = 0U; round < WORD_ROUNDS; round++) {
			significand = random_64() >> random_below(20U);
			digits = (size_t)snprintf(text, sizeof(text), "%llu", (unsigned long long)significand);
			exponent = 2 - (long)random_below(33U);
			if (random_below(2U) == 0U)
				exponent = (long)random_below(3U) - (long)digits;
			(void)snprintf(text + digits, sizeof(text) - digits, "e%ld", exponent);
			expect_oracle(format, mode, text);
		}
	}
}

/* Numbers that conversions have got wrong before, and the largest long doubles. */
static void
check_famous(void)
{
	static const char *const doubles[] = {
		"2.2250738585072011e-308",
		"2.2250738585072014e-308",
		"1.7976931348623157e308",
		"1.7976931348623159e308",
		"4.9406564584124654e-324",
		"9007199254740993"
	};
	char text[TEXT_SIZE];
	size_t index;
	const struct zfp_format *format;
	struct zfp_bits maximum;
	int precision;

	/* The binary64 ones. */
	for (index = 0U; index < sizeof(doubles) / sizeof(doubles[0]); index++)
		expect_oracle_all(&zfp_binary64, doubles[index]);

	/* LDBL_MAX with the digits that LDBL_DECIMAL_DIG asks for: 21 and 36. */
	for (index = 0U; index < 2U; index++) {
		format = long_formats[index];
		precision = format->precision == 64U ? 20 : 35;
		maximum = make_maximum(format, 0U);
		(void)oracle_print(text, sizeof(text), format, ZFP_ROUND_NEAREST, maximum, 'e', precision);
		expect_oracle_all(format, text);
	}
}

/*
 * strtof, strtod and strtold: each asks for the direction once, and reports as
 * float_parse_text does.
 */
static void
check_public(void)
{
	static const char *const texts[] = { "3.5", "-0.1", "0x1.921fb54442d18p+1", "1e39", "1e400", "1e-400", "-1e-45", "1e5000" };
	struct oracle_value want;
	struct zfp_bits got;
	float single;
	double twice;
	long double extended;
	uint32_t word;
	uint64_t wide;
	uint16_t top;
	char *end;
	size_t index;

	/* Each text through the three functions, to nearest. */
	for (index = 0U; index < sizeof(texts) / sizeof(texts[0]); index++) {
		/* binary32. */
		zed_reset();
		single = zed_strtof(texts[index], &end);
		memcpy(&word, &single, sizeof(word));
		want = oracle_text(&zfp_binary32, ZFP_ROUND_NEAREST, texts[index]);
		check_bits(make_bits(0U, word), want.bits, "strtof \"%s\"", texts[index]);
		check_report(exceptions_of(want.status), errno_of(want.status), "strtof \"%s\"", texts[index]);
		check(zed_direction_reads == 1U, "strtof \"%s\": %u direction reads", texts[index], zed_direction_reads);
		check(end == texts[index] + strlen(texts[index]), "strtof \"%s\": end", texts[index]);

		/* binary64. */
		zed_reset();
		twice = zed_strtod(texts[index], &end);
		memcpy(&wide, &twice, sizeof(wide));
		want = oracle_text(&zfp_binary64, ZFP_ROUND_NEAREST, texts[index]);
		check_bits(make_bits(0U, wide), want.bits, "strtod \"%s\"", texts[index]);
		check_report(exceptions_of(want.status), errno_of(want.status), "strtod \"%s\"", texts[index]);
		check(zed_direction_reads == 1U, "strtod \"%s\": %u direction reads", texts[index], zed_direction_reads);
		check(end == texts[index] + strlen(texts[index]), "strtod \"%s\": end", texts[index]);

		/* The x87 format of the host's long double: ten bytes. */
		zed_reset();
		extended = zed_strtold(texts[index], NULL);
		memcpy(&wide, &extended, sizeof(wide));
		memcpy(&top, (const unsigned char *)&extended + sizeof(wide), sizeof(top));
		got = make_bits(top, wide);
		want = oracle_text(&zfp_x87_extended, ZFP_ROUND_NEAREST, texts[index]);
		check_bits(got, want.bits, "strtold \"%s\"", texts[index]);
		check_report(exceptions_of(want.status), errno_of(want.status), "strtold \"%s\"", texts[index]);
		check(zed_direction_reads == 1U, "strtold \"%s\": %u direction reads", texts[index], zed_direction_reads);
	}
}
