/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the calculator's text (calculator/format.c and paste.c): the
 * answers and the items in each language, the reading of pasted texts, the
 * round trip through the clipboard's text and random bytes.
 *
 *   calculator-format-host-test
 */

#include "userland/desktop/calculator/format.h"
#include "userland/desktop/calculator/paste.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The random texts, their longest length and the generator's seed. */
#define TEST_RANDOM_COUNT	100000L
#define TEST_RANDOM_LENGTH	300U
#define TEST_RANDOM_SEED	520UL

/* The failures printed; more are only counted. */
#define TEST_PRINTED_MAX	30

/* The signs the expected texts are written with. */
#define TIMES	"\xc3\x97"
#define MINUS	"\xe2\x88\x92"
#define NARROW	"\xe2\x80\xaf"
#define UP0	"\xe2\x81\xb0"
#define UP1	"\xc2\xb9"
#define UP2	"\xc2\xb2"
#define UP3	"\xc2\xb3"
#define UP5	"\xe2\x81\xb5"
#define UP7	"\xe2\x81\xb7"
#define UP8	"\xe2\x81\xb8"
#define UPMINUS	"\xe2\x81\xbb"
#define ROOT	"\xe2\x88\x9a"
#define PI	"\xcf\x80"

/* One answer: the number's text, how it is written and the expected text. */
struct test_answer {
	const char *number;
	const char *language;
	enum calc_form form;
	int digits;
	const char *expected;
};

/* One pasted text and the written form it reads to, or NULL when it is not read. */
struct test_paste {
	const char *language;
	const char *text;
	const char *expected;
};

/* One expression whose clipboard text reads back to the expected written form. */
struct test_round {
	const char *written;
	const char *expected;
};

/*
 * The failures counted so far; the run fails when it is not zero.
 */
static int test_failures;

/*
 * The state of the random generator.
 */
static unsigned long test_random_state = TEST_RANDOM_SEED;

/*
 * The answers, shown in several languages and forms.
 */
static const struct test_answer test_answers[] = {
	{"1234567.891", "en", CALC_FORM_SHOWN, 15, "1,234,567.891"},
	{"1234567.891", "de", CALC_FORM_SHOWN, 15, "1.234.567,891"},
	{"1234567.891", "fr", CALC_FORM_SHOWN, 15, "1" NARROW "234" NARROW "567,891"},
	{"1234567.891", "ja_JP", CALC_FORM_SHOWN, 15, "1,234,567.891"},
	{"1234567.891", "es-ES", CALC_FORM_SHOWN, 15, "1.234.567,891"},
	{"1234567.891", "deu", CALC_FORM_SHOWN, 15, "1,234,567.891"},
	{"1234567.891", "zh", CALC_FORM_SHOWN, 15, "1,234,567.891"},
	{"1234567.891", "xx", CALC_FORM_SHOWN, 15, "1,234,567.891"},
	{"0.3333333333333333333333333333333333", "en", CALC_FORM_SHOWN, 15, "0.333333333333333"},
	{"0.3333333333333333333333333333333333", "de", CALC_FORM_SHOWN, 15, "0,333333333333333"},
	{"-5", "en", CALC_FORM_SHOWN, 15, MINUS "5"},
	{"-5", "de", CALC_FORM_SHOWN, 15, MINUS "5"},
	{"-5", "fr", CALC_FORM_SHOWN, 15, MINUS "5"},
	{"0", "en", CALC_FORM_SHOWN, 15, "0"},
	{"0", "de", CALC_FORM_SCIENTIFIC, 15, "0"},
	{"0", "fr", CALC_FORM_INLINE, 15, "0"},
	{"0", "en", CALC_FORM_COPY, 15, "0"},
	{"999999999999999", "en", CALC_FORM_SHOWN, 15, "999,999,999,999,999"},
	{"999999999999999", "de", CALC_FORM_SHOWN, 15, "999.999.999.999.999"},
	{"999999999999999.9", "en", CALC_FORM_SHOWN, 15, "1 " TIMES " 10" UP1 UP5},
	{"999999999999999.9", "de", CALC_FORM_SHOWN, 15, "1 " TIMES " 10" UP1 UP5},
	{"1.234e18", "en", CALC_FORM_SHOWN, 15, "1.234 " TIMES " 10" UP1 UP8},
	{"1.234e18", "de", CALC_FORM_SHOWN, 15, "1,234 " TIMES " 10" UP1 UP8},
	{"0.000001", "en", CALC_FORM_SHOWN, 15, "0.000001"},
	{"0.00000099", "en", CALC_FORM_SHOWN, 15, "9.9 " TIMES " 10" UPMINUS UP7},
	{"1.234e18", "en", CALC_FORM_INLINE, 15, "1.234E18"},
	{"-1.5e-9", "en", CALC_FORM_INLINE, 15, MINUS "1.5E" MINUS "9"},
	{"1.234e18", "de", CALC_FORM_INLINE, 15, "1,234E18"},
	{"1234567.891", "en", CALC_FORM_INLINE, 15, "1,234,567.891"},
	{"1234567.891", "de", CALC_FORM_INLINE, 15, "1.234.567,891"},
	{"1234", "en", CALC_FORM_SHOWN, 15, "1,234"},
	{"1.234e18", "en", CALC_FORM_COPY, 15, "1.234e18"},
	{"-1234.5", "en", CALC_FORM_COPY, 15, "-1234.5"},
	{"1.234e18", "de", CALC_FORM_COPY, 15, "1,234e18"},
	{"-1234.5", "de", CALC_FORM_COPY, 15, "-1234,5"},
	{"-1.5e-9", "en", CALC_FORM_COPY, 15, "-1.5e-9"},
	{"1234.5", "en", CALC_FORM_SCIENTIFIC, 6, "1.2345 " TIMES " 10" UP3},
	{"1234.5", "de", CALC_FORM_SCIENTIFIC, 6, "1,2345 " TIMES " 10" UP3},
	{"2.5", "en", CALC_FORM_SHOWN, 1, "3"},
	{"1e-9999", "en", CALC_FORM_SHOWN, 15, "1 " TIMES " 10" UPMINUS "\xe2\x81\xb9\xe2\x81\xb9\xe2\x81\xb9\xe2\x81\xb9"},
	{"1e10", "en", CALC_FORM_SHOWN, 15, "10,000,000,000"},
	{"1e100", "en", CALC_FORM_SHOWN, 15, "1 " TIMES " 10" UP1 UP0 UP0}
};

/*
 * The pasted texts.
 */
static const struct test_paste test_pastes[] = {
	{"en", "12.5 " TIMES " 4 + 10", "12.5*4+10"},
	{"en", "\xef\xbc\x91\xef\xbc\x92\xef\xbc\x8b\xef\xbc\x93", "12+3"},
	{"en", "2\xc2\xb7" "3", "2*3"},
	{"en", "6\xe2\x88\x95" "2", "6/2"},
	{"en", "1,234.5", "1234.5"},
	{"en", "1,234,567", "1234567"},
	{"en", "1,5", NULL},
	{"en", "12,34", NULL},
	{"en", "1,2345", NULL},
	{"en", "1234,567", NULL},
	{"en", "1.5,000", NULL},
	{"de", "1.234,5", "1234.5"},
	{"de", "3.14", NULL},
	{"de", ".5", NULL},
	{"fr", "1 234,5", "1234.5"},
	{"fr", "1\xc2\xa0" "234,5", "1234.5"},
	{"fr", "1" NARROW "234,5", "1234.5"},
	{"fr", "1\xe2\x80\x89" "234,5", "1234.5"},
	{"en", "1 234", "1234"},
	{"en", "12 345 678", "12345678"},
	{"en", "12 34", NULL},
	{"en", "12\n34", NULL},
	{"en", "1\n234", NULL},
	{"en", "2 .5", NULL},
	{"en", "1.5e10", "1.5E10"},
	{"en", "1.5E-3", "1.5E-3"},
	{"en", "1.5e" MINUS "3", "1.5E-3"},
	{"en", "1.5 " TIMES " 10" UP1 UP8, "1.5*10^18"},
	{"en", "2e", "2e"},
	{"en", "2e+1", "2E+1"},
	{"en", "2 e", "2e"},
	{"en", "1e2e3", NULL},
	{"en", "=12+3", "12+3"},
	{"en", "12+3=15", "12+3"},
	{"en", "12 + 3 =", "12+3"},
	{"en", "sin(30)", "sin(30)"},
	{"en", "SIN (30)", "sin(30)"},
	{"en", "asin(1)", "asin(1)"},
	{"en", "arcsin(1)", "asin(1)"},
	{"en", "sin" UPMINUS UP1 "(1)", "asin(1)"},
	{"en", "log2(8)", "log2(8)"},
	{"en", "log\xe2\x82\x82(8)", "log2(8)"},
	{"en", "lb(8)", "log2(8)"},
	{"en", "log10(5)", "log(5)"},
	{"en", ROOT "9", "sqrt(9)"},
	{"en", ROOT "(9)", "sqrt(9)"},
	{"en", "sqrt(9)", "sqrt(9)"},
	{"en", ROOT PI, "sqrt(p)"},
	{"en", ROOT "1,000", "sqrt(1000)"},
	{"en", UP3 ROOT "(8)", "cbrt(8)"},
	{"en", UP3 ROOT "8", "cbrt(8)"},
	{"en", ROOT "+", NULL},
	{"en", "pi", "p"},
	{"en", PI, "p"},
	{"en", "5" UP2, "5s"},
	{"en", "5" UP3, "5^3"},
	{"en", "2" UPMINUS UP3, "2^-3"},
	{"en", "2" UPMINUS, NULL},
	{"en", "+5", "5"},
	{"en", "5 + -3", "5+-3"},
	{"en", "3 x 4", "3*4"},
	{"en", "3x4", "3*4"},
	{"en", "6:2", "6/2"},
	{"en", "8 \xe2\x80\x93 1", "8-1"},
	{"en", "", NULL},
	{"en", "  \n ", NULL},
	{"en", "=", NULL},
	{"en", "hello", NULL},
	{"en", "5 +* 3", NULL},
	{"en", "1..2", NULL},
	{"en", "#", NULL},
	{"en", "sin 30", NULL},
	{"en", "1)", NULL},
	{"en", "pie", NULL},
	{"en", "5 - - 3", NULL},
	{"en", "\xc3", NULL},
	{"en", "\xc0\xaf", NULL},
	{"en", "\xed\xa0\x80", NULL},
	{"en", "1\x80", NULL}
};

/*
 * Expressions whose clipboard text reads back.
 */
static const struct test_round test_rounds[] = {
	{"1.5E3+2-3*4/5^6r7+(8)%+9!+2s+p+e", "1.5E3+2-3*4/5^6r7+(8)%+9!+2s+p+e"},
	{"sin(1)+cos(1)+tan(1)+asin(1)+acos(1)+atan(1)", "sin(1)+cos(1)+tan(1)+asin(1)+acos(1)+atan(1)"},
	{"sinh(1)+cosh(1)+tanh(1)+asinh(1)+acosh(1)+atanh(1)", "sinh(1)+cosh(1)+tanh(1)+asinh(1)+acosh(1)+atanh(1)"},
	{"ln(1)+log(1)+log2(1)+sqrt(1)+cbrt(1)+abs(1)", "ln(1)+log(1)+log2(1)+sqrt(1)+cbrt(1)+abs(1)"},
	{"-2*-3+1E-3+1E+3+3!!+2^-3+.5+5.", "-2*-3+1E-3+1E+3+3!!+2^-3+.5+5."},
	{"2ss+2e3+2.e3+esin(1)+ee+eabs(1)+5+-3", "2ss+2e3+2.e3+esin(1)+ee+eabs(1)+5+-3"},
	{"2scbrt(8)+1234567.5*p3", "2scbrt(8)+1234567.5*p3"},
	{"[2.5e0]+1", "2.5+1"},
	{"[-2e0]s", "(-2)s"},
	{"[-2e0]+1", "-2+1"},
	{"3*[-4e0]", "3*(-4)"},
	{"[-4e0]!", "(-4)!"},
	{"[-4e0]%", "(-4)%"},
	{"[-4e0]^2", "(-4)^2"},
	{"[-2e0]r8", "(-2)r8"},
	{"1E", "1"},
	{"1E-", "1"},
	{"2*1E+", "2*1"},
	{"[1.234e18]+1", "1.234E18+1"},
	{"[-1.5e-9]*2", "-1.5E-9*2"},
	{"[1.234567891e6]", "1234567.891"},
	{"[~3.333333333333333333333333333333333e-1]", "0.333333333333333"},
	{"[0]!", "0!"},
	{"[5e0]e", "5e"},
	{"[1e18]e", "1E18e"}
};

static void test_answer_table(void);
static void test_items(void);
static void test_paste_table(void);
static void test_round_trips(void);
static void test_random(void);
static void test_check_written(const char *what, const struct calc_expression *expression, const char *expected);
static unsigned test_random_below(unsigned limit);
static void test_fail(const char *what, const char *detail);

/*
 * Runs the tests.
 */
int
main(void)
{
	/* The tables, the round trips and the random bytes. */
	test_answer_table();
	test_items();
	test_paste_table();
	test_round_trips();
	test_random();

	/* The verdict. */
	if (test_failures != 0) {
		printf("calculator-format-host-test: FAIL (%d)\n", test_failures);
		return 1;
	}

	/* Succeeded: every case held. */
	printf("calculator-format-host-test: PASS\n");
	return 0;
}

/* Checks each answer's text. */
static void
test_answer_table(void)
{
	const struct test_answer *row;
	const struct calc_locale *locale;
	struct number number;
	enum number_status status;
	char text[CALC_ANSWER_ROOM];
	size_t length;
	size_t i;
	size_t size;
	int order;

	/* One row at a time. */
	for (i = 0; i < sizeof(test_answers) / sizeof(test_answers[0]); i++) {
		row = &test_answers[i];
		status = number_from_text(&number, row->number, strlen(row->number));
		if (status != NUMBER_OK) {
			test_fail("number", row->number);
			continue;
		}

		/* The locale of the row's language. */
		locale = calc_locale_of(row->language);
		length = calc_format_answer(&number, locale, row->form, row->digits, text, sizeof(text));
		order = strcmp(text, row->expected);
		size = strlen(text);
		if (order != 0 || length != size) {
			printf("%s %s: \"%s\", expected \"%s\"\n", row->number, row->language, text, row->expected);
			test_fail("answer", row->number);
		}
	}
}

/* Checks what the items are shown as. */
static void
test_items(void)
{
	static const char *const pieces[] = {
		"1", "2", ",3", "4", "5", ".", "5", " " TIMES " ", MINUS, "2", " + ", "sin(", "3", ")"
	};
	static const struct {
		const char *written;
		int index;
		const char *language;
		const char *expected;
	} items[] = {
		{"1E5", 1, "en", "E"},
		{"1.5", 1, "de", ","},
		{"1-2", 1, "en", " " MINUS " "},
		{"2*+3", 2, "en", "+"},
		{"1E-3", 2, "en", MINUS},
		{"-1", 0, "en", MINUS},
		{"6/2", 1, "en", " \xc3\xb7 "},
		{"2^3", 1, "en", "^"},
		{"3r8", 1, "en", "\xcb\xa3" ROOT},
		{"(1)", 0, "en", "("},
		{"5%", 1, "en", "%"},
		{"5!", 1, "en", "!"},
		{"5s", 1, "en", UP2},
		{"p", 0, "en", PI},
		{"e", 0, "en", "e"},
		{"sin(1", 0, "en", "sin("},
		{"cos(1", 0, "en", "cos("},
		{"tan(1", 0, "en", "tan("},
		{"asin(1", 0, "en", "sin" UPMINUS UP1 "("},
		{"acos(1", 0, "en", "cos" UPMINUS UP1 "("},
		{"atan(1", 0, "en", "tan" UPMINUS UP1 "("},
		{"sinh(1", 0, "en", "sinh("},
		{"cosh(1", 0, "en", "cosh("},
		{"tanh(1", 0, "en", "tanh("},
		{"asinh(1", 0, "en", "sinh" UPMINUS UP1 "("},
		{"acosh(1", 0, "en", "cosh" UPMINUS UP1 "("},
		{"atanh(1", 0, "en", "tanh" UPMINUS UP1 "("},
		{"ln(1", 0, "en", "ln("},
		{"log(1", 0, "en", "log("},
		{"log2(1", 0, "en", "log\xe2\x82\x82("},
		{"sqrt(1", 0, "en", ROOT "("},
		{"cbrt(1", 0, "en", UP3 ROOT "("},
		{"abs(1", 0, "en", "abs("},
		{"[2e0]", 0, "en", "2"},
		{"[-2e0]+1", 0, "en", MINUS "2"},
		{"[-2e0]^2", 0, "en", "(" MINUS "2)"},
		{"[-2e0]r8", 0, "en", "(" MINUS "2)"},
		{"1E", 1, "en", "E"},
		{"1*[-2e0]", 2, "en", "(" MINUS "2)"},
		{"[1234e0]", 0, "en", "1,234"},
		{"'x", 0, "en", "x"},
		{"1234567", 1, "de", ".2"},
		{"1234567", 2, "de", "3"},
		{"1234567", 4, "de", ".5"},
		{"1.2345", 4, "en", "4"},
		{"1E1234", 3, "en", "2"},
		{"1E+1234", 4, "en", "2"}
	};
	struct calc_expression expression;
	const struct calc_locale *locale;
	char text[CALC_ANSWER_ROOM];
	char whole[CALC_EXPRESSION_ROOM];
	const char *line;
	size_t i;
	size_t length;
	int taken;
	size_t size;
	int order;

	/* The line of the specification, item by item. */
	locale = calc_locale_of("en");
	calc_expression_clear(&expression);
	line = "12345.5*-2+sin(3)";
	taken = calc_expression_read(&expression, line, strlen(line));
	if (taken == 0 || expression.count != (int)(sizeof(pieces) / sizeof(pieces[0]))) {
		test_fail("items", line);
		return;
	}

	/* The line as its items make it, one after another. */
	whole[0] = '\0';
	for (i = 0; i < sizeof(pieces) / sizeof(pieces[0]); i++) {
		length = calc_format_item(&expression, (int)i, locale, text, sizeof(text));
		order = strcmp(text, pieces[i]);
		size = strlen(text);
		if (order != 0 || length != size)
			test_fail("item", pieces[i]);

		/* Puts it on the line. */
		strcat(whole, text);
	}

	/* The whole line. */
	order = strcmp(whole, "12,345.5 " TIMES " " MINUS "2 + sin(3)");
	if (order != 0)
		test_fail("line", whole);

	/* One item of each kind. */
	for (i = 0; i < sizeof(items) / sizeof(items[0]); i++) {
		calc_expression_clear(&expression);
		taken = calc_expression_read(&expression, items[i].written, strlen(items[i].written));
		if (taken == 0) {
			test_fail("read", items[i].written);
			continue;
		}

		/* The item in the row's language. */
		locale = calc_locale_of(items[i].language);
		calc_format_item(&expression, items[i].index, locale, text, sizeof(text));
		order = strcmp(text, items[i].expected);
		if (order != 0) {
			printf("%s [%d]: \"%s\", expected \"%s\"\n", items[i].written, items[i].index, text, items[i].expected);
			test_fail("kind", items[i].written);
		}
	}
}

/* Checks each pasted text. */
static void
test_paste_table(void)
{
	const struct test_paste *row;
	struct calc_expression expression;
	struct calc_expression before;
	const struct calc_locale *locale;
	static char long_text[CALC_PASTE_MAX + 2];
	size_t i;
	int taken;
	int order;

	/* One row at a time; a text not read leaves the expression alone. */
	for (i = 0; i < sizeof(test_pastes) / sizeof(test_pastes[0]); i++) {
		row = &test_pastes[i];
		calc_expression_clear(&expression);
		calc_expression_insert(&expression, CALC_DIGIT, 7U);
		before = expression;
		locale = calc_locale_of(row->language);
		taken = calc_paste_read(&expression, row->text, strlen(row->text), locale);
		if (row->expected == NULL) {
			order = memcmp(&expression, &before, sizeof(before));
			if (taken != 0 || order != 0) {
				printf("row %lu read: \"%s\"\n", (unsigned long)i, row->text);
				test_fail("paste refused", row->text);
			}

			/* Nothing more to check of a text refused. */
			continue;
		}

		/* A text that should read was read. */
		if (taken == 0) {
			test_fail("paste not read", row->text);
			continue;
		}

		/* The caret is at the end. */
		if (expression.caret != expression.count)
			test_fail("paste caret", row->text);

		/* The items are the ones expected. */
		test_check_written("paste", &expression, row->expected);
	}

	/* The longest text is taken; one byte more is not. */
	locale = calc_locale_of("en");
	memset(long_text, ' ', sizeof(long_text));
	long_text[0] = '1';
	calc_expression_clear(&expression);
	taken = calc_paste_read(&expression, long_text, CALC_PASTE_MAX, locale);
	if (taken == 0)
		test_fail("paste length", "4096");

	/* One byte more is not read. */
	taken = calc_paste_read(&expression, long_text, CALC_PASTE_MAX + 1U, locale);
	if (taken != 0)
		test_fail("paste length", "4097");

	/* More items than the expression holds. */
	memset(long_text, '1', 501);
	taken = calc_paste_read(&expression, long_text, 501U, locale);
	if (taken != 0)
		test_fail("paste items", "501");
}

/* Copies each expression in every language and reads it back. */
static void
test_round_trips(void)
{
	static const char *const languages[] = {"en", "ja", "de", "es", "fr", "zh"};
	const struct test_round *row;
	const struct calc_locale *locale;
	struct calc_expression expression;
	struct calc_expression read;
	char text[CALC_EXPRESSION_ROOM];
	size_t length;
	size_t i;
	size_t j;
	int taken;
	size_t size;

	/* Every row in every language. */
	for (j = 0; j < sizeof(languages) / sizeof(languages[0]); j++) {
		locale = calc_locale_of(languages[j]);
		for (i = 0; i < sizeof(test_rounds) / sizeof(test_rounds[0]); i++) {
			row = &test_rounds[i];
			calc_expression_clear(&expression);
			taken = calc_expression_read(&expression, row->written, strlen(row->written));
			if (taken == 0) {
				test_fail("round read", row->written);
				continue;
			}

			/* The text a copy gives. */
			length = calc_format_copy(&expression, locale, text, sizeof(text));
			size = strlen(text);
			if (length != size)
				test_fail("copy length", row->written);

			/* It reads back. */
			calc_expression_clear(&read);
			taken = calc_paste_read(&read, text, length, locale);
			if (taken == 0) {
				printf("%s: copied \"%s\" not read\n", languages[j], text);
				test_fail("round paste", row->written);
				continue;
			}

			/* To the same items. */
			test_check_written("round", &read, row->expected);
		}
	}
}

/* Reads random bytes; it always returns, and what is read is well formed. */
static void
test_random(void)
{
	static const char *const pieces[] = {
		"1", "23", "456", ".", ",", " ", "\n", "=", "+", "-", "*", "/", "^", "%", "!", "(", ")",
		"e", "E", "x", "pi", "sin", "log2", "lb", "sqrt", "cbrt", "abs", TIMES, MINUS, ROOT,
		PI, UP2, UP3, UPMINUS, NARROW, "\xef\xbc\x91", "\xcb\xa3", "\xe2\x82\x82", "\xc3"
	};
	static const char *const languages[] = {"en", "de", "fr"};
	const struct calc_locale *locale;
	struct calc_expression expression;
	char text[TEST_RANDOM_LENGTH + 8U];
	const char *piece;
	size_t length;
	size_t wanted;
	size_t size;
	unsigned below;
	long step;
	int taken;

	/* Half of the texts are bytes, half are pieces of expressions. */
	for (step = 0; step < TEST_RANDOM_COUNT; step++) {
		wanted = test_random_below(TEST_RANDOM_LENGTH + 1U);
		length = 0;
		while (length < wanted) {
			if ((step & 1L) == 0) {
				text[length] = (char)test_random_below(256U);
				length++;
				continue;
			}

			/* Or a piece of an expression. */
			below = test_random_below((unsigned)(sizeof(pieces) / sizeof(pieces[0])));
			piece = pieces[below];
			size = strlen(piece);
			if (length + size > wanted)
				break;

			/* Appended whole. */
			memcpy(text + length, piece, size);
			length += size;
		}

		/* Read in each language in turn. */
		locale = calc_locale_of(languages[step % 3L]);
		calc_expression_clear(&expression);
		taken = calc_paste_read(&expression, text, length, locale);
		if (taken != 0 && (expression.count < 1 || expression.count > CALC_ITEMS_MAX))
			test_fail("random", "count");
	}
}

/* Compares an expression's written form. */
static void
test_check_written(
	const char *what,
	const struct calc_expression *expression,
	const char *expected)
{
	char written[CALC_TEXT_ROOM];
	int order;

	/* The written form tells the items apart. */
	calc_expression_write(expression, written, sizeof(written));
	order = strcmp(written, expected);
	if (order != 0) {
		printf("%s: \"%s\", expected \"%s\"\n", what, written, expected);
		test_fail(what, expected);
	}
}

/* Gives a number below a limit from the generator. */
static unsigned
test_random_below(
	unsigned limit)
{
	/* A linear congruential step, keeping the upper bits. */
	test_random_state = (test_random_state * 1103515245UL + 12345UL) & 0xffffffffUL;

	/* Succeeded: a number under the limit. */
	return (unsigned)((test_random_state >> 8) % limit);
}

/* Counts a failure and prints the first ones. */
static void
test_fail(
	const char *what,
	const char *detail)
{
	/* Only the first few are printed. */
	test_failures++;
	if (test_failures <= TEST_PRINTED_MAX)
		printf("FAIL %s: %s\n", what, detail);
}
