/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of regcomp and regexec: the match and the positions of the
 * subexpressions.  It uses the public interface alone, so it judges any
 * implementation of it.  A table holds cases worked out by hand from XBD 9
 * and from the text of regexec; a random part compares with an oracle; the
 * last part makes each allocation fail once.
 */

#include "libc-regex-oracle.h"

#include <regex.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most positions a case compares. */
#define POSITIONS 10

/* The compilation flags of the table, by short names. */
#define ERE REG_EXTENDED
#define BRE 0

/* One case of the table: "none" when nothing matches, or the positions of the whole match and of each subexpression. */
struct regex_case {
	const char *pattern;
	int cflags;
	const char *subject;
	int eflags;
	const char *positions;
};

/* The cases. */
static const struct regex_case cases[] = {
	/* Each subpattern takes the longest string from left to right. */
	{"(a*)(ab)*(b*)", ERE, "abc123 zz", 0, "(0,2)(0,1)(-1,-1)(1,2)"},
	{"\\(a*\\)\\(ab\\)*\\(b*\\)", BRE, "abc123 zz", 0, "(0,2)(0,1)(-1,-1)(1,2)"},
	{"(a|ab)(c|bcd)(d*)", ERE, "abcd", 0, "(0,4)(0,2)(2,3)(3,4)"},
	{"(a|ab)(bcd|c)(d*)", ERE, "abcd", 0, "(0,4)(0,2)(2,3)(3,4)"},
	{"\\(.*\\).*", BRE, "abcdef", 0, "(0,6)(0,6)"},
	{"(a?)(a?)(a?)", ERE, "aa", 0, "(0,2)(0,1)(1,2)(2,2)"},
	{"a*(a*)b", ERE, "aab", 0, "(0,3)(2,2)"},
	{"(a?)((ab)?)(b?)", ERE, "ab", 0, "(0,2)(0,1)(1,1)(-1,-1)(1,2)"},
	{"[ab]?a?(b?)(.*)", ERE, "abb", 0, "(0,3)(1,2)(2,3)"},

	/* The leftmost match, also where a later one ends further. */
	{"((a?(.b?))a).?", ERE, "baaa", 0, "(0,3)(0,2)(0,1)(0,1)"},
	{"(b+aa?|a*a.?)", ERE, "baaa", 0, "(0,3)(0,3)"},
	{"xx|yyy", ERE, "ayyyxx", 0, "(1,4)"},

	/* Alternation: the longest branch, and the first of equal ones. */
	{"(a|b|ab|c)", ERE, "abc", 0, "(0,2)(0,2)"},
	{"((ab)|(a.))", ERE, "ab", 0, "(0,2)(0,2)(0,2)(-1,-1)"},
	{"((a.)|(ab))(c?)", ERE, "abc", 0, "(0,3)(0,2)(0,2)(-1,-1)(2,3)"},
	{"a?b|(a)?(.)*", ERE, "a", 0, "(0,1)(0,1)(-1,-1)"},
	{"(|a)(a|)", ERE, "a", 0, "(0,1)(0,1)(1,1)"},

	/* A repeated subexpression reports its last round, and -1 what took no part in it. */
	{"(ab|a)*", ERE, "aabab", 0, "(0,5)(3,5)"},
	{"(a|(b))*", ERE, "ba", 0, "(0,2)(1,2)(-1,-1)"},
	{"(a(x*)|b)*", ERE, "ab", 0, "(0,2)(1,2)(-1,-1)"},
	{"((a)|b)*c", ERE, "abc", 0, "(0,3)(1,2)(-1,-1)"},
	{"(a)*b", ERE, "b", 0, "(0,1)(-1,-1)"},
	{"((a).?)*a*", ERE, "aaa", 0, "(0,3)(2,3)(2,3)"},
	{"((a|ab)(c|bcd)(d*))*", ERE, "abcdabcd", 0, "(0,8)(4,8)(4,6)(6,7)(7,8)"},
	{"((a*)b)*", ERE, "abaab", 0, "(0,5)(2,5)(2,4)"},
	{"(((a)|(b))*x)*", ERE, "axbx", 0, "(0,4)(2,4)(2,3)(-1,-1)(2,3)"},

	/* The first different round is the longer one, whatever the last ones are. */
	{"(ab|abcd|cde|e|dex)*(x?)", ERE, "abcde", 0, "(0,5)(4,5)(5,5)"},
	{"(a|ab|bcd|cde|d|e)*", ERE, "abcde", 0, "(0,5)(2,5)"},

	/* An empty round only as the one round, or when the minimum needs it. */
	{"\\(a*\\)*", BRE, "bc", 0, "(0,0)(0,0)"},
	{"(a*)*", ERE, "aa", 0, "(0,2)(0,2)"},
	{"(a*)+", ERE, "b", 0, "(0,0)(0,0)"},
	{"(a*)?", ERE, "b", 0, "(0,0)(0,0)"},
	{"(a*){2}", ERE, "aa", 0, "(0,2)(2,2)"},
	{"(a|b*){2,}", ERE, "aa", 0, "(0,2)(1,2)"},
	{"(a*){0,2}", ERE, "b", 0, "(0,0)(0,0)"},
	{"(a*){1,2}", ERE, "aa", 0, "(0,2)(0,2)"},
	{"a+(a*)*", ERE, "aa", 0, "(0,2)(2,2)"},

	/* Bounds, nested and with unused positions. */
	{"(ab){2}", ERE, "ababab", 0, "(0,4)(2,4)"},
	{"\\(ab\\)\\{1,2\\}", BRE, "ababab", 0, "(0,4)(2,4)"},
	{"(a{1,2}){2}", ERE, "aaa", 0, "(0,3)(2,3)"},
	{"((a|b){2}x){2}", ERE, "abxbax", 0, "(0,6)(3,6)(4,5)"},
	{"a?((a(a{2,}a|b)?)a)?", ERE, "aabaa", 0, "(0,4)(1,4)(1,3)(2,3)"},
	{"(xa{0}y){2}", ERE, "xyxy", 0, "(0,4)(2,4)"},
	{"((x{2}y{2}){2}z)*w", ERE, "xxyyxxyyzw", 0, "(0,10)(0,9)(4,8)"},
	{"(a){0}b", ERE, "ab", 0, "(1,2)(-1,-1)"},
	{"(b{2}a?(b){0,2}){2}", ERE, "bbabbb", 0, "(0,6)(4,6)(-1,-1)"},

	/* Back references. */
	{"\\(a*\\)b\\1", BRE, "aabaa", 0, "(0,5)(0,2)"},
	{"\\(ab*\\)*\\1", BRE, "abbabb", 0, "(0,6)(0,3)"},
	{"(a*)(ab)*(b*)\\1", ERE, "aba", 0, "(0,3)(0,1)(-1,-1)(1,2)"},
	{"\\(.\\)\\(.\\)\\2\\1", BRE, "xabba", 0, "(1,5)(1,2)(2,3)"},

	/* Lines. */
	{"^(a*)", ERE, "a", REG_NOTBOL, "none"},
	{"(a*)$", ERE, "a", REG_NOTEOL, "none"},
	{"^(b*)$", ERE | REG_NEWLINE, "a\nbb\nc", 0, "(2,4)(2,4)"},
	{"^(b*)$", ERE, "a\nbb\nc", 0, "none"},
	{"(.*)c", ERE | REG_NEWLINE, "a\nbc", 0, "(2,4)(2,3)"},
	{"^(a)|(b)", ERE, "ab", REG_NOTBOL, "(1,2)(-1,-1)(1,2)"},
	{"(A*)(AB)*(B*)", ERE | REG_ICASE, "abc", 0, "(0,2)(0,1)(-1,-1)(1,2)"},

	/* Characters of several bytes: the positions count bytes. */
	{"(\303\251*)(\303\251x)*(x*)", ERE, "a\303\251xz", 0, "(0,0)(0,0)(-1,-1)(0,0)"},
	{"a(\303\251*)(\303\251x)*(x*)", ERE, "a\303\251xz", 0, "(0,4)(1,3)(-1,-1)(3,4)"},
	{"(.)*([[:alpha:]])z", ERE, "\343\201\202\343\201\204z", 0, "(0,7)(0,3)(3,6)"},
	{"([\343\201\202-\343\201\212]|a)+", ERE, "xa\343\201\204", 0, "(1,5)(2,5)"},

	/* With REG_MINIMAL a repetition takes the shortest string. */
	{"a.*b", ERE | REG_MINIMAL, "abab", 0, "(0,2)"},
	{"a*", ERE | REG_MINIMAL, "aaa", 0, "(0,0)"}
};

/* How many cases differed so far. */
static int failures;

int test_use_utf8(void);
void test_fail_after(long count);
int __zed_collate_symbol(void *locale, const char *name, size_t length, uint32_t *sequence, size_t *count);
int __zed_collate_equiv(void *locale, uint32_t character, uint32_t *out, size_t capacity);

/* Forward declarations. */
static void check_case(const char *pattern, int cflags, const char *subject, int eflags, const char *wanted);
static void find(const char *pattern, int cflags, const char *subject, int eflags, size_t count, char *text);
static void check_random(int patterns, int length, unsigned long seed);
static void check_long(void);
static void check_memory(const char *pattern, int cflags, const char *subject, const char *wanted);

/* The collation lookups a bracket expression makes; no case uses them. */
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
 * Runs every part.
 */
int
main(void)
{
	size_t i;
	int selected;

	/* The table has characters of several bytes. */
	selected = test_use_utf8();
	if (!selected) {
		printf("FAIL: the host has no UTF-8 locale\n");
		return 1;
	}

	/* Runs the table. */
	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
		check_case(cases[i].pattern, cases[i].cflags, cases[i].subject, cases[i].eflags, cases[i].positions);
	printf("table: %lu cases\n", (unsigned long)(sizeof(cases) / sizeof(cases[0])));

	/* Runs the random patterns, on short subjects and on longer ones. */
	check_random(12000, 8, 1);
	check_random(2000, REGEX_ORACLE_LENGTH, 2);

	/* A subject far longer than the oracle takes. */
	check_long();

	/* Memory that runs out is reported, and nothing is lost. */
	check_memory("((a|ab)(c|bcd)(d*)){1,3}", ERE, "abcdabcd", "(0,8)(4,8)(4,6)(6,7)(7,8)");
	check_memory("\\(a*\\)\\(b*\\)\\1", BRE, "aabaa", "(0,5)(0,2)(2,3)");

	if (failures != 0) {
		printf("libc-regex-host-test: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every case agreed. */
	printf("libc-regex-host-test: PASS\n");
	return 0;
}

/* Compares one case with the positions wanted, and with what fewer positions and REG_NOSUB give. */
static void
check_case(
	const char *pattern,
	int cflags,
	const char *subject,
	int eflags,
	const char *wanted)
{
	char found[512];
	char whole[512];
	const char *result;
	size_t length;
	int none;

	/* Every position. */
	find(pattern, cflags, subject, eflags, POSITIONS, found);
	if (strcmp(found, wanted) != 0) {
		printf("FAIL: %s on \"%.40s\": found %s, wanted %s\n", pattern, subject, found, wanted);
		failures++;
	}

	/* The whole match alone is the same one. */
	find(pattern, cflags, subject, eflags, 1, whole);
	length = strcspn(wanted, ")");
	if (strncmp(whole, wanted, length) != 0) {
		printf("FAIL: %s on \"%.40s\": the whole match alone is %s, wanted %s\n", pattern, subject, whole, wanted);
		failures++;
	}

	/* Without positions there is a match in the same cases. */
	result = "";
	none = strcmp(wanted, "none");
	if (none == 0)
		result = "none";
	find(pattern, cflags, subject, eflags, 0, whole);
	if (strcmp(whole, result) != 0) {
		printf("FAIL: %s on \"%.40s\": without positions %s\n", pattern, subject, whole);
		failures++;
	}
	find(pattern, cflags | REG_NOSUB, subject, eflags, POSITIONS, whole);
	if (strcmp(whole, result) != 0) {
		printf("FAIL: %s on \"%.40s\": with REG_NOSUB %s\n", pattern, subject, whole);
		failures++;
	}
}

/* Writes the positions of a match as text, up to count of them. */
static void
find(
	const char *pattern,
	int cflags,
	const char *subject,
	int eflags,
	size_t count,
	char *text)
{
	regex_t compiled;
	regmatch_t match[POSITIONS];
	int error;
	size_t i;

	/* Compiles the pattern. */
	error = regcomp(&compiled, pattern, cflags);
	if (error != 0) {
		sprintf(text, "regcomp error %d", error);
		return;
	}

	/* Finds the match. */
	error = regexec(&compiled, subject, count, match, eflags);
	if (error == REG_NOMATCH) {
		strcpy(text, "none");
	} else if (error != 0) {
		sprintf(text, "regexec error %d", error);
	} else {
		/* Positions past the subexpressions are not part of the case. */
		text[0] = '\0';
		if ((cflags & REG_NOSUB) != 0)
			count = 0;
		for (i = 0; i < count && i <= compiled.re_nsub; i++)
			sprintf(text + strlen(text), "(%ld,%ld)", (long)match[i].rm_so, (long)match[i].rm_eo);
	}

	regfree(&compiled);
}

/* Compares random patterns with the oracle. */
static void
check_random(
	int patterns,
	int length,
	unsigned long seed)
{
	static struct regex_oracle_pattern pattern;
	struct regex_oracle_match match;
	unsigned long state;
	char text[2048];
	char subject[REGEX_ORACLE_LENGTH + 1];
	char wanted[512];
	int written;
	int matched;
	int count;
	int i;
	int j;
	int k;

	/* Tries each pattern on three subjects. */
	state = seed * 2654435761UL;
	for (i = 0; i < patterns; i++) {
		regex_oracle_random(&pattern, &state, 1 + i % 4);
		written = regex_oracle_write(&pattern, text, sizeof(text));
		if (written != 0)
			continue;

		for (j = 0; j < 3; j++) {
			/* Makes a subject of the characters of the patterns. */
			count = regex_oracle_number(&state) % (length + 1);
			for (k = 0; k < count; k++)
				subject[k] = regex_oracle_number(&state) % 3 == 0 ? 'b' : 'a';
			subject[count] = '\0';

			/* Writes the answer of the oracle in the form of the table. */
			matched = regex_oracle_match(&pattern, subject, &match);
			strcpy(wanted, "none");
			if (matched) {
				wanted[0] = '\0';
				for (k = 0; k <= pattern.group_count; k++)
					sprintf(wanted + strlen(wanted), "(%d,%d)", match.start[k], match.end[k]);
			}
			check_case(text, REG_EXTENDED, subject, 0, wanted);

			/* A wrong matcher fails often enough without the rest. */
			if (failures > 20) {
				printf("too many failures\n");
				exit(1);
			}
		}
	}
	printf("random: %d patterns, subjects of up to %d characters\n", patterns, length);
}

/* Matches many rounds, more than any counter of rounds can hold. */
static void
check_long(void)
{
	static char subject[20002];
	int i;

	/* Rounds of two characters from the front leave the odd one for the last. */
	for (i = 0; i < 20001; i++)
		subject[i] = 'a';
	check_case("(a|aa)*", REG_EXTENDED, subject, 0, "(0,20001)(20000,20001)");
	check_case("((a|aa)*(a?)){2}", REG_EXTENDED, subject, 0, "(0,20001)(20001,20001)(-1,-1)(20001,20001)");
	check_case("((a)|(aa))*", REG_EXTENDED, subject, 0, "(0,20001)(20000,20001)(20000,20001)(-1,-1)");
}

/* Makes each allocation of a case fail in turn; the answer is REG_ESPACE, until none is left to fail. */
static void
check_memory(
	const char *pattern,
	int cflags,
	const char *subject,
	const char *wanted)
{
	char espace_compile[32];
	char espace_match[32];
	char found[512];
	int differs;
	long i;

	/* The two forms of the error. */
	sprintf(espace_compile, "regcomp error %d", REG_ESPACE);
	sprintf(espace_match, "regexec error %d", REG_ESPACE);

	/* Lets one more allocation succeed each time. */
	for (i = 0; i < 100000; i++) {
		test_fail_after(i);
		find(pattern, cflags, subject, 0, POSITIONS, found);
		test_fail_after(-1);

		differs = strcmp(found, wanted);
		if (differs == 0)
			break;
		if (strcmp(found, espace_compile) != 0 && strcmp(found, espace_match) != 0) {
			printf("FAIL: %s with allocation %ld failing: %s\n", pattern, i, found);
			failures++;
			return;
		}
	}
	printf("memory: %s, %ld allocations\n", pattern, i);
}
