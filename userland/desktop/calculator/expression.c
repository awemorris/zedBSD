/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The expression being typed.
 *
 * It is a row of items with a caret, not a string of characters: a function
 * with its parenthesis is one item, and an answer put into it is one item that
 * keeps the whole number.  The rules of a calculator's keys keep orders that
 * mean nothing out of it where the keys are typed at the end.  Nothing here
 * allocates.
 */

#include "expression.h"

#include <assert.h>
#include <string.h>

/*
 * The written form of each kind, in the order of enum calc_kind.  A digit, a
 * value and a letter have none of their own: they are written from their
 * detail.  It never changes.
 */
static const char *const calc_words[CALC_KINDS] = {
	NULL,		/* CALC_DIGIT */
	".",
	"E",
	"+",
	"-",
	"*",
	"/",
	"^",
	"r",
	"(",
	")",
	"%",
	"!",
	"s",
	"p",
	"e",
	NULL,		/* CALC_VALUE */
	NULL,		/* CALC_LETTER */
	"sin(",
	"cos(",
	"tan(",
	"asin(",
	"acos(",
	"atan(",
	"sinh(",
	"cosh(",
	"tanh(",
	"asinh(",
	"acosh(",
	"atanh(",
	"ln(",
	"log(",
	"log2(",
	"sqrt(",
	"cbrt(",
	"abs("
};

static int calc_is_operator(enum calc_kind kind);
static int calc_is_sign(const struct calc_expression *expression, int index);
static int calc_in_number(const struct calc_expression *expression, int index);
static int calc_in_exponent(const struct calc_expression *expression, int index);
static int calc_run_has(const struct calc_expression *expression, int start, int step, enum calc_kind kind);
static int calc_ends_at(const struct calc_expression *expression, int index);
static int calc_depth_with(const struct calc_expression *expression, int position, enum calc_kind kind);
static int calc_free_value(const struct calc_expression *expression);
static void calc_splice(struct calc_expression *expression, int position, enum calc_kind kind, unsigned detail);
static void calc_remove(struct calc_expression *expression, int position, int count);
static void calc_put(struct calc_expression *expression, enum calc_kind kind, unsigned detail);
static int calc_put_operand(struct calc_expression *expression, enum calc_kind kind, unsigned detail, int times_before, int times_after);
static int calc_insert_number(struct calc_expression *expression, enum calc_kind kind, unsigned detail);
static int calc_insert_exponent(struct calc_expression *expression);
static int calc_insert_minus(struct calc_expression *expression);
static int calc_insert_operator(struct calc_expression *expression, enum calc_kind kind);
static int calc_insert_mark(struct calc_expression *expression, enum calc_kind kind);
static int calc_insert_close(struct calc_expression *expression);
static int calc_insert_operand(struct calc_expression *expression, enum calc_kind kind, unsigned detail);
static int calc_read_item(struct calc_expression *expression, const char *text, size_t length, size_t *position, int *values);
static int calc_match_word(const char *text, size_t length, size_t *matched);

/*
 * Empties the expression.
 */
void
calc_expression_clear(
	struct calc_expression *expression)
{
	/* No item, the caret at the start and every value free. */
	memset(expression, 0, sizeof(*expression));
}

/*
 * Puts an item at the caret under the rules of a calculator's keys.
 */
int
calc_expression_insert(
	struct calc_expression *expression,
	enum calc_kind kind,
	unsigned detail)
{
	int changed;
	int left_exponent;

	/* A full expression takes nothing, not even in place of an item. */
	if (expression->count >= CALC_ITEMS_MAX)
		return 0;

	/* A sign right after the exponent's mark is the sign of the exponent. */
	left_exponent = 0;
	if (expression->caret > 0 && expression->items[expression->caret - 1].kind == CALC_EXPONENT)
		left_exponent = 1;

	/* Such a sign goes in as it stands. */
	if (left_exponent != 0 &&
	    (kind == CALC_ADD ||
	     kind == CALC_SUBTRACT)) {
		calc_put(expression, kind, 0U);

		/* Succeeded: the exponent has its sign. */
		return 1;
	}

	/* Each kind has its rules. */
	switch (kind) {
	case CALC_DIGIT:
	case CALC_POINT:
		changed = calc_insert_number(expression, kind, detail);
		break;
	case CALC_EXPONENT:
		changed = calc_insert_exponent(expression);
		break;
	case CALC_SUBTRACT:
		changed = calc_insert_minus(expression);
		break;
	case CALC_ADD:
	case CALC_MULTIPLY:
	case CALC_DIVIDE:
	case CALC_POWER:
	case CALC_ROOT:
		changed = calc_insert_operator(expression, kind);
		break;
	case CALC_PERCENT:
	case CALC_FACTORIAL:
	case CALC_SQUARE:
		changed = calc_insert_mark(expression, kind);
		break;
	case CALC_CLOSE:
		changed = calc_insert_close(expression);
		break;
	case CALC_VALUE:
	case CALC_KINDS:
		/* A value is put by calc_expression_insert_value. */
		changed = 0;
		break;
	default:
		changed = calc_insert_operand(expression, kind, detail);
		break;
	}

	/* A refused item leaves the expression as it was. */
	if (changed == 0)
		return 0;

	/* Succeeded: the expression changed. */
	return 1;
}

/*
 * Puts an answer at the caret as one item.
 */
int
calc_expression_insert_value(
	struct calc_expression *expression,
	const struct number *value)
{
	int slot;
	int times_before;
	int times_after;
	int changed;
	int kind;
	int inside;

	/* A full expression, and the middle of an exponent, take no value. */
	if (expression->count >= CALC_ITEMS_MAX)
		return 0;

	/* No value goes into the middle of an exponent. */
	inside = calc_in_exponent(expression, expression->caret - 1);
	if (inside != 0)
		return 0;

	/* The value needs a place that no item names. */
	slot = calc_free_value(expression);
	if (slot < 0)
		return 0;

	/* A number or a value beside it needs a times sign between them. */
	times_before = 0;
	if (expression->caret > 0) {
		kind = expression->items[expression->caret - 1].kind;
		if (kind == CALC_DIGIT ||
		    kind == CALC_POINT ||
		    kind == CALC_VALUE)
			times_before = 1;
	}

	/* So does one after it. */
	times_after = 0;
	if (expression->caret < expression->count) {
		kind = expression->items[expression->caret].kind;
		if (kind == CALC_DIGIT ||
		    kind == CALC_POINT ||
		    kind == CALC_VALUE)
			times_after = 1;
	}

	/* Puts the item, then keeps the number it names. */
	changed = calc_put_operand(expression, CALC_VALUE, (unsigned)slot, times_before, times_after);
	if (changed == 0)
		return 0;

	/* Keeps the number the item names. */
	expression->values[slot] = *value;

	/* Succeeded: the value is in the expression. */
	return 1;
}

/*
 * Puts every item of another expression at the caret, all or none.
 */
int
calc_expression_insert_all(
	struct calc_expression *expression,
	const struct calc_expression *other)
{
	struct calc_expression copy;
	const struct calc_item *item;
	int changed;
	int i;

	/* Puts them into a copy, which takes the place only when all went in. */
	copy = *expression;
	for (i = 0; i < other->count; i++) {
		item = &other->items[i];
		if (item->kind == CALC_VALUE)
			changed = calc_expression_insert_value(&copy, &other->values[item->detail]);
		else
			changed = calc_expression_insert(&copy, (enum calc_kind)item->kind, item->detail);

		/* Refuses a second point, and one in an exponent. */
		if (changed == 0)
			return 0;
	}

	/* Gives the expression the items of the copy. */
	*expression = copy;

	/* Succeeded: every item is in. */
	return 1;
}

/*
 * Takes away the item before the caret.
 */
int
calc_expression_delete_before(
	struct calc_expression *expression)
{
	/* Nothing stands before the start. */
	if (expression->caret <= 0)
		return 0;

	/* Takes the item the caret passes. */
	expression->caret--;
	calc_remove(expression, expression->caret, 1);

	/* Succeeded: one item is gone. */
	return 1;
}

/*
 * Takes away the item after the caret.
 */
int
calc_expression_delete_after(
	struct calc_expression *expression)
{
	/* Nothing stands after the end. */
	if (expression->caret >= expression->count)
		return 0;

	/* Takes the item at the caret. */
	calc_remove(expression, expression->caret, 1);

	/* Succeeded: one item is gone. */
	return 1;
}

/*
 * Puts the caret before an item, kept within the expression.
 */
int
calc_expression_set_caret(
	struct calc_expression *expression,
	int caret)
{
	/* The caret stays between the first and past the last item. */
	if (caret < 0)
		caret = 0;

	/* Nor past the last item. */
	if (caret > expression->count)
		caret = expression->count;

	/* A caret that stays did not move. */
	if (caret == expression->caret)
		return 0;

	/* Moves it. */
	expression->caret = caret;

	/* Succeeded: the caret moved. */
	return 1;
}

/*
 * Adds the closing parentheses missing at the end and puts the caret there.
 */
void
calc_expression_close(
	struct calc_expression *expression)
{
	int depth;
	int opens;
	int i;

	/* Counts the parentheses still open; a stray closing one closes nothing. */
	depth = 0;
	for (i = 0; i < expression->count; i++) {
		opens = calc_kind_opens((enum calc_kind)expression->items[i].kind);
		if (opens != 0)
			depth++;
		else if (expression->items[i].kind == CALC_CLOSE && depth > 0)
			depth--;
	}

	/* Closes them as far as there is room. */
	while (depth > 0 && expression->count < CALC_ITEMS_MAX) {
		calc_splice(expression, expression->count, CALC_CLOSE, 0U);
		depth--;
	}

	/* The caret goes to the end. */
	expression->caret = expression->count;
}

/*
 * Tells whether the expression holds anything to work out.
 */
int
calc_expression_has_work(
	const struct calc_expression *expression)
{
	int in_number;
	int i;

	/* Nothing, and one value alone, are their own answers. */
	if (expression->count == 0)
		return 0;

	/* One value alone is its own answer. */
	if (expression->count == 1 && expression->items[0].kind == CALC_VALUE)
		return 0;

	/* So is one number, with or without a minus sign before it. */
	i = 0;
	if (expression->items[0].kind == CALC_SUBTRACT)
		i = 1;

	/* Every item left must belong to the number. */
	for (; i < expression->count; i++) {
		in_number = calc_in_number(expression, i);
		if (in_number == 0)
			return 1;
	}

	/* Succeeded: it is only a number. */
	return 0;
}

/*
 * Tells whether the kind opens a parenthesis.
 */
int
calc_kind_opens(
	enum calc_kind kind)
{
	/* A parenthesis, and every function with its own. */
	if (kind == CALC_OPEN)
		return 1;

	/* Every function opens its own parenthesis. */
	if (kind >= CALC_SIN && kind < CALC_KINDS)
		return 1;

	/* Succeeded: it opens nothing. */
	return 0;
}

/*
 * Tells whether an operand can end with the kind.
 */
int
calc_kind_ends(
	enum calc_kind kind)
{
	/* A point ends one only beside a digit, which the caller looks at. */
	switch (kind) {
	case CALC_DIGIT:
	case CALC_POINT:
	case CALC_PI:
	case CALC_EULER:
	case CALC_VALUE:
	case CALC_CLOSE:
	case CALC_PERCENT:
	case CALC_FACTORIAL:
	case CALC_SQUARE:
	case CALC_LETTER:
		return 1;
	default:
		break;
	}

	/* Succeeded: an operand goes on after it. */
	return 0;
}

/*
 * Tells whether two expressions are the same but for the caret.
 */
int
calc_expression_same(
	const struct calc_expression *left,
	const struct calc_expression *right)
{
	const struct number *first;
	const struct number *second;
	int order;
	int i;

	/* Expressions of different lengths differ. */
	if (left->count != right->count)
		return 0;

	/* Each item must match; a value matches by its number, not by its place. */
	for (i = 0; i < left->count; i++) {
		if (left->items[i].kind != right->items[i].kind)
			return 0;

		/* A value's place among the values does not matter. */
		if (left->items[i].kind != CALC_VALUE) {
			if (left->items[i].detail != right->items[i].detail)
				return 0;

			/* Anything else must match in its detail too. */
			continue;
		}

		/* The numbers must be the same, and as exact. */
		first = &left->values[left->items[i].detail];
		second = &right->values[right->items[i].detail];
		order = number_compare(first, second);
		if (order != 0 || first->exact != second->exact)
			return 0;
	}

	/* Succeeded: the expressions are the same. */
	return 1;
}

/*
 * Writes the expression in a form that does not depend on the language.
 */
size_t
calc_expression_write(
	const struct calc_expression *expression,
	char *text,
	size_t size)
{
	const struct calc_item *item;
	size_t used;
	size_t length;
	int i;

	/* The room holds the longest expression. */
	assert(size >= CALC_TEXT_ROOM);

	/* Writes each item. */
	used = 0;
	for (i = 0; i < expression->count; i++) {
		item = &expression->items[i];
		switch (item->kind) {
		case CALC_DIGIT:
			text[used] = (char)('0' + item->detail);
			used++;
			break;
		case CALC_VALUE:
			/* A value is its number in brackets. */
			text[used] = '[';
			used++;
			length = number_to_text(&expression->values[item->detail], text + used, NUMBER_TEXT_ROOM);
			used += length;
			text[used] = ']';
			used++;
			break;
		case CALC_LETTER:
			text[used] = '\'';
			used++;
			text[used] = (char)item->detail;
			used++;
			break;
		default:
			length = strlen(calc_words[item->kind]);
			memcpy(text + used, calc_words[item->kind], length);
			used += length;
			break;
		}
	}

	/* Ends the text. */
	text[used] = '\0';

	/* Succeeded: reports the length. */
	return used;
}

/*
 * Reads an expression from its written form, with the caret at the end.
 */
int
calc_expression_read(
	struct calc_expression *expression,
	const char *text,
	size_t length)
{
	struct calc_expression parsed;
	size_t position;
	int values;
	int taken;

	/* Reads into an expression of its own, so that a bad text changes nothing. */
	calc_expression_clear(&parsed);
	position = 0;
	values = 0;
	while (position < length) {
		if (parsed.count >= CALC_ITEMS_MAX)
			return 0;

		/* Reads the next item. */
		taken = calc_read_item(&parsed, text, length, &position, &values);
		if (taken == 0)
			return 0;
	}

	/* The caret goes to the end of what was read. */
	parsed.caret = parsed.count;
	*expression = parsed;

	/* Succeeded: the expression holds what the text wrote. */
	return 1;
}

/* Tells whether the kind is an operator between two operands. */
static int
calc_is_operator(
	enum calc_kind kind)
{
	/* The operators that take each other's place. */
	switch (kind) {
	case CALC_ADD:
	case CALC_SUBTRACT:
	case CALC_MULTIPLY:
	case CALC_DIVIDE:
	case CALC_POWER:
	case CALC_ROOT:
		return 1;
	default:
		break;
	}

	/* Succeeded: it is not one. */
	return 0;
}

/* Tells whether the item at an index is the sign of an exponent. */
static int
calc_is_sign(
	const struct calc_expression *expression,
	int index)
{
	int kind;

	/* A plus or minus right after the exponent's mark. */
	if (index <= 0 || index >= expression->count)
		return 0;

	/* Only a plus or a minus is a sign. */
	kind = expression->items[index].kind;
	if (kind != CALC_ADD && kind != CALC_SUBTRACT)
		return 0;

	/* The mark of the exponent must stand before it. */
	if (expression->items[index - 1].kind != CALC_EXPONENT)
		return 0;

	/* Succeeded: it is the sign. */
	return 1;
}

/* Tells whether the item at an index is part of a number being typed. */
static int
calc_in_number(
	const struct calc_expression *expression,
	int index)
{
	int kind;
	int sign;

	/* Digits, the point, the exponent's mark and its sign. */
	kind = expression->items[index].kind;
	if (kind == CALC_DIGIT ||
	    kind == CALC_POINT ||
	    kind == CALC_EXPONENT)
		return 1;

	/* The sign of an exponent belongs to the number. */
	sign = calc_is_sign(expression, index);
	if (sign != 0)
		return 1;

	/* Succeeded: it is not. */
	return 0;
}

/* Tells whether the item at an index, if any, is an exponent's mark or sign. */
static int
calc_in_exponent(
	const struct calc_expression *expression,
	int index)
{
	int sign;

	/* Nothing stands before the start. */
	if (index < 0)
		return 0;

	/* The mark itself, or the sign that follows it. */
	if (expression->items[index].kind == CALC_EXPONENT)
		return 1;

	/* The sign of an exponent belongs to it. */
	sign = calc_is_sign(expression, index);
	if (sign != 0)
		return 1;

	/* Succeeded: an operand may stand here. */
	return 0;
}

/* Tells whether the number from start, going by step, holds an item of the kind. */
static int
calc_run_has(
	const struct calc_expression *expression,
	int start,
	int step,
	enum calc_kind kind)
{
	int in_number;
	int i;

	/* Walks while the items belong to the number. */
	for (i = start; i >= 0 && i < expression->count; i += step) {
		in_number = calc_in_number(expression, i);
		if (in_number == 0)
			break;

		/* This item is the kind asked for. */
		if (expression->items[i].kind == kind)
			return 1;
	}

	/* Succeeded: the number has none. */
	return 0;
}

/* Tells whether an operand ends with the item at an index. */
static int
calc_ends_at(
	const struct calc_expression *expression,
	int index)
{
	enum calc_kind kind;
	int ends;

	/* The kind alone decides, except for a point. */
	kind = (enum calc_kind)expression->items[index].kind;
	ends = calc_kind_ends(kind);
	if (ends == 0)
		return 0;

	/* Every other kind ends one. */
	if (kind != CALC_POINT)
		return 1;

	/* A point ends an operand only beside a digit. */
	if (index > 0 && expression->items[index - 1].kind == CALC_DIGIT)
		return 1;

	/* Or one after it. */
	if (index + 1 < expression->count && expression->items[index + 1].kind == CALC_DIGIT)
		return 1;

	/* Succeeded: a lone point is not a number yet. */
	return 0;
}

/* Gives the deepest nesting once an item of the kind stood at a position. */
static int
calc_depth_with(
	const struct calc_expression *expression,
	int position,
	enum calc_kind kind)
{
	enum calc_kind item;
	int depth;
	int deepest;
	int opens;
	int i;

	/* Walks the items with the new one in its place. */
	depth = 0;
	deepest = 0;
	for (i = 0; i <= expression->count; i++) {
		if (i == position) {
			opens = calc_kind_opens(kind);
			if (opens != 0)
				depth++;

			/* The level of the new parenthesis counts too. */
			if (depth > deepest)
				deepest = depth;
		}

		/* The new item may stand past the last one. */
		if (i == expression->count)
			break;

		/* Counts what this item opens or closes. */
		item = (enum calc_kind)expression->items[i].kind;
		opens = calc_kind_opens(item);
		if (opens != 0)
			depth++;
		else if (item == CALC_CLOSE && depth > 0)
			depth--;

		/* Keeps the deepest level. */
		if (depth > deepest)
			deepest = depth;
	}

	/* Succeeded: reports the deepest level. */
	return deepest;
}

/* Gives a place for a value that no item names, or -1. */
static int
calc_free_value(
	const struct calc_expression *expression)
{
	int used[CALC_VALUES_MAX];
	int i;

	/* Marks the places the items name. */
	memset(used, 0, sizeof(used));
	for (i = 0; i < expression->count; i++) {
		if (expression->items[i].kind == CALC_VALUE)
			used[expression->items[i].detail] = 1;
	}

	/* Takes the first one left. */
	for (i = 0; i < CALC_VALUES_MAX; i++) {
		if (used[i] == 0)
			return i;
	}

	/* Every place is taken. */
	return -1;
}

/* Puts one item at a position; the caller has checked there is room. */
static void
calc_splice(
	struct calc_expression *expression,
	int position,
	enum calc_kind kind,
	unsigned detail)
{
	size_t after;

	assert(expression->count < CALC_ITEMS_MAX);

	/* Moves the items from the position up by one. */
	after = (size_t)(expression->count - position) * sizeof(expression->items[0]);
	memmove(&expression->items[position + 1], &expression->items[position], after);
	expression->items[position].kind = (unsigned char)kind;
	expression->items[position].detail = (unsigned char)detail;
	expression->count++;
}

/* Takes a run of items away. */
static void
calc_remove(
	struct calc_expression *expression,
	int position,
	int count)
{
	size_t after;

	/* Moves the items past the run down over it. */
	after = (size_t)(expression->count - position - count) * sizeof(expression->items[0]);
	memmove(&expression->items[position], &expression->items[position + count], after);
	expression->count -= count;
}

/* Puts one item at the caret and moves the caret past it. */
static void
calc_put(
	struct calc_expression *expression,
	enum calc_kind kind,
	unsigned detail)
{
	/* Puts it where the caret stands. */
	calc_splice(expression, expression->caret, kind, detail);
	expression->caret++;
}

/* Puts an operand at the caret with a times sign before or after it as asked. */
static int
calc_put_operand(
	struct calc_expression *expression,
	enum calc_kind kind,
	unsigned detail,
	int times_before,
	int times_after)
{
	int needed;

	/* The operand and its times signs must all fit. */
	needed = 1 + times_before + times_after;
	if (expression->count + needed > CALC_ITEMS_MAX)
		return 0;

	/* The times sign before goes first; the one after stays past the caret. */
	if (times_before != 0)
		calc_put(expression, CALC_MULTIPLY, 0U);

	/* Puts the operand. */
	calc_put(expression, kind, detail);
	if (times_after != 0)
		calc_splice(expression, expression->caret, CALC_MULTIPLY, 0U);

	/* Succeeded: the operand is in. */
	return 1;
}

/* Puts a digit or a point. */
static int
calc_insert_number(
	struct calc_expression *expression,
	enum calc_kind kind,
	unsigned detail)
{
	int caret;
	int left;
	int right;
	int exponent;
	int times_before;
	int times_after;
	int changed;

	/* One number takes one point, and none in its exponent. */
	caret = expression->caret;
	if (kind == CALC_POINT) {
		left = calc_run_has(expression, caret - 1, -1, CALC_POINT);
		right = calc_run_has(expression, caret, 1, CALC_POINT);
		exponent = calc_run_has(expression, caret - 1, -1, CALC_EXPONENT);
		if (left != 0 ||
		    right != 0 ||
		    exponent != 0)
			return 0;
	}

	/* A value beside a digit is multiplied with it. */
	times_before = 0;
	if (caret > 0 && expression->items[caret - 1].kind == CALC_VALUE)
		times_before = 1;

	/* The same after it. */
	times_after = 0;
	if (caret < expression->count && expression->items[caret].kind == CALC_VALUE)
		times_after = 1;

	/* Puts it with the times signs. */
	changed = calc_put_operand(expression, kind, detail, times_before, times_after);
	if (changed == 0)
		return 0;

	/* Succeeded: the digit or the point is in. */
	return 1;
}

/* Puts the mark of an exponent, which a number with a digit takes once. */
static int
calc_insert_exponent(
	struct calc_expression *expression)
{
	int caret;
	int digit;
	int left;
	int right;
	int point;

	/* There must be a digit before it. */
	caret = expression->caret;
	digit = calc_run_has(expression, caret - 1, -1, CALC_DIGIT);
	if (digit == 0)
		return 0;

	/* A number has one exponent, and no point after it. */
	left = calc_run_has(expression, caret - 1, -1, CALC_EXPONENT);
	right = calc_run_has(expression, caret, 1, CALC_EXPONENT);
	point = calc_run_has(expression, caret, 1, CALC_POINT);
	if (left != 0 ||
	    right != 0 ||
	    point != 0)
		return 0;

	/* Puts the mark. */
	calc_put(expression, CALC_EXPONENT, 0U);

	/* Succeeded: the number has its exponent's mark. */
	return 1;
}

/* Puts a minus, which may stand after an operator as the sign of a number. */
static int
calc_insert_minus(
	struct calc_expression *expression)
{
	struct calc_item *left;

	/* Two minus signs do not follow each other, and a minus takes a plus's place. */
	if (expression->caret > 0) {
		left = &expression->items[expression->caret - 1];
		if (left->kind == CALC_SUBTRACT)
			return 0;

		/* A plus before it becomes the minus. */
		if (left->kind == CALC_ADD) {
			left->kind = CALC_SUBTRACT;

			/* Succeeded: the plus became a minus. */
			return 1;
		}
	}

	/* Puts the minus at the caret. */
	calc_put(expression, CALC_SUBTRACT, 0U);

	/* Succeeded: the minus is in. */
	return 1;
}

/* Puts an operator, which takes the place of the operators before the caret. */
static int
calc_insert_operator(
	struct calc_expression *expression,
	enum calc_kind kind)
{
	enum calc_kind left;
	int start;
	int operator;
	int sign;
	int ends;

	/* Finds where the run of operators before the caret starts; an exponent's sign is not one. */
	start = expression->caret;
	while (start > 0) {
		left = (enum calc_kind)expression->items[start - 1].kind;
		operator = calc_is_operator(left);
		sign = calc_is_sign(expression, start - 1);
		if (operator == 0 || sign != 0)
			break;

		/* This operator goes in the run too. */
		start--;
	}

	/* An operator needs an operand before the run; without one, nothing changes. */
	if (start == 0)
		return 0;

	/* The item before the run must end an operand. */
	ends = calc_ends_at(expression, start - 1);
	if (ends == 0)
		return 0;

	/* The same operator alone stays. */
	if (expression->caret - start == 1 && expression->items[start].kind == kind)
		return 0;

	/* Puts the operator where the run was. */
	calc_remove(expression, start, expression->caret - start);
	expression->caret = start;
	calc_put(expression, kind, 0U);

	/* Succeeded: the operator is in. */
	return 1;
}

/* Puts a percent, a factorial or a square, which follow an operand. */
static int
calc_insert_mark(
	struct calc_expression *expression,
	enum calc_kind kind)
{
	int ends;

	/* It needs an operand before it. */
	if (expression->caret == 0)
		return 0;

	/* The item before the caret must end an operand. */
	ends = calc_ends_at(expression, expression->caret - 1);
	if (ends == 0)
		return 0;

	/* Puts the mark. */
	calc_put(expression, kind, 0U);

	/* Succeeded: the mark is in. */
	return 1;
}

/* Puts a closing parenthesis, when one is open before the caret after an operand. */
static int
calc_insert_close(
	struct calc_expression *expression)
{
	int depth;
	int opens;
	int ends;
	int i;

	/* It needs an operand before it. */
	if (expression->caret == 0)
		return 0;

	/* The item before the caret must end an operand. */
	ends = calc_ends_at(expression, expression->caret - 1);
	if (ends == 0)
		return 0;

	/* It must close a parenthesis that is open here. */
	depth = 0;
	for (i = 0; i < expression->caret; i++) {
		opens = calc_kind_opens((enum calc_kind)expression->items[i].kind);
		if (opens != 0)
			depth++;
		else if (expression->items[i].kind == CALC_CLOSE && depth > 0)
			depth--;
	}

	/* Without one there is nothing to close. */
	if (depth == 0)
		return 0;

	/* Puts the closing parenthesis. */
	calc_put(expression, CALC_CLOSE, 0U);

	/* Succeeded: the parenthesis is closed. */
	return 1;
}

/* Puts a constant, a letter, a parenthesis or a function. */
static int
calc_insert_operand(
	struct calc_expression *expression,
	enum calc_kind kind,
	unsigned detail)
{
	int inside;
	int opens;
	int depth;

	/* No operand starts in the middle of an exponent. */
	inside = calc_in_exponent(expression, expression->caret - 1);
	if (inside != 0)
		return 0;

	/* Parentheses nest only so deep. */
	opens = calc_kind_opens(kind);
	if (opens != 0) {
		depth = calc_depth_with(expression, expression->caret, kind);
		if (depth > CALC_DEPTH_MAX)
			return 0;
	}

	/* Puts the operand. */
	calc_put(expression, kind, detail);

	/* Succeeded: the operand is in. */
	return 1;
}

/* Reads one item of a written expression and appends it. */
static int
calc_read_item(
	struct calc_expression *expression,
	const char *text,
	size_t length,
	size_t *position,
	int *values)
{
	enum number_status status;
	const char *here;
	size_t matched;
	size_t end;
	size_t remaining;
	int kind;
	unsigned detail;

	/* Looks at the first character: a value, a letter, a digit or a word. */
	here = text + *position;
	remaining = length - *position;
	detail = 0U;
	if (here[0] == '[') {
		/* The number runs to the closing bracket. */
		for (end = 1; end < remaining; end++) {
			if (here[end] == ']')
				break;
		}

		/* Refuses a missing bracket, and more values than there is room for. */
		if (end >= remaining || *values >= CALC_VALUES_MAX)
			return 0;

		/* Reads the number between the brackets. */
		status = number_from_text(&expression->values[*values], here + 1, end - 1);
		if (status != NUMBER_OK)
			return 0;

		/* Records which value the item names. */
		kind = CALC_VALUE;
		detail = (unsigned)*values;
		(*values)++;
		matched = end + 1;
	} else if (here[0] == '\'') {
		if (remaining < 2 ||
		    here[1] < 'a' ||
		    here[1] > 'z')
			return 0;

		/* The letter is the item's detail. */
		kind = CALC_LETTER;
		detail = (unsigned)here[1];
		matched = 2;
	} else if (here[0] >= '0' && here[0] <= '9') {
		kind = CALC_DIGIT;
		detail = (unsigned)(here[0] - '0');
		matched = 1;
	} else {
		kind = calc_match_word(here, remaining, &matched);
		if (kind < 0)
			return 0;
	}

	/* Appends it; the written form is taken as it stands. */
	calc_splice(expression, expression->count, (enum calc_kind)kind, detail);
	*position += matched;

	/* Succeeded: one item is read. */
	return 1;
}

/* Gives the kind whose word matches the most of a text, or -1. */
static int
calc_match_word(
	const char *text,
	size_t length,
	size_t *matched)
{
	size_t size;
	size_t best;
	int found;
	int order;
	int kind;

	/* The longest word that fits wins: "sinh(" over "sin(", "sqrt(" over "s". */
	best = 0;
	found = -1;
	for (kind = 0; kind < CALC_KINDS; kind++) {
		if (calc_words[kind] == NULL)
			continue;

		/* A longer word that fits in the text is tried. */
		size = strlen(calc_words[kind]);
		if (size > length || size <= best)
			continue;

		/* Compares the word with the text. */
		order = memcmp(text, calc_words[kind], size);
		if (order == 0) {
			best = size;
			found = kind;
		}
	}

	/* Gives how much of the text the word took. */
	*matched = best;

	/* Succeeded: reports the kind, or that none fits. */
	return found;
}
