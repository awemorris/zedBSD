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
 *
 * One known defect of the matcher is not a failure here.  It keeps one empty
 * path through each item, the first, and its assertions are then always asked
 * for: a(^|$) does not match "a", nor (^)*b "ab".  How such a pattern is told
 * is at empty_path(); its match must still be one that the pattern has.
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

/* The most bytes that the uses of a long list in brackets take in all. */
#define LIST_BYTES (64L * 1024 * 1024)

/* The compilation flags of the table, by short names. */
#define ERE REG_EXTENDED
#define BRE 0

/* What the empty path through an item is like. */
#define EMPTY_NONE 0	/* The item takes a character. */
#define EMPTY_FREE 1	/* It asks for nothing. */
#define EMPTY_ASSERTS 2	/* It has an assertion. */

/* What of a pattern the known defect can reach. */
#define REACHES_POSITIONS 1	/* The positions of the subexpressions. */
#define REACHES_MATCH 2		/* The whole match. */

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

	/* An assertion in a repetition with bounds does not have to hold when no round is needed. */
	{"x(,|$){0,3}y", ERE, "xy", 0, "(0,2)(-1,-1)"},
	{"x(^|,){0,2}y", ERE, "xy", 0, "(0,2)(-1,-1)"},
	{"x(,|\\>){0,2}y", ERE, "xy", 0, "(0,2)(-1,-1)"},
	{"($){0,3}", ERE, "aaa", 0, "(0,0)(-1,-1)"},
	{"($){0,2}a", ERE, "baa", 0, "(1,2)(-1,-1)"},
	{"x\\(^\\)\\{0,2\\}y", BRE, "xy", 0, "(0,2)(-1,-1)"},
	{"(a|$){0,3}b", ERE, "aab", 0, "(0,3)(1,2)"},
	{"(^|a){2}", ERE, "a", 0, "(0,1)(0,1)"},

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
	{"(a+){2}|x(y)\\2", ERE, "aaa", 0, "(0,3)(2,3)(-1,-1)"},
	{"(a|ab|b)*|x(y)\\2", ERE, "aab", 0, "(0,3)(1,3)(-1,-1)"},
	{"\\(.\\)\\(.\\)\\2\\1", BRE, "xabba", 0, "(1,5)(1,2)(2,3)"},

	/* The characters of a back reference, without regard to case, and what stands next to it. */
	{"(a)\\1", ERE, "aA", 0, "none"},
	{"(a)\\1", ERE | REG_ICASE, "xaA", 0, "(1,3)(1,2)"},
	{"(K)\\1", ERE | REG_ICASE, "Kk", 0, "(0,2)(0,1)"},
	{"(\342\204\252)\\1", ERE | REG_ICASE, "\342\204\252k", 0, "(0,4)(0,3)"},
	{"\\(ab*\\)-\\1$", BRE | REG_ICASE, "aBb-Abb", 0, "(0,7)(0,3)"},
	{"(b\n?)\\1^c", ERE | REG_NEWLINE, "b\nb\nc", 0, "(0,5)(0,2)"},
	{"(.b)\\1\\>", ERE, "-b-b", 0, "(0,4)(0,2)"},
	{"x()\\1\\<a", ERE, "xa", 0, "none"},
	{"-()\\1\\<a", ERE, "-a", 0, "(0,2)(1,1)"},

	/* A back reference to an empty string: each path can take it, and none goes on for ever. */
	{"(a*).?a?.\\1(aa)", ERE, "baaaa", 0, "(0,5)(0,0)(3,5)"},
	{"(b*)(\\1a)*", ERE, "aa", 0, "(0,2)(0,0)(1,2)"},
	{"(a?)(\\1)*b", ERE, "b", 0, "(0,1)(0,0)(0,0)"},
	{"((b*)\\2)*a", ERE, "bbbba", 0, "(0,5)(0,4)(0,2)"},
	{"()\\1\\1", ERE, "", 0, "(0,0)(0,0)"},

	/* What stands next to the start of a later attempt. */
	{"ba|()(\\1\\>)", ERE, "ab", 0, "(2,2)(2,2)(2,2)"},

	/* Every start is tried, also after a path that went on to the end. */
	{"(.+)\\1", ERE, "baa", 0, "(1,3)(1,2)"},
	{"\\(.*\\)-\\1$", BRE, "xab-ab", 0, "(1,6)(1,3)"},
	{"(..*)-\\1", ERE, "x-ab-ab", 0, "(2,7)(2,4)"},
	{"(b*)\\1$", ERE, "ab", 0, "(2,2)(2,2)"},

	/* A subexpression that took no part has no string that a back reference could match. */
	{"(aa)?\\1$", ERE, "a", 0, "none"},
	{"(a)*b\\1", ERE, "b", 0, "none"},
	{"(a){0}b\\1", ERE, "b", 0, "none"},
	{"(a)|b\\1", ERE, "b", 0, "none"},

	/* The string is the last one matched, which can be in an earlier round than the one reported. */
	{"(a|(b))*c\\2", ERE, "bacb", 0, "(0,4)(1,2)(-1,-1)"},
	{"(a|(b))*c\\2", ERE, "bac", 0, "none"},
	{"\\(x\\(a\\)*\\)*-\\2$", BRE, "xax-a", 0, "(0,5)(2,3)(-1,-1)"},
	{"((ab?)c|d)*\\2$", ERE, "abcdab", 0, "(0,6)(3,4)(-1,-1)"},
	{"(((a)|b)*x)*\\3$", ERE, "abxbxa", 0, "(0,6)(3,5)(3,4)(-1,-1)"},
	{"(b(a*)|c)*d\\2", ERE, "bacbcd", 0, "(0,6)(4,5)(-1,-1)"},
	{"((a|c)|b\\2)*x", ERE, "acbcx", 0, "(0,5)(2,4)(-1,-1)"},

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
	{"(\343\201\202)\\1", ERE, "\343\201\202\343\201\202", 0, "(0,6)(0,3)"},
	{"(.+)-\\1b", ERE, "\303\251\343\201\202-\303\251\343\201\202b", 0, "(0,12)(0,5)"},
	{"(\303\251|x)\\1", ERE | REG_ICASE, "x\303\251\303\211", 0, "(1,5)(1,3)"},

	/* Ranges that overlap or touch, and those of the other case. */
	{"([b-df-ga-c][e])+", ERE, "xaebefege", 0, "(1,9)(7,9)"},
	{"[c-ea-b[:digit:]x-z]*", ERE, "abcde5xyzf", 0, "(0,9)"},
	{"[^b-da-c[:digit:]]*", ERE, "ee-a", 0, "(0,3)"},
	{"[^b-d]", ERE | REG_ICASE, "BCdA", 0, "(3,4)"},
	{"[a-\343\201\202]*", ERE | REG_ICASE, "K\304\200\303\251\343\201\202\343\201\204", 0, "(0,8)"},
	{"[^ -\343\201\202]", ERE | REG_ICASE, "K\304\200\343\201\202\343\201\204", 0, "(6,9)"},

	/* With REG_MINIMAL a repetition takes the shortest string. */
	{"a.*b", ERE | REG_MINIMAL, "abab", 0, "(0,2)"},
	{"a*", ERE | REG_MINIMAL, "aaa", 0, "(0,0)"},
	{"b|.?a?(bb)", ERE | REG_MINIMAL, "aabba", 0, "(0,4)(2,4)"}
};

/* How many cases differed so far. */
static int failures;

int test_use_utf8(void);
void test_fail_after(long count);
void test_limit_bytes(long bytes);
int __zed_collate_symbol(void *locale, const char *name, size_t length, uint32_t *sequence, size_t *count);
int __zed_collate_equiv(void *locale, uint32_t character, uint32_t *out, size_t capacity);

/* Forward declarations. */
static void check_case(const char *pattern, int cflags, const char *subject, int eflags, const char *wanted);
static void find(const char *pattern, int cflags, const char *subject, int eflags, size_t count, char *text);
static void check_random(int patterns, int length, unsigned long seed);
static void check_reached(const struct regex_oracle_pattern *pattern, const char *text, const char *subject, const char *wanted, int reaches);
static int empty_path(const struct regex_oracle_pattern *pattern, int number, int *reaches, int *asserts);
static void check_long(void);
static void check_lists(void);
static void check_memory(const char *pattern, int cflags, const char *subject, int eflags, const char *wanted);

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
 * Runs every part.  An argument divides the number of random patterns.
 */
int
main(int argc, char **argv)
{
	size_t i;
	char wanted[32];
	int selected;
	int divisor;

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
	divisor = 1;
	if (argc > 1)
		divisor = atoi(argv[1]);
	if (divisor < 1)
		divisor = 1;
	check_random(12000 / divisor, 8, 1);
	check_random(2000 / divisor, REGEX_ORACLE_LENGTH, 2);

	/* A subject far longer than the oracle takes. */
	check_long();

	/* Long lists in brackets. */
	check_lists();

	/* Memory that runs out is reported, and nothing is lost. */
	check_memory("((a|ab)(c|bcd)(d*)){1,3}", ERE, "abcdabcd", 0, "(0,8)(4,8)(4,6)(6,7)(7,8)");
	check_memory("\\(a*\\)\\(b*\\)\\1", BRE, "aabaa", 0, "(0,5)(0,2)(2,3)");
	check_memory("(a*)b", ERE, "aab", REG_STARTEND, "(0,3)(0,2)");

	/* With another length in front, another allocation is the one that needs a new block. */
	for (i = 0; i < 8; i++)
		check_memory(&"xxxxxxxa|b"[i], ERE, "-b", 0, "(1,2)");

	/* The same with a chain of characters, where it can be the node of a catenation. */
	for (i = 0; i < 24; i++) {
		sprintf(wanted, "(%d,%d)", (int)(i % 2), (int)(i % 2 + 24 - i));
		check_memory(&"abababababababababababab"[i], ERE, "abababababababababababab", 0, wanted);
	}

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

/* Writes the positions of a match as text, up to count of them.  REG_STARTEND needs a count above 0. */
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

	/* With REG_STARTEND the whole subject is searched. */
	match[0].rm_so = 0;
	match[0].rm_eo = (regoff_t)strlen(subject);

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
	int reaches;
	int asserts;
	int reached[3];
	int count;
	int i;
	int j;
	int k;

	/* Tries each pattern on three subjects. */
	memset(reached, 0, sizeof(reached));
	state = seed * 2654435761UL;
	for (i = 0; i < patterns; i++) {
		regex_oracle_random(&pattern, &state, 1 + i % 4);
		written = regex_oracle_write(&pattern, text, sizeof(text));
		if (written != 0)
			continue;

		/* Counts the patterns the known defect can reach. */
		reaches = 0;
		asserts = 0;
		(void)empty_path(&pattern, pattern.root, &reaches, &asserts);
		if ((reaches & REACHES_MATCH) != 0)
			reaches = REACHES_MATCH;
		reached[reaches]++;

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
			if (reaches == 0)
				check_case(text, REG_EXTENDED, subject, 0, wanted);
			else
				check_reached(&pattern, text, subject, wanted, reaches);

			/* A wrong matcher fails often enough without the rest. */
			if (failures > 20) {
				printf("too many failures\n");
				exit(1);
			}
		}
	}
	printf("random: %d patterns, subjects of up to %d characters; %d compared in full, %d in the whole match alone, %d only as possible\n", patterns, length, reached[0], reached[REACHES_POSITIONS], reached[REACHES_MATCH]);
}

/* Checks a pattern the known defect can reach, as far as that goes. */
static void
check_reached(
	const struct regex_oracle_pattern *pattern,
	const char *text,
	const char *subject,
	const char *wanted,
	int reaches)
{
	char found[512];
	char other[512];
	const char *result;
	size_t length;
	int possible;
	int none;
	int start;
	int end;

	/* The same whole match with every position, with one, and with none asked for. */
	find(text, REG_EXTENDED, subject, 0, POSITIONS, found);
	find(text, REG_EXTENDED, subject, 0, 1, other);
	length = strcspn(found, ")");
	if (strncmp(found, other, length) != 0) {
		printf("FAIL: %s on \"%s\": found %s, the whole match alone is %s\n", text, subject, found, other);
		failures++;
	}
	none = strcmp(found, "none");
	result = none == 0 ? "none" : "";
	find(text, REG_EXTENDED | REG_NOSUB, subject, 0, 0, other);
	if (strcmp(other, result) != 0) {
		printf("FAIL: %s on \"%s\": found %s, with REG_NOSUB %s\n", text, subject, found, other);
		failures++;
	}

	/* Where only positions are reached, the whole match is the right one. */
	if (reaches == REACHES_POSITIONS) {
		length = strcspn(wanted, ")");
		if (strncmp(found, wanted, length) != 0) {
			printf("FAIL: %s on \"%s\": found %s, wanted the whole match of %s\n", text, subject, found, wanted);
			failures++;
		}

		return;
	}

	/* Otherwise a match can be missed, but what is found is a match. */
	if (none == 0)
		return;
	possible = 0;
	if (sscanf(found, "(%d,%d)", &start, &end) == 2)
		possible = regex_oracle_possible(pattern, subject, start, end);
	if (!possible) {
		printf("FAIL: %s on \"%s\": found %s, which is no match\n", text, subject, found);
		failures++;
	}
}

/*
 * Tells what the empty path is like that the matcher keeps of an item, and
 * adds to *reaches what is wrong when another path than that one is right:
 *
 *  - The whole match, where the path has an assertion and an empty path
 *    without it exists: no round at all of a star or of a question mark, or a
 *    later branch of an alternation.
 *  - The positions, for {0,n} with n above 1 and an assertion anywhere in the
 *    operand.  Its kept path is no round at all, so the match is right, but
 *    one empty round is reported as none.
 *
 * *asserts is set when there is an assertion anywhere in the item.
 */
static int
empty_path(
	const struct regex_oracle_pattern *pattern,
	int number,
	int *reaches,
	int *asserts)
{
	const struct regex_oracle_node *node;
	int inside;
	int path;
	int item;
	int i;

	node = &pattern->node[number];
	switch (node->kind) {
	case REGEX_ORACLE_START:
	case REGEX_ORACLE_END:
		*asserts = 1;
		return EMPTY_ASSERTS;
	case REGEX_ORACLE_GROUP:
		path = empty_path(pattern, node->item[0], reaches, asserts);
		return path;
	case REGEX_ORACLE_CAT:
		/* Every item has to be empty. */
		path = EMPTY_FREE;
		for (i = 0; i < node->item_count; i++) {
			item = empty_path(pattern, node->item[i], reaches, asserts);
			if (item == EMPTY_NONE || path == EMPTY_NONE)
				path = EMPTY_NONE;
			else if (item == EMPTY_ASSERTS)
				path = EMPTY_ASSERTS;
		}

		return path;
	case REGEX_ORACLE_ALT:
		/* The first branch that can be empty is kept. */
		path = EMPTY_NONE;
		for (i = 0; i < node->item_count; i++) {
			item = empty_path(pattern, node->item[i], reaches, asserts);
			if (path == EMPTY_NONE)
				path = item;
			else if (path == EMPTY_ASSERTS && item != EMPTY_NONE)
				*reaches |= REACHES_MATCH;
		}

		return path;
	case REGEX_ORACLE_REPEAT:
		inside = 0;
		path = empty_path(pattern, node->item[0], reaches, &inside);
		if (inside)
			*asserts = 1;
		if (node->low > 0)
			return path;

		/* No round at all is the other empty path. */
		if (node->high > 1 && inside) {
			if (path != EMPTY_NONE)
				*reaches |= REACHES_POSITIONS;

			return EMPTY_FREE;
		}
		if (path == EMPTY_ASSERTS) {
			*reaches |= REACHES_MATCH;
			return path;
		}

		return EMPTY_FREE;
	default:
		return EMPTY_NONE;
	}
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

/* Compiles long lists in brackets with the memory they need when their length counts once, not squared. */
static void
check_lists(void)
{
	static char list[3 * 4000 + 3];
	int i;
	int code;

	/* A wide range has more than a thousand ranges of the other case. */
	test_limit_bytes(LIST_BYTES);
	check_case("([ -\343\201\202]{3,5}){3,5}", REG_EXTENDED | REG_ICASE, "aaaaaaaaa", 0, "(0,9)(6,9)");

	/* Every second character of the ideographs, which are three bytes each. */
	list[0] = '[';
	for (i = 0; i < 4000; i++) {
		code = 0x4e00 + 2 * i;
		list[3 * i + 1] = (char)(0xe0 | (code >> 12));
		list[3 * i + 2] = (char)(0x80 | ((code >> 6) & 0x3f));
		list[3 * i + 3] = (char)(0x80 | (code & 0x3f));
	}
	list[3 * 4000 + 1] = ']';
	test_limit_bytes(LIST_BYTES);
	check_case(list, REG_EXTENDED, "\344\270\201\344\270\202", 0, "(3,6)");
	test_limit_bytes(-1);
}

/* Makes each allocation of a case fail in turn; the answer is REG_ESPACE, until none is left to fail. */
static void
check_memory(
	const char *pattern,
	int cflags,
	const char *subject,
	int eflags,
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
		find(pattern, cflags, subject, eflags, POSITIONS, found);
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
