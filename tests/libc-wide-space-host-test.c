/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the white space classes of src/libc/wide.c on the host, for every code
 * point, in a locale of single bytes and in a UTF-8 one.
 *
 * The expected values are written down from Unicode's White_Space property
 * (PropList.txt), less the characters whose line breaking class is GL
 * (LineBreak.txt), which are the no-break spaces.
 *
 * It is built by tests/libc-wide-space-host-test.sh, which gives the names the
 * library defines a zed_ prefix.
 */

#include <stdio.h>

/* The classes of the library under test. */
int zed_iswspace(unsigned);
int zed_iswblank(unsigned);
int zed_iswalpha(unsigned);
int zed_iswgraph(unsigned);
int zed_iswprint(unsigned);

/* What the library asks of the rest of the C library. */
int __libc_mb_cur_max(void);

/* No locale has tables, so that the fixed rules answer. */
unsigned zed_locale_ctype_tables;

/* The white space that ends a line, and the white space within one. */
static const unsigned line_ends[] = {0x0a, 0x0b, 0x0c, 0x0d, 0x85, 0x2028, 0x2029};
static const unsigned blanks[] = {
	0x09, 0x20, 0x1680, 0x2000, 0x2001, 0x2002, 0x2003, 0x2004, 0x2005,
	0x2006, 0x2008, 0x2009, 0x200a, 0x205f, 0x3000
};

/* The no-break spaces. */
static const unsigned no_breaks[] = {0xa0, 0x2007, 0x202f};

/* The bytes of the longest character of the locale the library is asked about. */
static int longest_character;

static int in_list(const unsigned *list, size_t count, unsigned value);
static unsigned check_locale(void);

/*
 * Checks both locales and reports the summary.
 */
int
main(
	void)
{
	unsigned failures;

	/* The locale of single bytes, then the one of UTF-8. */
	longest_character = 1;
	failures = check_locale();
	longest_character = 4;
	failures += check_locale();

	/* Reports any code point in the wrong class. */
	if (failures != 0U) {
		printf("libc-wide-space-host-test: FAIL (%u)\n", failures);
		return 1;
	}

	/* Succeeded: every code point is in the classes it should be. */
	printf("libc-wide-space-host-test: PASS\n");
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

/* Tells whether a list holds a value. */
static int
in_list(
	const unsigned *list,
	size_t count,
	unsigned value)
{
	size_t index;

	/* Compares each entry. */
	for (index = 0; index < count; index++) {
		if (list[index] == value)
			return 1;
	}

	/* Not in the list. */
	return 0;
}

/* Checks every code point in one locale.  Returns how many are wrong. */
static unsigned
check_locale(
	void)
{
	unsigned value;
	unsigned failures;
	int blank;
	int line_end;
	int no_break;
	int is_space;
	int is_blank;
	int is_alpha;
	int is_graph;
	int is_print;

	/* Asks about each code point. */
	failures = 0;
	for (value = 0; value <= 0x10ffffU; value++) {
		blank = in_list(blanks, sizeof(blanks) / sizeof(blanks[0]), value);
		line_end = in_list(line_ends, sizeof(line_ends) / sizeof(line_ends[0]), value);
		no_break = in_list(no_breaks, sizeof(no_breaks) / sizeof(no_breaks[0]), value);

		/* Only ASCII has classes in the locale of single bytes. */
		if (longest_character == 1 && value > 0x7fU) {
			blank = 0;
			line_end = 0;
			no_break = 0;
		}

		/* White space is one of the two lists, a blank the second alone. */
		is_space = zed_iswspace(value) != 0;
		is_blank = zed_iswblank(value) != 0;
		is_alpha = zed_iswalpha(value) != 0;
		is_graph = zed_iswgraph(value) != 0;
		is_print = zed_iswprint(value) != 0;
		if (is_space != (blank || line_end) || is_blank != blank) {
			printf("U+%04X: space %d blank %d (longest character %d)\n", value, is_space, is_blank, longest_character);
			failures++;
		}

		/* What prints and is not white space is graphic. */
		if (is_graph != (is_print && !is_space)) {
			printf("U+%04X: graph %d print %d space %d\n", value, is_graph, is_print, is_space);
			failures++;
		}

		/* Neither white space nor a no-break space is a letter. */
		if (is_alpha && (is_space || no_break)) {
			printf("U+%04X: alpha\n", value);
			failures++;
		}
	}

	/* How many were wrong. */
	return failures;
}
