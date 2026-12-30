/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the number typed into PDF Viewer's Go to Page field
 * (pv_page_number): spaces aside, ASCII and full-width digits, kept within a
 * document of ten pages, and what is no number.  Built by
 * tests/pdfviewer-page-host-test.sh.
 */

#include "viewer.h"

#include <stdio.h>

static int failures;
static unsigned checks;

/* Checks that a text is read as the page at an index. */
static void
expect_page(
	const char *text,
	size_t want)
{
	size_t index;
	int number;

	/* Read in a document of ten pages. */
	index = 999U;
	number = pv_page_number(text, 10U, &index);
	checks++;
	if (!number || index != want) {
		failures++;
		printf("FAIL \"%s\": %d %lu, want %lu\n", text, number, (unsigned long)index, (unsigned long)want);
	}
}

/* Checks that a text is no page's number. */
static void
expect_none(
	const char *text,
	size_t count)
{
	size_t index;
	int number;

	/* Read in a document of count pages. */
	number = pv_page_number(text, count, &index);
	checks++;
	if (number) {
		failures++;
		printf("FAIL \"%s\" (%lu pages): read as %lu\n", text, (unsigned long)count, (unsigned long)index);
	}
}

int
main(void)
{
	/* Numbers within the document, and spaces around one. */
	expect_page("1", 0U);
	expect_page("10", 9U);
	expect_page(" 7 ", 6U);
	expect_page("\t7\t", 6U);
	expect_page("\xe3\x80\x80" "7" "\xe3\x80\x80", 6U);

	/* Past the ends: the nearest page. */
	expect_page("0", 0U);
	expect_page("11", 9U);
	expect_page("99999999999999999999", 9U);

	/* Full-width digits, as an input method types them. */
	expect_page("\xef\xbc\x95", 4U);
	expect_page("1" "\xef\xbc\x90", 9U);

	/* What is no number. */
	expect_none("", 10U);
	expect_none("   ", 10U);
	expect_none("a", 10U);
	expect_none("3a", 10U);
	expect_none("-1", 10U);
	expect_none("3.5", 10U);
	expect_none("1 0", 10U);
	expect_none("1", 0U);

	/* The count of checks and failures. */
	printf("%u checks, %d failed\n", checks, failures);
	if (failures != 0)
		return 1;
	return 0;
}
