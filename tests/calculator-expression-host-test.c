/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the calculator's expression (calculator/expression.c): the
 * keys' rules as a table of before, key and after, the written form, and a
 * long run of random keys.  A "|" in a text marks the caret.
 *
 *   calculator-expression-host-test
 */

#include "userland/desktop/calculator/expression.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The steps of the random run, and the seed of its generator. */
#define TEST_RANDOM_STEPS	200000L
#define TEST_RANDOM_SEED	517UL

/* The failures printed; more are only counted. */
#define TEST_PRINTED_MAX	20

/*
 * One step of the table: from the expression before, the operation gives the
 * expression after and returns the given value.
 *
 * The operation is one item's written form, "V" for putting a value, "BS" or
 * "DEL" for taking away before or after the caret, or "close".
 */
struct test_step {
	const char *before;
	const char *operation;
	const char *after;
	int result;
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
 * The table: each rule of the keys with a case it takes and a case it refuses.
 */
static const struct test_step test_steps[] = {
	/* Operators take the place of the ones before them. */
	{"12|", "+", "12+|", 1},
	{"12+|", "*", "12*|", 1},
	{"12*|", "-", "12*-|", 1},
	{"12*-|", "+", "12+|", 1},
	{"12+|", "-", "12-|", 1},
	{"12-|", "+", "12+|", 1},
	{"12-|", "-", "12-|", 0},
	{"12+|", "+", "12+|", 0},
	{"12*-|", "*", "12*|", 1},
	{"12-|", "r", "12r|", 1},
	{"|", "-", "-|", 1},
	{"|", "+", "|", 0},
	{"|", "*", "|", 0},
	{"|", "/", "|", 0},
	{"|", "^", "|", 0},
	{"-|", "+", "-|", 0},
	{"(|", "*", "(|", 0},
	{"(|", "%", "(|", 0},
	{"(|", ")", "(|", 0},
	{"(|", "-", "(-|", 1},
	{"1|2", "+", "1+|2", 1},

	/* One point to a number. */
	{"1.2|", ".", "1.2|", 0},
	{"1|2.5", ".", "1|2.5", 0},
	{"1.2+3|", ".", "1.2+3.|", 1},
	{"|", ".", ".|", 1},
	{"5+|", ".", "5+.|", 1},
	{"5E3|", ".", "5E3|", 0},
	{"5E|", ".", "5E|", 0},
	{"5E-|", ".", "5E-|", 0},

	/* The exponent and its sign. */
	{"5|", "E", "5E|", 1},
	{"5E|", "-", "5E-|", 1},
	{"5E-|", "3", "5E-3|", 1},
	{"5E|", "+", "5E+|", 1},
	{"5E+|", "-", "5E-|", 1},
	{"5E-|", "-", "5E-|", 0},
	{"5E-|", "+", "5E-|", 0},
	{"5E-|", "*", "5E-|", 0},
	{"5E|", "*", "5E|", 0},
	{"5.|", "E", "5.E|", 1},
	{"5|3", "E", "5E|3", 1},
	{"|", "E", "|", 0},
	{".|", "E", ".|", 0},
	{"5E3|", "E", "5E3|", 0},
	{")|", "E", ")|", 0},
	{"5|.3", "E", "5|.3", 0},
	{"5+|", "E", "5+|", 0},

	/* Marks after an operand. */
	{"5+|", "!", "5+|", 0},
	{"5+|", "%", "5+|", 0},
	{"5+|", "s", "5+|", 0},
	{"5E|", "%", "5E|", 0},
	{"|", "!", "|", 0},
	{"5|", "%", "5%|", 1},
	{"5%|", "%", "5%%|", 1},
	{"5|", "!", "5!|", 1},
	{"p|", "s", "ps|", 1},
	{".|", "%", ".|", 0},
	{"5.|", "%", "5.%|", 1},

	/* Closing a parenthesis. */
	{"(1+2|", ")", "(1+2)|", 1},
	{"(1+2)|", ")", "(1+2)|", 0},
	{"1|", ")", "1|", 0},
	{"(1+|", ")", "(1+|", 0},
	{"sin(3|", ")", "sin(3)|", 1},

	/* Operands, and no operand in the middle of an exponent. */
	{"2|", "(", "2(|", 1},
	{"2|", "sin(", "2sin(|", 1},
	{"2|", "p", "2p|", 1},
	{"2|", "e", "2e|", 1},
	{"2|", "'x", "2'x|", 1},
	{"5E|", "(", "5E|", 0},
	{"5E|", "p", "5E|", 0},
	{"5E-|", "e", "5E-|", 0},
	{"5E-|", "sqrt(", "5E-|", 0},
	{"5E|", "'x", "5E|", 0},

	/* Values: a times sign goes between a value and a number. */
	{"5|", "V", "5*[4.2e1]|", 1},
	{"[4.2e1]|", "7", "[4.2e1]*7|", 1},
	{"[4.2e1]|", "+", "[4.2e1]+|", 1},
	{"|7", "V", "[4.2e1]|*7", 1},
	{"[4.2e1]|", "V", "[4.2e1]*[4.2e1]|", 1},
	{"[4.2e1]|", ".", "[4.2e1]*.|", 1},
	{"|[4.2e1]", "7", "7|*[4.2e1]", 1},
	{"|.5", "V", "[4.2e1]|*.5", 1},
	{"(|", "V", "([4.2e1]|", 1},
	{"5E|", "V", "5E|", 0},
	{"5E-|", "V", "5E-|", 0},

	/* Taking away. */
	{"sin(3|", "BS", "sin(|", 1},
	{"sin(|", "BS", "|", 1},
	{"|", "BS", "|", 0},
	{"12|3", "BS", "1|3", 1},
	{"12|3", "DEL", "12|", 1},
	{"123|", "DEL", "123|", 0},

	/* The missing parentheses. */
	{"2*(3+sin(4|", "close", "2*(3+sin(4))|", 1},
	{"(1)|", "close", "(1)|", 1},
	{"|(1", "close", "(1)|", 1}
};

static void test_fail(const char *label, const char *what);
static void test_check(const char *label, int condition);
static void test_read_marked(struct calc_expression *expression, const char *text);
static void test_write_marked(const struct calc_expression *expression, char *text);
static int test_apply(struct calc_expression *expression, const char *operation);
static void test_table(void);
static void test_limits(void);
static void test_kinds(void);
static void test_bad_texts(void);
static void test_helpers(void);
static unsigned test_random(unsigned bound);
static void test_check_form(const struct calc_expression *expression);
static void test_random_run(void);

/*
 * Runs the table, the limits, the written form and the random run.
 */
int
main(void)
{
	/* Runs every part. */
	test_table();
	test_limits();
	test_kinds();
	test_bad_texts();
	test_helpers();
	test_random_run();

	/* Reports the failures. */
	if (test_failures != 0) {
		printf("calculator-expression-host-test: FAIL (%d)\n", test_failures);
		return 1;
	}

	/* Succeeded: every case agreed. */
	printf("calculator-expression-host-test: PASS\n");
	return 0;
}

/* Counts one failure and prints the first ones. */
static void
test_fail(
	const char *label,
	const char *what)
{
	/* Counts it. */
	test_failures++;

	/* Prints what failed while there is room for it. */
	if (test_failures <= TEST_PRINTED_MAX)
		printf("case %s: %s\n", label, what);
}

/* Counts a failure when the condition is not true. */
static void
test_check(
	const char *label,
	int condition)
{
	/* A false condition is a failure. */
	if (condition == 0)
		test_fail(label, "not as expected");
}

/* Reads a text whose "|" marks the caret. */
static void
test_read_marked(
	struct calc_expression *expression,
	const char *text)
{
	struct calc_expression before;
	char plain[CALC_TEXT_ROOM];
	const char *mark;
	size_t prefix;
	size_t length;
	int read;
	int read_before;

	/* Takes the mark out of the text. */
	mark = strchr(text, '|');
	prefix = (size_t)(mark - text);
	length = strlen(text) - 1;
	memcpy(plain, text, prefix);
	strcpy(plain + prefix, mark + 1);

	/* Reads the whole, and the part before the mark to find the caret. */
	calc_expression_clear(expression);
	calc_expression_clear(&before);
	read = calc_expression_read(expression, plain, length);
	read_before = calc_expression_read(&before, plain, prefix);
	test_check(text, read == 1 && read_before == 1);
	calc_expression_set_caret(expression, before.count);
}

/* Writes an expression with a "|" at its caret. */
static void
test_write_marked(
	const struct calc_expression *expression,
	char *text)
{
	struct calc_expression part;
	char plain[CALC_TEXT_ROOM];
	size_t prefix;
	size_t length;

	/* The written length of the items before the caret is where the mark goes. */
	part = *expression;
	part.count = expression->caret;
	prefix = calc_expression_write(&part, plain, sizeof(plain));
	length = calc_expression_write(expression, plain, sizeof(plain));

	/* Puts the mark in. */
	memcpy(text, plain, prefix);
	text[prefix] = '|';
	memcpy(text + prefix + 1, plain + prefix, length - prefix + 1);
}

/* Does one operation of the table. */
static int
test_apply(
	struct calc_expression *expression,
	const char *operation)
{
	struct calc_expression item;
	struct number value;
	int order;
	int read;
	int result;

	/* The words that are not items. */
	order = strcmp(operation, "BS");
	if (order == 0) {
		result = calc_expression_delete_before(expression);
		return result;
	}

	/* Deletes after the caret. */
	order = strcmp(operation, "DEL");
	if (order == 0) {
		result = calc_expression_delete_after(expression);
		return result;
	}

	/* Closes a parenthesis. */
	order = strcmp(operation, "close");
	if (order == 0) {
		calc_expression_close(expression);
		return 1;
	}

	/* Puts a value in. */
	order = strcmp(operation, "V");
	if (order == 0) {
		number_from_integer(&value, 42L);
		result = calc_expression_insert_value(expression, &value);
		return result;
	}

	/* Any other word is one item in its written form. */
	calc_expression_clear(&item);
	read = calc_expression_read(&item, operation, strlen(operation));
	test_check(operation, read == 1 && item.count == 1);
	result = calc_expression_insert(expression, (enum calc_kind)item.items[0].kind, item.items[0].detail);
	return result;
}

/* Runs every step of the table. */
static void
test_table(void)
{
	struct calc_expression expression;
	const struct test_step *step;
	char label[128];
	char found[CALC_TEXT_ROOM + 1];
	int result;
	int order;
	size_t i;

	/* Each step starts from its own expression. */
	for (i = 0; i < sizeof(test_steps) / sizeof(test_steps[0]); i++) {
		step = &test_steps[i];
		sprintf(label, "%s then %s", step->before, step->operation);
		test_read_marked(&expression, step->before);
		result = test_apply(&expression, step->operation);
		test_check(label, result == step->result);
		test_write_marked(&expression, found);
		order = strcmp(found, step->after);
		if (order != 0)
			test_fail(label, found);
	}
}

/* Checks the limits of items, depth and values. */
static void
test_limits(void)
{
	struct calc_expression expression;
	struct calc_expression before;
	struct number value;
	int inserted;
	int i;

	/* A full expression takes nothing, not even in place of an operator. */
	calc_expression_clear(&expression);
	for (i = 0; i < CALC_ITEMS_MAX - 1; i++)
		calc_expression_insert(&expression, CALC_DIGIT, 1U);

	/* The last place is still taken. */
	inserted = calc_expression_insert(&expression, CALC_ADD, 0U);
	test_check("500th item", inserted == 1 && expression.count == CALC_ITEMS_MAX);
	memcpy(&before, &expression, sizeof(before));
	number_from_integer(&value, 1L);
	test_check("full digit", calc_expression_insert(&expression, CALC_DIGIT, 1U) == 0);
	test_check("full operator", calc_expression_insert(&expression, CALC_MULTIPLY, 0U) == 0);
	test_check("full value", calc_expression_insert_value(&expression, &value) == 0);
	test_check("full unchanged", memcmp(&before, &expression, sizeof(before)) == 0);

	/* A value that needs a times sign as well does not fit in one place. */
	calc_expression_clear(&expression);
	for (i = 0; i < CALC_ITEMS_MAX - 1; i++)
		calc_expression_insert(&expression, CALC_DIGIT, 1U);

	/* A value and its times sign need two places. */
	test_check("value and times in one place", calc_expression_insert_value(&expression, &value) == 0);
	test_check("unchanged count", expression.count == CALC_ITEMS_MAX - 1);

	/* 64 parentheses open and no more. */
	calc_expression_clear(&expression);
	for (i = 0; i < CALC_DEPTH_MAX; i++)
		calc_expression_insert(&expression, CALC_OPEN, 0U);

	/* As deep as may be. */
	test_check("64 deep", expression.count == CALC_DEPTH_MAX);
	test_check("65th parenthesis", calc_expression_insert(&expression, CALC_OPEN, 0U) == 0);
	test_check("65th function", calc_expression_insert(&expression, CALC_SIN, 0U) == 0);
	calc_expression_set_caret(&expression, 0);
	test_check("65th before the others", calc_expression_insert(&expression, CALC_OPEN, 0U) == 0);
	calc_expression_set_caret(&expression, expression.count);
	calc_expression_insert(&expression, CALC_DIGIT, 1U);
	calc_expression_insert(&expression, CALC_CLOSE, 0U);
	test_check("room after closing one", calc_expression_insert(&expression, CALC_OPEN, 0U) == 1);

	/* Eight values and no more; one taken away gives its place back. */
	calc_expression_clear(&expression);
	for (i = 0; i < CALC_VALUES_MAX; i++) {
		number_from_integer(&value, (long)i);
		test_check("value", calc_expression_insert_value(&expression, &value) == 1);
	}

	/* A ninth value is refused, and changes nothing. */
	memcpy(&before, &expression, sizeof(before));
	test_check("ninth value", calc_expression_insert_value(&expression, &value) == 0);
	test_check("ninth unchanged", memcmp(&before, &expression, sizeof(before)) == 0);
	calc_expression_set_caret(&expression, 1);
	calc_expression_delete_before(&expression);
	number_from_integer(&value, 99L);
	calc_expression_set_caret(&expression, 0);
	test_check("value again", calc_expression_insert_value(&expression, &value) == 1);
	for (i = 1; i < expression.count; i++) {
		if (expression.items[i].kind == CALC_VALUE)
			test_check("others kept", expression.items[i].detail != expression.items[0].detail);
	}
}

/* Writes every kind of item and reads it back. */
static void
test_kinds(void)
{
	struct calc_expression expression;
	struct calc_expression again;
	char text[CALC_TEXT_ROOM];
	char expected[CALC_TEXT_ROOM];
	size_t length;
	int kind;
	int read;

	/* One expression with every kind, set straight into the items. */
	calc_expression_clear(&expression);
	number_from_integer(&expression.values[0], -25L);
	for (kind = 0; kind < CALC_KINDS; kind++) {
		expression.items[expression.count].kind = (unsigned char)kind;
		expression.items[expression.count].detail = 0;
		if (kind == CALC_DIGIT)
			expression.items[expression.count].detail = 7;

		/* A letter holds its character. */
		if (kind == CALC_LETTER)
			expression.items[expression.count].detail = 'q';

		/* The next place. */
		expression.count++;
	}

	/* Each kind of item as it is written. */
	strcpy(expected, "7.E+-*/^r()%!spe[-2.5e1]'qsin(cos(tan(asin(acos(atan(sinh(cosh(tanh(asinh(acosh(atanh(ln(log(log2(sqrt(cbrt(abs(");
	length = calc_expression_write(&expression, text, sizeof(text));
	test_check("written kinds", strcmp(text, expected) == 0);
	test_check("written length", length == strlen(expected));
	calc_expression_clear(&again);
	read = calc_expression_read(&again, text, length);
	test_check("read back", read == 1 && again.caret == again.count);
	test_check("same kinds", calc_expression_same(&expression, &again) == 1);

	/* The longest word that fits is taken. */
	read = calc_expression_read(&again, "sinh(sin(ssqrt(e", 16);
	test_check("longest word", read == 1 && again.count == 5);
	test_check("sinh", again.items[0].kind == CALC_SINH);
	test_check("sin", again.items[1].kind == CALC_SIN);
	test_check("square", again.items[2].kind == CALC_SQUARE);
	test_check("sqrt", again.items[3].kind == CALC_SQUARE_ROOT);
	test_check("euler", again.items[4].kind == CALC_EULER);
}

/* Reads texts that are not expressions. */
static void
test_bad_texts(void)
{
	static const char *const bad[] = {
		"x", "1 2", "[1e0", "[]", "[x]", "'A", "'", "sin", "[1e99999]"
	};
	struct calc_expression expression;
	char text[CALC_TEXT_ROOM];
	int read;
	int i;

	/* Each leaves the expression as it was. */
	for (i = 0; i < (int)(sizeof(bad) / sizeof(bad[0])); i++) {
		calc_expression_clear(&expression);
		calc_expression_insert(&expression, CALC_DIGIT, 5U);
		read = calc_expression_read(&expression, bad[i], strlen(bad[i]));
		test_check(bad[i], read == 0 && expression.count == 1);
	}

	/* Nine values are too many, and so are 501 items. */
	text[0] = '\0';
	for (i = 0; i < 9; i++)
		strcat(text, "[1e0]");

	/* Nine values are refused. */
	read = calc_expression_read(&expression, text, strlen(text));
	test_check("nine values", read == 0);
	memset(text, '1', CALC_ITEMS_MAX + 1);
	read = calc_expression_read(&expression, text, (size_t)CALC_ITEMS_MAX);
	test_check("500 items", read == 1 && expression.count == CALC_ITEMS_MAX);
	read = calc_expression_read(&expression, text, (size_t)CALC_ITEMS_MAX + 1);
	test_check("501 items", read == 0);
}

/* Checks the smaller questions: work to do, sameness, caret and whole insertion. */
static void
test_helpers(void)
{
	static const struct {
		const char *text;
		int work;
	} cases[] = {
		{"", 0}, {"1", 0}, {"12.5", 0}, {"-12", 0}, {"1E-3", 0}, {"-", 0},
		{"[1e0]", 0}, {"-[1e0]", 1}, {"1+2", 1}, {"--1", 1}, {"p", 1}, {"1%", 1}, {"[1e0]+1", 1}
	};
	struct calc_expression first;
	struct calc_expression second;
	struct calc_expression before;
	struct number value;
	int i;

	/* Whether there is anything to work out. */
	for (i = 0; i < (int)(sizeof(cases) / sizeof(cases[0])); i++) {
		calc_expression_clear(&first);
		if (cases[i].text[0] != '\0')
			calc_expression_read(&first, cases[i].text, strlen(cases[i].text));

		/* Tells whether it holds work. */
		test_check(cases[i].text, calc_expression_has_work(&first) == cases[i].work);
	}

	/* The same items and values are the same, whatever the caret. */
	calc_expression_read(&first, "[1e0]+2", 7);
	calc_expression_read(&second, "[1e0]+2", 7);
	calc_expression_set_caret(&second, 0);
	test_check("same", calc_expression_same(&first, &second) == 1);
	calc_expression_read(&second, "[3e0]+2", 7);
	test_check("other value", calc_expression_same(&first, &second) == 0);
	calc_expression_read(&second, "[~1e0]+2", 8);
	test_check("other exactness", calc_expression_same(&first, &second) == 0);
	calc_expression_read(&second, "[1e0]+3", 7);
	test_check("other digit", calc_expression_same(&first, &second) == 0);
	calc_expression_read(&second, "[1e0]+", 6);
	test_check("other length", calc_expression_same(&first, &second) == 0);

	/* The caret is kept within the expression. */
	calc_expression_read(&first, "123", 3);
	test_check("caret already at end", calc_expression_set_caret(&first, 10) == 0);
	test_check("caret moved", calc_expression_set_caret(&first, -4) == 1 && first.caret == 0);

	/* A whole expression goes in all at once or not at all. */
	calc_expression_read(&first, "12", 2);
	calc_expression_read(&second, "+3*[5e0]", 8);
	test_check("all in", calc_expression_insert_all(&first, &second) == 1);
	calc_expression_clear(&before);
	calc_expression_read(&before, "12+3*[5e0]", 10);
	test_check("all result", calc_expression_same(&first, &before) == 1);
	calc_expression_read(&second, "3+*", 3);
	calc_expression_read(&first, "1+", 2);
	memcpy(&before, &first, sizeof(before));
	calc_expression_read(&second, "+", 1);
	test_check("refused", calc_expression_insert_all(&first, &second) == 0);
	test_check("refused unchanged", memcmp(&before, &first, sizeof(before)) == 0);

	/* A value's copy is kept in the expression. */
	calc_expression_clear(&first);
	number_from_integer(&value, 7L);
	calc_expression_insert_value(&first, &value);
	number_from_integer(&value, 8L);
	calc_expression_clear(&second);
	calc_expression_read(&second, "[7e0]", 5);
	test_check("copied value", calc_expression_same(&first, &second) == 1);

	/* The kinds that open and end. */
	test_check("opens", calc_kind_opens(CALC_OPEN) == 1 && calc_kind_opens(CALC_ABSOLUTE) == 1);
	test_check("does not open", calc_kind_opens(CALC_PI) == 0 && calc_kind_opens(CALC_VALUE) == 0);
	test_check("ends", calc_kind_ends(CALC_CLOSE) == 1 && calc_kind_ends(CALC_LETTER) == 1);
	test_check("does not end", calc_kind_ends(CALC_ADD) == 0 && calc_kind_ends(CALC_SIN) == 0);
}

/* Gives a number below bound from a linear congruential generator. */
static unsigned
test_random(
	unsigned bound)
{
	/* The high bits of the state are the random ones. */
	test_random_state = (test_random_state * 1103515245UL + 12345UL) & 0xffffffffUL;

	/* Gives the number. */
	return (unsigned)((test_random_state >> 16) % bound);
}

/* Checks the invariants of an expression after a random step. */
static void
test_check_form(
	const struct calc_expression *expression)
{
	struct calc_expression again;
	char text[CALC_TEXT_ROOM];
	const struct number *value;
	size_t length;
	int read;
	int i;

	/* The caret and the count are in range. */
	test_check("caret", expression->caret >= 0 && expression->caret <= expression->count);
	test_check("count", expression->count <= CALC_ITEMS_MAX);

	/* Every value named is a number. */
	for (i = 0; i < expression->count; i++) {
		if (expression->items[i].kind != CALC_VALUE)
			continue;

		/* The value it names is there. */
		test_check("value index", expression->items[i].detail < CALC_VALUES_MAX);
		value = &expression->values[expression->items[i].detail % CALC_VALUES_MAX];
		test_check("value form", value->count >= 0 && value->count <= NUMBER_DIGITS);
		if (value->count != 0)
			test_check("value digits", value->digit[0] != 0 && value->digit[value->count - 1] != 0);
	}

	/* The written form reads back to the same. */
	length = calc_expression_write(expression, text, sizeof(text));
	calc_expression_clear(&again);
	read = calc_expression_read(&again, text, length);
	test_check("written read", read == 1);
	test_check("written same", calc_expression_same(expression, &again) == 1);
}

/* Presses random keys and checks the expression after each. */
static void
test_random_run(void)
{
	struct calc_expression expression;
	struct calc_expression before;
	struct number value;
	enum calc_kind kind;
	unsigned choice;
	unsigned detail;
	unsigned roll;
	long step;
	int result;

	/* The run starts empty. */
	calc_expression_clear(&expression);
	for (step = 0; step < TEST_RANDOM_STEPS; step++) {
		memcpy(&before, &expression, sizeof(before));
		choice = test_random(100U);
		if (choice < 55U) {
			/* A key, digits more often than the others. */
			kind = (enum calc_kind)test_random((unsigned)CALC_KINDS);
			roll = test_random(3U);
			if (roll == 0U)
				kind = CALC_DIGIT;

			/* The detail that the kind needs. */
			detail = 0U;
			if (kind == CALC_DIGIT)
				detail = test_random(10U);

			/* A letter's character. */
			if (kind == CALC_LETTER)
				detail = (unsigned)'a' + test_random(26U);

			/* Inserts it at the caret. */
			result = calc_expression_insert(&expression, kind, detail);
		} else if (choice < 62U) {
			number_from_integer(&value, (long)test_random(1000U) - 500L);
			result = calc_expression_insert_value(&expression, &value);
		} else if (choice < 78U) {
			result = calc_expression_delete_before(&expression);
		} else if (choice < 84U) {
			result = calc_expression_delete_after(&expression);
		} else if (choice < 99U) {
			result = calc_expression_set_caret(&expression, (int)test_random((unsigned)expression.count + 2U) - 1);
		} else {
			calc_expression_close(&expression);
			result = 1;
		}

		/* A refusal changes nothing. */
		if (result == 0)
			test_check("refusal unchanged", memcmp(&before, &expression, sizeof(before)) == 0);

		/* Checking the written form of every step is enough to do now and then for a long one. */
		if (expression.count < 60 || step % 50 == 0)
			test_check_form(&expression);

		/* Stops at the first failure, which names its step. */
		if (test_failures != 0) {
			printf("random run stopped at step %ld\n", step);
			break;
		}
	}
}
