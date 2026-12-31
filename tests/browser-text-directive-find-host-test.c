/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The C checks of tests/browser-text-directive-find-host-test.sh: the reading
 * of text directives (their forms, valid and not) and the looking for them in
 * a text, without a document.  In the texts below '|' is where a block parts
 * the text.  The values expected are worked out from the Text Fragments draft
 * and the rules of word bounds, not from what the engine printed.
 */

#include "page/text-directive.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

/* Prints one check's outcome and counts a failure. */
static void
check(
	int good,
	const char *what,
	const char *detail)
{
	/* One line per check. */
	if (good) {
		printf("PASS: %s (%s)\n", what, detail);
	} else {
		printf("FAIL: %s (%s)\n", what, detail);
		failures++;
	}
}

/* Writes a term as UTF-8 text, "-" when it is not given. */
static void
term_text(
	const struct wb_units *units,
	char *out,
	size_t room)
{
	struct wb_buffer utf8;
	size_t length;
	int error;

	if (units->length == 0U) {
		snprintf(out, room, "-");
		return;
	}
	wb_buffer_init(&utf8);
	error = wb_units_to_utf8(units->data, units->length, &utf8);
	if (error != 0)
		exit(2);
	length = utf8.length < room - 1U ? utf8.length : room - 1U;
	memcpy(out, utf8.data, length);
	out[length] = '\0';
	wb_buffer_release(&utf8);
}

/* Reads a directive value and compares what it holds, each directive as "prefix/start/end/suffix;". */
static void
parse_case(
	const char *value,
	const char *expected)
{
	struct wb_vector directives;
	const struct text_directive *directive;
	char got[512];
	char terms[4][64];
	size_t length;
	size_t index;
	int error;

	wb_vector_init(&directives, sizeof(struct text_directive));
	error = text_directives_parse(value, &directives);
	if (error != 0)
		exit(2);
	got[0] = '\0';
	length = 0;
	for (index = 0; index < directives.count; index++) {
		directive = wb_vector_at(&directives, index);
		term_text(&directive->prefix, terms[0], sizeof(terms[0]));
		term_text(&directive->start, terms[1], sizeof(terms[1]));
		term_text(&directive->end, terms[2], sizeof(terms[2]));
		term_text(&directive->suffix, terms[3], sizeof(terms[3]));
		length += (size_t)snprintf(got + length, sizeof(got) - length, "%s/%s/%s/%s;", terms[0], terms[1], terms[2], terms[3]);
	}
	text_directives_release(&directives);
	error = strcmp(got, expected);
	check(error == 0, "parse", value);
	if (error != 0)
		printf("  got %s, expected %s\n", got, expected);
}

/* Looks a directive value up in a text and compares the spans found, each as "from-to;". */
static void
match_case(
	const char *text,
	const char *value,
	const char *expected)
{
	struct wb_units units;
	struct wb_vector directives;
	struct wb_vector spans;
	const struct text_directive_span *span;
	char got[256];
	char detail[256];
	size_t length;
	size_t index;
	int error;

	wb_units_init(&units);
	error = wb_utf8_to_units((const unsigned char *)text, strlen(text), &units);
	if (error != 0)
		exit(2);
	for (index = 0; index < units.length; index++) {
		if (units.data[index] == '|')
			units.data[index] = 0;
	}
	wb_vector_init(&directives, sizeof(struct text_directive));
	wb_vector_init(&spans, sizeof(struct text_directive_span));
	error = text_directives_parse(value, &directives);
	if (error == 0)
		error = text_directives_match(&units, &directives, &spans);
	if (error != 0)
		exit(2);
	got[0] = '\0';
	length = 0;
	for (index = 0; index < spans.count; index++) {
		span = wb_vector_at(&spans, index);
		length += (size_t)snprintf(got + length, sizeof(got) - length, "%u-%u;", span->from, span->to);
	}
	wb_vector_release(&spans);
	text_directives_release(&directives);
	wb_units_release(&units);
	snprintf(detail, sizeof(detail), "%s in \"%s\"", value, text);
	error = strcmp(got, expected);
	check(error == 0, "match", detail);
	if (error != 0)
		printf("  got %s, expected %s\n", got, expected);
}

/* The forms of a directive that are kept and left out. */
static void
check_parse(void)
{
	parse_case("text=a", "-/a/-/-;");
	parse_case("text=a,b", "-/a/b/-;");
	parse_case("text=p-,a", "p/a/-/-;");
	parse_case("text=a,-s", "-/a/-/s;");
	parse_case("text=p-,a,b,-s", "p/a/b/s;");
	parse_case("text=a,b,c", "");
	parse_case("text=p-", "");
	parse_case("text=-s", "");
	parse_case("text=", "");
	parse_case("text=a,,b", "");
	parse_case("text=a-b", "-/a-b/-/-;");
	parse_case("text=-", "");
	parse_case("text=a--,b", "a-/b/-/-;");
	parse_case("text=a,--b", "-/a/-/-b;");
	parse_case("text=a,b,c,d,e", "");
	parse_case("text=%2D", "-/-/-/-;");
	parse_case("text=a%2Cb", "-/a,b/-/-;");
	parse_case("text=%E6%9D%B1%zz", "-/\346\235\261%zz/-/-;");
	parse_case("text=%FF", "-/\357\277\275/-/-;");
	parse_case("foo&text=a&text=b&TEXT=c&text", "-/a/-/-;-/b/-/-;");
}

/* Where terms are found, word bounds and the order of the places. */
static void
check_match(void)
{
	match_case("the cat sat", "text=cat", "4-7;");
	match_case("the cat sat", "text=ca", "");
	match_case("the cat sat", "text=at", "");
	match_case("the cat sat", "text=sat&text=cat", "8-11;4-7;");
	match_case("foo foo bar", "text=foo-,bar", "8-11;");
	match_case("aaab", "text=a,-b", "");
	match_case("aaab", "text=a-,b", "");
	match_case("foo|bar", "text=foo-,bar", "4-7;");
	match_case("foo|bar", "text=foo,-bar", "0-3;");
	match_case("foo|bar", "text=foo%20bar", "");
	match_case("foo|bar", "text=foo,bar", "0-7;");
	match_case("start x end y end z", "text=start,end,-z", "0-17;");
	match_case("start x end y end z", "text=start,end", "0-11;");
	match_case("aa bb aa", "text=bb,aa", "3-8;");
	match_case("see foo-bar now", "text=foo-bar", "4-11;");
	match_case("PASS\302\240|x", "text=PASS%20", "0-5;");
	match_case("PASS\302\240y", "text=PASS%20", "0-5;");
	match_case("PASS y", "text=PASS%20", "0-5;");
	match_case("x aa aa aa y", "text=aa%20aa-,y", "11-12;");
	match_case("Cr\303\250me Br\303\273l\303\251e", "text=creme%20brulee", "0-12;");
	match_case("information", "text=form", "");

	/* Japanese: ideographs and hiragana part anywhere between two of them; the scripts part where they meet. */
	match_case("\346\235\261\344\272\254\351\203\275\343\201\256\345\244\251\346\260\227\344\272\210\345\240\261",
	    "text=%E5%A4%A9%E6%B0%97", "4-6;");
	match_case("\346\235\261\344\272\254\351\203\275\343\201\256\345\244\251\346\260\227\344\272\210\345\240\261",
	    "text=%E4%BA%88%E5%A0%B1", "6-8;");
	match_case("\343\201\223\343\202\214\343\201\257\343\201\273\343\202\223\343\201\247\343\201\231",
	    "text=%E3%81%BB%E3%82%93", "3-5;");

	/* Katakana words stay whole, and no word parts before an iteration mark. */
	match_case("\343\202\263\343\203\263\343\203\224\343\203\245\343\203\274\343\202\277",
	    "text=%E3%83%94%E3%83%A5%E3%83%BC", "");
	match_case("\344\272\272\343\200\205\343\201\256\345\243\260", "text=%E4%BA%BA", "");
	match_case("\344\272\272\343\200\205\343\201\256\345\243\260", "text=%E4%BA%BA%E3%80%85", "0-2;");
}

/* Runs the checks. */
int
main(void)
{
	check_parse();
	check_match();
	if (failures != 0) {
		printf("%d failed\n", failures);
		return 1;
	}
	printf("all C checks passed\n");
	return 0;
}
