/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the calculator's behaviour (calculator/engine.c): runs of keys
 * written one character each and what the calculator then shows, and a long
 * run of random keys.
 *
 * A key is the written letter of an item, "=" for equals, "<" and ">" for
 * taking away before and after the caret, "C" for clear, "U" and "R" for undo
 * and redo, "[" and "]" for the caret, "Q" for the parenthesis key, "S" for
 * sine, "D" and "A" for degrees and radians, "V" for putting the value 42 and
 * "P" for pasting the row's text.
 *
 *   calculator-engine-host-test
 */

#include "userland/desktop/calculator/engine.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The digits the answers are compared at. */
#define TEST_SHOWN_DIGITS	15

/* The random keys, the generator's seed, and how often undo is walked. */
#define TEST_RANDOM_STEPS	200000L
#define TEST_RANDOM_SEED	521UL
#define TEST_WALK_EVERY		97L

/* The failures printed; more are only counted. */
#define TEST_PRINTED_MAX	30

/*
 * One row: the keys, the text "P" pastes, the expression with "|" at a caret
 * not at the end, the answer so far and the answer (NULL for none), why "="
 * gave none and what the last key returned.
 */
struct test_run {
	const char *keys;
	const char *paste;
	const char *expression;
	const char *live;
	const char *answer;
	enum calc_status failure;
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
 * The calculator under test; it is too large for the stack.
 */
static struct calc_engine test_engine;

/*
 * The rows.
 */
static const struct test_run test_runs[] = {
	{"", NULL, "", NULL, NULL, CALC_OK, 0},
	{"12", NULL, "12", NULL, NULL, CALC_OK, 1},
	{"12+", NULL, "12+", NULL, NULL, CALC_OK, 1},
	{"12+3", NULL, "12+3", "1.5e1", NULL, CALC_OK, 1},
	{"12+3=", NULL, "12+3", NULL, "1.5e1", CALC_OK, 1},
	{"12+3==", NULL, "12+3", NULL, "1.5e1", CALC_OK, 0},
	{"12+3=*2", NULL, "[1.5e1]*2", "3e1", NULL, CALC_OK, 1},
	{"12+3=7", NULL, "7", NULL, NULL, CALC_OK, 1},
	{"12+3=.", NULL, ".", NULL, NULL, CALC_OK, 1},
	{"12+3=%", NULL, "[1.5e1]%", "1.5e-1", NULL, CALC_OK, 1},
	{"12+3=!", NULL, "[1.5e1]!", "1.307674368e12", NULL, CALC_OK, 1},
	{"12+3=s", NULL, "[1.5e1]s", "2.25e2", NULL, CALC_OK, 1},
	{"12+3=-", NULL, "[1.5e1]-", NULL, NULL, CALC_OK, 1},
	{"12+3=^2", NULL, "[1.5e1]^2", "2.25e2", NULL, CALC_OK, 1},
	{"12+3=(", NULL, "(", NULL, NULL, CALC_OK, 1},
	{"12+3=S", NULL, "sin(", NULL, NULL, CALC_OK, 1},
	{"12+3=p", NULL, "p", "3.14159265358979e0", NULL, CALC_OK, 1},
	{"12+3=Q", NULL, "(", NULL, NULL, CALC_OK, 1},
	{"12+3=E", NULL, "12+3", NULL, "1.5e1", CALC_OK, 0},
	{"12+3=)", NULL, "12+3", NULL, "1.5e1", CALC_OK, 0},
	{"12+3=<", NULL, "12+", NULL, NULL, CALC_OK, 1},
	{"12+3=>", NULL, "12+3", "1.5e1", NULL, CALC_OK, 1},
	{"12+3=[", NULL, "12+|3", "1.5e1", NULL, CALC_OK, 1},
	{"12+3=]", NULL, "12+3", "1.5e1", NULL, CALC_OK, 1},
	{"12+3[[", NULL, "12|+3", "1.5e1", NULL, CALC_OK, 1},
	{"12]", NULL, "12", NULL, NULL, CALC_OK, 0},
	{"2*(3+4=", NULL, "2*(3+4)", NULL, "1.4e1", CALC_OK, 1},
	{"2*(3+4=U", NULL, "2*(3+4", "1.4e1", NULL, CALC_OK, 1},
	{"5*=", NULL, "5*", NULL, NULL, CALC_UNFINISHED, 0},
	{"1/0=", NULL, "1/0", NULL, NULL, CALC_DIVIDE_BY_ZERO, 0},
	{"1/0=<", NULL, "1/", NULL, NULL, CALC_OK, 1},
	{"1/0=5", NULL, "1/05", "2e-1", NULL, CALC_OK, 1},
	{"(1/0=", NULL, "(1/0", NULL, NULL, CALC_DIVIDE_BY_ZERO, 0},
	{"=", NULL, "", NULL, NULL, CALC_OK, 0},
	{"12=", NULL, "12", NULL, "1.2e1", CALC_OK, 0},
	{"C", NULL, "", NULL, NULL, CALC_OK, 0},
	{"12+3C", NULL, "", NULL, NULL, CALC_OK, 1},
	{"12+3=C", NULL, "", NULL, NULL, CALC_OK, 1},
	{"1/0=C", NULL, "", NULL, NULL, CALC_OK, 1},
	{"12+3CU", NULL, "12+3", "1.5e1", NULL, CALC_OK, 1},
	{"12+3[CU", NULL, "12+|3", "1.5e1", NULL, CALC_OK, 1},
	{"12+34UUUUU", NULL, "", NULL, NULL, CALC_OK, 1},
	{"12+34UUUUURRRRR", NULL, "12+34", "4.6e1", NULL, CALC_OK, 1},
	{"12+34UUUUUU", NULL, "", NULL, NULL, CALC_OK, 0},
	{"12UR R", NULL, "12", NULL, NULL, CALC_OK, 0},
	{"12U3R", NULL, "13", NULL, NULL, CALC_OK, 0},
	{"<", NULL, "", NULL, NULL, CALC_OK, 0},
	{"S30", NULL, "sin(30", "5e-1", NULL, CALC_OK, 1},
	{"S30A", NULL, "sin(30", "-9.88031624092862e-1", NULL, CALC_OK, 1},
	{"12+3=A", NULL, "12+3", "1.5e1", NULL, CALC_OK, 1},
	{"12+3=A=", NULL, "12+3", NULL, "1.5e1", CALC_OK, 1},
	{"12+P", "1,5", "12+", NULL, NULL, CALC_OK, 0},
	{"12+3=P", "2+3", "2+3", "5e0", NULL, CALC_OK, 1},
	{"12+P", "2*3", "12+2*3", "1.8e1", NULL, CALC_OK, 1},
	{"10+V", NULL, "10+[4.2e1]", "5.2e1", NULL, CALC_OK, 1},
	{"12+3=V", NULL, "[4.2e1]", NULL, NULL, CALC_OK, 1},
	{"Q", NULL, "(", NULL, NULL, CALC_OK, 1},
	{"(3Q", NULL, "(3)", "3e0", NULL, CALC_OK, 1},
	{"3Q", NULL, "3(", NULL, NULL, CALC_OK, 1},
	{"(3+Q", NULL, "(3+(", NULL, NULL, CALC_OK, 1}
};

static void test_table(void);
static void test_keys(const struct test_run *row);
static int test_key(struct calc_engine *engine, char key, const char *paste);
static void test_recall(void);
static void test_undo_limit(void);
static void test_random(void);
static void test_invariants(long step);
static void test_walk(long step);
static void test_written(char *text, const struct calc_expression *expression);
static void test_number(const char *what, int has, const struct number *number, const char *expected);
static unsigned test_random_below(unsigned limit);
static void test_fail(const char *what, const char *detail);

/*
 * Runs the tests.
 */
int
main(void)
{
	/* The rows, the history's expressions, the undo's limit and random keys. */
	test_table();
	test_recall();
	test_undo_limit();
	test_random();

	/* The verdict. */
	if (test_failures != 0) {
		printf("calculator-engine-host-test: FAIL (%d)\n", test_failures);
		return 1;
	}

	/* Succeeded: every case held. */
	printf("calculator-engine-host-test: PASS\n");
	return 0;
}

/* Runs every row. */
static void
test_table(void)
{
	size_t i;

	/* One row at a time. */
	for (i = 0; i < sizeof(test_runs) / sizeof(test_runs[0]); i++)
		test_keys(&test_runs[i]);
}

/* Presses a row's keys on a new calculator and compares. */
static void
test_keys(
	const struct test_run *row)
{
	char written[CALC_TEXT_ROOM + 2];
	size_t i;
	int result;
	int order;

	/* The keys one by one; the last one's return is compared. */
	calc_engine_init(&test_engine);
	result = 0;
	for (i = 0; row->keys[i] != '\0'; i++) {
		if (row->keys[i] == ' ')
			continue;

		/* Presses the key; the calculator holds together after each one. */
		result = test_key(&test_engine, row->keys[i], row->paste);
		test_invariants(-1L);
	}

	/* The expression written out and compared. */
	test_written(written, &test_engine.expression);
	order = strcmp(written, row->expression);
	if (order != 0) {
		printf("%s: \"%s\", expected \"%s\"\n", row->keys, written, row->expression);
		test_fail("expression", row->keys);
	}

	/* The live answer, the answer and the failure. */
	test_number("live", test_engine.has_live, &test_engine.live, row->live);
	test_number("answer", test_engine.answered, &test_engine.answer, row->answer);
	if (test_engine.failure != row->failure)
		test_fail("failure", row->keys);

	/* And what the last key returned. */
	if (result != row->result) {
		printf("%s: returned %d\n", row->keys, result);
		test_fail("result", row->keys);
	}
}

/* Presses one key. */
static int
test_key(
	struct calc_engine *engine,
	char key,
	const char *paste)
{
	static const char letters[] = ".E+-*/^r()%!spe";
	static const enum calc_kind kinds[] = {
		CALC_POINT, CALC_EXPONENT, CALC_ADD, CALC_SUBTRACT, CALC_MULTIPLY, CALC_DIVIDE,
		CALC_POWER, CALC_ROOT, CALC_OPEN, CALC_CLOSE, CALC_PERCENT, CALC_FACTORIAL,
		CALC_SQUARE, CALC_PI, CALC_EULER
	};
	const struct calc_locale *locale;
	struct number value;
	const char *found;
	int result;

	/* A digit, or one of the letters of an item. */
	if (key >= '0' && key <= '9') {
		result = calc_engine_press(engine, CALC_DIGIT, (unsigned)(key - '0'));
		return result;
	}

	/* Else a letter that stands for one item. */
	found = NULL;
	if (key != '\0')
		found = strchr(letters, key);

	/* Its item, where the letter is one. */
	if (found != NULL) {
		result = calc_engine_press(engine, kinds[found - letters], 0U);
		return result;
	}

	/* The other keys. */
	result = 0;
	switch (key) {
	case '=':
		result = calc_engine_equals(engine);
		break;
	case '<':
		result = calc_engine_delete_before(engine);
		break;
	case '>':
		result = calc_engine_delete_after(engine);
		break;
	case 'C':
		result = calc_engine_clear(engine);
		break;
	case 'U':
		result = calc_engine_undo(engine);
		break;
	case 'R':
		result = calc_engine_redo(engine);
		break;
	case '[':
		result = calc_engine_set_caret(engine, engine->expression.caret - 1);
		break;
	case ']':
		result = calc_engine_set_caret(engine, engine->expression.caret + 1);
		break;
	case 'Q':
		result = calc_engine_press_parenthesis(engine);
		break;
	case 'S':
		result = calc_engine_press(engine, CALC_SIN, 0U);
		break;
	case 'D':
		calc_engine_set_unit(engine, NUMBER_DEGREES);
		result = 1;
		break;
	case 'A':
		calc_engine_set_unit(engine, NUMBER_RADIANS);
		result = 1;
		break;
	case 'V':
		number_from_integer(&value, 42L);
		result = calc_engine_insert_value(engine, &value);
		break;
	case 'P':
		locale = calc_locale_of("en");
		result = calc_engine_paste(engine, paste, strlen(paste), locale);
		break;
	default:
		test_fail("key", "unknown");
		break;
	}

	/* Succeeded: what the key returned. */
	return result;
}

/* Brings an earlier expression back with its unit, and takes it back. */
static void
test_recall(void)
{
	struct calc_expression earlier;
	char written[CALC_TEXT_ROOM + 2];
	const char *text;
	int taken;
	int result;
	int order;
	int redo;

	/* The history's expression, its caret at the start. */
	text = "sin(1)";
	calc_expression_clear(&earlier);
	taken = calc_expression_read(&earlier, text, strlen(text));
	if (taken == 0) {
		test_fail("read", text);
		return;
	}

	/* The caret at the start, to see it go to the end. */
	earlier.caret = 0;

	/* It takes the place of the present one, in its unit, the caret at the end. */
	calc_engine_init(&test_engine);
	test_key(&test_engine, '7', NULL);
	calc_engine_recall(&test_engine, &earlier, NUMBER_RADIANS);
	test_written(written, &test_engine.expression);
	order = strcmp(written, "sin(1)");
	if (order != 0 || test_engine.unit != NUMBER_RADIANS)
		test_fail("recall", written);

	/* Its answer so far is worked out in that unit. */
	test_number("recall live", test_engine.has_live, &test_engine.live, "8.41470984807897e-1");

	/* Undo brings the one before back. */
	result = calc_engine_undo(&test_engine);
	test_written(written, &test_engine.expression);
	order = strcmp(written, "7");
	if (result != 1 || order != 0)
		test_fail("recall undo", written);

	/* Both ways are open again. */
	redo = calc_engine_can_redo(&test_engine);
	result = calc_engine_can_undo(&test_engine);
	if (redo == 0 || result == 0)
		test_fail("recall", "can");

	/* A new key drops what could be made again. */
	test_key(&test_engine, '8', NULL);
	redo = calc_engine_can_redo(&test_engine);
	if (redo != 0)
		test_fail("recall", "redo left");
}

/* Types more keys than undo keeps. */
static void
test_undo_limit(void)
{
	int i;
	int undone;
	int result;

	/* 100 digits, then as many undos as there are. */
	calc_engine_init(&test_engine);
	for (i = 0; i < 100; i++)
		calc_engine_press(&test_engine, CALC_DIGIT, 1U);

	/* As many undos as there are. */
	undone = 0;
	result = calc_engine_undo(&test_engine);
	while (result != 0) {
		undone++;
		result = calc_engine_undo(&test_engine);
	}

	/* One fewer than the states that are kept. */
	if (undone != CALC_UNDO_MAX - 1)
		test_fail("undo limit", "count");

	/* Each undo took one digit away. */
	if (test_engine.expression.count != 100 - (CALC_UNDO_MAX - 1))
		test_fail("undo limit", "expression");
}

/* Presses random keys; the calculator stays consistent and undo comes back. */
static void
test_random(void)
{
	static const char keys[] = "0123456789012345678901234567890123456789.E+-*/^r()%!spe+-*/=<<>[[]]CUURQSDAVP";
	long step;
	unsigned choice;

	/* One key at a time, with the undo walked now and then. */
	calc_engine_init(&test_engine);
	for (step = 0; step < TEST_RANDOM_STEPS; step++) {
		choice = test_random_below((unsigned)(sizeof(keys) - 1U));
		test_key(&test_engine, keys[choice], "2^3+1");
		test_invariants(step);
		if (step % TEST_WALK_EVERY == 0)
			test_walk(step);

		/* The expression is kept short. */
		if (test_engine.expression.count > 40)
			calc_engine_clear(&test_engine);
	}
}

/* Checks what always holds. */
static void
test_invariants(
	long step)
{
	const struct calc_expression *kept;
	int same;
	int bad;

	/* The answer, the failure, the live answer and the caret. */
	bad = 0;
	if (test_engine.answered != 0 && test_engine.failure != CALC_OK)
		bad = 1;

	/* Nor an answer and one so far together. */
	if (test_engine.answered != 0 && test_engine.has_live != 0)
		bad = 1;

	/* The caret stays inside the expression. */
	if (test_engine.expression.caret < 0 || test_engine.expression.caret > test_engine.expression.count)
		bad = 1;

	/* The undo's place holds the present expression. */
	if (test_engine.undo_place < 0 || test_engine.undo_place >= test_engine.undo_count ||
	    test_engine.undo_count > CALC_UNDO_MAX) {
		bad = 1;
	} else {
		kept = &test_engine.undo[test_engine.undo_place];
		same = calc_expression_same(kept, &test_engine.expression);
		if (same == 0 || kept->caret != test_engine.expression.caret)
			bad = 1;
	}

	/* Reports the step that broke a rule. */
	if (bad != 0) {
		printf("step %ld\n", step);
		test_fail("invariant", "state");
	}
}

/* Undoes to the start and redoes back: the same expression and caret. */
static void
test_walk(
	long step)
{
	struct calc_expression before;
	int same;
	int undone;
	int result;
	int i;

	/* All the way back, then forward again. */
	before = test_engine.expression;
	undone = 0;
	result = calc_engine_undo(&test_engine);
	while (result != 0) {
		undone++;
		result = calc_engine_undo(&test_engine);
	}

	/* Each change made again. */
	for (i = 0; i < undone; i++)
		calc_engine_redo(&test_engine);

	/* The same expression and caret as before. */
	same = calc_expression_same(&before, &test_engine.expression);
	if (same == 0 || before.caret != test_engine.expression.caret) {
		printf("step %ld\n", step);
		test_fail("walk", "undo and redo");
	}
}

/* Writes an expression with "|" at a caret that is not at the end. */
static void
test_written(
	char *text,
	const struct calc_expression *expression)
{
	struct calc_expression head;
	char whole[CALC_TEXT_ROOM];
	size_t length;

	/* The items before the caret say where it stands in the whole text. */
	calc_expression_write(expression, whole, sizeof(whole));
	if (expression->caret >= expression->count) {
		strcpy(text, whole);
		return;
	}

	/* The part before the caret is written first. */
	head = *expression;
	head.count = expression->caret;
	length = calc_expression_write(&head, text, CALC_TEXT_ROOM);
	text[length] = '|';
	strcpy(text + length + 1U, whole + length);
}

/* Compares a number that is there or not. */
static void
test_number(
	const char *what,
	int has,
	const struct number *number,
	const char *expected)
{
	struct number shown;
	char text[NUMBER_TEXT_ROOM];
	const char *plain;
	int order;

	/* None expected, none there. */
	if (expected == NULL) {
		if (has != 0) {
			number_to_text(number, text, sizeof(text));
			test_fail(what, text);
		}

		/* Nothing more to compare. */
		return;
	}

	/* The number that was expected is not there. */
	if (has == 0) {
		test_fail(what, expected);
		return;
	}

	/* The value at 15 digits, without the mark of an inexact one. */
	number_round_shown(&shown, number, TEST_SHOWN_DIGITS);
	number_to_text(&shown, text, sizeof(text));
	plain = text;
	if (plain[0] == '~')
		plain++;

	/* Compared without that mark. */
	order = strcmp(plain, expected);
	if (order != 0) {
		printf("%s: %s, expected %s\n", what, text, expected);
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
