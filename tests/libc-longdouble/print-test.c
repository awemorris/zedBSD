/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The floating conversions of printf (src/libc/format.c).
 *
 * The expected texts come from the oracle (MPFR), from the host's printf for
 * the flags, and from tables worked out by hand from the rounding directions
 * of IEEE 754-2019 4.3 and the conversions of C17 7.21.6.1.  None comes from
 * the code under test.
 */

#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tests/libc-longdouble/testlib.h"
#include "tests/libc-longdouble/print-hook.h"

/* Room for the longest text: every digit of a binary128 value and 17000 more. */
#define TEXT_SIZE 40000

/* How many values each format, direction and conversion is compared with. */
#define SMALL_ROUNDS 1500
#define LONG_ROUNDS 200

/* One precision in this many is a deep one, up to the largest of them. */
#define DEEP_ODDS 20
#define DEEP_PRECISION 17000

/* How many values the public functions and the double conversion take. */
#define PUBLIC_ROUNDS 300
#define DOUBLE_ROUNDS 1000

/* How many values the hexadecimal conversion takes in each format. */
#define HEX_ROUNDS 600

/* How many random values the flags are compared on. */
#define FLAG_ROUNDS 200

/* The significant bits MPFR keeps while reading a hexadecimal text. */
#define READ_PRECISION 256

/* The public function under test, and the one vsprintf of libc calls. */
int zed_snprintf(char *buffer, size_t size, const char *format, ...);
int zed___libc_vsnprintf_unchecked(char *buffer, size_t size, const char *format, va_list arguments);

/*
 * One row of the hand table: a directive, a value as text, and the text in the
 * directions to nearest, upward, downward and toward zero.
 */
struct table_row {
	const char *directive;
	const char *value;
	const char *expected[4];
};

/* zedBSD's EOVERFLOW, whose value differs from the host's (include/uapi/errno.h). */
#define ZED_EOVERFLOW 10

/* The bytes of the buffer that takes the head of a very long text. */
#define HEAD_SIZE 24

/*
 * One conversion of a double with a huge precision, and the number of
 * characters C17 7.21.6.1 gives its text, which may be more than an int holds.
 */
struct huge_row {
	const char *directive;
	int precision;
	double value;
	long long length;
};

/*
 * The largest precisions, with the lengths counted by hand: the sign, the
 * digits before the point, the point, the precision and the exponent.
 */
static const struct huge_row huge[] = {
	{ "%.*f", INT_MAX, 1.5, (long long)INT_MAX + 2 },
	{ "%.*f", INT_MAX, 0.0, (long long)INT_MAX + 2 },
	{ "%.*f", INT_MAX, 0.001, (long long)INT_MAX + 2 },
	{ "%.*f", INT_MAX, 12345.0, (long long)INT_MAX + 6 },
	{ "%.*f", INT_MAX - 2, 1.5, INT_MAX },
	{ "%.*f", INT_MAX - 2, -1.5, (long long)INT_MAX + 1 },
	{ "%.*f", INT_MAX - 6, 12345.0, INT_MAX },
	{ "%+.*f", INT_MAX - 3, 1.5, INT_MAX },
	{ "%.*e", INT_MAX, 1.5, (long long)INT_MAX + 6 },
	{ "%.*e", INT_MAX, 0.0, (long long)INT_MAX + 6 },
	{ "%.*e", INT_MAX, 0.001, (long long)INT_MAX + 6 },
	{ "%.*e", INT_MAX, 1e300, (long long)INT_MAX + 7 },
	{ "%.*e", INT_MAX - 6, 1.5, INT_MAX },
	{ "%.*g", INT_MAX, 1.5, 3 },
	{ "%.*g", INT_MAX, 100.0, 3 },
	{ "%.*g", INT_MAX, 0.0, 1 },
	{ "%#.*g", INT_MAX, 1.5, (long long)INT_MAX + 1 },
	{ "%#.*g", INT_MAX - 1, 1.5, INT_MAX },
	{ "%.*a", INT_MAX, 1.5, (long long)INT_MAX + 7 },
	{ "%.*a", INT_MAX, 0.0, (long long)INT_MAX + 7 },
	{ "%.*a", INT_MAX - 7, 1.5, INT_MAX },
	{ "%.2147483647f", -1, 1.5, (long long)INT_MAX + 2 },
	{ "%.2147483647e", -1, 1.5, (long long)INT_MAX + 6 },
	{ "%.2147483647g", -1, 1.5, 3 },
	{ "%.2147483647a", -1, 1.5, (long long)INT_MAX + 7 },
	{ "%#.*g", INT_MAX, 0.0, (long long)INT_MAX + 1 },
	{ "%#.*g", INT_MAX, 0.0001, (long long)INT_MAX + 5 }
};

/* One conversion of an x87 long double with a huge precision. */
struct huge_long_row {
	const char *directive;
	int precision;
	long double value;
	long long length;
};

/* The same lengths for long double, counted by hand in the same way. */
static const struct huge_long_row huge_long[] = {
	{ "%.*Lf", INT_MAX, 1.5L, (long long)INT_MAX + 2 },
	{ "%.*Lf", INT_MAX, 0.0L, (long long)INT_MAX + 2 },
	{ "%.*Lf", INT_MAX, 0.001L, (long long)INT_MAX + 2 },
	{ "%.*Lf", INT_MAX - 2, 1.5L, INT_MAX },
	{ "%.*Lf", INT_MAX - 2, 0.0L, INT_MAX },
	{ "%.*Lf", INT_MAX - 6, 12345.0L, INT_MAX },
	{ "%.*Le", INT_MAX, 1.5L, (long long)INT_MAX + 6 },
	{ "%.*Le", INT_MAX, 0.001L, (long long)INT_MAX + 6 },
	{ "%.*Le", INT_MAX - 6, 1.5L, INT_MAX },
	{ "%.*Le", INT_MAX - 6, 0.0L, INT_MAX },
	{ "%.*Le", INT_MAX - 8, 1e4000L, INT_MAX },
	{ "%.*Lg", INT_MAX, 1.5L, 3 },
	{ "%.*Lg", INT_MAX, 100.0L, 3 },
	{ "%.*Lg", INT_MAX, 0.0L, 1 },
	{ "%#.*Lg", INT_MAX, 1.5L, (long long)INT_MAX + 1 },
	{ "%#.*Lg", INT_MAX - 1, 1.5L, INT_MAX },
	{ "%#.*Lg", INT_MAX, 0.0L, (long long)INT_MAX + 1 },
	{ "%#.*Lg", INT_MAX - 1, 0.0L, INT_MAX },
	{ "%#.*Lg", INT_MAX, 0.0001L, (long long)INT_MAX + 5 },
	{ "%.*La", INT_MAX, 1.5L, (long long)INT_MAX + 7 },
	{ "%.*La", INT_MAX - 7, 1.5L, INT_MAX },
	{ "%.2147483647Lf", -1, 1.5L, (long long)INT_MAX + 2 },
	{ "%.2147483647Le", -1, 1.5L, (long long)INT_MAX + 6 },
	{ "%.2147483647Lg", -1, 1.5L, 3 }
};

/* One conversion of a binary128 encoding, whose directive holds the precision. */
struct huge_quad_row {
	const char *directive;
	uint64_t high;
	uint64_t low;
	long long length;
};

/*
 * The same for binary128: 1.5, zero, and the smallest subnormal value, about
 * 6.5e-4966.
 */
static const struct huge_quad_row huge_quad[] = {
	{ "%.2147483647Lf", 0x3fff800000000000ULL, 0U, (long long)INT_MAX + 2 },
	{ "%.2147483645Lf", 0x3fff800000000000ULL, 0U, INT_MAX },
	{ "%.2147483645Lf", 0U, 0U, INT_MAX },
	{ "%.2147483647Lf", 0U, 1U, (long long)INT_MAX + 2 },
	{ "%.2147483645Lf", 0U, 1U, INT_MAX },
	{ "%.2147483647Le", 0x3fff800000000000ULL, 0U, (long long)INT_MAX + 6 },
	{ "%.2147483641Le", 0x3fff800000000000ULL, 0U, INT_MAX },
	{ "%.2147483647Le", 0U, 1U, (long long)INT_MAX + 8 },
	{ "%.2147483639Le", 0U, 1U, INT_MAX },
	{ "%.2147483647Lg", 0x3fff800000000000ULL, 0U, 3 },
	{ "%.2147483647Lg", 0U, 0U, 1 },
	{ "%#.2147483646Lg", 0x3fff800000000000ULL, 0U, INT_MAX },
	{ "%#.2147483647Lg", 0U, 1U, (long long)INT_MAX + 7 },
	{ "%.2147483647La", 0x3fff800000000000ULL, 0U, (long long)INT_MAX + 7 },
	{ "%.2147483640La", 0x3fff800000000000ULL, 0U, INT_MAX }
};

/*
 * The direction of each column of the hand table.
 */
static const int table_modes[4] = { ZFP_ROUND_NEAREST, ZFP_ROUND_UPWARD, ZFP_ROUND_DOWNWARD, ZFP_ROUND_TOWARDZERO };

/*
 * Ties, carries and tiny values, worked out by hand.
 */
static const struct table_row table[] = {
	{ "%.0f", "0.5", { "0", "1", "0", "0" } },
	{ "%.0f", "-0.5", { "-0", "-0", "-1", "-0" } },
	{ "%.0f", "2.5", { "2", "3", "2", "2" } },
	{ "%.0f", "0.4", { "0", "1", "0", "0" } },
	{ "%.1f", "0.004", { "0.0", "0.1", "0.0", "0.0" } },
	{ "%.1e", "9.96", { "1.0e+01", "1.0e+01", "9.9e+00", "9.9e+00" } },
	{ "%.0e", "100.0", { "1e+02", "1e+02", "1e+02", "1e+02" } },
	{ "%.0e", "101.0", { "1e+02", "2e+02", "1e+02", "1e+02" } },
	{ "%.2g", "99.6", { "1e+02", "1e+02", "99", "99" } },
	{ "%.0f", "999.5", { "1000", "1000", "999", "999" } },
	{ "%.0a", "1.5", { "0x1p+1", "0x1p+1", "0x1p+0", "0x1p+0" } },
	{ "%.0a", "-1.5", { "-0x1p+1", "-0x1p+0", "-0x1p+1", "-0x1p+0" } },
};

static void compare_oracle(const struct zfp_format *format, int mode, int rounds);
static void check_specials(const struct zfp_format *format);
static void compare_public(int mode);
static void compare_double(int mode);
static void compare_flags(void);
static void compare_flags_value(double value);
static void compare_flags_long(struct zfp_bits bits);
static void check_hex(const struct zfp_format *format);
static void check_hex_value(const struct zfp_format *format, struct zfp_bits value, int precision);
static void check_hex_exact(const struct zfp_format *format, struct zfp_bits value);
static void check_hex_public(void);
static void check_table(void);
static void check_table_row(const struct zfp_format *format, const char *directive, const char *value, int mode, const char *expected);
static void check_x87(void);
static void check_x87_word(const char *directive, struct zfp_bits bits, const char *expected);
static void check_x87_same(struct zfp_bits bits, struct zfp_bits same);
static void check_edges(const struct zfp_format *format);
static void check_reads(void);
static void check_huge_precision(void);
static void check_length(int got, long long length, const char *directive, int precision);
static void check_huge_row(const struct huge_row *row);
static void check_huge_exact(double value);
static void check_huge_head(char conversion, double value);
static void check_huge_long_precision(void);
static void check_huge_long_exact(const struct zfp_format *format, struct zfp_bits bits);
static void check_huge_long_head(const struct zfp_format *format, struct zfp_bits bits, char conversion);
static void check_huge_sum(void);
static void check_huge_size(void);
static int print_unchecked(char *buffer, const char *format, ...);
static struct zfp_bits from_extended(long double value);
static double to_double(struct zfp_bits bits);
static long double to_extended(struct zfp_bits bits);
static unsigned int sign_of(const struct zfp_format *format, struct zfp_bits bits);
static void check_text(const char *got, int length, const char *want, const char *what, const struct zfp_format *format, int mode, struct zfp_bits bits);
static void negate_text(char *output, size_t size, const char *text);
static int direction_of(int mode);
static mpfr_rnd_t rounding_of(int mode);

/*
 * Runs every check.
 */
int
main(void)
{
	unsigned int format;
	int rounds;
	int mode;

	/* The conversions of the parts against the oracle, in every format and direction. */
	test_start("print");
	for (format = 0U; format < 4U; format++) {
		rounds = SMALL_ROUNDS;
		if (all_formats[format]->precision > 53U)
			rounds = LONG_ROUNDS;
		for (mode = 0; mode < ZFP_MODES; mode++)
			compare_oracle(all_formats[format], mode, rounds);
		check_specials(all_formats[format]);
	}

	/* The public functions, the double conversion and the flags. */
	for (mode = 0; mode < ZFP_MODES; mode++) {
		compare_public(mode);
		compare_double(mode);
	}
	compare_flags();

	/* The hexadecimal conversions. */
	for (format = 0U; format < 4U; format++)
		check_hex(all_formats[format]);
	check_hex_public();

	/* The hand table, the x87 encodings, the ends of the range and the direction. */
	check_table();
	check_x87();
	check_edges(&zfp_x87_extended);
	check_edges(&zfp_binary128);
	check_reads();
	check_huge_precision();
	check_huge_long_precision();
	check_huge_sum();
	check_huge_size();

	/* The counts. */
	return test_finish();
}

/*
 * Compares %e, %f and %g of random values with the oracle.
 */
static void
compare_oracle(
	const struct zfp_format *format,
	int mode,
	int rounds)
{
	static const char conversions[3] = { 'e', 'f', 'g' };
	static char got[TEXT_SIZE];
	static char want[TEXT_SIZE];
	struct zfp_bits value;
	char directive[32];
	char what[48];
	uint64_t deep;
	int precision;
	int length;
	int round;
	int index;

	/* Each conversion with its own random value and precision. */
	for (round = 0; round < rounds; round++) {
		for (index = 0; index < 3; index++) {
			value = random_any(format);
			precision = (int)random_below(41U);
			deep = random_below(DEEP_ODDS);
			if (deep == 0U)
				precision = (int)random_below(DEEP_PRECISION + 1U);
			(void)snprintf(directive, sizeof(directive), "%%.%d%c", precision, conversions[index]);

			/* The oracle and the code under test. */
			(void)oracle_print(want, sizeof(want), format, mode, value, conversions[index], precision);
			length = zed_print_encoding(got, sizeof(got), format, mode, value, directive);
			(void)snprintf(what, sizeof(what), "%s", directive);
			check_text(got, length, want, what, format, mode, value);
		}
	}
}

/*
 * Checks zero, infinity and not-a-number of a format, with each sign.
 */
static void
check_specials(
	const struct zfp_format *format)
{
	static const char *const directives[] = { "%e", "%.3f", "%g", "%a", "%E", "%F", "%G", "%A" };
	static const char *const zeros[] = { "0.000000e+00", "0.000", "0", "0x0p+0", "0.000000E+00", "0.000000", "0", "0X0P+0" };
	static const char *const infinities[] = { "inf", "inf", "inf", "inf", "INF", "INF", "INF", "INF" };
	static const char *const nans[] = { "nan", "nan", "nan", "nan", "NAN", "NAN", "NAN", "NAN" };
	static char got[TEXT_SIZE];
	char want[64];
	struct zfp_bits value;
	unsigned int sign;
	unsigned int index;
	int length;
	int mode;

	/* Every directive, sign and direction: none of these is rounded. */
	for (sign = 0U; sign < 2U; sign++) {
		for (index = 0U; index < sizeof(directives) / sizeof(directives[0]); index++) {
			for (mode = 0; mode < ZFP_MODES; mode++) {
				/* A zero. */
				value = make_zero(format, sign);
				(void)snprintf(want, sizeof(want), "%s%s", sign != 0U ? "-" : "", zeros[index]);
				length = zed_print_encoding(got, sizeof(got), format, mode, value, directives[index]);
				check_text(got, length, want, directives[index], format, mode, value);

				/* An infinity. */
				value = make_infinity(format, sign);
				(void)snprintf(want, sizeof(want), "%s%s", sign != 0U ? "-" : "", infinities[index]);
				length = zed_print_encoding(got, sizeof(got), format, mode, value, directives[index]);
				check_text(got, length, want, directives[index], format, mode, value);

				/* A not-a-number, quiet and signaling. */
				value = make_nan(format, sign, 1, 0U);
				(void)snprintf(want, sizeof(want), "%s%s", sign != 0U ? "-" : "", nans[index]);
				length = zed_print_encoding(got, sizeof(got), format, mode, value, directives[index]);
				check_text(got, length, want, directives[index], format, mode, value);
				value = make_nan(format, sign, 0, 5U);
				length = zed_print_encoding(got, sizeof(got), format, mode, value, directives[index]);
				check_text(got, length, want, directives[index], format, mode, value);
			}
		}
	}
}

/*
 * Compares zed_snprintf of a double and of a long double in a direction the
 * library's <fenv.h> has.
 */
static void
compare_public(
	int mode)
{
	static const char conversions[3] = { 'e', 'f', 'g' };
	static char got[TEXT_SIZE];
	static char want[TEXT_SIZE];
	struct zfp_bits value;
	char directive[32];
	int direction;
	int precision;
	int length;
	int round;
	int index;

	/* A direction <fenv.h> does not define cannot be chosen. */
	direction = direction_of(mode);
	if (direction == -1)
		return;

	/* A double and an x87 value for each conversion, as the functions take them. */
	zed_direction = direction;
	for (round = 0; round < PUBLIC_ROUNDS; round++) {
		for (index = 0; index < 3; index++) {
			value = random_any(&zfp_binary64);
			precision = (int)random_below(41U);
			(void)snprintf(directive, sizeof(directive), "%%.%d%c", precision, conversions[index]);
			(void)oracle_print(want, sizeof(want), &zfp_binary64, mode, value, conversions[index], precision);
			length = zed_snprintf(got, sizeof(got), directive, to_double(value));
			check_text(got, length, want, directive, &zfp_binary64, mode, value);

			value = random_any(&zfp_x87_extended);
			precision = (int)random_below(41U);
			(void)snprintf(directive, sizeof(directive), "%%.%dL%c", precision, conversions[index]);
			(void)oracle_print(want, sizeof(want), &zfp_x87_extended, mode, value, conversions[index], precision);
			length = zed_snprintf(got, sizeof(got), directive, to_extended(value));
			check_text(got, length, want, directive, &zfp_x87_extended, mode, value);
		}
	}

	/* Leaves the direction at the usual one. */
	zed_direction = 0;
}

/*
 * Compares the conversion of a double, in every direction, with the oracle.
 */
static void
compare_double(
	int mode)
{
	static const char conversions[3] = { 'e', 'f', 'g' };
	static char got[TEXT_SIZE];
	static char want[TEXT_SIZE];
	struct zfp_bits value;
	char directive[32];
	uint64_t deep;
	int precision;
	int length;
	int round;
	int index;

	/* Each conversion with its own random value and precision. */
	for (round = 0; round < DOUBLE_ROUNDS; round++) {
		for (index = 0; index < 3; index++) {
			value = random_any(&zfp_binary64);
			precision = (int)random_below(41U);
			deep = random_below(DEEP_ODDS);
			if (deep == 0U)
				precision = (int)random_below(1200U);
			(void)snprintf(directive, sizeof(directive), "%%.%d%c", precision, conversions[index]);
			(void)oracle_print(want, sizeof(want), &zfp_binary64, mode, value, conversions[index], precision);
			length = zed_print_double(got, sizeof(got), mode, to_double(value), directive);
			check_text(got, length, want, directive, &zfp_binary64, mode, value);
		}
	}
}

/*
 * Compares the flags, width and precision with the host's printf.
 */
static void
compare_flags(void)
{
	static const double specials[] = { 0.5, -2.5, 1e-5, -1e-7, 1e300, 123456.789, -123456.789, 9.999, 100.0 };
	struct zfp_bits bits;
	unsigned int index;
	unsigned int sign;
	int round;

	/* Values of both signs: the special ones, then the random ones. */
	for (index = 0U; index < sizeof(specials) / sizeof(specials[0]); index++)
		compare_flags_value(specials[index]);
	for (sign = 0U; sign < 2U; sign++) {
		compare_flags_value(to_double(make_zero(&zfp_binary64, sign)));
		compare_flags_value(to_double(make_infinity(&zfp_binary64, sign)));
		compare_flags_value(to_double(make_nan(&zfp_binary64, sign, 1, 0U)));
		compare_flags_value(to_double(make_smallest(&zfp_binary64, sign)));
		compare_flags_long(make_zero(&zfp_x87_extended, sign));
		compare_flags_long(make_infinity(&zfp_x87_extended, sign));
		compare_flags_long(make_nan(&zfp_x87_extended, sign, 1, 0U));
		compare_flags_long(make_smallest(&zfp_x87_extended, sign));
		compare_flags_long(make_maximum(&zfp_x87_extended, sign));
	}

	/* Random values. */
	for (round = 0; round < FLAG_ROUNDS; round++) {
		bits = random_any(&zfp_binary64);
		compare_flags_value(to_double(bits));
		bits = random_value(&zfp_x87_extended, -100, 100);
		compare_flags_long(bits);
	}
}

/*
 * Compares each double directive for one value.
 */
static void
compare_flags_value(
	double value)
{
	static const char *const directives[] = { "%+.3e", "% .0f", "%#.0f", "%#g", "%012.3f", "%-12.3f|", "%G", "%E", "%F" };
	static char got[TEXT_SIZE];
	static char want[TEXT_SIZE];
	unsigned int index;
	int differs;
	int wanted;
	int length;

	/* The host's printf in the direction to nearest is the reference. */
	for (index = 0U; index < sizeof(directives) / sizeof(directives[0]); index++) {
		wanted = snprintf(want, sizeof(want), directives[index], value);
		length = zed_snprintf(got, sizeof(got), directives[index], value);
		differs = strcmp(got, want);
		check(length == wanted && differs == 0, "flags %s of %a: got %.100s want %.100s", directives[index], value, got, want);
	}
}

/*
 * Compares the long double directive for one x87 value.
 */
static void
compare_flags_long(
	struct zfp_bits bits)
{
	static char got[TEXT_SIZE];
	static char want[TEXT_SIZE];
	long double value;
	int differs;
	int wanted;
	int length;

	/* The host's printf in the direction to nearest is the reference. */
	value = to_extended(bits);
	wanted = snprintf(want, sizeof(want), "%+#012.3Lf", value);
	length = zed_snprintf(got, sizeof(got), "%+#012.3Lf", value);
	differs = strcmp(got, want);
	check(length == wanted && differs == 0, "flags %%+#012.3Lf of %La: got %.100s want %.100s", value, got, want);
}

/*
 * Checks %a of random and special values in every direction.
 */
static void
check_hex(
	const struct zfp_format *format)
{
	struct zfp_bits value;
	unsigned int sign;
	int precision;
	int round;

	/* The ends of the range with every precision. */
	for (sign = 0U; sign < 2U; sign++) {
		for (precision = 0; precision <= 30; precision++) {
			check_hex_value(format, make_zero(format, sign), precision);
			check_hex_value(format, make_maximum(format, sign), precision);
			check_hex_value(format, make_smallest_normal(format, sign), precision);
			check_hex_value(format, make_smallest(format, sign), precision);
		}
		check_hex_exact(format, make_zero(format, sign));
		check_hex_exact(format, make_maximum(format, sign));
		check_hex_exact(format, make_smallest_normal(format, sign));
		check_hex_exact(format, make_smallest(format, sign));
	}

	/* Random values, each with a random precision. */
	for (round = 0; round < HEX_ROUNDS; round++) {
		value = random_any(format);
		check_hex_exact(format, value);
		precision = (int)random_below(31U);
		check_hex_value(format, value, precision);
	}
}

/*
 * Checks one value with a precision: it has that many digits and reads back as
 * the value rounded, in the direction, to the leading bit and four bits for each
 * digit.
 */
static void
check_hex_value(
	const struct zfp_format *format,
	struct zfp_bits value,
	int precision)
{
	static char got[TEXT_SIZE];
	mpfr_t exact;
	mpfr_t cut;
	mpfr_t read;
	const char *text;
	const char *mark;
	char directive[32];
	char *end;
	unsigned int sign;
	int digits;
	int length;
	int mode;
	int equal;
	int same_value;
	int read_sign;
	int cut_sign;
	int differs;
	int zero;
	int shape;

	/* The exact value, and room for the cut one and the one read back. */
	mpfr_init2(exact, READ_PRECISION);
	mpfr_init2(cut, (mpfr_prec_t)(4 * precision + 1));
	mpfr_init2(read, READ_PRECISION);
	oracle_load(exact, format, value);
	zero = mpfr_zero_p(exact) != 0;
	sign = sign_of(format, value);
	(void)snprintf(directive, sizeof(directive), "%%.%da", precision);

	/* Each direction. */
	for (mode = 0; mode < ZFP_MODES; mode++) {
		length = zed_print_encoding(got, sizeof(got), format, mode, value, directive);

		/* The sign, 0x and the leading digit: 1, or 0 for zero. */
		text = got;
		shape = 1;
		if (sign != 0U) {
			if (*text != '-')
				shape = 0;
			text++;
		}
		differs = strncmp(text, zero ? "0x0" : "0x1", 3U);
		if (differs != 0)
			shape = 0;

		/* The point and exactly as many digits as the precision. */
		mark = strchr(got, 'p');
		digits = 0;
		if (mark != NULL && shape) {
			text += 3;
			if (*text == '.')
				text++;
			digits = (int)(mark - text);
		}
		if (mark == NULL || digits != precision)
			shape = 0;

		/* The value read back is the rounded one, with the sign of the value. */
		(void)mpfr_set(cut, exact, rounding_of(mode));
		(void)mpfr_strtofr(read, got, &end, 0, MPFR_RNDN);
		same_value = mpfr_equal_p(read, cut);
		read_sign = mpfr_signbit(read) != 0;
		cut_sign = mpfr_signbit(cut) != 0;
		equal = 0;
		if (*end == '\0' && same_value != 0 && read_sign == cut_sign)
			equal = 1;

		check(shape && equal && length == (int)strlen(got), "%s %s %s of %016llx %016llx: got %.100s", format_name(format), mode_name(mode), directive,
		      (unsigned long long)value.high, (unsigned long long)value.low, got);
	}

	/* Frees the numbers. */
	mpfr_clear(read);
	mpfr_clear(cut);
	mpfr_clear(exact);
}

/*
 * Checks that %a without a precision reads back as the same encoding.
 */
static void
check_hex_exact(
	const struct zfp_format *format,
	struct zfp_bits value)
{
	static char got[TEXT_SIZE];
	struct oracle_value read;
	struct zfp_bits zero;
	const char *text;
	unsigned int sign;
	int order;
	int differs;
	int length;
	int mode;

	/* Each direction gives the same exact digits. */
	sign = sign_of(format, value);
	zero = make_zero(format, 0U);
	order = oracle_compare(format, value, zero);
	for (mode = 0; mode < ZFP_MODES; mode++) {
		length = zed_print_encoding(got, sizeof(got), format, mode, value, "%a");
		text = got;
		if (sign != 0U)
			text++;

		/* A zero is 0x0p+0; any other value starts with the digit 1. */
		if (order == 0) {
			differs = strcmp(text, "0x0p+0");
			check(differs == 0 && (got[0] == '-') == (sign != 0U), "%s %s %%a of zero: got %.100s", format_name(format), mode_name(mode), got);
			continue;
		}

		/* The text reads back as the value, with nothing lost. */
		read = oracle_text(format, ZFP_ROUND_NEAREST, got);
		differs = strncmp(text, "0x1", 3U);
		check(differs == 0 && read.status == 0U && length == (int)strlen(got), "%s %s %%a: got %.100s", format_name(format), mode_name(mode), got);
		check_bits(read.bits, value, "%s %s %%a reads back: %.100s", format_name(format), mode_name(mode), got);
	}
}

/*
 * Checks %a and %La through the public function.
 */
static void
check_hex_public(void)
{
	static char got[TEXT_SIZE];
	static char want[TEXT_SIZE];
	struct zfp_bits value;
	int length;
	int round;

	/* The public functions agree with the parts to nearest. */
	for (round = 0; round < HEX_ROUNDS; round++) {
		value = random_any(&zfp_binary64);
		(void)zed_print_encoding(want, sizeof(want), &zfp_binary64, ZFP_ROUND_NEAREST, value, "%.5a");
		length = zed_snprintf(got, sizeof(got), "%.5a", to_double(value));
		check_text(got, length, want, "%.5a", &zfp_binary64, ZFP_ROUND_NEAREST, value);

		value = random_any(&zfp_x87_extended);
		(void)zed_print_encoding(want, sizeof(want), &zfp_x87_extended, ZFP_ROUND_NEAREST, value, "%a");
		length = zed_snprintf(got, sizeof(got), "%La", to_extended(value));
		check_text(got, length, want, "%La", &zfp_x87_extended, ZFP_ROUND_NEAREST, value);
	}
}

/*
 * Runs the hand table and its mirror image in every format and direction.
 */
static void
check_table(void)
{
	static char value[32];
	static char expected[32];
	const struct table_row *row;
	unsigned int format;
	unsigned int index;
	int column;
	int mirrored;

	/* Each row in each format, and its negation. */
	for (index = 0U; index < sizeof(table) / sizeof(table[0]); index++) {
		row = &table[index];
		for (format = 0U; format < 4U; format++) {
			for (column = 0; column < 4; column++) {
				check_table_row(all_formats[format], row->directive, row->value, table_modes[column], row->expected[column]);

				/*
				 * The negated value: the text is negated, and upward and
				 * downward trade places (IEEE 754-2019 4.3.2).
				 */
				mirrored = column;
				if (column == 1)
					mirrored = 2;
				else if (column == 2)
					mirrored = 1;
				negate_text(value, sizeof(value), row->value);
				negate_text(expected, sizeof(expected), row->expected[mirrored]);
				check_table_row(all_formats[format], row->directive, value, table_modes[column], expected);
			}
		}
	}
}

/*
 * Checks one row in one format and direction.
 */
static void
check_table_row(
	const struct zfp_format *format,
	const char *directive,
	const char *value,
	int mode,
	const char *expected)
{
	static char got[TEXT_SIZE];
	struct oracle_value exact;
	const char *hexadecimal;
	int direction;
	int length;

	/* The value nearest to the text, and its text in the direction. */
	exact = oracle_text(format, ZFP_ROUND_NEAREST, value);
	length = zed_print_encoding(got, sizeof(got), format, mode, exact.bits, directive);
	check_text(got, length, expected, directive, format, mode, exact.bits);

	/* A double also goes through its own conversion and the public function. */
	if (format->precision != 53U)
		return;

	/* The conversion of a double, which %a does not take. */
	hexadecimal = strchr(directive, 'a');
	if (hexadecimal == NULL) {
		length = zed_print_double(got, sizeof(got), mode, to_double(exact.bits), directive);
		check_text(got, length, expected, directive, format, mode, exact.bits);
	}

	/* The public function, where <fenv.h> has the direction. */
	direction = direction_of(mode);
	if (direction == -1)
		return;

	/* The call reads the direction and changes nothing else. */
	zed_direction = direction;
	zed_reset();
	length = zed_snprintf(got, sizeof(got), directive, to_double(exact.bits));
	check_text(got, length, expected, directive, format, mode, exact.bits);
	check_report(0U, 0, "%s %s reports", directive, mode_name(mode));
	zed_direction = 0;
}

/*
 * Checks the encodings of the x87 format that the oracle does not cover.
 *
 * Values referenced: Intel SDM volume 1, table 8-3.
 */
static void
check_x87(void)
{
	static const uint64_t invalid[4][2] = {
		{ 0x7fffU, 0U },
		{ 0x7fffU, 0x4000000000000000U },
		{ 0x3fffU, 0x7fffffffffffffffU },
		{ 0x3fffU, 0U }
	};
	static char got[TEXT_SIZE];
	static char want[TEXT_SIZE];
	struct zfp_bits bits;
	long double value;
	unsigned int index;
	unsigned int sign;
	int length;

	/* Unnormal values, pseudo-infinity and pseudo-NaN are not-a-number. */
	for (index = 0U; index < 4U; index++) {
		for (sign = 0U; sign < 2U; sign++) {
			bits = make_bits(invalid[index][0] | ((uint64_t)sign << 15), invalid[index][1]);
			check_x87_word("%e", bits, sign != 0U ? "-nan" : "nan");
			check_x87_word("%f", bits, sign != 0U ? "-nan" : "nan");
			check_x87_word("%g", bits, sign != 0U ? "-nan" : "nan");
			check_x87_word("%a", bits, sign != 0U ? "-nan" : "nan");
			check_x87_word("%E", bits, sign != 0U ? "-NAN" : "NAN");

			/* The same through the public function. */
			value = to_extended(bits);
			length = zed_snprintf(got, sizeof(got), "%La", value);
			check_text(got, length, sign != 0U ? "-nan" : "nan", "%La", &zfp_x87_extended, ZFP_ROUND_NEAREST, bits);
		}
	}

	/* The valid infinity and not-a-number encodings. */
	check_x87_word("%e", make_bits(0x7fffU, 0x8000000000000000U), "inf");
	check_x87_word("%e", make_bits(0x7fffU, 0xc000000000000001U), "nan");
	check_x87_word("%e", make_bits(0x7fffU, 0xa000000000000000U), "nan");
	check_x87_word("%e", make_bits(0U, 0U), "0.000000e+00");

	/* The pseudo-denormal is the value of the smallest normal exponent. */
	check_x87_same(make_bits(0U, 0x8000000000000000U), make_value(&zfp_x87_extended, 0U, -16382, 0U, 0x8000000000000000U));
	check_x87_same(make_bits(0x8000U, 0x8000000000000001U), make_value(&zfp_x87_extended, 1U, -16382, 0U, 0x8000000000000001U));

	/* The values at the edge of the normal range read by the oracle. */
	for (index = 0U; index < 2U; index++) {
		bits = make_bits(0U, index == 0U ? 0x8000000000000001U : 0x7fffffffffffffffU);
		(void)oracle_print(want, sizeof(want), &zfp_x87_extended, ZFP_ROUND_NEAREST, bits, 'e', 30);
		length = zed_print_encoding(got, sizeof(got), &zfp_x87_extended, ZFP_ROUND_NEAREST, bits, "%.30e");
		check_text(got, length, want, "%.30e", &zfp_x87_extended, ZFP_ROUND_NEAREST, bits);
	}
}

/*
 * Checks the text of an x87 encoding by a directive.
 */
static void
check_x87_word(
	const char *directive,
	struct zfp_bits bits,
	const char *expected)
{
	static char got[TEXT_SIZE];
	int length;

	/* The words of special values do not depend on the direction. */
	length = zed_print_encoding(got, sizeof(got), &zfp_x87_extended, ZFP_ROUND_UPWARD, bits, directive);
	check_text(got, length, expected, directive, &zfp_x87_extended, ZFP_ROUND_UPWARD, bits);
}

/*
 * Checks that two encodings of one value have the same text.
 */
static void
check_x87_same(
	struct zfp_bits bits,
	struct zfp_bits same)
{
	static const char *const directives[] = { "%e", "%.40e", "%.20f", "%g", "%a", "%.3a", "%.4950Lf" };
	static char got[TEXT_SIZE];
	static char want[TEXT_SIZE];
	unsigned int index;
	int length;
	int mode;

	/* Every directive in every direction. */
	for (index = 0U; index < sizeof(directives) / sizeof(directives[0]); index++) {
		for (mode = 0; mode < ZFP_MODES; mode++) {
			(void)zed_print_encoding(want, sizeof(want), &zfp_x87_extended, mode, same, directives[index]);
			length = zed_print_encoding(got, sizeof(got), &zfp_x87_extended, mode, bits, directives[index]);
			check_text(got, length, want, directives[index], &zfp_x87_extended, mode, bits);
		}
	}
}

/*
 * Checks the largest and smallest values with the most digits.
 */
static void
check_edges(
	const struct zfp_format *format)
{
	static const int precisions[] = { 0, DEEP_PRECISION, 5000 };
	static const char conversions[] = { 'f', 'f', 'e' };
	static char got[TEXT_SIZE];
	static char want[TEXT_SIZE];
	struct zfp_bits values[4];
	char directive[32];
	unsigned int sign;
	unsigned int value;
	unsigned int index;
	long double extended;
	int length;
	int mode;

	/* Both ends, with both signs. */
	for (sign = 0U; sign < 2U; sign++) {
		values[sign] = make_maximum(format, sign);
		values[2U + sign] = make_smallest(format, sign);
	}

	/* Each value, precision and direction. */
	for (value = 0U; value < 4U; value++) {
		for (index = 0U; index < 3U; index++) {
			(void)snprintf(directive, sizeof(directive), "%%.%d%c", precisions[index], conversions[index]);
			for (mode = 0; mode < ZFP_MODES; mode++) {
				(void)oracle_print(want, sizeof(want), format, mode, values[value], conversions[index], precisions[index]);
				length = zed_print_encoding(got, sizeof(got), format, mode, values[value], directive);
				check_text(got, length, want, directive, format, mode, values[value]);
			}
		}
	}

	/* The largest value has 4933 digits, and %.*Lf of the x87 one writes them all. */
	length = zed_print_encoding(got, sizeof(got), format, ZFP_ROUND_NEAREST, values[0], "%.0f");
	check(length == 4933, "%s: the largest value has %d digits", format_name(format), length);
	if (format->precision != 64U)
		return;

	/* The same through the public function. */
	extended = to_extended(values[0]);
	length = zed_snprintf(got, sizeof(got), "%.*Lf", 0, extended);
	check(length == 4933, "%%.*Lf of the largest value has %d digits", length);
}

/*
 * Checks that a conversion reads the direction once, and no other conversion
 * reads it.
 */
static void
check_reads(void)
{
	static const char *const directives[] = { "%La", "%Lf", "%Le", "%Lg", "%.3La", "%.0Lf" };
	static const char *const doubles[] = { "%f", "%e", "%g", "%a", "%.2a", "%10.3E" };
	static char got[TEXT_SIZE];
	struct zfp_bits bits[4];
	unsigned int index;
	unsigned int value;

	/* A finite value, zero, infinity and not-a-number. */
	bits[0] = make_value(&zfp_x87_extended, 0U, 3, 0U, 0xc000000000000001U);
	bits[1] = make_zero(&zfp_x87_extended, 1U);
	bits[2] = make_infinity(&zfp_x87_extended, 0U);
	bits[3] = make_nan(&zfp_x87_extended, 0U, 1, 0U);

	/* Each conversion of a long double reads the direction once. */
	for (value = 0U; value < 4U; value++) {
		for (index = 0U; index < sizeof(directives) / sizeof(directives[0]); index++) {
			zed_reset();
			(void)zed_snprintf(got, sizeof(got), directives[index], to_extended(bits[value]));
			check(zed_direction_reads == 1U, "%s reads the direction %u times", directives[index], zed_direction_reads);
			check_report(0U, 0, "%s reports", directives[index]);
		}
	}

	/* So does each conversion of a double. */
	for (index = 0U; index < sizeof(doubles) / sizeof(doubles[0]); index++) {
		zed_reset();
		(void)zed_snprintf(got, sizeof(got), doubles[index], -12.5);
		check(zed_direction_reads == 1U, "%s reads the direction %u times", doubles[index], zed_direction_reads);
		check_report(0U, 0, "%s reports", doubles[index]);
	}

	/* A conversion that is not floating does not read it. */
	zed_reset();
	(void)zed_snprintf(got, sizeof(got), "%d %s", 5, "x");
	check(zed_direction_reads == 0U, "%%d %%s read the direction %u times", zed_direction_reads);
}

/*
 * Checks the conversions of a double with precisions up to INT_MAX, without
 * ever holding the long text.
 */
static void
check_huge_precision(void)
{
	static const double exact[] = { 0.001, -0.0001, 12345.678, 1e300, 1e-300, 5e-324 };
	unsigned int index;

	/* The length of each row. */
	for (index = 0U; index < sizeof(huge) / sizeof(huge[0]); index++)
		check_huge_row(&huge[index]);

	/* %g ends at the last digit of the value, however large the precision. */
	for (index = 0U; index < sizeof(exact) / sizeof(exact[0]); index++)
		check_huge_exact(exact[index]);

	/* A small buffer takes the head of the text. */
	for (index = 0U; index < sizeof(exact) / sizeof(exact[0]); index++) {
		check_huge_head('f', exact[index]);
		check_huge_head('e', exact[index]);
	}
}

/*
 * Checks a returned value against the length of the text: that length when an
 * int holds it, with errno untouched, and otherwise -1 with EOVERFLOW, as
 * POSIX asks.
 */
static void
check_length(
	int got,
	long long length,
	const char *directive,
	int precision)
{
	/* A length that fits is exact. */
	if (length <= INT_MAX) {
		check(got == (int)length, "%s (%d) returns %d, want %lld", directive, precision, got, length);
		check_report(0U, 0, "%s (%d) reports", directive, precision);
		return;
	}

	/* A longer one fails, and says why. */
	check(got == -1, "%s (%d) returns %d for a length of %lld", directive, precision, got, length);
	check_report(0U, ZED_EOVERFLOW, "%s (%d) reports", directive, precision);
}

/*
 * Checks what one conversion returns for a null buffer.
 */
static void
check_huge_row(
	const struct huge_row *row)
{
	int length;

	/* A precision of -1 means the directive holds its own. */
	zed_reset();
	if (row->precision < 0)
		length = zed_snprintf(NULL, 0, row->directive, row->value);
	else
		length = zed_snprintf(NULL, 0, row->directive, row->precision, row->value);

	check_length(length, row->length, row->directive, row->precision);
}

/*
 * Checks that %g with the largest precision writes the exact digits.
 */
static void
check_huge_exact(
	double value)
{
	static char got[TEXT_SIZE];
	static char want[TEXT_SIZE];
	struct zfp_bits bits;
	int length;

	/* No double has 1100 significant digits, so that precision shows them all. */
	bits.high = 0U;
	memcpy(&bits.low, &value, sizeof(value));
	(void)oracle_print(want, sizeof(want), &zfp_binary64, ZFP_ROUND_NEAREST, bits, 'g', 1100);
	length = zed_snprintf(got, sizeof(got), "%.*g", INT_MAX, value);
	check_text(got, length, want, "%.*g with INT_MAX", &zfp_binary64, ZFP_ROUND_NEAREST, bits);
}

/*
 * Checks the first characters of %f or %e with the largest precision.
 */
static void
check_huge_head(
	char conversion,
	double value)
{
	static char want[TEXT_SIZE];
	char got[HEAD_SIZE];
	char directive[8];
	struct zfp_bits bits;
	size_t written;
	int length;
	int differs;

	/* The head of the text with a precision far past the buffer is the same. */
	bits.high = 0U;
	memcpy(&bits.low, &value, sizeof(value));
	(void)oracle_print(want, sizeof(want), &zfp_binary64, ZFP_ROUND_NEAREST, bits, conversion, 1100);
	(void)snprintf(directive, sizeof(directive), "%%.*%c", conversion);
	zed_reset();
	length = zed_snprintf(got, sizeof(got), directive, INT_MAX, value);

	/* The whole text is too long, but its head is in the buffer. */
	check_length(length, (long long)INT_MAX + 2, directive, INT_MAX);

	/* The buffer is full, and the exponent of %e lies far past what it holds. */
	differs = strncmp(got, want, HEAD_SIZE - 1);
	written = strlen(got);
	check(differs == 0 && written == HEAD_SIZE - 1, "%s with INT_MAX of %a: got %s want %.23s", directive, value, got, want);
}

/*
 * Checks the conversions of long double with precisions up to INT_MAX, x87
 * through snprintf and binary128 through its encoding.
 */
static void
check_huge_long_precision(void)
{
	static const long double extended[] = { 0.001L, -0.0001L, 12345.678L, 1e300L };
	static const struct zfp_bits quad[] = {
		{ .high = 0x3ffd555555555555ULL, .low = 0x5555555555555555ULL },
		{ .high = 0x3ff5000000000000ULL, .low = 0U },
		{ .high = 0xbfff800000000000ULL, .low = 0U }
	};
	struct zfp_bits bits;
	unsigned int index;
	int length;

	/* The x87 rows. */
	for (index = 0U; index < sizeof(huge_long) / sizeof(huge_long[0]); index++) {
		zed_reset();
		if (huge_long[index].precision < 0)
			length = zed_snprintf(NULL, 0, huge_long[index].directive, huge_long[index].value);
		else
			length = zed_snprintf(NULL, 0, huge_long[index].directive, huge_long[index].precision, huge_long[index].value);

		check_length(length, huge_long[index].length, huge_long[index].directive, huge_long[index].precision);
	}

	/* The binary128 rows; the parts report nothing but the length. */
	for (index = 0U; index < sizeof(huge_quad) / sizeof(huge_quad[0]); index++) {
		bits.high = huge_quad[index].high;
		bits.low = huge_quad[index].low;
		length = zed_print_encoding(NULL, 0, &zfp_binary128, ZFP_ROUND_NEAREST, bits, huge_quad[index].directive);
		if (huge_quad[index].length <= INT_MAX)
			check(length == (int)huge_quad[index].length, "binary128 %s of row %u returns %d", huge_quad[index].directive, index, length);
		else
			check(length == -1, "binary128 %s of row %u returns %d", huge_quad[index].directive, index, length);
	}

	/* %Lg ends at the last digit, and a small buffer takes the head of the others. */
	for (index = 0U; index < sizeof(extended) / sizeof(extended[0]); index++) {
		bits = from_extended(extended[index]);
		check_huge_long_exact(&zfp_x87_extended, bits);
		check_huge_long_head(&zfp_x87_extended, bits, 'f');
		check_huge_long_head(&zfp_x87_extended, bits, 'e');
	}

	/* The same for binary128. */
	for (index = 0U; index < sizeof(quad) / sizeof(quad[0]); index++) {
		check_huge_long_exact(&zfp_binary128, quad[index]);
		check_huge_long_head(&zfp_binary128, quad[index], 'f');
		check_huge_long_head(&zfp_binary128, quad[index], 'e');
	}
}

/*
 * Checks that %Lg with the largest precision writes the exact digits.
 */
static void
check_huge_long_exact(
	const struct zfp_format *format,
	struct zfp_bits bits)
{
	static char got[TEXT_SIZE];
	static char want[TEXT_SIZE];
	int length;

	/* These values have fewer than 1100 significant digits, so that precision shows them all. */
	(void)oracle_print(want, sizeof(want), format, ZFP_ROUND_NEAREST, bits, 'g', 1100);
	if (format == &zfp_x87_extended)
		length = zed_snprintf(got, sizeof(got), "%.*Lg", INT_MAX, to_extended(bits));
	else
		length = zed_print_encoding(got, sizeof(got), format, ZFP_ROUND_NEAREST, bits, "%.2147483647Lg");

	check_text(got, length, want, "%.*Lg with INT_MAX", format, ZFP_ROUND_NEAREST, bits);
}

/*
 * Checks the first characters of %Lf or %Le with the largest precision.
 */
static void
check_huge_long_head(
	const struct zfp_format *format,
	struct zfp_bits bits,
	char conversion)
{
	static char want[TEXT_SIZE];
	char got[HEAD_SIZE];
	char directive[24];
	size_t written;
	int length;
	int differs;

	/* The head of the text with a precision far past the buffer is the same. */
	(void)oracle_print(want, sizeof(want), format, ZFP_ROUND_NEAREST, bits, conversion, 1100);
	if (format == &zfp_x87_extended) {
		(void)snprintf(directive, sizeof(directive), "%%.*L%c", conversion);
		length = zed_snprintf(got, sizeof(got), directive, INT_MAX, to_extended(bits));
	} else {
		(void)snprintf(directive, sizeof(directive), "%%.2147483647L%c", conversion);
		length = zed_print_encoding(got, sizeof(got), format, ZFP_ROUND_NEAREST, bits, directive);
	}

	/* The whole text is too long, but its head is in the buffer. */
	differs = strncmp(got, want, HEAD_SIZE - 1);
	written = strlen(got);
	check(length == -1 && differs == 0 && written == HEAD_SIZE - 1, "%s with INT_MAX: returns %d, got %s want %.23s", directive, length, got, want);
}

/*
 * Checks lengths that pass INT_MAX by the sum of what a call writes, and the
 * conversions other than the floating ones.
 */
static void
check_huge_sum(void)
{
	static const wchar_t unconvertible[] = { 0x100, 0 };
	int half;
	int length;

	/* Two conversions: 1.5 takes two characters before the precision. */
	half = INT_MAX / 2;
	zed_reset();
	length = zed_snprintf(NULL, 0, "%.*f|%.*f", half - 2, 1.5, half - 2, 1.5);
	check_length(length, INT_MAX, "%.*f|%.*f", half - 2);
	zed_reset();
	length = zed_snprintf(NULL, 0, "%.*f|%.*f", half - 1, 1.5, half - 2, 1.5);
	check_length(length, (long long)INT_MAX + 1, "%.*f|%.*f", half - 1);
	zed_reset();
	length = zed_snprintf(NULL, 0, "%.*Lf%.*Le", INT_MAX, 1.5L, INT_MAX, 1.5L);
	check_length(length, 2LL * INT_MAX + 8, "%.*Lf%.*Le", INT_MAX);

	/* A width, and one character before or after it. */
	zed_reset();
	length = zed_snprintf(NULL, 0, "%*s", INT_MAX, "");
	check_length(length, INT_MAX, "%*s", INT_MAX);
	zed_reset();
	length = zed_snprintf(NULL, 0, "%*sx", INT_MAX, "");
	check_length(length, (long long)INT_MAX + 1, "%*sx", INT_MAX);
	zed_reset();
	length = zed_snprintf(NULL, 0, "x%*s", INT_MAX, "");
	check_length(length, (long long)INT_MAX + 1, "x%*s", INT_MAX);
	zed_reset();
	length = zed_snprintf(NULL, 0, "%-*d", INT_MAX, 7);
	check_length(length, INT_MAX, "%-*d", INT_MAX);

	/* Enough to pass 32 bits. */
	zed_reset();
	length = zed_snprintf(NULL, 0, "%2147483647s%2147483647s%2147483647s", "", "", "");
	check_length(length, 3LL * INT_MAX, "%2147483647s three times", INT_MAX);

	/* The zeros of an integer's precision, with its sign or prefix. */
	zed_reset();
	length = zed_snprintf(NULL, 0, "%.*d", INT_MAX, 1);
	check_length(length, INT_MAX, "%.*d", INT_MAX);
	zed_reset();
	length = zed_snprintf(NULL, 0, "%.*d", INT_MAX, -1);
	check_length(length, (long long)INT_MAX + 1, "%.*d of -1", INT_MAX);
	zed_reset();
	length = zed_snprintf(NULL, 0, "%#.*x", INT_MAX - 2, 1U);
	check_length(length, INT_MAX, "%#.*x", INT_MAX - 2);
	zed_reset();
	length = zed_snprintf(NULL, 0, "%#.*x", INT_MAX - 1, 1U);
	check_length(length, (long long)INT_MAX + 1, "%#.*x", INT_MAX - 1);

	/*
	 * A conversion that fails after a long one fails the call for its own
	 * reason.  wcrtomb here is the host's, which sets the host's errno, so
	 * the library's stays untouched: it must not become EOVERFLOW.
	 */
	zed_reset();
	length = zed_snprintf(NULL, 0, "%*s%*s%ls", INT_MAX, "", INT_MAX, "", unconvertible);
	check(length == -1, "%%ls of an unconvertible string returns %d", length);
	check_report(0U, 0, "%%ls of an unconvertible string reports");
}

/*
 * Checks the sizes snprintf accepts, and the entry vsprintf uses.
 */
static void
check_huge_size(void)
{
	char buffer[HEAD_SIZE];
	int length;
	int differs;

	/* A size no int can count fails and writes nothing. */
	(void)snprintf(buffer, sizeof(buffer), "kept");
	zed_reset();
	length = zed_snprintf(buffer, (size_t)INT_MAX + 1U, "x");
	differs = strcmp(buffer, "kept");
	check(length == -1 && differs == 0, "a size of INT_MAX + 1 returns %d and holds %s", length, buffer);
	check_report(0U, ZED_EOVERFLOW, "a size of INT_MAX + 1 reports");

	zed_reset();
	length = zed_snprintf(NULL, (size_t)-1, "x");
	check(length == -1, "the largest size returns %d", length);
	check_report(0U, ZED_EOVERFLOW, "the largest size reports");

	/* INT_MAX itself is a size like any other. */
	zed_reset();
	length = zed_snprintf(buffer, (size_t)INT_MAX, "x");
	differs = strcmp(buffer, "x");
	check(length == 1 && differs == 0, "a size of INT_MAX returns %d and holds %s", length, buffer);
	check_report(0U, 0, "a size of INT_MAX reports");

	/* vsprintf has no size to give. */
	zed_reset();
	length = print_unchecked(buffer, "x%d", 1);
	differs = strcmp(buffer, "x1");
	check(length == 2 && differs == 0, "the unchecked entry returns %d and holds %s", length, buffer);
	check_report(0U, 0, "the unchecked entry reports");
}

/*
 * Writes as vsprintf of libc does.
 */
static int
print_unchecked(
	char *buffer,
	const char *format,
	...)
{
	va_list arguments;
	int length;

	/* The largest size, which vsprintf gives. */
	va_start(arguments, format);
	length = zed___libc_vsnprintf_unchecked(buffer, (size_t)-1, format, arguments);
	va_end(arguments);

	/* Succeeded: what the library returned. */
	return length;
}

/*
 * Takes the ten bytes of the host's long double as an x87 encoding.
 */
static struct zfp_bits
from_extended(
	long double value)
{
	struct zfp_bits bits;
	uint16_t top;

	/* The significand, then the sign and the exponent. */
	memcpy(&bits.low, &value, sizeof(bits.low));
	memcpy(&top, (const char *)&value + sizeof(bits.low), sizeof(top));
	bits.high = top;
	return bits;
}

/*
 * Copies the encoding of a binary64 value into a double.
 */
static double
to_double(
	struct zfp_bits bits)
{
	double value;

	/* The low half is the whole encoding. */
	memcpy(&value, &bits.low, sizeof(value));
	return value;
}

/*
 * Copies the encoding of an x87 value into the host's long double.
 */
static long double
to_extended(
	struct zfp_bits bits)
{
	long double value;

	/* The unused bytes of the object are 0. */
	memset(&value, 0, sizeof(value));
	memcpy(&value, &bits.low, 8U);
	memcpy((char *)&value + 8, &bits.high, 2U);
	return value;
}

/*
 * Returns the sign bit of an encoding.
 */
static unsigned int
sign_of(
	const struct zfp_format *format,
	struct zfp_bits bits)
{
	/* The x87 format keeps it in bit 15 of the high half, binary128 in bit 63. */
	if (format->precision == 64U)
		return (unsigned int)(bits.high >> 15) & 1U;
	if (format->precision == 113U)
		return (unsigned int)(bits.high >> 63);

	/* The small formats keep it in the low half. */
	return (unsigned int)(bits.low >> (format->precision - 1U + format->exponent_bits)) & 1U;
}

/*
 * Checks a text and the length reported for it.
 */
static void
check_text(
	const char *got,
	int length,
	const char *want,
	const char *what,
	const struct zfp_format *format,
	int mode,
	struct zfp_bits bits)
{
	size_t wanted;
	int differs;
	int same;

	/* The same text, and the length of it. */
	differs = strcmp(got, want);
	wanted = strlen(want);
	same = 0;
	if (differs == 0 && length == (int)wanted)
		same = 1;

	check(same, "%s %s %s of %016llx %016llx: got %d %.100s want %.100s", format_name(format), mode_name(mode), what,
	      (unsigned long long)bits.high, (unsigned long long)bits.low, length, got, want);
}

/*
 * Writes the text of a number with its sign turned over.
 */
static void
negate_text(
	char *output,
	size_t size,
	const char *text)
{
	/* A minus sign goes, or one comes. */
	if (*text == '-')
		(void)snprintf(output, size, "%s", text + 1);
	else
		(void)snprintf(output, size, "-%s", text);
}

/*
 * The value of <fenv.h> for a direction, or -1 when the library has none.
 */
static int
direction_of(
	int mode)
{
	/* To nearest is 0, which every target has. */
	if (mode == ZFP_ROUND_TOWARDZERO)
		return zed_fe_towardzero;
	if (mode == ZFP_ROUND_DOWNWARD)
		return zed_fe_downward;
	if (mode == ZFP_ROUND_UPWARD)
		return zed_fe_upward;

	/* The usual direction. */
	return 0;
}

/*
 * MPFR's name of a direction.
 */
static mpfr_rnd_t
rounding_of(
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
