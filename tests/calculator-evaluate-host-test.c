/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the calculator's evaluation (calculator/evaluate.c): a table of
 * expressions with their answers to 15 digits, the depth limit and a long run
 * of random arithmetic.  The expected answers were worked out apart from the
 * calculator.
 *
 *   calculator-evaluate-host-test
 */

#include "userland/desktop/calculator/evaluate.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The digits the answers are compared at. */
#define TEST_SHOWN_DIGITS	15

/* The random expressions, the seed of their generator and the least that must work out. */
#define TEST_RANDOM_COUNT	20000L
#define TEST_RANDOM_SEED	519UL
#define TEST_RANDOM_OK_MIN	5000L

/* The failures printed; more are only counted. */
#define TEST_PRINTED_MAX	20

/*
 * One row of the table: the expression's written form, the angle unit, the
 * status and, for CALC_OK, the answer without the mark of an inexact one.
 */
struct test_case {
	const char *text;
	enum number_angle unit;
	enum calc_status status;
	const char *value;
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
 * The table.
 */
static const struct test_case test_cases[] = {
	/* Strength and direction of the operators. */
	{"1+2*3", NUMBER_DEGREES, CALC_OK, "7e0"},
	{"2^3^2", NUMBER_DEGREES, CALC_OK, "5.12e2"},
	{"-2s", NUMBER_DEGREES, CALC_OK, "-4e0"},
	{"-2^2", NUMBER_DEGREES, CALC_OK, "-4e0"},
	{"2^-2", NUMBER_DEGREES, CALC_OK, "2.5e-1"},

	/* The multiplication left out is as strong as a written one. */
	{"1/2p", NUMBER_DEGREES, CALC_OK, "1.5707963267949e0"},
	{"3(4+1)", NUMBER_DEGREES, CALC_OK, "1.5e1"},
	{"8/2(2+2)", NUMBER_DEGREES, CALC_OK, "1.6e1"},
	{"sqrt(9)4", NUMBER_DEGREES, CALC_OK, "1.2e1"},

	/* Percent. */
	{"100+10%", NUMBER_DEGREES, CALC_OK, "1.1e2"},
	{"100-10%", NUMBER_DEGREES, CALC_OK, "9e1"},
	{"100+10%+10%", NUMBER_DEGREES, CALC_OK, "1.21e2"},
	{"100+-10%", NUMBER_DEGREES, CALC_OK, "9e1"},
	{"100*10%", NUMBER_DEGREES, CALC_OK, "1e1"},
	{"100+2*10%", NUMBER_DEGREES, CALC_OK, "1.002e2"},
	{"100+(10%)", NUMBER_DEGREES, CALC_OK, "1.001e2"},
	{"100+-(10%)", NUMBER_DEGREES, CALC_OK, "9.99e1"},
	{"100+10%*2", NUMBER_DEGREES, CALC_OK, "1.002e2"},
	{"50%", NUMBER_DEGREES, CALC_OK, "5e-1"},
	{"100+5%%", NUMBER_DEGREES, CALC_OK, "1.0005e2"},
	{"10%5", NUMBER_DEGREES, CALC_OK, "5e-1"},
	{"10%^2", NUMBER_DEGREES, CALC_OK, "1e-2"},
	{"100+10%^2", NUMBER_DEGREES, CALC_OK, "1.0001e2"},
	{"100+5%s", NUMBER_DEGREES, CALC_OK, "1.000025e2"},

	/* Factorials, roots and numbers. */
	{"3!!", NUMBER_DEGREES, CALC_OK, "7.2e2"},
	{"2^3!", NUMBER_DEGREES, CALC_OK, "6.4e1"},
	{"5!", NUMBER_DEGREES, CALC_OK, "1.2e2"},
	{"3r8", NUMBER_DEGREES, CALC_OK, "2e0"},
	{"1E3+1", NUMBER_DEGREES, CALC_OK, "1.001e3"},
	{"1E-2*100", NUMBER_DEGREES, CALC_OK, "1e0"},
	{"1E+2", NUMBER_DEGREES, CALC_OK, "1e2"},
	{"5.", NUMBER_DEGREES, CALC_OK, "5e0"},
	{".5", NUMBER_DEGREES, CALC_OK, "5e-1"},
	{"--5", NUMBER_DEGREES, CALC_OK, "5e0"},
	{"5--3", NUMBER_DEGREES, CALC_OK, "8e0"},
	{"2*-3", NUMBER_DEGREES, CALC_OK, "-6e0"},
	{"2*(3+4", NUMBER_DEGREES, CALC_OK, "1.4e1"},
	{"e^2", NUMBER_DEGREES, CALC_OK, "7.38905609893065e0"},
	{"1/3*3", NUMBER_DEGREES, CALC_OK, "1e0"},
	{"1/3", NUMBER_DEGREES, CALC_OK, "3.33333333333333e-1"},
	{"sqrt(2)*sqrt(2)-2", NUMBER_DEGREES, CALC_OK, "0"},
	{"2^0.5", NUMBER_DEGREES, CALC_OK, "1.4142135623731e0"},
	{"ps", NUMBER_DEGREES, CALC_OK, "9.86960440108936e0"},
	{"p", NUMBER_DEGREES, CALC_OK, "3.14159265358979e0"},
	{"e", NUMBER_DEGREES, CALC_OK, "2.71828182845905e0"},
	{"[2.5e0]*2", NUMBER_DEGREES, CALC_OK, "5e0"},
	{"[1e0]3", NUMBER_DEGREES, CALC_OK, "3e0"},

	/* Every function, in degrees and in radians. */
	{"sin(30", NUMBER_DEGREES, CALC_OK, "5e-1"},
	{"cos(60)", NUMBER_DEGREES, CALC_OK, "5e-1"},
	{"tan(45)", NUMBER_DEGREES, CALC_OK, "1e0"},
	{"asin(0.5)", NUMBER_DEGREES, CALC_OK, "3e1"},
	{"acos(0.5)", NUMBER_DEGREES, CALC_OK, "6e1"},
	{"atan(1)", NUMBER_DEGREES, CALC_OK, "4.5e1"},
	{"sin(1)", NUMBER_RADIANS, CALC_OK, "8.41470984807897e-1"},
	{"cos(1)", NUMBER_RADIANS, CALC_OK, "5.4030230586814e-1"},
	{"tan(1)", NUMBER_RADIANS, CALC_OK, "1.5574077246549e0"},
	{"asin(0.5)", NUMBER_RADIANS, CALC_OK, "5.23598775598299e-1"},
	{"acos(0.5)", NUMBER_RADIANS, CALC_OK, "1.0471975511966e0"},
	{"atan(1)", NUMBER_RADIANS, CALC_OK, "7.85398163397448e-1"},
	{"sin(30)", NUMBER_RADIANS, CALC_OK, "-9.88031624092862e-1"},
	{"sinh(1)", NUMBER_DEGREES, CALC_OK, "1.1752011936438e0"},
	{"cosh(1)", NUMBER_DEGREES, CALC_OK, "1.54308063481524e0"},
	{"tanh(1)", NUMBER_DEGREES, CALC_OK, "7.61594155955765e-1"},
	{"asinh(1)", NUMBER_DEGREES, CALC_OK, "8.81373587019543e-1"},
	{"acosh(2)", NUMBER_DEGREES, CALC_OK, "1.31695789692482e0"},
	{"atanh(0.5)", NUMBER_DEGREES, CALC_OK, "5.49306144334055e-1"},
	{"ln(10)", NUMBER_DEGREES, CALC_OK, "2.30258509299405e0"},
	{"log(1000)", NUMBER_DEGREES, CALC_OK, "3e0"},
	{"log2(8)", NUMBER_DEGREES, CALC_OK, "3e0"},
	{"sqrt(2)", NUMBER_DEGREES, CALC_OK, "1.4142135623731e0"},
	{"cbrt(27)", NUMBER_DEGREES, CALC_OK, "3e0"},
	{"abs(-3.5)", NUMBER_DEGREES, CALC_OK, "3.5e0"},

	/* Not finished. */
	{"", NUMBER_DEGREES, CALC_UNFINISHED, NULL},
	{"-", NUMBER_DEGREES, CALC_UNFINISHED, NULL},
	{"1+", NUMBER_DEGREES, CALC_UNFINISHED, NULL},
	{"5*", NUMBER_DEGREES, CALC_UNFINISHED, NULL},
	{"(", NUMBER_DEGREES, CALC_UNFINISHED, NULL},
	{")1", NUMBER_DEGREES, CALC_UNFINISHED, NULL},
	{"1)", NUMBER_DEGREES, CALC_UNFINISHED, NULL},
	{"1.2.3", NUMBER_DEGREES, CALC_UNFINISHED, NULL},
	{".", NUMBER_DEGREES, CALC_UNFINISHED, NULL},
	{"1E", NUMBER_DEGREES, CALC_UNFINISHED, NULL},
	{"1E+", NUMBER_DEGREES, CALC_UNFINISHED, NULL},
	{"E5", NUMBER_DEGREES, CALC_UNFINISHED, NULL},
	{"2^", NUMBER_DEGREES, CALC_UNFINISHED, NULL},
	{"sin(", NUMBER_DEGREES, CALC_UNFINISHED, NULL},
	{"'s'i'n", NUMBER_DEGREES, CALC_UNFINISHED, NULL},
	{"(1'a)", NUMBER_DEGREES, CALC_UNFINISHED, NULL},
	{"1/0+(", NUMBER_DEGREES, CALC_UNFINISHED, NULL},
	{"1/0+1.2.3", NUMBER_DEGREES, CALC_UNFINISHED, NULL},

	/* No answer, the first failure told. */
	{"1/0", NUMBER_DEGREES, CALC_DIVIDE_BY_ZERO, NULL},
	{"sqrt(-1)", NUMBER_DEGREES, CALC_NOT_REAL, NULL},
	{"9E9999*2", NUMBER_DEGREES, CALC_TOO_LARGE, NULL},
	{"1E99999", NUMBER_DEGREES, CALC_TOO_LARGE, NULL},
	{"tan(90", NUMBER_DEGREES, CALC_NOT_DEFINED, NULL},
	{"0^0", NUMBER_DEGREES, CALC_NOT_DEFINED, NULL},
	{"1/0+sqrt(-1)", NUMBER_DEGREES, CALC_DIVIDE_BY_ZERO, NULL},
	{"100+1/0%", NUMBER_DEGREES, CALC_DIVIDE_BY_ZERO, NULL}
};

static void test_table(void);
static void test_case_one(const char *text, enum number_angle unit, enum calc_status status, const char *value);
static void test_depth(void);
static void test_random(void);
static void test_random_expression(struct calc_expression *expression);
static void test_shape(const struct number *number, long step);
static unsigned test_random_below(unsigned limit);
static void test_fail(const char *what, const char *detail);

/*
 * Runs the tests.
 */
int
main(void)
{
	/* The table, the depth limit and the random run. */
	test_table();
	test_depth();
	test_random();

	/* The verdict. */
	if (test_failures != 0) {
		printf("calculator-evaluate-host-test: FAIL (%d)\n", test_failures);
		return 1;
	}

	/* Succeeded: every case held. */
	printf("calculator-evaluate-host-test: PASS\n");
	return 0;
}

/* Runs every row of the table. */
static void
test_table(void)
{
	size_t i;

	/* One row at a time. */
	for (i = 0; i < sizeof(test_cases) / sizeof(test_cases[0]); i++)
		test_case_one(test_cases[i].text, test_cases[i].unit, test_cases[i].status, test_cases[i].value);
}

/* Works one written expression out and compares. */
static void
test_case_one(
	const char *text,
	enum number_angle unit,
	enum calc_status status,
	const char *value)
{
	struct calc_expression expression;
	struct number answer;
	struct number shown;
	enum calc_status got;
	char written[NUMBER_TEXT_ROOM];
	const char *plain;
	int taken;
	int order;

	/* Reads the expression. */
	calc_expression_clear(&expression);
	taken = calc_expression_read(&expression, text, strlen(text));
	if (taken == 0) {
		test_fail("read", text);
		return;
	}

	/* Works it out; the answer is left alone unless it came to one. */
	number_from_integer(&answer, 12345L);
	got = calc_evaluate(&answer, &expression, unit);
	if (got != status) {
		printf("%s: status %d, expected %d\n", text, (int)got, (int)status);
		test_fail("status", text);
		return;
	}

	/* A failure leaves the answer given as it was. */
	if (got != CALC_OK) {
		number_to_text(&answer, written, sizeof(written));
		order = strcmp(written, "1.2345e4");
		if (order != 0)
			test_fail("answer changed", text);

		/* There is no value to compare. */
		return;
	}

	/* Compares the answer at 15 digits, without the mark of an inexact one. */
	number_round_shown(&shown, &answer, TEST_SHOWN_DIGITS);
	number_to_text(&shown, written, sizeof(written));
	plain = written;
	if (plain[0] == '~')
		plain++;

	/* Compared without that mark. */
	order = strcmp(plain, value);
	if (order != 0) {
		printf("%s: %s, expected %s\n", text, written, value);
		test_fail("value", text);
	}
}

/* Checks the depth limit of the powers and the parentheses. */
static void
test_depth(void)
{
	char text[1200];
	size_t used;
	int i;

	/* A tower of 249 powers is deeper than the limit of the reading. */
	used = 0;
	for (i = 0; i < 249; i++) {
		memcpy(text + used, "2^", 2);
		used += 2;
	}

	/* The last 2 ends the tower. */
	text[used] = '2';
	text[used + 1] = '\0';
	test_case_one(text, NUMBER_DEGREES, CALC_UNFINISHED, NULL);

	/* A tower within the limit works out. */
	used = 0;
	for (i = 0; i < 150; i++) {
		memcpy(text + used, "1^", 2);
		used += 2;
	}

	/* The last 1 ends this one. */
	text[used] = '1';
	text[used + 1] = '\0';
	test_case_one(text, NUMBER_DEGREES, CALC_OK, "1e0");

	/* The most parentheses the keys give. */
	used = 0;
	for (i = 0; i < CALC_DEPTH_MAX; i++) {
		text[used] = '(';
		used++;
	}

	/* The one number inside them all. */
	text[used] = '1';
	text[used + 1] = '\0';
	test_case_one(text, NUMBER_DEGREES, CALC_OK, "1e0");
}

/* Works random arithmetic out; it always returns, and every answer is well formed. */
static void
test_random(void)
{
	struct calc_expression expression;
	struct number answer;
	enum calc_status status;
	long step;
	long worked;

	/* Each expression is typed with random keys. */
	worked = 0;
	for (step = 0; step < TEST_RANDOM_COUNT; step++) {
		test_random_expression(&expression);
		status = calc_evaluate(&answer, &expression, NUMBER_DEGREES);
		if (status > CALC_NOT_DEFINED) {
			test_fail("random status", "out of range");
			continue;
		}

		/* What was worked out has the shape of a number. */
		if (status == CALC_OK) {
			worked++;
			test_shape(&answer, step);
		}
	}

	/* Enough were worked out for the run to mean something. */
	if (worked < TEST_RANDOM_OK_MIN) {
		printf("random: %ld worked out\n", worked);
		test_fail("random", "too few worked out");
	}
}

/* Types a random expression of digits, the four operators and parentheses. */
static void
test_random_expression(
	struct calc_expression *expression)
{
	static const enum calc_kind kinds[] = {
		CALC_ADD, CALC_SUBTRACT, CALC_MULTIPLY, CALC_DIVIDE, CALC_OPEN, CALC_CLOSE
	};
	const struct calc_item *last;
	unsigned keys;
	unsigned i;
	unsigned choice;
	int ends;

	/* Random keys at the end of an empty expression. */
	calc_expression_clear(expression);
	keys = 1U + test_random_below((unsigned)CALC_ITEMS_MAX - 1U);
	for (i = 0; i < keys; i++) {
		choice = test_random_below(12U);
		if (choice < 6U)
			calc_expression_insert(expression, CALC_DIGIT, test_random_below(10U));
		else
			calc_expression_insert(expression, kinds[choice - 6U], 0U);
	}

	/* A digit finishes an expression left hanging. */
	if (expression->count == 0) {
		calc_expression_insert(expression, CALC_DIGIT, 1U);
		return;
	}

	/* The last item tells what may follow it. */
	last = &expression->items[expression->count - 1];
	ends = calc_kind_ends((enum calc_kind)last->kind);
	if (ends == 0)
		calc_expression_insert(expression, CALC_DIGIT, 1U + test_random_below(9U));
}

/* Checks that the fields of an answer keep the rules of struct number. */
static void
test_shape(
	const struct number *number,
	long step)
{
	int i;
	int bad;

	/* The digits and their count. */
	bad = 0;
	if (number->count < 0 || number->count > NUMBER_DIGITS)
		bad = 1;

	/* Every digit is a digit, and zero past the count. */
	for (i = 0; bad == 0 && i < NUMBER_WORK_DIGITS; i++) {
		if (number->digit[i] > 9 || (i >= number->count && number->digit[i] != 0))
			bad = 1;
	}

	/* Neither end of the digits is a zero. */
	if (bad == 0 && number->count > 0) {
		if (number->digit[0] == 0 || number->digit[number->count - 1] == 0)
			bad = 1;
	}

	/* Zero has one form, and the exponent is in range. */
	if (number->count == 0 && (number->exponent != 0 || number->negative != 0))
		bad = 1;

	/* The exponent is within its bounds. */
	if (number->exponent > NUMBER_EXPONENT_MAX || number->exponent < -NUMBER_EXPONENT_MAX)
		bad = 1;

	/* Reports the malformed answer. */
	if (bad != 0) {
		printf("random step %ld: a malformed answer\n", step);
		test_fail("shape", "random");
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
