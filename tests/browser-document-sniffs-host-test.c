/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of page_document_sniffs: which declared Content-Types leave a
 * response's type to its first bytes (a missing, unreadable or unknown one,
 * and one servers send for any file unless sniffing is forbidden).
 */

#include "page/page.h"

#include <stdio.h>
#include <string.h>

/* One declaration and whether the bytes decide. */
struct test_case {
	const char *mime;
	int nosniff;
	int sniffs;
};

static const struct test_case test_cases[] = {
	{ "", 0, 1 },
	{ "", 1, 1 },
	{ "garbage", 0, 1 },
	{ "*/*", 0, 1 },
	{ "unknown/unknown", 0, 1 },
	{ "application/unknown", 1, 1 },
	{ "text/plain", 0, 1 },
	{ "text/plain", 1, 0 },
	{ "text/plain; charset=UTF-8", 0, 1 },
	{ "text/plain; charset=utf-8", 0, 0 },
	{ "text/html", 0, 0 },
	{ "application/zip", 0, 0 },
	{ "application/octet-stream", 0, 0 },
	{ "image/png", 0, 0 },
};

/* Runs each case. */
int
main(void)
{
	const struct test_case *test;
	size_t index;
	size_t count;
	int sniffs;
	int failed;

	failed = 0;
	count = sizeof(test_cases) / sizeof(test_cases[0]);
	for (index = 0; index < count; index++) {
		test = &test_cases[index];
		sniffs = page_document_sniffs(test->mime, strlen(test->mime), test->nosniff);
		if (sniffs != test->sniffs) {
			printf("FAIL \"%s\" nosniff %d: %d, expected %d\n", test->mime, test->nosniff, sniffs, test->sniffs);
			failed++;
		}
	}
	printf("%zu cases, %d failed\n", count, failed);
	return failed != 0;
}
