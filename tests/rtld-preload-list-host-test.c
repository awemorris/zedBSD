/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for rtld_list_next() in src/rtld/string.c: the entries of an
 * LD_PRELOAD list.  The loader itself runs on zedBSD system calls and is
 * tested on a target; only the separation of the list can run on the host.
 *
 * Build and run:
 *   cc -std=c99 -O1 -Wall -Wextra -Werror -I. \
 *     -fsanitize=address,undefined -fno-sanitize-recover=all \
 *     tests/rtld-preload-list-host-test.c src/rtld/string.c \
 *     -o build/rtld-preload-list-host-test && \
 *     ./build/rtld-preload-list-host-test
 */

#include "src/rtld/rtld.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

/*
 * Splits a list and writes the entries, each in brackets, in one string.
 * An entry's length is written in front of a long one's bracket instead
 * of the entry, so that the 300-character entry stays readable.
 */
static void
split(
	const char *list,
	char *out,
	size_t out_size)
{
	const char *cursor;
	const char *entry;
	size_t length;
	size_t used;

	cursor = list;
	used = 0;
	out[0] = '\0';
	while ((entry = rtld_list_next(&cursor, &length)) != NULL) {
		/* A long entry is written by its length only. */
		if (length > 64) {
			used += (size_t)snprintf(out + used, out_size - used,
						 "[long %lu]",
						 (unsigned long)length);
			continue;
		}
		used += (size_t)snprintf(out + used, out_size - used, "[%.*s]",
					 (int)length, entry);
	}
}

static void
expect(
	const char *list,
	const char *want)
{
	char got[512];

	split(list, got, sizeof(got));
	if (strcmp(got, want) != 0) {
		printf("FAIL: list \"%s\": got %s, want %s\n", list, got, want);
		failures++;
		return;
	}
	printf("ok: \"%s\" -> %s\n", list, got);
}

int
main(void)
{
	const char *cursor;
	size_t length;
	char *big;

	/* One entry, with and without a slash. */
	expect("a.so", "[a.so]");
	expect("/usr/local/lib/libefence.so.0", "[/usr/local/lib/libefence.so.0]");

	/* Each of the three separators. */
	expect("a.so:b.so", "[a.so][b.so]");
	expect("a.so b.so", "[a.so][b.so]");
	expect("a.so\tb.so", "[a.so][b.so]");

	/* Leading, trailing and repeated separators make no empty entry. */
	expect(" :a.so::  b.so: ", "[a.so][b.so]");
	expect(":a.so", "[a.so]");
	expect("a.so:", "[a.so]");
	expect("a.so \t:: \tb.so \t c.so", "[a.so][b.so][c.so]");

	/* No entry at all. */
	expect("", "");
	expect(":: \t", "");

	/* Characters that are not separators stay in an entry. */
	expect("a;b.so,c", "[a;b.so,c]");
	expect("a.so\nb.so", "[a.so\nb.so]");

	/* A long entry is returned whole, for the caller to refuse. */
	big = malloc(301);
	if (big == NULL)
		return 2;
	memset(big, 'x', 300);
	big[300] = '\0';
	expect(big, "[long 300]");
	free(big);

	/* The cursor stops at the end and keeps answering NULL. */
	cursor = "a.so";
	if (rtld_list_next(&cursor, &length) == NULL || length != 4) {
		printf("FAIL: first entry\n");
		failures++;
	}
	if (rtld_list_next(&cursor, &length) != NULL || length != 0) {
		printf("FAIL: after the last entry\n");
		failures++;
	}
	if (rtld_list_next(&cursor, &length) != NULL) {
		printf("FAIL: repeated call after the end\n");
		failures++;
	}

	/* A NULL list or argument is no entry. */
	cursor = NULL;
	if (rtld_list_next(&cursor, &length) != NULL) {
		printf("FAIL: NULL list\n");
		failures++;
	}
	if (rtld_list_next(NULL, &length) != NULL ||
	    rtld_list_next(&cursor, NULL) != NULL) {
		printf("FAIL: NULL argument\n");
		failures++;
	}

	if (failures != 0) {
		printf("rtld-preload-list: FAIL (%d)\n", failures);
		return 1;
	}
	printf("rtld-preload-list: PASS\n");
	return 0;
}
