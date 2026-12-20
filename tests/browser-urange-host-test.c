/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the unicode-range descriptor of @font-face (css/urange.c):
 * the <urange> forms that read, with the code points they cover, the forms
 * that do not, and how a list of ranges is sorted and joined.  The expected
 * values are worked out by hand from the CSS Fonts and CSS Syntax rules.
 *
 *   browser-urange-host-test
 *
 * Run from the repository's root by tests/browser-urange-host-test.sh.
 * Prints one line per mismatch and a summary; the last line is PASS or FAIL.
 */

#include "css/internal.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

struct good_case {
	const char *text;
	uint32_t first;
	uint32_t last;
};

static unsigned checks;
static unsigned failures;

static const struct good_case good_cases[] = {
	{ "U+0-7F", 0x0U, 0x7FU },
	{ "u+0025-00ff", 0x25U, 0xFFU },
	{ "U+4??", 0x400U, 0x4FFU },
	{ "U+A5", 0xA5U, 0xA5U },
	{ "U+1e3", 0x1E3U, 0x1E3U },
	{ "U+?", 0x0U, 0xFU },
	{ "U+00??", 0x0U, 0xFFU },
	{ "U+10FFFF", 0x10FFFFU, 0x10FFFFU },
	{ "U+0-10FFFF", 0x0U, 0x10FFFFU },
	{ NULL, 0, 0 }
};

static const char *const bad_cases[] = {
	"U+",
	"U+G",
	"U+110000",
	"U+0-110000",
	"U+7F-0",
	"U+11????",
	"U+??????",
	"U+1234567",
	"U+0-",
	"U+0-7F-",
	"U+4?-50",
	"V+0",
	"+0-7F",
	"U+0x",
	NULL
};

/* Widens an ASCII text into the 16-bit units the parser reads. */
static size_t
widen(const char *text, uint16_t *units)
{
	size_t index;

	for (index = 0; text[index] != '\0'; index++)
		units[index] = (uint16_t)(unsigned char)text[index];
	return index;
}

/* Reads one <urange> from an ASCII text. */
static int
parse_text(const char *text, uint32_t *first, uint32_t *last)
{
	uint16_t units[64];
	size_t length;

	length = widen(text, units);
	return css_urange_parse(units, length, first, last);
}

/* Records a mismatch. */
static void
check(int condition, const char *what, const char *text)
{
	checks++;
	if (!condition) {
		failures++;
		printf("mismatch: %s: %s\n", what, text);
	}
}

/* Reads every form that is valid and compares its ends. */
static void
check_good(void)
{
	const struct good_case *item;
	uint32_t first;
	uint32_t last;
	int error;

	for (item = good_cases; item->text != NULL; item++) {
		first = 0xFFFFFFFFU;
		last = 0xFFFFFFFFU;
		error = parse_text(item->text, &first, &last);
		check(error == 0, "reads", item->text);
		check(first == item->first, "first", item->text);
		check(last == item->last, "last", item->text);
	}
}

/* Reads every form that is invalid and expects EINVAL. */
static void
check_bad(void)
{
	const char *const *item;
	uint32_t first;
	uint32_t last;
	int error;

	for (item = bad_cases; *item != NULL; item++) {
		first = 0;
		last = 0;
		error = parse_text(*item, &first, &last);
		check(error == EINVAL, "is refused", *item);
	}
}

/* Sorts and joins a list that overlaps, touches and stands apart. */
static void
check_normalize(void)
{
	struct css_unicode_range ranges[5];
	size_t count;

	ranges[0].first = 0x100U;
	ranges[0].last = 0x17FU;
	ranges[1].first = 0x0U;
	ranges[1].last = 0x7FU;
	ranges[2].first = 0x80U;
	ranges[2].last = 0xFFU;
	ranges[3].first = 0x50U;
	ranges[3].last = 0x60U;
	ranges[4].first = 0x200U;
	ranges[4].last = 0x200U;
	count = css_urange_normalize(ranges, 5U);
	check(count == 2U, "normalized count", "list");
	check(ranges[0].first == 0x0U, "normalized first of 0", "list");
	check(ranges[0].last == 0x17FU, "normalized last of 0", "list");
	check(ranges[1].first == 0x200U, "normalized first of 1", "list");
	check(ranges[1].last == 0x200U, "normalized last of 1", "list");
}

int
main(void)
{
	check_good();
	check_bad();
	check_normalize();
	printf("%u checks, %u mismatches\n", checks, failures);
	if (failures != 0) {
		printf("browser-urange-host-test: FAIL\n");
		return 1;
	}
	printf("browser-urange-host-test: PASS\n");
	return 0;
}
