/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the limits on the size of a compiled expression.  regcomp
 * refuses with REG_ESPACE an expression whose subexpressions and repetitions
 * nest more than 255 deep, one whose tree has more than 262144 nodes after the
 * bounded repetitions are copied out, and a bracket expression with more than
 * 64 collating elements.  Each limit is checked on both sides, and an
 * allocation that fails must give REG_ESPACE and lose nothing.  The one
 * exception is a realloc that only gives back room: when it fails regcomp may
 * keep the larger block and succeed, and the expression must then match as it
 * does when nothing fails.
 */

#include <regex.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The room for a pattern, the longest being the long row of letters. */
#define PATTERN_ROOM 200000

/* The length of the subject every expression that is taken is matched with. */
#define SUBJECT_LENGTH 600

/* The letters of the long row, below the limit on the nodes of a tree. */
#define ROW_LETTERS 100000

/* The most allocations one expression is expected to make. */
#define ALLOCATIONS_MAX 100000

/* The whole match and the two subexpressions of the expression whose allocations fail. */
#define FAILURE_MATCHES 3

/* The pattern under test, which each check writes before it is compiled. */
static char pattern[PATTERN_ROOM];

/* The string that every pattern taken is matched with. */
static char subject[SUBJECT_LENGTH + 1];

/* The checks that failed so far. */
static int failures;

long test_fail_after(long count);
int test_failed_shrink(void);
int __zed_collate_symbol(void *locale, const char *name, size_t length, uint32_t *sequence, size_t *count);
int __zed_collate_equiv(void *locale, uint32_t character, uint32_t *out, size_t capacity);

static void check_groups(int depth, int expected);
static void check_stars(int stars, int expected);
static void check_both(int levels, int expected);
static void check_elements(int elements, int expected);
static void check_failures(void);
static int match_groups(const regex_t *compiled, regmatch_t *matches);
static void check(const char *name, int expected, int found);

/*
 * Finds a collating symbol: a name of one character stands for itself and a
 * name of two stands for the element of the two.
 */
int
__zed_collate_symbol(
	void *locale,
	const char *name,
	size_t length,
	uint32_t *sequence,
	size_t *count)
{
	size_t i;

	(void)locale;
	if (length < 1 || length > 2)
		return -1;
	for (i = 0; i < length; i++)
		sequence[i] = (uint32_t)(unsigned char)name[i];
	*count = length;
	return 0;
}

/*
 * Finds the characters equal to one.  The patterns here ask for none.
 */
int
__zed_collate_equiv(
	void *locale,
	uint32_t character,
	uint32_t *out,
	size_t capacity)
{
	(void)locale;
	(void)character;
	(void)out;
	(void)capacity;
	return 0;
}

/*
 * Runs every check.
 */
int
main(
	void)
{
	/* Every pattern is matched with a row of the letter a. */
	memset(subject, 'a', SUBJECT_LENGTH);

	/* Subexpressions nest 255 deep and not one deeper. */
	check_groups(255, 0);
	check_groups(256, REG_ESPACE);

	/* Repetitions stacked on one another count one each. */
	check_stars(255, 0);
	check_stars(256, REG_ESPACE);

	/* Each level of a subexpression under a repetition counts two. */
	check_both(127, 0);
	check_both(128, REG_ESPACE);

	/* A long row of letters is within the limit on the nodes. */
	memset(pattern, 'a', ROW_LETTERS);
	pattern[ROW_LETTERS] = '\0';
	check("a row of letters", 0, REG_NOMATCH);

	/* The limit on the nodes is on the tree after the copies are made. */
	strcpy(pattern, "(a{255}){255}");
	check("copies of copies", 0, REG_NOMATCH);
	strcpy(pattern, "((a{255}){255}){5}");
	check("too many copies", REG_ESPACE, 0);
	strcpy(pattern, "(((a{255}){255}){255}){255}");
	check("copies that overflow", REG_ESPACE, 0);

	/* A bracket lists 64 elements of two characters and not one more. */
	check_elements(64, 0);
	check_elements(65, REG_ESPACE);

	/* A refused expression frees what it made, whatever fails first. */
	check_failures();

	/* Reports the result. */
	if (failures != 0) {
		printf("libc-regex-count-host-test: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every expression was taken or refused as it should. */
	printf("libc-regex-count-host-test: ok\n");
	return 0;
}

/* Checks so many subexpressions one inside the other. */
static void
check_groups(
	int depth,
	int expected)
{
	/* Writes the parentheses round one letter. */
	memset(pattern, '(', (size_t)depth);
	pattern[depth] = 'a';
	memset(pattern + depth + 1, ')', (size_t)depth);
	pattern[2 * depth + 1] = '\0';

	/* The one letter matches the subject. */
	check("nested subexpressions", expected, 0);
}

/* Checks a letter with so many stars after it. */
static void
check_stars(
	int stars,
	int expected)
{
	/* Writes the letter and the stars. */
	pattern[0] = 'a';
	memset(pattern + 1, '*', (size_t)stars);
	pattern[stars + 1] = '\0';
	check("stacked repetitions", expected, 0);
}

/* Checks so many levels of a subexpression with a star after it. */
static void
check_both(
	int levels,
	int expected)
{
	char *end;
	int i;

	/* Writes (((a)*)*)* and so on. */
	memset(pattern, '(', (size_t)levels);
	end = pattern + levels;
	*end++ = 'a';
	for (i = 0; i < levels; i++) {
		*end++ = ')';
		*end++ = '*';
	}
	*end = '\0';
	check("repeated subexpressions", expected, 0);
}

/* Checks a bracket expression of so many collating elements. */
static void
check_elements(
	int elements,
	int expected)
{
	char *end;
	int i;

	/* Writes [[.aa.][.ab.]...], a name of its own each time; the subject starts with the first. */
	end = pattern;
	*end++ = '[';
	for (i = 0; i < elements; i++) {
		*end++ = '[';
		*end++ = '.';
		*end++ = (char)('a' + i / 26);
		*end++ = (char)('a' + i % 26);
		*end++ = '.';
		*end++ = ']';
	}
	*end++ = ']';
	*end = '\0';
	check("collating elements", expected, 0);
}

/* Makes each allocation of an expression fail in turn. */
static void
check_failures(
	void)
{
	regex_t compiled;
	regmatch_t wanted[FAILURE_MATCHES], matches[FAILURE_MATCHES];
	long i, left;
	int error, expected, matched, shrink, same, j;

	/* Takes the answer of the expression when nothing fails. */
	strcpy(pattern, "(a{255}|(b)){2}");
	error = regcomp(&compiled, pattern, REG_EXTENDED);
	if (error != 0) {
		printf("FAIL: %s: regcomp gives %d\n", pattern, error);
		failures++;
		return;
	}
	expected = match_groups(&compiled, wanted);
	regfree(&compiled);

	/* Fails one allocation later each time, until none is left to fail. */
	for (i = 0; i < ALLOCATIONS_MAX; i++) {
		test_fail_after(i);
		error = regcomp(&compiled, pattern, REG_EXTENDED);
		left = test_fail_after(-1);

		/* No allocation failed: the expression is taken. */
		if (left >= 0) {
			if (error != 0) {
				printf("FAIL: allocation %ld: no failure, but %d\n", i, error);
				failures++;
			} else {
				regfree(&compiled);
			}
			return;
		}

		/* Only a realloc that gives back room may fail without an error. */
		if (error == 0) {
			shrink = test_failed_shrink();
			if (shrink == 0) {
				printf("FAIL: allocation %ld, which is no shrink, failing gives 0\n", i);
				failures++;
			}

			/* The expression that did without it matches as before. */
			matched = match_groups(&compiled, matches);
			regfree(&compiled);
			same = 1;
			if (matched != expected)
				same = 0;
			for (j = 0; j < FAILURE_MATCHES; j++) {
				if (matches[j].rm_so != wanted[j].rm_so || matches[j].rm_eo != wanted[j].rm_eo)
					same = 0;
			}
			if (same == 0) {
				printf("FAIL: allocation %ld failing changes the match\n", i);
				failures++;
			}
			continue;
		}

		/* Any other failed allocation gives REG_ESPACE. */
		if (error != REG_ESPACE) {
			printf("FAIL: allocation %ld failing gives %d\n", i, error);
			failures++;
			return;
		}
	}

	/* Too many allocations for the loop to reach the end. */
	printf("FAIL: more than %d allocations\n", ALLOCATIONS_MAX);
	failures++;
}

/*
 * Matches the subject and stores the whole match and the subexpressions, each
 * entry first marked so that one regexec leaves alone is seen.
 */
static int
match_groups(
	const regex_t *compiled,
	regmatch_t *matches)
{
	int i, matched;

	/* Marks every entry. */
	for (i = 0; i < FAILURE_MATCHES; i++) {
		matches[i].rm_so = -2;
		matches[i].rm_eo = -2;
	}

	/* Matches. */
	matched = regexec(compiled, subject, FAILURE_MATCHES, matches, 0);

	/* Reports what regexec answered. */
	return matched;
}

/*
 * Compiles the pattern as an extended one, checks that regcomp returns
 * expected, and where the expression was taken matches it, expecting found
 * from regexec.
 */
static void
check(
	const char *name,
	int expected,
	int found)
{
	regex_t compiled;
	int error, matched;

	/* Compiles it. */
	error = regcomp(&compiled, pattern, REG_EXTENDED);
	if (error != expected) {
		printf("FAIL: %s, %lu characters: regcomp gives %d, not %d\n",
		    name, (unsigned long)strlen(pattern), error, expected);
		failures++;
	}

	/* A refused expression has nothing to match with or to free. */
	if (error != 0)
		return;

	/* An expression that is taken still works. */
	matched = regexec(&compiled, subject, 0, NULL, 0);
	regfree(&compiled);
	if (matched != found) {
		printf("FAIL: %s: regexec gives %d, not %d\n", name, matched, found);
		failures++;
	}
}
