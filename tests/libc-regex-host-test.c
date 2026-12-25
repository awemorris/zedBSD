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
#include <unistd.h>

/* The most positions a case compares. */
#define POSITIONS 10

/* The most bytes that the uses of a long list in brackets take in all. */
#define LIST_BYTES (64L * 1024 * 1024)

/* The longest the matches of the speed part may take in all, in seconds. */
#define SPEED_SECONDS 180

/*
 * The most bytes that the uses of a short pattern with many empty paths take in all.
 * A pattern of 64 branches takes about 1.4 MB to compile and match; keeping every path takes far more.
 */
#define PATH_BYTES (2L * 1024 * 1024)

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

	/* An assertion in a repetition with bounds does not have to hold when no round is needed. */
	{"x(,|$){0,3}y", ERE, "xy", 0, "(0,2)(-1,-1)"},
	{"x(^|,){0,2}y", ERE, "xy", 0, "(0,2)(-1,-1)"},
	{"x(,|\\>){0,2}y", ERE, "xy", 0, "(0,2)(-1,-1)"},
	{"($){0,3}", ERE, "aaa", 0, "(0,0)(-1,-1)"},
	{"($){0,2}a", ERE, "baa", 0, "(1,2)(-1,-1)"},
	{"x\\(^\\)\\{0,2\\}y", BRE, "xy", 0, "(0,2)(-1,-1)"},
	{"(a|$){0,3}b", ERE, "aab", 0, "(0,3)(1,2)"},
	{"(^|a){2}", ERE, "a", 0, "(0,1)(0,1)"},

	/* An empty path asks only for the assertions of the branches and rounds it takes. */
	{"a(^|$)", ERE, "a", 0, "(0,1)(1,1)"},
	{"(^)*b", ERE, "ab", 0, "(1,2)(-1,-1)"},
	{"$|a*", ERE, "ba", 0, "(0,0)"},
	{"($)?a", ERE, "ba", 0, "(1,2)(-1,-1)"},
	{"(^){0,2}", ERE, "b", 0, "(0,0)(0,0)"},
	{"(^|$){2}", ERE, "a", 0, "(0,0)(0,0)"},
	{"(($)|(^))a", ERE, "a", 0, "(0,1)(0,0)(-1,-1)(0,0)"},
	{"a(($)|(^)|())b", ERE, "ab", 0, "(0,2)(1,1)(-1,-1)(-1,-1)(1,1)"},
	{"(^){0,2}\\1", ERE, "b", 0, "(0,0)(0,0)"},
	{"(^| *)foo", ERE, "xfoo", 0, "(1,4)(1,1)"},
	{"foo($| *)bar", ERE, "foobar", 0, "(0,6)(3,3)"},
	{"[ac](^|$)", ERE, "c", 0, "(0,1)(1,1)"},

	/* An empty round of a question mark is preferred over none, also where another path has none. */
	{"a($)?", ERE, "a", 0, "(0,1)(1,1)"},
	{"a($|b)?", ERE, "a", 0, "(0,1)(1,1)"},
	{".($)?|.", ERE, "a", 0, "(0,1)(1,1)"},
	{"(a?)(\\1)?", ERE, "b", 0, "(0,0)(0,0)(0,0)"},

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

	/*
	 * Paths that meet at one place of the subject.  A later one adds nothing
	 * when an earlier one there had the same strings for the back references
	 * and had passed no empty back reference that it has not passed too.
	 */
	{"\\(.* \\)*\\(-L[^ ]*\\) \\(.* \\)*\\2 ", BRE, "a -Lx b -Lx c", 0, "(0,12)(0,2)(2,5)(6,8)"},
	{"\\(/[^/]*\\)\\(/.*\\)*\\1$", BRE, "/a/b/c/a", 0, "(0,8)(0,2)(2,6)"},
	{"()((a|)\\1(\\3b)?|a)*c", ERE, "abc", 0, "(0,3)(0,0)(1,2)(1,1)(1,2)"},
	{"()(a|(a|)\\1(\\3b)?)*c", ERE, "abc", 0, "(0,3)(0,0)(1,2)(1,1)(1,2)"},
	{"()(a|(|a)\\1(\\3b)?)*c", ERE, "ababbc", 0, "(0,6)(0,0)(4,5)(4,4)(4,5)"},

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

	/*
	 * A back reference reads what the group matched in the last round that
	 * counts: each round of an enclosing repetition clears the groups inside
	 * it, and a group that took no part has no string (XBD 9.3.6).
	 */
	{"\\(a\\(b\\)*\\)*\\2", BRE, "abab", 0, "none"},
	{"(a|(b))*c\\2", ERE, "bacb", 0, "none"},
	{"(a|(b))*c\\2", ERE, "bac", 0, "none"},
	{"\\(x\\(a\\)*\\)*-\\2$", BRE, "xax-a", 0, "none"},
	{"((ab?)c|d)*\\2$", ERE, "abcdab", 0, "none"},
	{"(((a)|b)*x)*\\3$", ERE, "abxbxa", 0, "none"},
	{"(b(a*)|c)*d\\2", ERE, "bacbcd", 0, "none"},
	{"((a|c)|b\\2)*x", ERE, "acbcx", 0, "(3,5)(3,4)(3,4)"},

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
	{"b|.?a?(bb)", ERE | REG_MINIMAL, "aabba", 0, "(0,4)(2,4)"},
	{"(b*)[ab]", ERE | REG_MINIMAL, "bbx", 0, "(0,1)(0,0)"},
	{"(a*).", ERE | REG_MINIMAL, "aab", 0, "(0,1)(0,0)"},
	{"([ab]{1,2}).", ERE | REG_MINIMAL, "abab", 0, "(0,2)(0,1)"},
	{".?(a|ab)", ERE | REG_MINIMAL, "xab", 0, "(0,3)(1,3)"},

	/* The leftmost match wins with it too, also where a later one ends first. */
	{"(b|.+ab)", ERE | REG_MINIMAL, "abaaba", 0, "(0,5)(0,5)"},
	{"\\(b\\|.\\{1,\\}ab\\)", BRE | REG_MINIMAL, "abaaba", 0, "(0,5)(0,5)"},
	{"a{2,3}b", ERE | REG_MINIMAL, "aaab", 0, "(0,4)"},
	{"b*(a|x)c|x", ERE | REG_MINIMAL, "bbxc", 0, "(0,4)(2,3)"},

	/* A word boundary: no character before the start or after the end is one of a word. */
	{"\\b", ERE, "", 0, "none"},
	{"\\b", ERE, " ", 0, "none"},
	{"\\b", ERE, "a", 0, "(0,0)"},
	{"\\B", ERE, "", 0, "(0,0)"},
	{"\\B", ERE, " ", 0, "(0,0)"},
	{"\\B", ERE, "a", 0, "none"},
	{"\\b$", ERE, "a ", 0, "none"},
	{"\\B$", ERE, "a ", 0, "(2,2)"},
	{" \\b", ERE, " ", 0, "none"},
	{" \\B", ERE, " ", 0, "(0,1)"},
	{"^\\B", ERE, " a", 0, "(0,0)"}
};

/* How many cases differed so far. */
static int failures;

int test_use_utf8(void);
long test_fail_after(long count);
void test_limit_bytes(long bytes);
int __zed_collate_symbol(void *locale, const char *name, size_t length, uint32_t *sequence, size_t *count);
int __zed_collate_equiv(void *locale, uint32_t character, uint32_t *out, size_t capacity);

/* Forward declarations. */
static void check_case(const char *pattern, int cflags, const char *subject, int eflags, const char *wanted);
static void find(const char *pattern, int cflags, const char *subject, int eflags, size_t count, char *text);
static void check_ranges(void);
static void check_range(const char *pattern, int cflags, const char *subject, regoff_t start, regoff_t end, int eflags, const char *wanted);
static void check_random(int patterns, int length, unsigned long seed);
static void check_long(void);
static void check_lists(void);
static void check_paths(void);
static void check_assertions(int first, int copies);
static void repeat(char *subject, const char *unit, size_t length);
static void check_positions(const char *pattern, int cflags, const char *subject, const char *wanted);
static void check_alternatives(int count);
static void check_speed(void);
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

	/* The parts of a subject that REG_STARTEND names. */
	check_ranges();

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
	check_paths();

	/* Back references that take exponential time unless paths are dropped. */
	check_speed();

	/* Memory that runs out is reported, and nothing is lost. */
	check_memory("((a|ab)(c|bcd)(d*)){1,3}", ERE, "abcdabcd", 0, "(0,8)(4,8)(4,6)(6,7)(7,8)");
	check_memory("\\(a*\\)\\(b*\\)\\1", BRE, "aabaa", 0, "(0,5)(0,2)(2,3)");
	check_memory("(a*)b", ERE, "aab", REG_STARTEND, "(0,3)(0,2)");
	check_memory("a(($)|(^)|())b", ERE, "ab", 0, "(0,2)(1,1)(-1,-1)(-1,-1)(1,1)");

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

/*
 * Matches parts of subjects.  With REG_NOTBOL the character before a part
 * decides whether it starts a word, as inside a line; without it the part
 * starts as a line does.
 */
static void
check_ranges(void)
{
	/* A part that starts inside a word. */
	check_range("\\<b", ERE, "ab", 1, 2, REG_NOTBOL, "none");
	check_range("\\Bb", ERE, "ab", 1, 2, REG_NOTBOL, "(1,2)");
	check_range("\\<b", ERE, "ab", 1, 2, 0, "(1,2)");

	/* The character before is one of several bytes. */
	check_range("\\<b", ERE, "\303\251b", 2, 3, REG_NOTBOL, "none");

	/* A newline before is where a line starts, when the lines are asked for. */
	check_range("^b", ERE | REG_NEWLINE, "a\nb", 2, 3, REG_NOTBOL, "(2,3)");
	check_range("^b", ERE, "a\nb", 2, 3, REG_NOTBOL, "none");

	/* A byte that begins no character matches nothing, and hides nothing after it. */
	check_range("b", ERE, "a\377b", 0, 3, 0, "(2,3)");
	check_range("^.*", ERE, "a\377b", 0, 3, 0, "(0,1)");
	check_range("[^a]", ERE, "\377", 0, 1, 0, "none");
	check_range("(b)\\1", ERE, "\303bb", 0, 3, 0, "(1,3)");
	check_range("b", ERE, "\346\274b", 0, 3, 0, "(2,3)");
	check_range("\\<b", ERE, "\303\251\251b", 3, 4, REG_NOTBOL, "(3,4)");

	/* The transition after an empty back reference reads no character. */
	check_range("\\(x*\\)\\1b", 0, "\377b", 0, 2, 0, "(1,2)");
	check_range("\\(x*\\)y*\\1b", 0, "a\377b", 0, 3, 0, "(2,3)");
	check_range("\\(x*\\)\\1b", 0, "caf\351b", 0, 5, 0, "(4,5)");

	/* U+FFFF is a character like any other. */
	check_range(".", ERE, "\357\277\277", 0, 3, 0, "(0,3)");

	/* A part that ends before the subject does. */
	check_range("b$", ERE, "abc", 0, 2, 0, "(1,2)");
}

/* Compares the whole match of a part of a subject, given with REG_STARTEND. */
static void
check_range(
	const char *pattern,
	int cflags,
	const char *subject,
	regoff_t start,
	regoff_t end,
	int eflags,
	const char *wanted)
{
	regex_t compiled;
	regmatch_t match[1];
	char found[64];
	int error;

	/* Compiles the pattern. */
	error = regcomp(&compiled, pattern, cflags);
	if (error != 0) {
		printf("FAIL: %s: regcomp error %d\n", pattern, error);
		failures++;
		return;
	}

	/* Searches the part alone. */
	match[0].rm_so = start;
	match[0].rm_eo = end;
	error = regexec(&compiled, subject, 1, match, eflags | REG_STARTEND);
	if (error == REG_NOMATCH) {
		strcpy(found, "none");
	} else if (error != 0) {
		sprintf(found, "regexec error %d", error);
	} else {
		sprintf(found, "(%ld,%ld)", (long)match[0].rm_so, (long)match[0].rm_eo);
	}

	/* The positions count from the start of the subject. */
	if (strcmp(found, wanted) != 0) {
		printf("FAIL: %s on [%ld,%ld] of \"%s\": found %s, wanted %s\n", pattern, (long)start, (long)end, subject, found, wanted);
		failures++;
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

/* Uses patterns whose items have two empty paths each; the paths through all of them must not be kept one by one. */
static void
check_paths(void)
{
	/* Copies on the left, copies on the right, and a chain. */
	test_limit_bytes(PATH_BYTES);
	check_case("($|a*){20}", ERE, "aa", 0, "(0,2)(2,2)");
	test_limit_bytes(PATH_BYTES);
	check_case("((^)?x?){0,20}", ERE, "xx", 0, "(0,2)(1,2)(-1,-1)");
	test_limit_bytes(PATH_BYTES);
	check_case("x(^|a*)(^|a*)(^|a*)(^|a*)(^|a*)(^|a*)(^|a*)(^|a*)(^|a*)(^|a*)(^|a*)(^|a*)(^|a*)(^|a*)(^|a*)(^|a*)", ERE | REG_NOSUB, "xa", 0, "");

	/* The branch that asks for nothing comes first, so those after it are of no use. */
	test_limit_bytes(PATH_BYTES);
	check_assertions(0, 8);
	test_limit_bytes(-1);
}

/*
 * Matches a repetition of an alternation that has a branch for each set of the
 * six assertions: from the set first (0 for none of them, 63 for all) on to the
 * other end, up to so many copies of it.
 */
static void
check_assertions(
	int first,
	int copies)
{
	static const char *const assertions[] = {"^", "$", "\\<", "\\>", "\\b", "\\B"};
	char pattern[1024];
	size_t used;
	int set;
	int i;
	int bit;

	/* Writes the branches; a set always comes on the same side of those it holds. */
	strcpy(pattern, "(a?(");
	used = strlen(pattern);
	for (i = 0; i < 64; i++) {
		set = first ^ i;

		/* Separates the branch from the one before. */
		if (i != 0)
			pattern[used++] = '|';

		/* Writes the assertions of the set. */
		for (bit = 0; bit < 6; bit++) {
			if ((set >> bit & 1) == 0)
				continue;
			strcpy(pattern + used, assertions[bit]);
			used += strlen(assertions[bit]);
		}
	}
	sprintf(pattern + used, ")b?){0,%d}", copies);

	/* The first round takes both characters. */
	check_positions(pattern, ERE, "ab ab", "(0,2)(0,2)(1,1)");
}

/* Writes a subject of so many characters that repeats unit. */
static void
repeat(
	char *subject,
	const char *unit,
	size_t length)
{
	size_t size;
	size_t i;

	size = strlen(unit);
	for (i = 0; i < length; i++)
		subject[i] = unit[i % size];
	subject[length] = '\0';
}

/* Compares the positions of one match, with all of them asked for. */
static void
check_positions(
	const char *pattern,
	int cflags,
	const char *subject,
	const char *wanted)
{
	char found[512];

	find(pattern, cflags, subject, 0, POSITIONS, found);
	if (strcmp(found, wanted) != 0) {
		printf("FAIL: %.40s on \"%.40s\": found %s, wanted %s\n", pattern, subject, found, wanted);
		failures++;
	}
}

/* Matches a line of repeated words with many branches that have a back reference. */
static void
check_alternatives(
	int count)
{
	static char pattern[65536];
	static char subject[7000];
	size_t used;
	int i;

	strcpy(pattern, "()(");
	used = strlen(pattern);
	for (i = 0; i < count; i++) {
		sprintf(pattern + used, "%sw%dx*\\1", i == 0 ? "" : "|", i);
		used += strlen(pattern + used);
	}
	strcpy(pattern + used, ")Z");

	repeat(subject, "w1xxxx ", 900 * 7);
	check_positions(pattern, ERE, subject, "none");
}

/*
 * Matches that end only when the matcher drops the paths that add nothing, and
 * one that needs many transitions: each takes far longer than the time allowed
 * otherwise.  Only the answers are judged, not the times.
 */
static void
check_speed(void)
{
	static const char link[] =
	    "-L/usr/lib/x86_64 -L/opt/foo/lib -lfoo -lbar -L/usr/local/lib -Wl,-rpath,/usr/lib ";
	static const char words[] = "\\(.* \\)*\\(-L[^ ]*\\) \\(.* \\)*\\2 ";
	static const char path[] = "\\(/[^/]*\\)\\(/.*\\)*\\1$";
	static char subject[1001];

	alarm(SPEED_SECONDS);

	/* A link line of a build, where the same directory comes twice. */
	repeat(subject, link, 1000);
	check_positions(words, BRE, subject, "(0,964)(0,865)(865,881)(882,947)");
	check_positions("\\(.* \\)*\\(-L[^ ]*\\) \\(.* \\)*\\2 x", BRE, subject, "none");

	/* A path that ends as it has a part before. */
	repeat(subject, "/usr/lib/a/b/../c", 80);
	check_positions(path, BRE, subject, "(10,80)(10,12)(12,78)");
	repeat(subject, "/usr/lib/a/b/../c", 1000);
	check_positions(path, BRE, subject, "none");

	/* Patterns made to leave many ways to one place. */
	check_positions("(a?)*(a?b|\\1?\\1a*|\\1.\\1*)*a*", ERE, "abababab", "(0,8)(0,1)(6,8)");
	check_positions("()\\1{0,2}{2}{0,2}{0,2}{0,2}", ERE, "a", "(0,0)(0,0)");
	check_positions("((\\<|\\b|^)[a-z]*(\\>|\\b|$)[ ,]?)*\\1Z", ERE, "ab ab ab ab ab ab ab ab ab ab ", "none");
	check_positions("(\\B)\\1{2,3}{2,3}{0,2}{2,3}\\B?*(([1aA]))", ERE, "aA", "(1,2)(1,1)(1,2)(1,2)");
	check_positions("()\\1\\1?{2}{2}{2}{2,3}|", ERE, "bb", "(0,0)(0,0)");

	/* The branch that asks for the most comes first, so each of the 64 is of use. */
	check_assertions(63, 24);

	/* Many branches, each with a back reference. */
	check_alternatives(400);
	check_alternatives(4000);

	alarm(0);
}

/*
 * Makes each allocation of a case fail in turn, until none is left to fail.
 * The answer is REG_ESPACE, or the right one where the matcher can do without
 * what it asked for.
 */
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
	long left;
	long without;
	long i;

	/* The two forms of the error. */
	sprintf(espace_compile, "regcomp error %d", REG_ESPACE);
	sprintf(espace_match, "regexec error %d", REG_ESPACE);

	/* Lets one more allocation succeed each time. */
	without = 0;
	for (i = 0; i < 100000; i++) {
		test_fail_after(i);
		find(pattern, cflags, subject, eflags, POSITIONS, found);
		left = test_fail_after(-1);

		differs = strcmp(found, wanted);
		if (differs != 0 && (left >= 0 || (strcmp(found, espace_compile) != 0 && strcmp(found, espace_match) != 0))) {
			printf("FAIL: %s with allocation %ld failing: %s\n", pattern, i, found);
			failures++;
			return;
		}

		/* No allocation was left to fail. */
		if (left >= 0)
			break;
		if (differs == 0)
			without++;
	}
	printf("memory: %s, %ld allocations, %ld done without\n", pattern, i, without);
}
