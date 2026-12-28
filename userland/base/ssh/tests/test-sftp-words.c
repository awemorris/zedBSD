/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The tables of the word splitting, the flags and the path joining of
 * sftp's commands (sftp-command.c).
 *
 *   test-sftp-words
 *
 * Exit: 0, or 1 when a check failed.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sftp-command.h"

static int test_failures;
static int test_checks;

static void test_check(const char *what, int ok);
static void test_split(const char *line, int error, unsigned count, const char *const *literal, const char *const *pattern);
static void test_flags(const char *line, const char *allowed, int failed, const char *seen, unsigned rest);
static void test_pattern(const char *pwd, const char *pattern, const char *expected);

/*
 * Runs the tables.
 */
int
main(void)
{
	static const char *const plain[] = { "a", "b" };
	static const char *const spaces[] = { "a b", "c d", "e f" };
	static const char *const stars[] = { "st*r", "q?", "[x]" };
	static const char *const stars_quoted[] = { "st\\*r", "q\\?", "\\[x\\]" };
	static const char *const wild[] = { "a*", "b?c", "[de]" };
	static const char *const joined[] = { "abc d" };
	static const char *const inside[] = { "it's", "say \"x\"" };
	static const char *const slash[] = { "a\\b" };
	static const char *const slash_quoted[] = { "a\\\\b" };
	static const char *const kept[] = { "a\\nb" };
	static const char *const kept_pattern[] = { "a\\\\nb" };
	static const char *const hash[] = { "a#b" };
	static const char *const empty[] = { "" };

	/* Blanks and comments. */
	test_split("", 0, 0, NULL, NULL);
	test_split("   \t ", 0, 0, NULL, NULL);
	test_split("a b", 0, 2, plain, plain);
	test_split("  a \t b  ", 0, 2, plain, plain);
	test_split("a b # c d", 0, 2, plain, plain);
	test_split("a#b", 0, 1, hash, hash);
	test_split("#a", 0, 0, NULL, NULL);

	/* Quotes and "\". */
	test_split("\"a b\" 'c d' e\\ f", 0, 3, spaces, spaces);
	test_split("'st*r' \"q?\" \\[x\\]", 0, 3, stars, stars_quoted);
	test_split("a* b?c [de]", 0, 3, wild, wild);
	test_split("a'bc 'd", 0, 1, joined, joined);
	test_split("\"it's\" 'say \"x\"'", 0, 2, inside, inside);
	test_split("a\\\\b", 0, 1, slash, slash_quoted);
	test_split("\"a\\nb\"", 0, 1, kept, kept_pattern);
	test_split("''", 0, 1, empty, empty);
	test_split("\"abc", EINVAL, 0, NULL, NULL);
	test_split("a 'b", EINVAL, 0, NULL, NULL);

	/* Flags. */
	test_flags("-la x", "al", 0, "la", 1U);
	test_flags("-l -a -l", "al", 0, "la", 0U);
	test_flags("-- -x", "al", 0, "", 1U);
	test_flags("\"-l\"", "al", 0, "", 1U);
	test_flags("- x", "al", 0, "", 2U);
	test_flags("-z", "al", 1, "", 0U);

	/* The current directory's wildcards are quoted in a pattern. */
	test_pattern("/home/u", "*.c", "/home/u/*.c");
	test_pattern("/home/a*b", "x?", "/home/a\\*b/x?");
	test_pattern("/", "x", "/x");
	test_pattern("/home/u", "/etc/*", "/etc/*");

	/* The result. */
	printf("checks: %d, failures: %d\n", test_checks, test_failures);
	if (test_failures != 0)
		return 1;
	return 0;
}

/* Counts one check. */
static void
test_check(
	const char *what,
	int ok)
{
	/* A failed one is named. */
	test_checks++;
	if (ok)
		return;
	test_failures++;
	printf("FAIL: %s\n", what);
}

/* A line splits into the words expected, in both forms. */
static void
test_split(
	const char *line,
	int error,
	unsigned count,
	const char *const *literal,
	const char *const *pattern)
{
	struct sftp_words words;
	unsigned index;
	int got;
	int same;
	int ok;

	/* The words and the error. */
	got = sftp_words_split(line, &words);
	ok = got == error && (error != 0 || words.count == count);
	for (index = 0; ok && error == 0 && index < count; index++) {
		same = strcmp(words.literal[index], literal[index]);
		if (same == 0)
			same = strcmp(words.pattern[index], pattern[index]);
		ok = same == 0;
	}
	test_check(line, ok);
	sftp_words_free(&words);
}

/* The flags of a line, and how many words follow them. */
static void
test_flags(
	const char *line,
	const char *allowed,
	int failed,
	const char *seen,
	unsigned rest)
{
	struct sftp_words words;
	char letters[16];
	unsigned index;
	int got;
	int error;
	int same;
	int ok;

	/* Splits, then reads the flags. */
	error = sftp_words_split(line, &words);
	index = 0;
	got = 1;
	if (error == 0)
		got = sftp_command_flags("test", &words, &index, allowed, letters, sizeof(letters));
	ok = error == 0 && got == failed;
	if (ok && failed == 0) {
		same = strcmp(letters, seen);
		ok = same == 0 && words.count - index == rest;
	}
	test_check(line, ok);
	sftp_words_free(&words);
}

/* A pattern from a current directory. */
static void
test_pattern(
	const char *pwd,
	const char *pattern,
	const char *expected)
{
	struct sftp_session *session;
	char absolute[SFTP_PATTERN_MAX];
	int error;
	int same;
	int ok;

	/* Joins them in a session that has only its directory. */
	session = calloc(1, sizeof(*session));
	if (session == NULL) {
		test_check(pattern, 0);
		return;
	}
	(void)snprintf(session->pwd, sizeof(session->pwd), "%s", pwd);
	error = sftp_path_pattern(session, pattern, absolute, sizeof(absolute));
	ok = 0;
	if (error == 0) {
		same = strcmp(absolute, expected);
		ok = same == 0;
	}
	test_check(pattern, ok);
	free(session);
}
