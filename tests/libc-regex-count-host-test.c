/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the limit on the size of a compiled expression.  regcomp counts
 * positions (one for each character of the expression as it is after the
 * repetitions are copied, and one for the end) and transitions between them,
 * and must refuse an expression with more than COUNT_MAX of the two together
 * instead of letting a count wrap.  Built with COUNT_MAX set to 1000 it checks
 * both sides of the limit; built without, it checks an expression whose
 * positions do not fit in an int, and one with a position whose transitions do
 * not.
 */

#include <regex.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The letters left out in each copy of the expression with the wide gaps. */
#define GAP 66050

/* The characters of the wide bracket expression, and how often the choices after it double. */
#define BRACKET_CHARACTERS 32768
#define CHOICE_DEPTH 17

/* The room for a pattern, the longest being the wide bracket, and for the subject it is matched with. */
#define PATTERN_ROOM (4 * BRACKET_CHARACTERS + (4 << CHOICE_DEPTH) + 64)
#define SUBJECT_LENGTH 600

/* The most allocations a refused expression is expected to make. */
#define ALLOCATIONS_MAX 100000

/* The pattern under test, which each check writes before it is compiled. */
static char pattern[PATTERN_ROOM];

/* The string that every pattern taken is matched with. */
static char subject[SUBJECT_LENGTH + 1];

/* The checks that failed so far. */
static int failures;

int test_use_utf8(void);
long test_fail_after(long count);
int __zed_collate_symbol(void *locale, const char *name, size_t length, uint32_t *sequence, size_t *count);
int __zed_collate_equiv(void *locale, uint32_t character, uint32_t *out, size_t capacity);

#ifdef COUNT_MAX
static void check_letters(int letters, int expected);
static void check_choices(int letters, int expected);
static void check_failures(void);
#else
static void check_gaps(void);
static void check_wide_bracket(void);
static char *write_choice(char *end, int depth);
#endif
static void check(const char *name, int flags, int expected);

/*
 * Finds a collating symbol.  The patterns here have none.
 */
int
__zed_collate_symbol(
	void *locale,
	const char *name,
	size_t length,
	uint32_t *sequence,
	size_t *count)
{
	(void)locale;
	(void)name;
	(void)length;
	(void)sequence;
	(void)count;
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
 * Runs the checks that belong to the limit the sources were built with.
 */
int
main(
	void)
{
	/* Every pattern is matched with a row of the letter a. */
	memset(subject, 'a', SUBJECT_LENGTH);

#ifdef COUNT_MAX
	/* N letters in a row are N + 1 positions and N transitions. */
	check_letters(499, 0);
	check_letters(500, REG_ESPACE);

	/* The same letters made by copies. */
	strcpy(pattern, "a{255}a{244}");
	check("499 copies", 0, 0);
	strcpy(pattern, "a{255}a{245}");
	check("500 copies", 0, REG_ESPACE);
	strcpy(pattern, "(a{255}){255}");
	check("copies of copies", 0, REG_ESPACE);

	/* N repeated choices are N + 1 positions and N * N + N transitions. */
	check_choices(30, 0);
	check_choices(31, REG_ESPACE);

	/* A refused expression frees what it made, whatever fails first. */
	check_failures();
#else
	/* The positions wrap before the copies take much memory. */
	check_gaps();

	/* The transitions of one position wrap to 0, so their sum looks small. */
	check_wide_bracket();
#endif

	/* Reports the result. */
	if (failures != 0) {
		printf("libc-regex-count-host-test: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every expression was taken or refused as it should. */
	printf("libc-regex-count-host-test: ok\n");
	return 0;
}

#ifdef COUNT_MAX
/* Checks a pattern of so many letters in a row. */
static void
check_letters(
	int letters,
	int expected)
{
	/* Writes the letters out. */
	memset(pattern, 'a', (size_t)letters);
	pattern[letters] = '\0';
	check("letters", 0, expected);
}

/* Checks a repeated choice between so many letters. */
static void
check_choices(
	int letters,
	int expected)
{
	char *end;
	int i;

	/* Writes (a|a|...|a)*. */
	end = pattern;
	*end++ = '(';
	for (i = 0; i < letters; i++) {
		*end++ = 'a';
		*end++ = '|';
	}

	/* The end takes the place of the last bar. */
	strcpy(end - 1, ")*");
	check("choices", 0, expected);
}

/* Makes each allocation of a refused expression fail in turn. */
static void
check_failures(
	void)
{
	regex_t compiled;
	long i, left;
	int error;

	/* Fails one allocation later each time, until all of them succeed. */
	strcpy(pattern, "(a{255}|(b)){2}");
	left = 0;
	for (i = 0; i < ALLOCATIONS_MAX && left <= 0; i++) {
		test_fail_after(i);
		error = regcomp(&compiled, pattern, REG_EXTENDED);
		left = test_fail_after(-1);
		if (error != REG_ESPACE) {
			printf("FAIL: allocation %ld failing gives %d\n", i, error);
			failures++;
			return;
		}
	}
}
#else
/* Checks copies whose positions run far apart, over letters that are left out. */
static void
check_gaps(
	void)
{
	char *end;

	/* Writes (x(aa...a){0}y){255}{255}: few copies, but 66052 positions in each. */
	strcpy(pattern, "(x(");
	end = pattern + strlen(pattern);
	memset(end, 'a', GAP);
	strcpy(end + GAP, "){0}y){255}{255}");
	check("gaps", 0, REG_ESPACE);
}

/* Checks a bracket expression of many characters before many choices. */
static void
check_wide_bracket(
	void)
{
	char *end;
	int i, character;

	/* The characters of the bracket expression need UTF-8. */
	if (!test_use_utf8()) {
		printf("FAIL: no UTF-8 locale\n");
		failures++;
		return;
	}

	/* Writes a bracket of every other character from U+10000, so that no two make a range. */
	end = pattern;
	*end++ = '[';
	for (i = 0; i < BRACKET_CHARACTERS; i++) {
		character = 0x10000 + 2 * i;
		*end++ = (char)(0xf0 | (character >> 18));
		*end++ = (char)(0x80 | (character >> 12 & 0x3f));
		*end++ = (char)(0x80 | (character >> 6 & 0x3f));
		*end++ = (char)(0x80 | (character & 0x3f));
	}
	*end++ = ']';

	/* The one position of the bracket has 2^15 characters, each with 2^17 letters after it. */
	end = write_choice(end, CHOICE_DEPTH);
	*end = '\0';
	check("wide bracket", REG_NOSUB, REG_ESPACE);
}

/* Writes a choice between 2^depth letters, in pairs, and gives where it ends. */
static char *
write_choice(
	char *end,
	int depth)
{
	/* One letter needs no choice. */
	if (depth == 0) {
		*end++ = 'a';
		return end;
	}

	/* Writes both halves. */
	*end++ = '(';
	end = write_choice(end, depth - 1);
	*end++ = '|';
	end = write_choice(end, depth - 1);
	*end++ = ')';

	/* Reports the end. */
	return end;
}
#endif

/* Compiles the pattern as an extended one with the flags, checks what regcomp returns, and matches where it was taken. */
static void
check(
	const char *name,
	int flags,
	int expected)
{
	regex_t compiled;
	int error, matched;

	/* Compiles it. */
	error = regcomp(&compiled, pattern, REG_EXTENDED | flags);
	if (error != expected) {
		printf("FAIL: %s, %lu characters: regcomp gives %d, not %d\n",
		    name, (unsigned long)strlen(pattern), error, expected);
		failures++;
	}

	/* A refused expression has nothing to match with or to free. */
	if (error != 0)
		return;

	/* The largest expression taken still works. */
	matched = regexec(&compiled, subject, 0, NULL, 0);
	regfree(&compiled);
	if (matched != 0) {
		printf("FAIL: %s: regexec gives %d\n", name, matched);
		failures++;
	}
}
