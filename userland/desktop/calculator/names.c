/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The names that can be typed.
 *
 * A letter goes into the expression only while the letters before the caret
 * still begin a name, or when they make one, which then takes its place before
 * the new letter starts the next.  So the letters left in an expression always
 * begin a name, unless the caret was moved among them.
 */

#include "names.h"

#include <string.h>

/* The letters of the longest name, "asinh" and "atanh". */
#define NAMES_LETTERS_MAX	5

/*
 * One name and the item it stands for.
 */
struct names_entry {
	const char *word;
	enum calc_kind kind;
};

/*
 * The names.  "ans" stands for the last answer.  "log2" is "log" followed by
 * the digit.  It never changes.
 */
static const struct names_entry names_table[] = {
	{"sin", CALC_SIN}, {"cos", CALC_COS}, {"tan", CALC_TAN},
	{"asin", CALC_ARCSIN}, {"acos", CALC_ARCCOS}, {"atan", CALC_ARCTAN},
	{"sinh", CALC_SINH}, {"cosh", CALC_COSH}, {"tanh", CALC_TANH},
	{"asinh", CALC_ARSINH}, {"acosh", CALC_ARCOSH}, {"atanh", CALC_ARTANH},
	{"ln", CALC_LN}, {"log", CALC_LOG}, {"lb", CALC_LOG2},
	{"sqrt", CALC_SQUARE_ROOT}, {"cbrt", CALC_CUBE_ROOT}, {"abs", CALC_ABSOLUTE},
	{"pi", CALC_PI}, {"e", CALC_EULER}, {"ans", CALC_VALUE}
};

static int names_before(const struct calc_engine *engine, char *run);
static int names_begins(const char *letters);
static const struct names_entry *names_find(const char *letters);

/*
 * Types a letter.
 *
 * Returns 0 when no name goes on with it, which leaves the expression as it
 * was.
 */
int
calc_names_type(
	struct calc_engine *engine,
	int letter)
{
	const struct names_entry *name;
	struct calc_item items[2];
	char run[NAMES_LETTERS_MAX + 2];
	int length;
	int begins;
	int changed;

	/* A capital is the same letter. */
	if (letter >= 'A' && letter <= 'Z')
		letter += 'a' - 'A';

	/* Only letters make names. */
	if (letter < 'a' || letter > 'z')
		return 0;

	/* Takes the letters before the caret; too many of them begin no name. */
	length = names_before(engine, run);
	if (length < 0)
		return 0;

	/* The letter goes on the letters while they still begin a name. */
	items[1].kind = CALC_LETTER;
	items[1].detail = (unsigned char)letter;
	run[length] = (char)letter;
	run[length + 1] = '\0';
	begins = names_begins(run);
	if (begins != 0) {
		changed = calc_engine_press_items(engine, 0, &items[1], 1);
		return changed;
	}

	/* Else the letters before must make a name, and the new one begin another. */
	run[length] = '\0';
	name = names_find(run);
	if (name == NULL)
		return 0;

	/* The new letter alone must begin one. */
	run[0] = (char)letter;
	run[1] = '\0';
	begins = names_begins(run);
	if (begins == 0)
		return 0;

	/* The name takes its letters' place and the new letter follows, as one change. */
	items[0].kind = (unsigned char)name->kind;
	items[0].detail = 0U;
	changed = calc_engine_press_items(engine, length, items, 2);
	if (changed == 0)
		return 0;

	/* Succeeded: the name and the letter are in. */
	return 1;
}

/*
 * Turns the letters before the caret into the name they make.
 *
 * Letters that make no name, and "ans" with no answer yet, stay as they are.
 */
enum calc_name
calc_names_settle(
	struct calc_engine *engine,
	int next,
	int *used)
{
	const struct names_entry *name;
	struct calc_item item;
	char run[NAMES_LETTERS_MAX + 2];
	enum calc_kind kind;
	int length;
	int changed;
	int took;

	/* Nothing is taken until a name is made. */
	*used = 0;
	length = names_before(engine, run);
	if (length <= 0)
		return CALC_NAME_NONE;

	/* Looks the letters up. */
	name = names_find(run);
	if (name == NULL)
		return CALC_NAME_NONE;

	/* The 2 after "log" is the logarithm's base. */
	kind = name->kind;
	took = 0;
	if (kind == CALC_LOG && next == '2') {
		kind = CALC_LOG2;
		took = 1;
	}

	/* The name takes its letters' place. */
	item.kind = (unsigned char)kind;
	item.detail = 0U;
	changed = calc_engine_press_items(engine, length, &item, 1);
	if (changed == 0)
		return CALC_NAME_NONE;

	/* Tells whether the next character went into the name. */
	*used = took;

	/* A constant and the answer are values. */
	if (kind == CALC_PI ||
	    kind == CALC_EULER ||
	    kind == CALC_VALUE)
		return CALC_NAME_VALUE;

	/* Succeeded: tells that a function was opened. */
	return CALC_NAME_FUNCTION;
}

/*
 * Gives the letters before the caret and how many, or -1 when they are too
 * many to make a name.  run has room for one letter more than a name.
 */
static int
names_before(
	const struct calc_engine *engine,
	char *run)
{
	const struct calc_expression *expression;
	int length;
	int start;
	int i;

	/* An answer shown is not being typed. */
	run[0] = '\0';
	if (engine->answered != 0)
		return 0;

	/* Walks back over the letters. */
	expression = &engine->expression;
	start = expression->caret;
	while (start > 0 && expression->items[start - 1].kind == CALC_LETTER)
		start--;

	/* Refuses more letters than a name has. */
	length = expression->caret - start;
	if (length > NAMES_LETTERS_MAX)
		return -1;

	/* Copies them out. */
	for (i = 0; i < length; i++)
		run[i] = (char)expression->items[start + i].detail;

	/* Ends the run. */
	run[length] = '\0';

	/* Succeeded: reports the count. */
	return length;
}

/* Tells whether some name begins with the letters. */
static int
names_begins(
	const char *letters)
{
	size_t length;
	size_t i;
	int order;

	/* Compares the letters with the start of each name. */
	length = strlen(letters);
	for (i = 0; i < sizeof(names_table) / sizeof(names_table[0]); i++) {
		order = strncmp(names_table[i].word, letters, length);
		if (order == 0)
			return 1;
	}

	/* Succeeded: none does. */
	return 0;
}

/* Gives the name the letters make, or NULL. */
static const struct names_entry *
names_find(
	const char *letters)
{
	size_t i;
	int order;

	/* Looks for the name spelt exactly so. */
	for (i = 0; i < sizeof(names_table) / sizeof(names_table[0]); i++) {
		order = strcmp(names_table[i].word, letters);
		if (order == 0)
			return &names_table[i];
	}

	/* None is made of them. */
	return NULL;
}
