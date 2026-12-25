/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the matcher as the Windows vi builds it: a wchar_t of 16 bits
 * and the Windows UTF-8 mbrtowc (apps/terminal/win32/vi-tre-win32.c), built by
 * tests/libc-regex-host-test.sh under AddressSanitizer.  A byte that begins
 * no character matches nothing, a back reference does not read outside the
 * string, and the characters after such a byte are still matched.
 */

#include <regex.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The number of cases that differed. */
static int failures;

static void check(const char *pattern, int cflags, const char *subject, const char *wanted);

/*
 * Runs the cases.
 */
int
main(void)
{
	/* A byte that begins no character matches no dot and no bracket. */
	check("a.b", REG_EXTENDED, "a\377b", "none");
	check("a[^x]b", REG_EXTENDED, "a\377b", "none");
	check("[^x]", REG_EXTENDED, "\377y", "(1,2)");

	/* The rest of the string is still searched. */
	check("b", REG_EXTENDED, "a\377b", "(2,3)");
	check(".", REG_EXTENDED, "\303\251", "(0,2)");

	/* No subexpression holds such a byte for a back reference to read back. */
	check("\\(.\\)\\1", 0, "\377\377", "none");
	check("\\(.\\)x\\1", 0, "\377x\377", "none");
	check("\\(.\\)\\1", 0, "\377abc", "none");
	check("\\(.\\)\\1", 0, "\377aa", "(1,3)");

	/* The transition after an empty back reference reads no character. */
	check("\\(x*\\)\\1b", 0, "\377b", "(1,2)");

	/* Reports the outcome. */
	if (failures != 0) {
		printf("short wchar_t: %d cases differ\n", failures);
		return 1;
	}

	/* Succeeded. */
	printf("short wchar_t: PASS\n");
	return 0;
}

/* Compares the whole match of a pattern in a subject, which is copied so that a read outside it is caught. */
static void
check(
	const char *pattern,
	int cflags,
	const char *subject,
	const char *wanted)
{
	regex_t compiled;
	regmatch_t match[2];
	char found[64];
	char *copy;
	int error;

	/* Compiles the pattern. */
	error = regcomp(&compiled, pattern, cflags);
	if (error != 0) {
		printf("FAIL: %s: regcomp error %d\n", pattern, error);
		failures++;
		return;
	}

	/* A copy of exactly the subject's length. */
	copy = strdup(subject);
	if (copy == NULL) {
		printf("FAIL: %s: no memory\n", pattern);
		failures++;
		regfree(&compiled);
		return;
	}

	/* Searches it. */
	error = regexec(&compiled, copy, 2, match, 0);
	if (error == REG_NOMATCH) {
		strcpy(found, "none");
	} else if (error != 0) {
		sprintf(found, "regexec error %d", error);
	} else {
		sprintf(found, "(%d,%d)", (int)match[0].rm_so, (int)match[0].rm_eo);
	}

	/* Reports a difference. */
	error = strcmp(found, wanted);
	if (error != 0) {
		printf("FAIL: %s: want %s got %s\n", pattern, wanted, found);
		failures++;
	}

	free(copy);
	regfree(&compiled);
}
