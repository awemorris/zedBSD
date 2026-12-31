/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The expression a person types into the calculator: a row of items with a
 * caret, the rules under which keys change it, and its written form.
 */

#ifndef CALCULATOR_EXPRESSION_H
#define CALCULATOR_EXPRESSION_H

#include "number.h"

#include <stddef.h>

/* The most items and values an expression holds, and how deep its parentheses nest. */
#define CALC_ITEMS_MAX	500
#define CALC_VALUES_MAX	8
#define CALC_DEPTH_MAX	64

/* The room of calc_expression_write's longest text: values, items and the end. */
#define CALC_TEXT_ROOM	4096

/*
 * What one item of an expression is.  A function's item holds its opening
 * parenthesis, so that the two go together.
 */
enum calc_kind {
	CALC_DIGIT,		/* detail: 0 to 9 */
	CALC_POINT,
	CALC_EXPONENT,		/* the ten's power of a number, as in 1E3 */
	CALC_ADD,
	CALC_SUBTRACT,		/* also the sign of a number */
	CALC_MULTIPLY,
	CALC_DIVIDE,
	CALC_POWER,
	CALC_ROOT,		/* the root's index stands on its left */
	CALC_OPEN,
	CALC_CLOSE,
	CALC_PERCENT,
	CALC_FACTORIAL,
	CALC_SQUARE,
	CALC_PI,
	CALC_EULER,
	CALC_VALUE,		/* detail: which of the expression's values */
	CALC_LETTER,		/* detail: 'a' to 'z', of a name being typed */
	CALC_SIN,
	CALC_COS,
	CALC_TAN,
	CALC_ARCSIN,
	CALC_ARCCOS,
	CALC_ARCTAN,
	CALC_SINH,
	CALC_COSH,
	CALC_TANH,
	CALC_ARSINH,
	CALC_ARCOSH,
	CALC_ARTANH,
	CALC_LN,
	CALC_LOG,
	CALC_LOG2,
	CALC_SQUARE_ROOT,
	CALC_CUBE_ROOT,
	CALC_ABSOLUTE,
	CALC_KINDS
};

/* One item: its kind and, for a digit, a letter or a value, which. */
struct calc_item {
	unsigned char kind;
	unsigned char detail;
};

/*
 * An expression being typed: its items, the caret before items[caret], and
 * the answers put into it whole (CALC_VALUE).  A value no item names is free.
 * A struct is copied by assignment.
 */
struct calc_expression {
	struct calc_item items[CALC_ITEMS_MAX];
	int count;
	int caret;
	struct number values[CALC_VALUES_MAX];
};

/* Empties the expression. */
void calc_expression_clear(struct calc_expression *expression);

/*
 * Puts an item at the caret under the rules of a calculator's keys (an
 * operator takes the place of the one before it, a second point is refused).
 * Returns 1 when the expression changed, 0 when it was refused.  CALC_VALUE is
 * not given here.
 */
int calc_expression_insert(struct calc_expression *expression, enum calc_kind kind, unsigned detail);

/* Puts an answer at the caret as one item; as calc_expression_insert. */
int calc_expression_insert_value(struct calc_expression *expression, const struct number *value);

/* Puts every item of other at the caret by the same rules: all or, with 0, none. */
int calc_expression_insert_all(struct calc_expression *expression, const struct calc_expression *other);

/* Takes away the item before or after the caret; 0 when there is none. */
int calc_expression_delete_before(struct calc_expression *expression);
int calc_expression_delete_after(struct calc_expression *expression);

/* Puts the caret before item caret, kept within 0 to count; 1 when it moved. */
int calc_expression_set_caret(struct calc_expression *expression, int caret);

/* Adds the closing parentheses missing at the end, and puts the caret there. */
void calc_expression_close(struct calc_expression *expression);

/* Tells whether there is anything to work out: more than one number, one value or nothing. */
int calc_expression_has_work(const struct calc_expression *expression);

/* Tells whether the kind opens a parenthesis: CALC_OPEN and every function. */
int calc_kind_opens(enum calc_kind kind);

/* Tells whether an operand can end with the kind, so that an operator or "%" may follow it. */
int calc_kind_ends(enum calc_kind kind);

/* Tells whether two expressions are the same but for the caret. */
int calc_expression_same(const struct calc_expression *left, const struct calc_expression *right);

/*
 * Writes the expression in letters, digits and signs that do not depend on the
 * language (the history's file), and reads it back.  Writing returns the
 * length; size is at least CALC_TEXT_ROOM.  Reading returns 1, or 0 for a text
 * that is not one, which leaves *expression as it was; the caret is at the end.
 */
size_t calc_expression_write(const struct calc_expression *expression, char *text, size_t size);
int calc_expression_read(struct calc_expression *expression, const char *text, size_t length);

#endif
