/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A value written by printf with enough digits and read back by the
 * conversion of float-parse.c gives the same bits.
 *
 * The digits are those of FLT_DECIMAL_DIG and its relatives (C17 5.2.4.2.2):
 * 9 significant digits for binary32, 17 for binary64, 21 for the x87 format
 * and 36 for binary128, and %a, which is exact.  The expected value is the
 * value that was written, so no other oracle is needed.  Writing and reading
 * are to nearest.
 *
 * With one digit less the test must see values that do not come back.  Just
 * above 1000 (10^3 against 2^9, a ratio of nearly 2) the step between two such
 * decimals is larger than the step between two values in every format, so
 * among NEIGHBOURS consecutive values some have the same decimal.
 */

#include <string.h>

#include "tests/libc-longdouble/testlib.h"
#include "tests/libc-longdouble/print-hook.h"
#include "src/libc/float-parse.h"

/* How many random values each format is given. */
#define RANDOM_VALUES 20000

/* How many consecutive values from 1000 are written with one digit less. */
#define NEIGHBOURS 200U

/* The longest text of one value: %.35e of binary128 and %a are shorter. */
#define TEXT_SIZE 128U

/* One format and the directives that write it. */
struct form {
	const struct zfp_format *format;
	const char *enough;
	const char *short_of;
};

/* The workspaces of the conversion, too large for the stack. */
static uint32_t workspace_long[2U * FLOAT_PARSE_LIMBS_LONG_DOUBLE];
static uint32_t workspace_double[2U * FLOAT_PARSE_LIMBS_DOUBLE];

static void check_format(const struct form *form);
static void check_value(const struct form *form, struct zfp_bits bits);
static void check_one_digit_less(const struct form *form);
static struct zfp_bits read_back(const struct zfp_format *format, const char *text, char **end);
static int write_value(char *text, const struct zfp_format *format, struct zfp_bits bits, const char *directive);

int
main(void)
{
	static struct form forms[4];
	size_t index;

	test_start("roundtrip");

	/* The two narrow formats, and the two of a long double. */
	forms[0].format = &zfp_binary32;
	forms[0].enough = "%.8e";
	forms[0].short_of = "%.7e";
	forms[1].format = &zfp_binary64;
	forms[1].enough = "%.16e";
	forms[1].short_of = "%.15e";
	forms[2].format = &zfp_x87_extended;
	forms[2].enough = "%.20e";
	forms[2].short_of = "%.19e";
	forms[3].format = &zfp_binary128;
	forms[3].enough = "%.35e";
	forms[3].short_of = "%.34e";

	for (index = 0; index < sizeof(forms) / sizeof(forms[0]); index++) {
		check_format(&forms[index]);
		check_one_digit_less(&forms[index]);
	}

	return test_finish();
}

/* Gives one format its ends and its random values, of both signs. */
static void
check_format(
	const struct form *form)
{
	const struct zfp_format *format;
	struct zfp_bits bits;
	uint64_t high;
	uint64_t low;
	unsigned int sign;
	unsigned int precision;
	int count;

	/* The significand of the largest subnormal value: P - 1 ones. */
	format = form->format;
	precision = format->precision;
	if (precision > 65U) {
		high = (UINT64_C(1) << (precision - 65U)) - 1U;
		low = ~UINT64_C(0);
	} else {
		high = 0U;
		low = (UINT64_C(1) << (precision - 1U)) - 1U;
	}

	/* The ends of the format. */
	for (sign = 0U; sign <= 1U; sign++) {
		bits = make_zero(format, sign);
		check_value(form, bits);
		bits = make_infinity(format, sign);
		check_value(form, bits);
		bits = make_maximum(format, sign);
		check_value(form, bits);
		bits = make_smallest_normal(format, sign);
		check_value(form, bits);
		bits = make_smallest(format, sign);
		check_value(form, bits);
		bits = make_value(format, sign, format->min_exponent, high, low);
		check_value(form, bits);
		bits = make_integer(format, sign == 0U ? 1 : -1);
		check_value(form, bits);
	}

	/* Random values from anywhere in the format. */
	for (count = 0; count < RANDOM_VALUES; count++) {
		bits = random_any(format);
		check_value(form, bits);
	}
}

/* Checks that a value comes back from its %a text and from its text with enough digits. */
static void
check_value(
	const struct form *form,
	struct zfp_bits bits)
{
	const char *directives[2];
	struct zfp_bits got;
	char text[TEXT_SIZE];
	char *end;
	size_t length;
	size_t index;
	int written;

	/* Enough digits, and hexadecimal. */
	directives[0] = form->enough;
	directives[1] = "%a";
	for (index = 0; index < sizeof(directives) / sizeof(directives[0]); index++) {
		written = write_value(text, form->format, bits, directives[index]);
		if (!written)
			continue;
		length = strlen(text);
		got = read_back(form->format, text, &end);
		check_bits(got, bits, "%s %s: \"%s\"", format_name(form->format), directives[index], text);
		check(end == text + length, "%s %s: \"%s\" is not read to its end", format_name(form->format), directives[index], text);
	}
}

/* Checks that one digit less loses some of the values just above 1000. */
static void
check_one_digit_less(
	const struct form *form)
{
	struct zfp_bits bits;
	struct zfp_bits got;
	char text[TEXT_SIZE];
	char *end;
	unsigned int step;
	unsigned int lost;
	int written;

	/* 1000 is below 2^10, so the added steps stay in the low half. */
	lost = 0U;
	for (step = 0U; step < NEIGHBOURS; step++) {
		bits = make_integer(form->format, 1000);
		bits.low += step;
		written = write_value(text, form->format, bits, form->short_of);
		if (!written)
			continue;
		got = read_back(form->format, text, &end);
		if (got.high != bits.high || got.low != bits.low)
			lost++;
	}
	check(lost > 0U, "%s: every value comes back from %s", format_name(form->format), form->short_of);
}

/* Writes a value to nearest, and checks that the text fits. */
static int
write_value(
	char *text,
	const struct zfp_format *format,
	struct zfp_bits bits,
	const char *directive)
{
	int length;
	int fits;

	length = zed_print_encoding(text, TEXT_SIZE, format, ZFP_ROUND_NEAREST, bits, directive);
	fits = length >= 0 && (size_t)length < TEXT_SIZE;
	check(fits, "%s %s: the text has length %d", format_name(format), directive, length);

	return fits;
}

/* Reads a text to nearest with the workspace of the format. */
static struct zfp_bits
read_back(
	const struct zfp_format *format,
	const char *text,
	char **end)
{
	struct zfp_bits bits;

	/* The two sizes of workspace go with the two sizes of precision. */
	zed_reset();
	if (format->precision > 53U) {
		bits = float_parse_text(format, ZFP_ROUND_NEAREST, text, end, workspace_long, FLOAT_PARSE_LIMBS_LONG_DOUBLE);
	} else {
		bits = float_parse_text(format, ZFP_ROUND_NEAREST, text, end, workspace_double, FLOAT_PARSE_LIMBS_DOUBLE);
	}

	return bits;
}
