/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Working out the expression.
 *
 * The items are read by recursive descent, the weakest operators first:
 *
 *   expression = term { ("+" | "-") term }
 *   term       = unary { ("*" | "/") unary | power }
 *   unary      = { "+" | "-" } power
 *   power      = postfix [ ("^" | "r") unary ]
 *   postfix    = atom { "%" | "!" | "s" }
 *   atom       = number | "p" | "e" | value
 *              | ( "(" | function ) expression ( ")" | end )
 *
 * A term with no sign before its next operand multiplies, as strongly as a
 * written sign.  An expression that is not finished is told before one that
 * has no answer: after a failure of the arithmetic the reading goes on, but
 * nothing more is worked out.  Nothing here allocates.
 */

#include "evaluate.h"

#include "function.h"
#include "hyperbolic.h"
#include "number-root.h"

/* The deepest the powers and parentheses may nest, so that the stack stays small. */
#define EVALUATE_DEPTH_MAX	200

/*
 * The state of one working out: the items, how far they are read, and the
 * first failure.  It lives only while calc_evaluate runs.
 */
struct evaluator {
	const struct calc_expression *expression;
	enum number_angle unit;
	int position;
	int depth;
	enum calc_status status;	/* The first failure; reading goes on, working out stops. */
};

/*
 * One operand as a level of the rules hands it up.
 */
struct operand {
	struct number value;
	int percent;	/* The value is a factor alone whose last sign is "%". */
	int euler;	/* The value is the constant e alone. */
};

static void read_expression(struct evaluator *evaluator, struct operand *operand);
static void read_term(struct evaluator *evaluator, struct operand *operand);
static void read_unary(struct evaluator *evaluator, struct operand *operand);
static void read_power(struct evaluator *evaluator, struct operand *operand);
static void read_postfix(struct evaluator *evaluator, struct operand *operand);
static void read_atom(struct evaluator *evaluator, struct operand *operand);
static void read_number(struct evaluator *evaluator, struct operand *operand);
static void read_group(struct evaluator *evaluator, struct operand *operand, enum calc_kind kind);
static void apply_function(struct evaluator *evaluator, struct operand *operand, enum calc_kind kind);
static int next_kind(const struct evaluator *evaluator);
static int starts_operand(int kind);
static void note_status(struct evaluator *evaluator, enum number_status status);
static void stop_unfinished(struct evaluator *evaluator);

/*
 * Works an expression out.
 *
 * Parentheses left open are closed at its end, and *answer is set only with
 * CALC_OK.
 */
enum calc_status
calc_evaluate(
	struct number *answer,
	const struct calc_expression *expression,
	enum number_angle unit)
{
	struct evaluator evaluator;
	struct operand result;

	/* Reads from the first item. */
	evaluator.expression = expression;
	evaluator.unit = unit;
	evaluator.position = 0;
	evaluator.depth = 0;
	evaluator.status = CALC_OK;
	read_expression(&evaluator, &result);

	/* An item left over, such as a stray ")" or a letter, leaves it unfinished. */
	if (evaluator.position != expression->count)
		stop_unfinished(&evaluator);

	/* The answer is given only when nothing failed. */
	if (evaluator.status == CALC_OK)
		*answer = result.value;

	/* Succeeded: reports what the expression came to. */
	return evaluator.status;
}

/* Reads terms added and subtracted. */
static void
read_expression(
	struct evaluator *evaluator,
	struct operand *operand)
{
	struct operand right;
	enum number_status status;
	int kind;

	/* The first term. */
	read_term(evaluator, operand);

	/* Each further term is added or subtracted. */
	for (;;) {
		kind = next_kind(evaluator);
		if (kind != CALC_ADD && kind != CALC_SUBTRACT)
			break;

		/* Passes the sign and reads the term after it. */
		evaluator->position++;
		read_term(evaluator, &right);
		if (evaluator->status != CALC_OK)
			continue;

		/* "a + b%" adds b percent of a. */
		if (right.percent != 0) {
			status = number_multiply(&right.value, &operand->value, &right.value);
			note_status(evaluator, status);
			if (evaluator->status != CALC_OK)
				continue;
		}

		/* Adds or takes away the term. */
		if (kind == CALC_ADD)
			status = number_add(&operand->value, &operand->value, &right.value);
		else
			status = number_subtract(&operand->value, &operand->value, &right.value);

		/* Records a failure; the sum is neither a percentage nor the constant e. */
		note_status(evaluator, status);
		operand->percent = 0;
		operand->euler = 0;
	}
}

/* Reads factors multiplied and divided, the multiplication sign left out or not. */
static void
read_term(
	struct evaluator *evaluator,
	struct operand *operand)
{
	struct operand right;
	enum number_status status;
	int kind;
	int starts;

	/* The first factor. */
	read_unary(evaluator, operand);

	/* Each further factor is multiplied or divided. */
	for (;;) {
		kind = next_kind(evaluator);
		if (kind == CALC_MULTIPLY || kind == CALC_DIVIDE) {
			evaluator->position++;
			read_unary(evaluator, &right);
		} else {
			starts = starts_operand(kind);
			if (starts == 0)
				break;

			/* A times sign left out: the factor is a power of its own. */
			kind = CALC_MULTIPLY;
			read_power(evaluator, &right);
		}

		/* A factor among others is no percentage of a sum. */
		operand->percent = 0;
		operand->euler = 0;
		if (evaluator->status != CALC_OK)
			continue;

		/* Multiplies or divides by the factor. */
		if (kind == CALC_MULTIPLY)
			status = number_multiply(&operand->value, &operand->value, &right.value);
		else
			status = number_divide(&operand->value, &operand->value, &right.value);

		/* Records a failure of the arithmetic. */
		note_status(evaluator, status);
	}
}

/* Reads the signs before a power. */
static void
read_unary(
	struct evaluator *evaluator,
	struct operand *operand)
{
	int kind;
	int signs;
	int minus;

	/* Counts the signs; only an odd number of minus signs turns the value round. */
	signs = 0;
	minus = 0;
	for (;;) {
		kind = next_kind(evaluator);
		if (kind != CALC_ADD && kind != CALC_SUBTRACT)
			break;

		/* Each minus sign flips the sign. */
		if (kind == CALC_SUBTRACT)
			minus = !minus;

		/* Passes the sign. */
		signs++;
		evaluator->position++;
	}

	/* Reads what the signs stand before. */
	read_power(evaluator, operand);

	/* A signed e is no longer the constant alone. */
	if (signs > 0)
		operand->euler = 0;

	/* Turns the value round for an odd number of minus signs. */
	if (minus != 0 && evaluator->status == CALC_OK)
		number_negate(&operand->value);
}

/* Reads a value raised to a power, or a root taken of one. */
static void
read_power(
	struct evaluator *evaluator,
	struct operand *operand)
{
	struct operand right;
	enum number_status status;
	int kind;

	/* The base, or the root's index. */
	read_postfix(evaluator, operand);
	kind = next_kind(evaluator);
	if (kind != CALC_POWER && kind != CALC_ROOT)
		return;

	/* The right side binds to the right, so it nests. */
	evaluator->position++;
	evaluator->depth++;
	if (evaluator->depth > EVALUATE_DEPTH_MAX)
		stop_unfinished(evaluator);

	/* Reads the right side. */
	read_unary(evaluator, &right);
	evaluator->depth--;

	/* A power of the constant e is the exponential function. */
	if (evaluator->status == CALC_OK) {
		if (kind == CALC_ROOT)
			status = number_root(&operand->value, &operand->value, &right.value);
		else if (operand->euler != 0)
			status = number_exp(&operand->value, &right.value);
		else
			status = number_power(&operand->value, &operand->value, &right.value);

		/* Records a failure of the arithmetic. */
		note_status(evaluator, status);
	}

	/* The result is neither a percentage nor the constant e. */
	operand->percent = 0;
	operand->euler = 0;
}

/* Reads an operand with the marks that follow it. */
static void
read_postfix(
	struct evaluator *evaluator,
	struct operand *operand)
{
	struct number hundred;
	enum number_status status;
	int kind;

	/* The operand itself. */
	read_atom(evaluator, operand);

	/* Each mark works on what stands before it. */
	for (;;) {
		kind = next_kind(evaluator);
		if (kind != CALC_PERCENT &&
		    kind != CALC_FACTORIAL &&
		    kind != CALC_SQUARE)
			break;

		/* Passes the mark; only a last "%" makes the value a percentage. */
		evaluator->position++;
		operand->percent = 0;
		operand->euler = 0;
		if (kind == CALC_PERCENT)
			operand->percent = 1;

		/* Nothing is worked out after a failure. */
		if (evaluator->status != CALC_OK)
			continue;

		/* Works out the mark. */
		if (kind == CALC_PERCENT) {
			number_from_integer(&hundred, 100L);
			status = number_divide(&operand->value, &operand->value, &hundred);
		} else if (kind == CALC_FACTORIAL) {
			status = number_factorial(&operand->value, &operand->value);
		} else {
			status = number_multiply(&operand->value, &operand->value, &operand->value);
		}

		/* Records a failure of the arithmetic. */
		note_status(evaluator, status);
	}
}

/* Reads a number, a constant, a value or a group in parentheses. */
static void
read_atom(
	struct evaluator *evaluator,
	struct operand *operand)
{
	const struct calc_item *item;
	int kind;
	int opens;

	/* The value stays 0 when nothing is worked out. */
	number_zero(&operand->value);
	operand->percent = 0;
	operand->euler = 0;

	/* An operand must stand here. */
	kind = next_kind(evaluator);
	switch (kind) {
	case CALC_DIGIT:
	case CALC_POINT:
		read_number(evaluator, operand);
		break;
	case CALC_PI:
		evaluator->position++;
		if (evaluator->status == CALC_OK)
			number_pi(&operand->value);

		break;
	case CALC_EULER:
		evaluator->position++;
		operand->euler = 1;
		if (evaluator->status == CALC_OK)
			number_euler(&operand->value);

		break;
	case CALC_VALUE:
		item = &evaluator->expression->items[evaluator->position];
		operand->value = evaluator->expression->values[item->detail];
		evaluator->position++;
		break;
	default:
		opens = 0;
		if (kind >= 0)
			opens = calc_kind_opens((enum calc_kind)kind);

		/* Without an operand here the expression is not finished. */
		if (opens == 0) {
			stop_unfinished(evaluator);
			break;
		}

		/* Reads the group. */
		read_group(evaluator, operand, (enum calc_kind)kind);
		break;
	}
}

/* Reads a number typed digit by digit, with its point and its exponent. */
static void
read_number(
	struct evaluator *evaluator,
	struct operand *operand)
{
	const struct calc_expression *expression;
	char text[CALC_ITEMS_MAX + 1];
	enum number_status status;
	size_t length;
	int kind;
	int last;
	char written;

	/* Copies the run of the number's items in the form number_from_text reads. */
	expression = evaluator->expression;
	length = 0;
	last = -1;
	while (evaluator->position < expression->count) {
		kind = expression->items[evaluator->position].kind;
		if (kind == CALC_DIGIT)
			written = (char)('0' + expression->items[evaluator->position].detail);
		else if (kind == CALC_POINT)
			written = '.';
		else if (kind == CALC_EXPONENT)
			written = 'E';
		else if (kind == CALC_ADD && last == CALC_EXPONENT)
			written = '+';
		else if (kind == CALC_SUBTRACT && last == CALC_EXPONENT)
			written = '-';
		else
			break;

		/* Keeps the character. */
		text[length] = written;
		length++;
		last = kind;
		evaluator->position++;
	}

	/* A number with a second point, or no digit where one belongs, is not finished. */
	status = number_from_text(&operand->value, text, length);
	if (status == NUMBER_BAD_TEXT) {
		stop_unfinished(evaluator);
		return;
	}

	/* A number too large is a failure of the arithmetic. */
	note_status(evaluator, status);
}

/* Reads a parenthesis or a function with what it holds. */
static void
read_group(
	struct evaluator *evaluator,
	struct operand *operand,
	enum calc_kind kind)
{
	int next;

	/* What it holds nests one deeper. */
	evaluator->position++;
	evaluator->depth++;
	if (evaluator->depth > EVALUATE_DEPTH_MAX)
		stop_unfinished(evaluator);

	/* Reads what it holds. */
	read_expression(evaluator, operand);
	evaluator->depth--;

	/* It ends with ")" or with the end of the expression. */
	next = next_kind(evaluator);
	if (next == CALC_CLOSE)
		evaluator->position++;
	else if (next >= 0)
		stop_unfinished(evaluator);

	/* Applies the function of the group. */
	if (evaluator->status == CALC_OK)
		apply_function(evaluator, operand, kind);

	/* A group is neither a percentage nor the constant e. */
	operand->percent = 0;
	operand->euler = 0;
}

/* Applies the function a group opened with, if any. */
static void
apply_function(
	struct evaluator *evaluator,
	struct operand *operand,
	enum calc_kind kind)
{
	struct number *value;
	enum number_angle unit;
	enum number_status status;

	/* Each function replaces the value with its answer. */
	value = &operand->value;
	unit = evaluator->unit;
	status = NUMBER_OK;
	switch (kind) {
	case CALC_SIN:
		status = number_sin(value, value, unit);
		break;
	case CALC_COS:
		status = number_cos(value, value, unit);
		break;
	case CALC_TAN:
		status = number_tan(value, value, unit);
		break;
	case CALC_ARCSIN:
		status = number_arcsin(value, value, unit);
		break;
	case CALC_ARCCOS:
		status = number_arccos(value, value, unit);
		break;
	case CALC_ARCTAN:
		status = number_arctan(value, value, unit);
		break;
	case CALC_SINH:
		status = number_sinh(value, value);
		break;
	case CALC_COSH:
		status = number_cosh(value, value);
		break;
	case CALC_TANH:
		status = number_tanh(value, value);
		break;
	case CALC_ARSINH:
		status = number_arsinh(value, value);
		break;
	case CALC_ARCOSH:
		status = number_arcosh(value, value);
		break;
	case CALC_ARTANH:
		status = number_artanh(value, value);
		break;
	case CALC_LN:
		status = number_ln(value, value);
		break;
	case CALC_LOG:
		status = number_log10(value, value);
		break;
	case CALC_LOG2:
		status = number_log2(value, value);
		break;
	case CALC_SQUARE_ROOT:
		status = number_square_root(value, value);
		break;
	case CALC_CUBE_ROOT:
		status = number_cube_root(value, value);
		break;
	case CALC_ABSOLUTE:
		value->negative = 0;
		break;
	default:
		/* A plain parenthesis changes nothing. */
		break;
	}

	/* Records a failure of the function. */
	note_status(evaluator, status);
}

/* Gives the kind of the next item, or -1 at the end. */
static int
next_kind(
	const struct evaluator *evaluator)
{
	/* The end has no kind. */
	if (evaluator->position >= evaluator->expression->count)
		return -1;

	/* Succeeded: the next item's kind. */
	return evaluator->expression->items[evaluator->position].kind;
}

/* Tells whether an item of the kind starts an operand, so that a times sign may be left out. */
static int
starts_operand(
	int kind)
{
	int opens;

	/* Numbers, constants and values. */
	if (kind == CALC_DIGIT ||
	    kind == CALC_POINT ||
	    kind == CALC_VALUE ||
	    kind == CALC_PI ||
	    kind == CALC_EULER)
		return 1;

	/* The end starts none. */
	if (kind < 0)
		return 0;

	/* Groups. */
	opens = calc_kind_opens((enum calc_kind)kind);
	if (opens != 0)
		return 1;

	/* Succeeded: an operator or a mark starts none. */
	return 0;
}

/* Records the first failure of the arithmetic. */
static void
note_status(
	struct evaluator *evaluator,
	enum number_status status)
{
	/* Only the first failure counts, and success is none. */
	if (evaluator->status != CALC_OK)
		return;

	/* Each failure of a number has its status. */
	switch (status) {
	case NUMBER_OK:
		break;
	case NUMBER_BAD_TEXT:
		evaluator->status = CALC_UNFINISHED;
		break;
	case NUMBER_DIVIDE_BY_ZERO:
		evaluator->status = CALC_DIVIDE_BY_ZERO;
		break;
	case NUMBER_NOT_REAL:
		evaluator->status = CALC_NOT_REAL;
		break;
	case NUMBER_TOO_LARGE:
		evaluator->status = CALC_TOO_LARGE;
		break;
	case NUMBER_NOT_DEFINED:
		evaluator->status = CALC_NOT_DEFINED;
		break;
	}
}

/* Ends the reading: the expression is not finished, whatever else it was. */
static void
stop_unfinished(
	struct evaluator *evaluator)
{
	/* With nothing left to read, every level returns. */
	evaluator->status = CALC_UNFINISHED;
	evaluator->position = evaluator->expression->count;
}
