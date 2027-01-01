/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs towupper, towlower, iswupper and iswlower of src/libc/wide.c on the
 * host, for every code point, in a locale of single bytes and in a UTF-8 one.
 *
 * It also checks which characters are letters and which are punctuation.
 *
 * The expected mappings are a list written down by hand and, for every code
 * point, the table of the browser that src/libc/letters.h is made from.
 *
 * It is built by tests/libc-wide-case-host-test.sh, which gives the names the
 * library defines a zed_ prefix.
 */

#include "base/unicode.h"

#include <stdio.h>

/* The functions under test. */
unsigned zed_towupper(unsigned);
unsigned zed_towlower(unsigned);
int zed_iswupper(unsigned);
int zed_iswlower(unsigned);
int zed_iswalpha(unsigned);
int zed_iswpunct(unsigned);

/* What the library asks of the rest of the C library. */
int __libc_mb_cur_max(void);

/* No locale has tables, so that the fixed rules answer. */
unsigned zed_locale_ctype_tables;

/* A character and its partners of the two cases. */
struct sample {
	unsigned character;
	unsigned upper;
	unsigned lower;
};

/* The mappings written down by hand. */
static const struct sample samples[] = {
	{ 'a', 'A', 'a' },
	{ 'Z', 'Z', 'z' },
	{ '1', '1', '1' },
	/* The micro sign, the sharp s, the multiplication sign and the y with two dots. */
	{ 0xb5, 0x39c, 0xb5 },
	{ 0xdf, 0xdf, 0xdf },
	{ 0xd7, 0xd7, 0xd7 },
	{ 0xff, 0x178, 0xff },
	/* Latin with a macron, and the I with a dot and the one without. */
	{ 0x100, 0x100, 0x101 },
	{ 0x101, 0x100, 0x101 },
	{ 0x130, 0x130, 0x69 },
	{ 0x131, 0x49, 0x131 },
	/* A title case letter has both partners. */
	{ 0x1c5, 0x1c4, 0x1c6 },
	/* Greek, with the final sigma, and Cyrillic. */
	{ 0x3a3, 0x3a3, 0x3c3 },
	{ 0x3c2, 0x3a3, 0x3c2 },
	{ 0x3c3, 0x3a3, 0x3c3 },
	{ 0x42f, 0x42f, 0x44f },
	{ 0x44f, 0x42f, 0x44f },
	/* The capital sharp s, and a kana and a kanji, which have no case. */
	{ 0x1e9e, 0x1e9e, 0xdf },
	{ 0x3042, 0x3042, 0x3042 },
	{ 0x6f22, 0x6f22, 0x6f22 },
	/* The full width letters, and Deseret, outside the first plane. */
	{ 0xff21, 0xff21, 0xff41 },
	{ 0xff41, 0xff21, 0xff41 },
	{ 0x10400, 0x10400, 0x10428 },
	{ 0x10428, 0x10400, 0x10428 }
};

/* Letters that have no case: an ordinal, Arabic, Thai, kana, a prolonged sound mark, a kanji, Hangul, a half width kana and a kanji outside the first plane. */
static const unsigned letters[] = {
	0xaa, 0xba, 0x627, 0xe01, 0x3005, 0x3042, 0x30a2, 0x30fc, 0x4e00,
	0x6f22, 0xac00, 0xff71, 0x20000
};

/* Punctuation, symbols and numbers that are no letters. */
static const unsigned marks[] = {
	0xa1, 0xa9, 0xab, 0xb2, 0xbc, 0xd7, 0xf7, 0x2014, 0x2018, 0x201c,
	0x2026, 0x20ac, 0x2192, 0x2460, 0x3001, 0x3002, 0x300c, 0x300d,
	0x30fb, 0xff01, 0xff08, 0xffe5, 0x1f600
};

/* The bytes of the longest character of the locale the library is asked about. */
static int longest_character;

static unsigned table_partner(const struct wb_case_simple *table, size_t count, unsigned character);
static unsigned check_samples(void);
static unsigned check_every(void);
static unsigned check_classes(void);
static unsigned check_single_bytes(void);

/*
 * Checks both locales and reports the summary.
 */
int
main(
	void)
{
	unsigned failures;

	/* The locale of UTF-8, then the one of single bytes. */
	longest_character = 4;
	failures = check_samples();
	failures += check_every();
	failures += check_classes();
	longest_character = 1;
	failures += check_single_bytes();

	/* Reports any code point with the wrong case. */
	if (failures != 0U) {
		printf("libc-wide-case-host-test: FAIL (%u)\n", failures);
		return 1;
	}

	/* Succeeded: every code point has the case it should have. */
	printf("libc-wide-case-host-test: PASS\n");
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

/* Returns what a table of the browser maps a character to. */
static unsigned
table_partner(
	const struct wb_case_simple *table,
	size_t count,
	unsigned character)
{
	size_t index;

	/* Compares each entry up to the character. */
	for (index = 0; index < count && table[index].code_point <= character; index++) {
		if (table[index].code_point == character)
			return table[index].mapping;
	}

	/* The table does not have it. */
	return character;
}

/* Checks the list written down by hand.  Returns how many are wrong. */
static unsigned
check_samples(
	void)
{
	unsigned failures;
	unsigned upper;
	unsigned lower;
	size_t index;

	/* Each sample in turn. */
	failures = 0;
	for (index = 0; index < sizeof(samples) / sizeof(samples[0]); index++) {
		upper = zed_towupper(samples[index].character);
		lower = zed_towlower(samples[index].character);
		if (upper != samples[index].upper || lower != samples[index].lower) {
			printf("DIFF U+%04X: want %04X %04X got %04X %04X\n",
			       samples[index].character,
			       samples[index].upper,
			       samples[index].lower,
			       upper,
			       lower);
			failures++;
		}
	}

	/* How many were wrong. */
	return failures;
}

/* Checks every code point against the browser's table.  Returns how many are wrong. */
static unsigned
check_every(
	void)
{
	unsigned failures;
	unsigned value;
	unsigned upper;
	unsigned lower;
	int is_upper;
	int is_lower;
	int is_alpha;

	/* Each code point in turn. */
	failures = 0;
	for (value = 0; value <= 0x10ffffU; value++) {
		upper = table_partner(wb_case_upper, wb_case_upper_count, value);
		lower = table_partner(wb_case_lower, wb_case_lower_count, value);
		if (zed_towupper(value) != upper || zed_towlower(value) != lower)
			failures++;

		/* A letter is of the case whose other case it has; the sharp s is lower case. */
		is_upper = zed_iswupper(value) != 0;
		is_lower = zed_iswlower(value) != 0;
		is_alpha = zed_iswalpha(value) != 0;
		if (is_upper != (lower != value))
			failures++;
		if (is_lower != (upper != value || value == 0xdfU))
			failures++;
		if ((is_upper || is_lower) && !is_alpha)
			failures++;
	}

	/* How many were wrong. */
	return failures;
}

/* Checks the letters and the punctuation.  Returns how many are wrong. */
static unsigned
check_classes(
	void)
{
	unsigned failures;
	size_t index;

	/* Each letter. */
	failures = 0;
	for (index = 0; index < sizeof(letters) / sizeof(letters[0]); index++) {
		if (!zed_iswalpha(letters[index]) || zed_iswpunct(letters[index])) {
			printf("DIFF U+%04X: want a letter\n", letters[index]);
			failures++;
		}
	}

	/* Each character that is none. */
	for (index = 0; index < sizeof(marks) / sizeof(marks[0]); index++) {
		if (zed_iswalpha(marks[index]) || !zed_iswpunct(marks[index])) {
			printf("DIFF U+%04X: want punctuation\n", marks[index]);
			failures++;
		}
	}

	/* How many were wrong. */
	return failures;
}

/* Checks that only ASCII has a case in a locale of single bytes.  Returns how many are wrong. */
static unsigned
check_single_bytes(
	void)
{
	unsigned failures;
	unsigned value;

	/* Each value above ASCII. */
	failures = 0;
	for (value = 0x80U; value <= 0x10ffffU; value++) {
		if (zed_towupper(value) != value || zed_towlower(value) != value)
			failures++;
		if (zed_iswupper(value) || zed_iswlower(value))
			failures++;
	}

	/* ASCII keeps its case. */
	if (zed_towupper('q') != 'Q' || zed_towlower('Q') != 'q')
		failures++;

	/* How many were wrong. */
	return failures;
}
