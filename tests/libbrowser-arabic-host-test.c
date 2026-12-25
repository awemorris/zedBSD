/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test: the forms libbrowser gives Arabic letters (text/arabic.c and its
 * table).  The expected forms are those of the Unicode charts.
 */

#include "text/text.h"

#include <stdio.h>

static int failures;

/* One letter of a text: where it stands, and the form and the units expected (form 0: none). */
struct expectation {
	const char *name;
	uint16_t text[24];
	size_t length;
	size_t offset;
	size_t end;
	int ligate;
	uint32_t form;
	size_t units;
};

/* Lam, then seventeen fathas, then beh: more marks than the joining passes over. */
#define FATHAS_17 0x064e, 0x064e, 0x064e, 0x064e, 0x064e, 0x064e, 0x064e, 0x064e, 0x064e, 0x064e, 0x064e, 0x064e, \
	0x064e, 0x064e, 0x064e, 0x064e, 0x064e

static const struct expectation expectations[] = {
	{ "a letter alone is isolated", { 0x0628 }, 1, 0, 1, 1, 0xfe8f, 1 },
	{ "a letter before one that joins is initial", { 0x0628, 0x064a }, 2, 0, 2, 1, 0xfe91, 1 },
	{ "a letter between two is medial", { 0x0628, 0x064a, 0x062a }, 3, 1, 3, 1, 0xfef4, 1 },
	{ "a letter after one that joins is final", { 0x064a, 0x062a }, 2, 1, 2, 1, 0xfe96, 1 },
	{ "alef joins nothing after it", { 0x0627, 0x0628 }, 2, 1, 2, 1, 0xfe8f, 1 },
	{ "a mark does not part two letters", { 0x0628, 0x064e, 0x064a }, 3, 2, 3, 1, 0xfef2, 1 },
	{ "too many marks part them", { 0x0644, FATHAS_17, 0x0628 }, 19, 18, 19, 1, 0xfe8f, 1 },
	{ "ZWNJ parts two letters", { 0x0628, 0x200c, 0x064a }, 3, 0, 3, 1, 0xfe8f, 1 },
	{ "ZWJ joins", { 0x0628, 0x200d }, 2, 0, 2, 1, 0xfe91, 1 },
	{ "the tatweel joins", { 0x0640, 0x0628 }, 2, 1, 2, 1, 0xfe90, 1 },
	{ "letters past the range join", { 0x0628, 0x064a }, 2, 0, 1, 1, 0xfe91, 1 },
	{ "lam and alef are one", { 0x0644, 0x0627 }, 2, 0, 2, 1, 0xfefb, 2 },
	{ "joined lam and alef hamza", { 0x0628, 0x0644, 0x0623 }, 3, 1, 3, 1, 0xfef8, 2 },
	{ "no ligature when not asked", { 0x0644, 0x0627 }, 2, 0, 2, 0, 0xfedf, 1 },
	{ "no ligature past the range", { 0x0644, 0x0627 }, 2, 0, 1, 1, 0xfedf, 1 },
	{ "no ligature over a mark", { 0x0644, 0x064e, 0x0627 }, 3, 0, 3, 1, 0xfedf, 1 },
	{ "hamza has one form", { 0x0628, 0x0621 }, 2, 1, 2, 1, 0xfe80, 1 },
	{ "a Latin letter has none", { 0x0061 }, 1, 0, 1, 1, 0, 0 },
	{ "the tatweel has none", { 0x0640 }, 1, 0, 1, 1, 0, 0 },
	{ "a mark has none", { 0x064e }, 1, 0, 1, 1, 0, 0 },
};

int
main(void)
{
	const struct expectation *expected;
	uint32_t form;
	size_t units;
	size_t at;
	int found;

	/* Each letter's form and the units it draws. */
	for (at = 0; at < sizeof(expectations) / sizeof(expectations[0]); at++) {
		expected = &expectations[at];
		form = 0;
		units = 0;
		found = text_arabic_form(expected->text, expected->length, expected->offset, expected->end, expected->ligate, &form, &units);
		if (!found) {
			form = 0;
			units = 0;
		}
		if (form != expected->form || units != expected->units) {
			printf("FAIL %s: U+%04X of %zu units, expected U+%04X of %zu\n", expected->name, (unsigned)form, units,
			    (unsigned)expected->form, expected->units);
			failures++;
		}
	}

	if (failures != 0) {
		printf("FAIL (%d)\n", failures);
		return 1;
	}
	printf("PASS (%zu letters)\n", sizeof(expectations) / sizeof(expectations[0]));
	return 0;
}
