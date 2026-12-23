/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the memory of the back reference matcher.  regexec.c is
 * compiled twice: zed_regexec_plain never remembers a path, and zed_regexec
 * remembers from the first step, with a table so small that it fills and
 * grows, and with a low limit on the places replaced before the search starts
 * again.  Both get the same random patterns with back references and must
 * give the same answers.  The last part makes each allocation fail once.
 */

#include <regex.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How many patterns are compared. */
#define PATTERNS 20000

/* The subjects of one pattern, and the most characters of one. */
#define SUBJECTS 3
#define SUBJECT_LENGTH 8

/* How long one pattern may take; a slower one is left out. */
#define PATTERN_MILLISECONDS 200

/* The most positions compared, and the room for them as text. */
#define POSITIONS 10
#define TEXT 512

/* The signature both matchers have. */
typedef int matcher(const regex_t *compiled, const char *string, size_t count, regmatch_t *match, int flags);

/* The pieces the patterns are made of. */
static const char *const pieces[] = {
	"(.*-)*", "(a|b)*", "([ab]*)", "-", "\\1", "\\2", "\\3", "\\1", "\\2", "(.*)", "(", ")", "*", "{0,2}", "{2}",
	"((.*)-)*", "(a*)*", "a?", "(a|ab)*", "|", "(-[ab]*)-", "()", "$", "^", "\\>", "(b|(a))*"
};

/* The command that starts the program again, with its counts. */
static char *command[5];
static char numbers[3][24];

/* The patterns compared, cut off and different. */
static long cut;
static long differences;
static int failures;

int zed_regexec_plain(const regex_t *compiled, const char *string, size_t count, regmatch_t *match, int flags);
long test_fail_after(long count);
void test_restart_after(long milliseconds, char *const *arguments);
int __zed_collate_symbol(void *locale, const char *name, size_t length, uint32_t *sequence, size_t *count);
int __zed_collate_equiv(void *locale, uint32_t character, uint32_t *out, size_t capacity);

/* Forward declarations. */
static uint32_t draw(uint64_t *state, uint32_t bound);
static void make_pattern(uint64_t *state, char *pattern);
static void outcome(matcher *match, const regex_t *compiled, const char *subject, size_t count, char *text);
static void compare(const char *pattern, const regex_t *compiled, const regex_t *nosub, const char *subject);
static void check_pattern(long number);
static void attempt(matcher *match, const char *pattern, int cflags, const char *subject, char *text);
static void check_memory(const char *pattern, int cflags, const char *subject);

/* The collation lookups a bracket expression makes; no pattern uses them. */
int
__zed_collate_symbol(void *locale, const char *name, size_t length, uint32_t *sequence, size_t *count)
{
	(void)locale;
	(void)name;
	(void)length;
	(void)sequence;
	(void)count;
	return -1;
}

int
__zed_collate_equiv(void *locale, uint32_t character, uint32_t *out, size_t capacity)
{
	(void)locale;
	(void)character;
	(void)out;
	(void)capacity;
	return -1;
}

/*
 * Compares the two matchers and lets allocations fail.  The arguments, given
 * only when the program starts itself again, are the first pattern to
 * compare and the counts of those cut off and different so far.
 */
int
main(int argc, char **argv)
{
	long number;

	/* Goes on where the program left off. */
	number = 0;
	if (argc > 3) {
		number = atol(argv[1]);
		cut = atol(argv[2]);
		differences = atol(argv[3]);
	}

	/* A pattern that takes too long starts the program after it. */
	command[0] = argv[0];
	command[1] = numbers[0];
	command[2] = numbers[1];
	command[3] = numbers[2];
	command[4] = NULL;
	for (; number < PATTERNS; number++) {
		sprintf(numbers[0], "%ld", number + 1);
		sprintf(numbers[1], "%ld", cut + 1);
		sprintf(numbers[2], "%ld", differences);
		check_pattern(number);
	}
	printf("backref: %d patterns, %ld cut off, %ld different\n", PATTERNS, cut, differences);

	/*
	 * Memory that runs out: the matcher goes without what it remembers,
	 * and reports REG_ESPACE when it cannot go on.  The long line makes
	 * the table grow.
	 */
	check_memory("\\(a*\\)\\(b*\\)\\1", 0, "aabaa");
	check_memory("\\(.* \\)*\\(-L[^ ]*\\) \\(.* \\)*\\2 ", 0,
	    "-L/usr/lib/x86_64 -L/opt/foo/lib -lfoo -lbar -L/usr/local/lib -Wl,-rpath,/usr/lib -L/usr/lib ");

	if (differences != 0 || failures != 0) {
		printf("libc-regex-backref-host-test: FAIL\n");
		return 1;
	}

	/* Succeeded: the memory changed no answer. */
	printf("libc-regex-backref-host-test: PASS\n");
	return 0;
}

/* Returns a number below bound, from the generator whose state is given. */
static uint32_t
draw(
	uint64_t *state,
	uint32_t bound)
{
	*state = *state * 6364136223846793005ULL + 1442695040888963407ULL;

	/* The high bits are the ones worth using. */
	return (uint32_t)(*state >> 33) % bound;
}

/* Writes a pattern of 3 to 7 pieces, with its parentheses closed. */
static void
make_pattern(
	uint64_t *state,
	char *pattern)
{
	const char *piece;
	uint32_t count;
	uint32_t open;
	uint32_t i;

	pattern[0] = '\0';
	open = 0;
	count = 3 + draw(state, 5);
	for (i = 0; i < count; i++) {
		piece = pieces[draw(state, sizeof(pieces) / sizeof(pieces[0]))];

		/* A closing parenthesis only where one is open. */
		if (strcmp(piece, ")") == 0) {
			if (open == 0)
				continue;
			open--;
		}
		if (strcmp(piece, "(") == 0)
			open++;
		strcat(pattern, piece);
	}
	for (i = 0; i < open; i++)
		strcat(pattern, ")");
}

/* Writes what a matcher answers as text: the error, or the positions. */
static void
outcome(
	matcher *match,
	const regex_t *compiled,
	const char *subject,
	size_t count,
	char *text)
{
	regmatch_t positions[POSITIONS];
	size_t i;
	int error;

	error = match(compiled, subject, count, positions, 0);
	sprintf(text, "%d", error);
	if (error != 0)
		return;
	for (i = 0; i < count; i++)
		sprintf(text + strlen(text), "(%ld,%ld)", (long)positions[i].rm_so, (long)positions[i].rm_eo);
}

/* Compares the two matchers with all positions, with one and with none. */
static void
compare(
	const char *pattern,
	const regex_t *compiled,
	const regex_t *nosub,
	const char *subject)
{
	static const size_t counts[] = { POSITIONS, 1, 0 };
	const regex_t *used;
	char plain[TEXT];
	char remembering[TEXT];
	size_t i;

	for (i = 0; i < sizeof(counts) / sizeof(counts[0]); i++) {
		/* No positions at all is how REG_NOSUB is compiled. */
		used = compiled;
		if (counts[i] == 0)
			used = nosub;
		outcome(zed_regexec_plain, used, subject, counts[i], plain);
		outcome(regexec, used, subject, counts[i], remembering);

		if (strcmp(plain, remembering) != 0) {
			differences++;
			printf("FAIL: %s on \"%s\", %lu positions: %s without, %s with\n", pattern, subject,
			    (unsigned long)counts[i], plain, remembering);
			fflush(stdout);
		}
	}
}

/* Compares one random pattern, which the number alone decides, on its subjects. */
static void
check_pattern(
	long number)
{
	static const char letters[] = "ab-";
	regex_t compiled;
	regex_t nosub;
	uint64_t state;
	char pattern[128];
	char subject[SUBJECT_LENGTH + 1];
	uint32_t length;
	uint32_t i;
	uint32_t j;
	int error;

	/* Draws until a pattern has a back reference and compiles. */
	state = (uint64_t)number * 0x9e3779b97f4a7c15ULL + 1;
	for (;;) {
		make_pattern(&state, pattern);
		if (strstr(pattern, "\\1") == NULL && strstr(pattern, "\\2") == NULL && strstr(pattern, "\\3") == NULL)
			continue;
		error = regcomp(&compiled, pattern, REG_EXTENDED);
		if (error == 0)
			break;
	}
	error = regcomp(&nosub, pattern, REG_EXTENDED | REG_NOSUB);
	if (error != 0) {
		printf("FAIL: %s: regcomp with REG_NOSUB gives %d\n", pattern, error);
		failures++;
		regfree(&compiled);
		return;
	}

	test_restart_after(PATTERN_MILLISECONDS, command);
	for (i = 0; i < SUBJECTS; i++) {
		length = draw(&state, SUBJECT_LENGTH + 1);
		for (j = 0; j < length; j++)
			subject[j] = letters[draw(&state, 3)];
		subject[length] = '\0';
		compare(pattern, &compiled, &nosub, subject);
	}
	test_restart_after(0, command);

	regfree(&compiled);
	regfree(&nosub);
}

/* Compiles and matches with all positions, writing the outcome as text. */
static void
attempt(
	matcher *match,
	const char *pattern,
	int cflags,
	const char *subject,
	char *text)
{
	regex_t compiled;
	int error;

	error = regcomp(&compiled, pattern, cflags);
	if (error != 0) {
		sprintf(text, "regcomp %d", error);
		return;
	}
	outcome(match, &compiled, subject, POSITIONS, text);
	regfree(&compiled);
}

/*
 * Makes each allocation fail in turn, with each matcher.  Without memory to
 * remember in, the answer must be the right one; otherwise REG_ESPACE.  So
 * the matcher that remembers may not report REG_ESPACE more often than the
 * plain one, and the plain one may never give the right answer then.  This
 * holds for patterns whose stack grows alike in both, which a search that
 * starts again need not do.
 */
static void
check_memory(
	const char *pattern,
	int cflags,
	const char *subject)
{
	matcher *const matchers[] = { zed_regexec_plain, regexec };
	char wanted[TEXT];
	char found[TEXT];
	char espace_compile[32];
	char espace_match[32];
	long refused[2];
	long without[2];
	long left;
	long i;
	int m;

	sprintf(espace_compile, "regcomp %d", REG_ESPACE);
	sprintf(espace_match, "%d", REG_ESPACE);
	attempt(zed_regexec_plain, pattern, cflags, subject, wanted);

	for (m = 0; m < 2; m++) {
		refused[m] = 0;
		without[m] = 0;
		for (i = 0; i < 100000; i++) {
			test_fail_after(i);
			attempt(matchers[m], pattern, cflags, subject, found);
			left = test_fail_after(-1);

			/* No allocation was left to fail. */
			if (left >= 0)
				break;
			if (strcmp(found, wanted) == 0) {
				without[m]++;
			} else if (strcmp(found, espace_compile) == 0 || strcmp(found, espace_match) == 0) {
				refused[m]++;
			} else {
				printf("FAIL: %s with allocation %ld failing: %s\n", pattern, i, found);
				failures++;
				return;
			}
		}
	}

	printf("backref memory: %s, %ld and %ld refused, %ld and %ld done without\n", pattern, refused[0], refused[1],
	    without[0], without[1]);
	if (without[0] != 0 || without[1] == 0 || refused[1] > refused[0]) {
		printf("FAIL: %s: a failing allocation was not handled\n", pattern);
		failures++;
	}
}
