/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The floating conversions of the wide-character functions and of scanf, on
 * the text-to-number conversion of float-parse.c: wcstof, wcstod, wcstold,
 * and sscanf's %f, %lf and %Lf.
 *
 * The expected values come from MPFR (oracle_text) or are written here by hand.
 * The locale is "C", and the direction of the environment is to nearest.
 */

#include <string.h>
#include <wchar.h>

#include "tests/libc-longdouble/testlib.h"

/* The library's functions that a program calls, under the names of the test. */
float zed_wcstof(const wchar_t *string, wchar_t **end);
double zed_wcstod(const wchar_t *string, wchar_t **end);
long double zed_wcstold(const wchar_t *string, wchar_t **end);
int zed_sscanf(const char *string, const char *format, ...);

/*
 * The binary32 encoding of 1 + 2^-23, which a text a little above 1 + 2^-24
 * gives when it is rounded once; a rounding to binary64 first gives the
 * midpoint 1 + 2^-24 and then 1.
 */
#define ONCE_ROUNDED 0x3f800001U

/* What an int and a floating object hold before a call, so that a store shows. */
#define MARK_INT (-5)
#define MARK_VALUE 9.5

/* One wide string: how many of its characters are taken, and the number they write. */
struct wide_row {
	const wchar_t *text;
	size_t end;
	const char *same;
};

static const struct wide_row wide_rows[] = {
	{ L"0.1", 3, "0.1" },
	{ L"1e400", 5, "1e400" },
	{ L"  -2.5e3xyz", 8, "-2.5e3" },
	{ L"abc", 0, "0" },
	{ L"1.00000005960464477540", 22, "1.00000005960464477540" }
};

static void check_wide(const struct wide_row *row);
static void check_wide_once(void);
static void check_scan_values(void);
static void check_scan_range(void);
static void check_scan_matching(void);
static struct zfp_bits bits_of_float(float value);
static struct zfp_bits bits_of_double(double value);
static struct zfp_bits bits_of_long_double(long double value);
static void check_stored(const struct zfp_format *format, struct zfp_bits got, const char *same, const char *label);

int
main(void)
{
	size_t index;

	test_start("scan");

	/* Every wide row through the three conversions. */
	for (index = 0; index < sizeof(wide_rows) / sizeof(wide_rows[0]); index++)
		check_wide(&wide_rows[index]);

	/* A wide string is rounded once, and the end pointer may be NULL. */
	check_wide_once();

	/* The floating conversions of sscanf. */
	check_scan_values();
	check_scan_range();
	check_scan_matching();

	return test_finish();
}

/* Checks the value, the end and the report of one wide row in the three types. */
static void
check_wide(
	const struct wide_row *row)
{
	struct oracle_value want;
	wchar_t *end;
	long double extended;
	double twice;
	float single;

	/* The long double. */
	want = oracle_text(ZFP_LONG_DOUBLE, ZFP_ROUND_NEAREST, row->same);
	zed_reset();
	extended = zed_wcstold(row->text, &end);
	check_bits(bits_of_long_double(extended), want.bits, "wcstold \"%ls\"", row->text);
	check(end == row->text + row->end, "wcstold \"%ls\": end %d want %zu", row->text, (int)(end - row->text), row->end);
	check_report(exceptions_of(want.status), errno_of(want.status), "wcstold \"%ls\"", row->text);

	/* The double. */
	want = oracle_text(&zfp_binary64, ZFP_ROUND_NEAREST, row->same);
	zed_reset();
	twice = zed_wcstod(row->text, &end);
	check_bits(bits_of_double(twice), want.bits, "wcstod \"%ls\"", row->text);
	check(end == row->text + row->end, "wcstod \"%ls\": end %d want %zu", row->text, (int)(end - row->text), row->end);
	check_report(exceptions_of(want.status), errno_of(want.status), "wcstod \"%ls\"", row->text);

	/* The float. */
	want = oracle_text(&zfp_binary32, ZFP_ROUND_NEAREST, row->same);
	zed_reset();
	single = zed_wcstof(row->text, &end);
	check_bits(bits_of_float(single), want.bits, "wcstof \"%ls\"", row->text);
	check(end == row->text + row->end, "wcstof \"%ls\": end %d want %zu", row->text, (int)(end - row->text), row->end);
	check_report(exceptions_of(want.status), errno_of(want.status), "wcstof \"%ls\"", row->text);
}

/* The rounding of one float by hand, and calls without an end pointer. */
static void
check_wide_once(
	void)
{
	struct oracle_value want;
	long double extended;
	struct zfp_bits bits;
	float single;

	single = zed_wcstof(L"1.00000005960464477540", NULL);
	bits = bits_of_float(single);
	check(bits.low == ONCE_ROUNDED, "wcstof is rounded once: got %llx", (unsigned long long)bits.low);

	want = oracle_text(ZFP_LONG_DOUBLE, ZFP_ROUND_NEAREST, "0.1");
	extended = zed_wcstold(L"0.1", NULL);
	check_bits(bits_of_long_double(extended), want.bits, "wcstold without an end pointer");
}

/* The values sscanf stores, the items it counts and the text it takes. */
static void
check_scan_values(
	void)
{
	struct oracle_value want;
	struct zfp_bits bits;
	long double extended;
	double twice;
	float single;
	int count;
	int number;
	int taken;

	/* %Lf, %Le and %La store a long double. */
	zed_reset();
	extended = MARK_VALUE;
	count = zed_sscanf("0.1", "%Lf", &extended);
	check(count == 1, "%%Lf of 0.1 returns %d", count);
	check_stored(ZFP_LONG_DOUBLE, bits_of_long_double(extended), "0.1", "%Lf of 0.1");
	want = oracle_text(ZFP_LONG_DOUBLE, ZFP_ROUND_NEAREST, "0.1");
	check_report(exceptions_of(want.status), errno_of(want.status), "%%Lf of 0.1");

	extended = MARK_VALUE;
	count = zed_sscanf("0.1", "%Le", &extended);
	check(count == 1, "%%Le of 0.1 returns %d", count);
	check_stored(ZFP_LONG_DOUBLE, bits_of_long_double(extended), "0.1", "%Le of 0.1");

	extended = MARK_VALUE;
	count = zed_sscanf("0.1", "%La", &extended);
	check(count == 1, "%%La of 0.1 returns %d", count);
	check_stored(ZFP_LONG_DOUBLE, bits_of_long_double(extended), "0.1", "%La of 0.1");

	/* %lf stores a double, and %f a float rounded once. */
	zed_reset();
	twice = MARK_VALUE;
	count = zed_sscanf("0.1", "%lf", &twice);
	check(count == 1, "%%lf of 0.1 returns %d", count);
	check_stored(&zfp_binary64, bits_of_double(twice), "0.1", "%lf of 0.1");
	want = oracle_text(&zfp_binary64, ZFP_ROUND_NEAREST, "0.1");
	check_report(exceptions_of(want.status), errno_of(want.status), "%%lf of 0.1");

	zed_reset();
	single = (float)MARK_VALUE;
	count = zed_sscanf("1.00000005960464477540", "%f", &single);
	check(count == 1, "%%f returns %d", count);
	bits = bits_of_float(single);
	check(bits.low == ONCE_ROUNDED, "%%f is rounded once: got %llx", (unsigned long long)bits.low);

	/* A suppressed item is read but neither stored nor counted. */
	number = MARK_INT;
	count = zed_sscanf("0.1 7", "%*Lf %d", &number);
	check(count == 1, "%%*Lf %%d returns %d", count);
	check(number == 7, "%%*Lf %%d reads %d", number);

	count = zed_sscanf("0.1", "%*Lf");
	check(count == 0, "%%*Lf returns %d", count);

	/* A width of 5 takes "1.234". */
	extended = MARK_VALUE;
	taken = MARK_INT;
	count = zed_sscanf("1.2345678", "%5Lf%n", &extended, &taken);
	check(count == 1, "%%5Lf returns %d", count);
	check(taken == 5, "%%5Lf takes %d", taken);
	check_stored(ZFP_LONG_DOUBLE, bits_of_long_double(extended), "1.234", "%5Lf");
}

/* Numbers outside the range of double and float, and one outside neither of long double. */
static void
check_scan_range(
	void)
{
	struct oracle_value want;
	long double extended;
	double twice;
	float single;
	int count;

	/* In range of long double: errno is not touched by a conversion to double on the way. */
	zed_reset();
	extended = MARK_VALUE;
	count = zed_sscanf("1e4000", "%Lf", &extended);
	want = oracle_text(ZFP_LONG_DOUBLE, ZFP_ROUND_NEAREST, "1e4000");
	check(count == 1, "%%Lf of 1e4000 returns %d", count);
	check_bits(bits_of_long_double(extended), want.bits, "%%Lf of 1e4000");
	check_report(exceptions_of(want.status), errno_of(want.status), "%%Lf of 1e4000");

	/* Above double: infinity and ERANGE. */
	zed_reset();
	twice = MARK_VALUE;
	count = zed_sscanf("1e4000", "%lf", &twice);
	want = oracle_text(&zfp_binary64, ZFP_ROUND_NEAREST, "1e4000");
	check(count == 1, "%%lf of 1e4000 returns %d", count);
	check_bits(bits_of_double(twice), want.bits, "%%lf of 1e4000");
	check_report(exceptions_of(want.status), errno_of(want.status), "%%lf of 1e4000");

	/* Above float: infinity and ERANGE. */
	zed_reset();
	single = (float)MARK_VALUE;
	count = zed_sscanf("1e39", "%f", &single);
	want = oracle_text(&zfp_binary32, ZFP_ROUND_NEAREST, "1e39");
	check(count == 1, "%%f of 1e39 returns %d", count);
	check_bits(bits_of_float(single), want.bits, "%%f of 1e39");
	check_report(exceptions_of(want.status), errno_of(want.status), "%%f of 1e39");
}

/* An exponent without a digit does not match, and nothing is stored. */
static void
check_scan_matching(
	void)
{
	long double extended;
	double twice;
	float single;
	int count;

	extended = MARK_VALUE;
	count = zed_sscanf("1e", "%Lf", &extended);
	check(count == 0, "%%Lf of 1e returns %d", count);
	check(extended == MARK_VALUE, "%%Lf of 1e stores nothing");

	twice = MARK_VALUE;
	count = zed_sscanf("1e", "%lf", &twice);
	check(count == 0, "%%lf of 1e returns %d", count);
	check(twice == MARK_VALUE, "%%lf of 1e stores nothing");

	single = (float)MARK_VALUE;
	count = zed_sscanf("1e", "%f", &single);
	check(count == 0, "%%f of 1e returns %d", count);
	check(single == (float)MARK_VALUE, "%%f of 1e stores nothing");
}

/* The encoding of a float. */
static struct zfp_bits
bits_of_float(
	float value)
{
	uint32_t word;

	memcpy(&word, &value, sizeof(word));
	return make_bits(0, word);
}

/* The encoding of a double. */
static struct zfp_bits
bits_of_double(
	double value)
{
	uint64_t word;

	memcpy(&word, &value, sizeof(word));
	return make_bits(0, word);
}

/* The encoding of the x87 long double of x86_64: the significand and the sign and exponent. */
static struct zfp_bits
bits_of_long_double(
	long double value)
{
	uint64_t word;
	uint16_t top;

	memcpy(&word, &value, sizeof(word));
	memcpy(&top, (const unsigned char *)&value + sizeof(word), sizeof(top));
	return make_bits(top, word);
}

/* Checks a stored value against the oracle's reading of the same number. */
static void
check_stored(
	const struct zfp_format *format,
	struct zfp_bits got,
	const char *same,
	const char *label)
{
	struct oracle_value want;

	want = oracle_text(format, ZFP_ROUND_NEAREST, same);
	check_bits(got, want.bits, "%s", label);
}
