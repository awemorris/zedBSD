/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the names that can be typed (calculator/names.c) and of the
 * keys that put several items in at once (calc_engine_press_items).
 *
 *   calculator-names-host-test
 */

#include "userland/desktop/calculator/names.h"

#include <stdio.h>
#include <string.h>

/*
 * One name typed whole and the text of the expression it becomes.
 */
struct test_name {
	const char *letters;
	const char *expression;
	enum calc_name name;
};

/*
 * The failures counted so far; the run fails when it is not zero.
 */
static int test_failures;

/*
 * The calculator under test; it is too large for the stack.
 */
static struct calc_engine test_engine;

/*
 * Every name; "ans" is after an answer of 5.
 */
static const struct test_name test_names[] = {
	{"sin", "sin(", CALC_NAME_FUNCTION}, {"cos", "cos(", CALC_NAME_FUNCTION}, {"tan", "tan(", CALC_NAME_FUNCTION},
	{"asin", "asin(", CALC_NAME_FUNCTION}, {"acos", "acos(", CALC_NAME_FUNCTION}, {"atan", "atan(", CALC_NAME_FUNCTION},
	{"sinh", "sinh(", CALC_NAME_FUNCTION}, {"cosh", "cosh(", CALC_NAME_FUNCTION}, {"tanh", "tanh(", CALC_NAME_FUNCTION},
	{"asinh", "asinh(", CALC_NAME_FUNCTION}, {"acosh", "acosh(", CALC_NAME_FUNCTION}, {"atanh", "atanh(", CALC_NAME_FUNCTION},
	{"ln", "ln(", CALC_NAME_FUNCTION}, {"log", "log(", CALC_NAME_FUNCTION}, {"lb", "log2(", CALC_NAME_FUNCTION},
	{"sqrt", "sqrt(", CALC_NAME_FUNCTION}, {"cbrt", "cbrt(", CALC_NAME_FUNCTION}, {"abs", "abs(", CALC_NAME_FUNCTION},
	{"pi", "p", CALC_NAME_VALUE}, {"e", "e", CALC_NAME_VALUE}, {"ans", "[5e0]", CALC_NAME_VALUE},
	{"SIN", "sin(", CALC_NAME_FUNCTION}, {"Pi", "p", CALC_NAME_VALUE}
};

static void check(int condition, const char *what);
static void expect(const char *wanted, const char *what);
static void type_letters(const char *letters);
static void settle(int next, enum calc_name wanted, int wanted_used, const char *what);
static void press(enum calc_kind kind, unsigned detail);
static void answer_five(void);
static void test_every_name(void);
static void test_typing(void);
static void test_answer(void);
static void test_items(void);

/*
 * Runs the tests.
 */
int
main(void)
{
	test_every_name();
	test_typing();
	test_answer();
	test_items();

	/* Reports how many failed. */
	if (test_failures != 0) {
		printf("calculator-names-host-test: FAIL (%d)\n", test_failures);
		return 1;
	}

	/* Succeeded: every case held. */
	printf("calculator-names-host-test: PASS\n");
	return 0;
}

/* Counts a failure. */
static void
check(int condition, const char *what)
{
	if (condition)
		return;

	/* Counts it and says which. */
	test_failures++;
	printf("failed: %s\n", what);
}

/* The expression's written text must be the wanted one. */
static void
expect(const char *wanted, const char *what)
{
	char text[CALC_TEXT_ROOM];
	int order;

	/* The expression as it is written. */
	(void)calc_expression_write(&test_engine.expression, text, sizeof(text));
	order = strcmp(text, wanted);
	if (order == 0)
		return;

	/* Counts it and shows both. */
	test_failures++;
	printf("failed: %s: \"%s\", wanted \"%s\"\n", what, text, wanted);
}

/* Types letters; each must be taken. */
static void
type_letters(const char *letters)
{
	size_t i;
	int taken;

	/* Each letter is taken. */
	for (i = 0; letters[i] != '\0'; i++) {
		taken = calc_names_type(&test_engine, letters[i]);
		check(taken == 1, letters);
	}
}

/* Settles the letters before a character, and checks what they became. */
static void
settle(int next, enum calc_name wanted, int wanted_used, const char *what)
{
	enum calc_name name;
	int used;

	/* What the letters become. */
	name = calc_names_settle(&test_engine, next, &used);
	check(name == wanted, what);
	check(used == wanted_used, what);
}

/* Presses the key of an item. */
static void
press(enum calc_kind kind, unsigned detail)
{
	(void)calc_engine_press(&test_engine, kind, detail);
}

/* A fresh calculator that has just answered 2+3. */
static void
answer_five(void)
{
	calc_engine_init(&test_engine);
	press(CALC_DIGIT, 2U);
	press(CALC_ADD, 0U);
	press(CALC_DIGIT, 3U);
	(void)calc_engine_equals(&test_engine);
}

/* Each name typed whole becomes its item. */
static void
test_every_name(void)
{
	size_t i;

	/* Each name in turn. */
	for (i = 0; i < sizeof(test_names) / sizeof(test_names[0]); i++) {
		answer_five();
		type_letters(test_names[i].letters);
		settle(0, test_names[i].name, 0, test_names[i].letters);
		expect(test_names[i].expression, test_names[i].letters);
	}
}

/* Letters on their way, refused ones, and names one after another. */
static void
test_typing(void)
{
	int taken;

	/* A name as it is typed. */
	calc_engine_init(&test_engine);
	type_letters("s");
	expect("'s", "a name begins");
	type_letters("i");
	expect("'s'i", "it goes on");
	settle(0, CALC_NAME_NONE, 0, "an unfinished name stays");
	expect("'s'i", "as typed");
	taken = calc_names_type(&test_engine, 'z');
	check(taken == 0, "no name goes on with z");
	expect("'s'i", "nothing changed by a refused letter");
	(void)calc_engine_delete_before(&test_engine);
	expect("'s", "Backspace takes a letter");

	/* A letter that begins no name. */
	calc_engine_init(&test_engine);
	taken = calc_names_type(&test_engine, 'q');
	check(taken == 0, "q begins no name");
	taken = calc_names_type(&test_engine, '1');
	check(taken == 0, "a digit is no letter");
	expect("", "nothing typed");

	/* A letter that does not go on a whole name settles it first, as one change. */
	press(CALC_DIGIT, 2U);
	type_letters("pis");
	expect("2p's", "pi then s");
	(void)calc_engine_undo(&test_engine);
	expect("2'p'i", "one undo takes the settling and the letter back");
	(void)calc_engine_redo(&test_engine);
	type_letters("in");
	settle('1', CALC_NAME_FUNCTION, 0, "sin before a digit");
	press(CALC_DIGIT, 1U);
	expect("2psin(1", "2 pi sin 1");

	/* The 2 after "log" is its base. */
	calc_engine_init(&test_engine);
	type_letters("log");
	settle('2', CALC_NAME_FUNCTION, 1, "log2");
	expect("log2(", "the logarithm to base 2");
	calc_engine_init(&test_engine);
	type_letters("log");
	settle('(', CALC_NAME_FUNCTION, 0, "log before a parenthesis");
	expect("log(", "the logarithm");

	/* A name in a number's exponent is not typed. */
	calc_engine_init(&test_engine);
	press(CALC_DIGIT, 1U);
	press(CALC_EXPONENT, 0U);
	taken = calc_names_type(&test_engine, 'p');
	check(taken == 0, "no letter in an exponent");
}

/* "ans" stands for the last answer, when there is one. */
static void
test_answer(void)
{
	calc_engine_init(&test_engine);
	type_letters("ans");
	settle('+', CALC_NAME_NONE, 0, "no answer yet");
	expect("'a'n's", "the letters stay");

	/* With an answer, "ans" is its name. */
	answer_five();
	press(CALC_DIGIT, 7U);
	type_letters("ans");
	settle(0, CALC_NAME_VALUE, 0, "the last answer");
	expect("7*[5e0]", "a value beside a digit is multiplied");

	/* A lone number is an answer too. */
	calc_engine_init(&test_engine);
	press(CALC_DIGIT, 9U);
	(void)calc_engine_equals(&test_engine);
	(void)calc_engine_clear(&test_engine);
	type_letters("ans");
	settle(0, CALC_NAME_VALUE, 0, "a lone number's answer");
	expect("[9e0]", "nine");
}

/* Several items go in as one change, or none of them. */
static void
test_items(void)
{
	static const struct calc_item ten[] = {
		{CALC_MULTIPLY, 0U}, {CALC_DIGIT, 1U}, {CALC_DIGIT, 0U}, {CALC_POWER, 0U}, {CALC_OPEN, 0U}
	};
	static const struct calc_item cube[] = {{CALC_POWER, 0U}, {CALC_DIGIT, 3U}};
	static const struct calc_item power_of_e[] = {{CALC_EULER, 0U}, {CALC_POWER, 0U}, {CALC_OPEN, 0U}};
	static const struct calc_item closing[] = {{CALC_CLOSE, 0U}};
	static const struct calc_item broken[] = {{CALC_DIGIT, 1U}, {CALC_ADD, 0U}, {CALC_PERCENT, 0U}};
	static const struct calc_item value[] = {{CALC_VALUE, 0U}};
	int changed;

	/* Items put in at once. */
	calc_engine_init(&test_engine);
	press(CALC_DIGIT, 5U);
	changed = calc_engine_press_items(&test_engine, 0, ten, 5);
	check(changed == 1, "ten's power");
	expect("5*10^(", "5 times ten to the");
	(void)calc_engine_undo(&test_engine);
	expect("5", "one undo takes it all back");

	/* One refused item refuses them all. */
	changed = calc_engine_press_items(&test_engine, 0, broken, 3);
	check(changed == 0, "percent after a plus");
	expect("5", "nothing changed");
	changed = calc_engine_press_items(&test_engine, 2, cube, 2);
	check(changed == 0, "more to take than there is");
	expect("5", "nothing taken");
	changed = calc_engine_press_items(&test_engine, 0, value, 1);
	check(changed == 0, "no last answer");

	/* After "=": a power goes on from the answer, e to the x starts anew. */
	answer_five();
	changed = calc_engine_press_items(&test_engine, 0, cube, 2);
	check(changed == 1, "cube of the answer");
	expect("[5e0]^3", "from the answer");
	answer_five();
	changed = calc_engine_press_items(&test_engine, 0, power_of_e, 3);
	check(changed == 1, "e to the x");
	expect("e^(", "a new expression");
	answer_five();
	changed = calc_engine_press_items(&test_engine, 0, closing, 1);
	check(changed == 0, "nothing to close after =");
	expect("2+3", "the expression stays");
	check(test_engine.answered == 1, "and its answer");
}
