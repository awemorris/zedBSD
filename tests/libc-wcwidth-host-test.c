/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the widths of characters on the host, for every code point: wcwidth of
 * src/libc/wide.c, the classes that must agree with it, terminal's width.c,
 * the line editor's char_width and the pager's measure; and runs the changes
 * to lines with combining marks in the line editor and in more, and a row of
 * the pager.
 *
 * The expected widths are written down from the Unicode Character Database
 * 17.0.0: no column for Mn, Me, Default_Ignorable_Code_Point (but not U+00AD
 * or U+115F) and the Hangul vowels and trailing consonants; two columns for
 * East Asian Width W and F (the unassigned code points of the CJK blocks and
 * of planes 2 and 3 among them); -1 for controls, surrogates, U+2028 and
 * U+2029; one column for everything else, and two for the Ambiguous ones when
 * ZEDBSD_AMBIGUOUS_WIDE is 1.
 *
 * It is built by tests/libc-wcwidth-host-test.sh, which gives the names of
 * wide.c a zed_ prefix.
 */

#include <locale.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

/* The library under test. */
int zed_wcwidth(uint32_t);
int zed_iswprint(unsigned);
int zed_iswcntrl(unsigned);
int zed_iswalpha(unsigned);

/* The terminal's widths. */
int terminal_width_wide(uint32_t codepoint, int ambiguous_wide);
int terminal_width_combining(uint32_t codepoint);

/* The line editor's and the pager's. */
size_t test_readline_width(const unsigned char *bytes, size_t size, size_t *used);
void pager_measure_character(const unsigned char *bytes, size_t length, size_t at, size_t *used, unsigned *width);
unsigned test_more_erase(void);
unsigned test_readline_redraw(void);
unsigned test_pager_rows(void);

/* What the library asks of the rest of the C library. */
int __libc_mb_cur_max(void);

/* No locale has tables, so that the fixed rules answer. */
unsigned zed_locale_ctype_tables;

/* One code point and the columns it takes, narrow and with Ambiguous characters wide. */
struct expected_width {
	uint32_t codepoint;
	int narrow;
	int wide;
};

/* The values written down from the rules and the data. */
static const struct expected_width expected[] = {
	{ 0x0061, 1, 1 }, { 0x0301, 0, 0 }, { 0x0300, 0, 0 }, { 0x3099, 0, 0 }, { 0x200b, 0, 0 },
	{ 0x1160, 0, 0 }, { 0x11ff, 0, 0 }, { 0xd7b0, 0, 0 }, { 0xd7fb, 0, 0 }, { 0x0e31, 0, 0 },
	{ 0x3164, 0, 0 }, { 0x20dd, 0, 0 }, { 0xfe0f, 0, 0 }, { 0xfff0, 0, 0 }, { 0xe0000, 0, 0 },
	{ 0xe0fff, 0, 0 }, { 0x2028, -1, -1 }, { 0x2029, -1, -1 }, { 0x00ad, 1, 1 }, { 0x0600, 1, 1 },
	{ 0x1f321, 1, 1 }, { 0x303f, 1, 1 }, { 0x2fffe, 1, 1 }, { 0x115f, 2, 2 }, { 0x1100, 2, 2 },
	{ 0x231a, 2, 2 }, { 0x2329, 2, 2 }, { 0x1f300, 2, 2 }, { 0x1f600, 2, 2 }, { 0x3000, 2, 2 },
	{ 0x3042, 2, 2 }, { 0xac00, 2, 2 }, { 0xff21, 2, 2 }, { 0x9fff, 2, 2 }, { 0xfa6e, 2, 2 },
	{ 0x2a6e0, 2, 2 }, { 0x2fffd, 2, 2 }, { 0x3134b, 2, 2 }, { 0x3248, 1, 2 }, { 0x25cb, 1, 2 },
	{ 0x00e9, 1, 2 }, { 0x0085, -1, -1 }, { 0x001f, -1, -1 }, { 0xd800, -1, -1 }, { 0x110000, -1, -1 }
};

/*
 * How many code points from U+0001 take no column and two, with Ambiguous
 * characters narrow: counted from the three UCD files by the rules above.
 */
#define EXPECTED_ZERO_WIDTH 6212U
#define EXPECTED_TWO_WIDTH 182868U

/* The bytes of the longest character of the locale the library is asked about. */
static int longest_character;

static unsigned test_failures;

static void test_fail(const char *what, uint32_t codepoint, int got, int want);
static size_t test_encode(uint32_t codepoint, unsigned char *bytes);
static int test_terminal_width(uint32_t codepoint, int ambiguous_wide);
static void check_every_code_point(int ambiguous_wide);
static void check_single_byte_locale(void);
static void check_values(void);
static void check_pager(void);

/*
 * Runs every check and reports the summary.
 */
int
main(
	void)
{
	/* The pager decodes with the host's library. */
	if (setlocale(LC_CTYPE, "C.UTF-8") == NULL) {
		printf("libc-wcwidth-host-test: FAIL (no C.UTF-8 locale)\n");
		return 1;
	}

	/* The locale of single bytes, then UTF-8 with the Ambiguous setting off and on. */
	longest_character = 1;
	check_single_byte_locale();
	longest_character = 4;
	unsetenv("ZEDBSD_AMBIGUOUS_WIDE");
	check_values();
	check_every_code_point(0);
	check_pager();
	test_failures += test_more_erase();
	test_failures += test_readline_redraw();
	test_failures += test_pager_rows();
	setenv("ZEDBSD_AMBIGUOUS_WIDE", "1", 1);
	check_every_code_point(1);
	unsetenv("ZEDBSD_AMBIGUOUS_WIDE");

	/* Reports any wrong width or class. */
	if (test_failures != 0U) {
		printf("libc-wcwidth-host-test: FAIL (%u)\n", test_failures);
		return 1;
	}

	/* Succeeded: every width is the one it should be. */
	printf("libc-wcwidth-host-test: PASS\n");
	return 0;
}

/*
 * Tells the library how many bytes the longest character of the locale has.
 */
int
__libc_mb_cur_max(
	void)
{
	/* What the test is checking now. */
	return longest_character;
}

/* Counts a failure, printing the first few. */
static void
test_fail(
	const char *what,
	uint32_t codepoint,
	int got,
	int want)
{
	test_failures++;
	if (test_failures <= 40U)
		printf("FAIL: %s U+%04X: got %d, want %d\n", what, (unsigned)codepoint, got, want);
}

/* Writes a code point as UTF-8 and returns how many bytes there are. */
static size_t
test_encode(
	uint32_t codepoint,
	unsigned char *bytes)
{
	/* One byte for ASCII. */
	if (codepoint < 0x80U) {
		bytes[0] = (unsigned char)codepoint;
		return 1U;
	}

	/* Two, three or four bytes above it. */
	if (codepoint < 0x800U) {
		bytes[0] = (unsigned char)(0xc0U | (codepoint >> 6));
		bytes[1] = (unsigned char)(0x80U | (codepoint & 0x3fU));
		return 2U;
	}
	if (codepoint < 0x10000U) {
		bytes[0] = (unsigned char)(0xe0U | (codepoint >> 12));
		bytes[1] = (unsigned char)(0x80U | ((codepoint >> 6) & 0x3fU));
		bytes[2] = (unsigned char)(0x80U | (codepoint & 0x3fU));
		return 3U;
	}
	bytes[0] = (unsigned char)(0xf0U | (codepoint >> 18));
	bytes[1] = (unsigned char)(0x80U | ((codepoint >> 12) & 0x3fU));
	bytes[2] = (unsigned char)(0x80U | ((codepoint >> 6) & 0x3fU));
	bytes[3] = (unsigned char)(0x80U | (codepoint & 0x3fU));
	return 4U;
}

/* The cells the terminal's grid gives a printing character. */
static int
test_terminal_width(
	uint32_t codepoint,
	int ambiguous_wide)
{
	/* A character of no width takes no cell. */
	if (terminal_width_combining(codepoint))
		return 0;

	/* Else one or two. */
	if (terminal_width_wide(codepoint, ambiguous_wide))
		return 2;
	return 1;
}

/* Checks the classes against wcwidth, and the other counts of width against it. */
static void
check_every_code_point(
	int ambiguous_wide)
{
	unsigned char bytes[4];
	uint32_t value;
	size_t length;
	size_t used;
	size_t columns;
	int width;
	int print;
	int cells;
	unsigned zero;
	unsigned two;

	zero = 0;
	two = 0;
	for (value = 1U; value <= 0x110010U; value++) {
		width = zed_wcwidth(value);
		print = zed_iswprint(value) != 0;
		if ((width < 0) == print)
			test_fail("print and wcwidth disagree", value, print, width);

		/* A character that does not print has no other width to compare. */
		if (width < 0)
			continue;

		/* Counts the widths, to notice a table that lost or gained code points. */
		if (width == 0)
			zero++;
		if (width == 2)
			two++;

		cells = test_terminal_width(value, ambiguous_wide);
		if (cells != width)
			test_fail("terminal", value, cells, width);

		/* The editor has no Ambiguous setting, and measures the printing ASCII itself. */
		if (ambiguous_wide)
			continue;
		length = test_encode(value, bytes);
		columns = test_readline_width(bytes, length, &used);
		if ((int)columns != width || used != length)
			test_fail("readline", value, (int)columns, width);
	}

	/* The Ambiguous setting moves characters between one column and two. */
	if (ambiguous_wide)
		return;
	if (zero != EXPECTED_ZERO_WIDTH)
		test_fail("count of no column", 0U, (int)zero, (int)EXPECTED_ZERO_WIDTH);
	if (two != EXPECTED_TWO_WIDTH)
		test_fail("count of two columns", 0U, (int)two, (int)EXPECTED_TWO_WIDTH);
}

/* The locale of single bytes: only ASCII prints. */
static void
check_single_byte_locale(
	void)
{
	uint32_t value;
	int width;
	int print;

	for (value = 1U; value <= 0x3100U; value++) {
		width = zed_wcwidth(value);
		print = zed_iswprint(value) != 0;
		if ((width < 0) == print)
			test_fail("C locale: print and wcwidth disagree", value, print, width);
		if (value > 0x7fU && width != -1)
			test_fail("C locale: a high value", value, width, -1);
		if (value >= 0x20U && value < 0x7fU && width != 1)
			test_fail("C locale: ASCII", value, width, 1);
	}
	if (zed_wcwidth(0U) != 0)
		test_fail("C locale: null", 0U, zed_wcwidth(0U), 0);
}

/* The values written down, in a UTF-8 locale. */
static void
check_values(
	void)
{
	size_t index;
	uint32_t value;
	int width;

	if (zed_wcwidth(0U) != 0)
		test_fail("null", 0U, zed_wcwidth(0U), 0);
	for (index = 0; index < sizeof(expected) / sizeof(expected[0]); index++) {
		value = expected[index].codepoint;
		width = zed_wcwidth(value);
		if (width != expected[index].narrow)
			test_fail("narrow", value, width, expected[index].narrow);
		setenv("ZEDBSD_AMBIGUOUS_WIDE", "1", 1);
		width = zed_wcwidth(value);
		unsetenv("ZEDBSD_AMBIGUOUS_WIDE");
		if (width != expected[index].wide)
			test_fail("ambiguous wide", value, width, expected[index].wide);
	}

	/* The separators are controls, neither printable nor letters. */
	for (value = 0x2028U; value <= 0x2029U; value++) {
		if (!zed_iswcntrl(value) || zed_iswprint(value) || zed_iswalpha(value))
			test_fail("separator class", value, zed_iswcntrl(value), 1);
	}
}

/* The pager gives a combining mark no column, and keeps one column for what does not print. */
static void
check_pager(
	void)
{
	static const struct {
		const char *text;
		size_t bytes;
		unsigned columns;
	} cases[] = {
		{ "a", 1U, 1U },
		{ "\xe3\x82\x99", 3U, 0U },
		{ "\xe0\xb8\xb1", 3U, 0U },
		{ "\xe3\x81\x82", 3U, 2U },
		{ "\xe2\x80\xa8", 3U, 1U }
	};
	size_t index;
	size_t used;
	unsigned width;

	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		pager_measure_character((const unsigned char *)cases[index].text, cases[index].bytes, 0U, &used, &width);
		if (used != cases[index].bytes || width != cases[index].columns)
			test_fail("pager", (uint32_t)index, (int)width, (int)cases[index].columns);
	}
}
