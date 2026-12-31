/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the calculator does.
 *
 * Every change to the expression goes through one path, which lets the answer
 * and the failure go, keeps the expression for undo and works out the answer
 * so far.  The list of kept expressions holds the present one too, so that
 * undo and redo move a place along it.  Moving the caret is not a change: it
 * is only noted on the kept expression, so that undo returns to where it was.
 * Nothing here draws, stores or allocates.
 */

#include "engine.h"

#include "paste.h"

#include <string.h>

static void engine_changed(struct calc_engine *engine);
static void engine_remember(struct calc_engine *engine);
static void engine_live(struct calc_engine *engine);
static void engine_restore(struct calc_engine *engine);
static void engine_forget_answer(struct calc_engine *engine);
static int engine_takes_answer(enum calc_kind kind);
static int engine_begin(const struct calc_engine *engine, const struct calc_item *first, struct calc_expression *next);
static int engine_put(const struct calc_engine *engine, struct calc_expression *expression, const struct calc_item *item);
static int engine_delete(struct calc_engine *engine, int before);

/*
 * Starts an empty calculator that counts angles in degrees.
 */
void
calc_engine_init(
	struct calc_engine *engine)
{
	/* An empty expression, no answer, and only that expression kept. */
	memset(engine, 0, sizeof(*engine));
	engine->unit = NUMBER_DEGREES;
	engine->failure = CALC_OK;
	number_zero(&engine->answer);
	number_zero(&engine->live);
	number_zero(&engine->last);
	engine->undo_count = 1;
	engine->undo_place = 0;
}

/*
 * Presses the key of an item.
 *
 * After "=", an operator or a mark after an operand goes on from the answer,
 * and anything else starts a new expression.
 */
int
calc_engine_press(
	struct calc_engine *engine,
	enum calc_kind kind,
	unsigned detail)
{
	struct calc_expression next;
	int takes;
	int changed;

	/* While it is typed, the key works on the expression itself. */
	if (engine->answered == 0) {
		changed = calc_expression_insert(&engine->expression, kind, detail);
		if (changed == 0)
			return 0;

		/* Follows the change. */
		engine_changed(engine);

		/* Succeeded: the item is in. */
		return 1;
	}

	/* After "=", a closing parenthesis or an exponent has nothing to go on. */
	if (kind == CALC_CLOSE || kind == CALC_EXPONENT)
		return 0;

	/* The new expression, started from the answer where the key follows one. */
	calc_expression_clear(&next);
	takes = engine_takes_answer(kind);
	if (takes != 0)
		calc_expression_insert_value(&next, &engine->answer);

	/* Puts the key's item after it. */
	changed = calc_expression_insert(&next, kind, detail);
	if (changed == 0)
		return 0;

	/* The new expression takes the place of the answered one. */
	engine->expression = next;
	engine_changed(engine);

	/* Succeeded: a new expression is begun. */
	return 1;
}

/*
 * Presses the one key of both parentheses.
 */
int
calc_engine_press_parenthesis(
	struct calc_engine *engine)
{
	struct calc_expression closed;
	int changed;

	/* While it is typed, the key closes where it may; after "=" it opens a new expression. */
	if (engine->answered == 0) {
		/* Closes where a closing one is taken. */
		closed = engine->expression;
		changed = calc_expression_insert(&closed, CALC_CLOSE, 0U);
		if (changed != 0) {
			engine->expression = closed;
			engine_changed(engine);

			/* Succeeded: a parenthesis is closed. */
			return 1;
		}
	}

	/* Opens otherwise. */
	changed = calc_engine_press(engine, CALC_OPEN, 0U);
	if (changed == 0)
		return 0;

	/* Succeeded: a parenthesis is opened. */
	return 1;
}

/*
 * Puts several items in at the caret, in place of the ones just before it.
 *
 * The change is made on a copy, which takes the expression's place only when
 * every item was taken out and put in, so that one undo takes all of it back.
 */
int
calc_engine_press_items(
	struct calc_engine *engine,
	int take,
	const struct calc_item *items,
	int count)
{
	struct calc_expression next;
	int changed;
	int i;

	/* After "=" with nothing taken, the first item decides what the new expression starts from. */
	if (engine->answered != 0 && take == 0) {
		if (count <= 0)
			return 0;

		/* Starts the new expression. */
		changed = engine_begin(engine, &items[0], &next);
		if (changed == 0)
			return 0;
	} else {
		next = engine->expression;
	}

	/* The items asked for go. */
	for (i = 0; i < take; i++) {
		changed = calc_expression_delete_before(&next);
		if (changed == 0)
			return 0;
	}

	/* Then every new one goes in, or nothing is changed. */
	for (i = 0; i < count; i++) {
		changed = engine_put(engine, &next, &items[i]);
		if (changed == 0)
			return 0;
	}

	/* The changed expression takes the old one's place. */
	engine->expression = next;
	engine_changed(engine);

	/* Succeeded: the items are in. */
	return 1;
}

/*
 * Puts a number in at the caret.
 */
int
calc_engine_insert_value(
	struct calc_engine *engine,
	const struct number *value)
{
	struct calc_expression next;
	int changed;

	/* While it is typed, the number goes into the expression itself. */
	if (engine->answered == 0) {
		changed = calc_expression_insert_value(&engine->expression, value);
		if (changed == 0)
			return 0;

		/* Follows the change. */
		engine_changed(engine);

		/* Succeeded: the number is in. */
		return 1;
	}

	/* After "=" it starts a new expression. */
	calc_expression_clear(&next);
	changed = calc_expression_insert_value(&next, value);
	if (changed == 0)
		return 0;

	/* The new expression takes the place of the answered one. */
	engine->expression = next;
	engine_changed(engine);

	/* Succeeded: a new expression is begun. */
	return 1;
}

/*
 * Presses "=".
 *
 * Returns 1 when a calculation was made; the parentheses it closed stay in the
 * expression, where undo takes them out again.
 */
int
calc_engine_equals(
	struct calc_engine *engine)
{
	struct calc_expression closed;
	struct number value;
	enum calc_status status;
	int same;
	int work;

	/* An answer shown already, and an empty expression, leave nothing to do. */
	if (engine->answered != 0 || engine->expression.count == 0)
		return 0;

	/* Works out the expression with its parentheses closed. */
	closed = engine->expression;
	calc_expression_close(&closed);
	status = calc_evaluate(&value, &closed, engine->unit);
	if (status != CALC_OK) {
		engine->failure = status;
		return 0;
	}

	/* The closed expression takes the place of the typed one. */
	same = calc_expression_same(&closed, &engine->expression);
	engine->expression = closed;
	if (same == 0)
		engine_remember(engine);
	else
		engine->undo[engine->undo_place].caret = engine->expression.caret;

	/* Shows the answer, and keeps it for "ans". */
	engine->answered = 1;
	engine->answer = value;
	engine->has_last = 1;
	engine->last = value;
	engine->failure = CALC_OK;
	engine->has_live = 0;
	work = calc_expression_has_work(&engine->expression);

	/* Succeeded: tells whether there was a calculation. */
	return work;
}

/*
 * Empties the expression.
 */
int
calc_engine_clear(
	struct calc_engine *engine)
{
	/* Nothing typed, no answer and no failure leave nothing to clear. */
	if (engine->expression.count == 0 &&
	    engine->answered == 0 &&
	    engine->failure == CALC_OK)
		return 0;

	/* Empties it, which is a change to take back. */
	calc_expression_clear(&engine->expression);
	engine_changed(engine);

	/* Succeeded: the expression is empty. */
	return 1;
}

/*
 * Takes away the item before the caret.
 */
int
calc_engine_delete_before(
	struct calc_engine *engine)
{
	int changed;

	/* Takes the item before the caret, or only the answer. */
	changed = engine_delete(engine, 1);
	if (changed == 0)
		return 0;

	/* Succeeded: the item or the answer is gone. */
	return 1;
}

/*
 * Takes away the item after the caret.
 */
int
calc_engine_delete_after(
	struct calc_engine *engine)
{
	int changed;

	/* Takes the item after the caret, or only the answer. */
	changed = engine_delete(engine, 0);
	if (changed == 0)
		return 0;

	/* Succeeded: the item or the answer is gone. */
	return 1;
}

/*
 * Puts the caret before an item, and lets the answer go.
 */
int
calc_engine_set_caret(
	struct calc_engine *engine,
	int caret)
{
	int answered;
	int moved;

	/* The answer goes even when the caret stays. */
	answered = engine->answered;
	if (answered != 0)
		engine_forget_answer(engine);

	/* The kept expression follows the caret. */
	moved = calc_expression_set_caret(&engine->expression, caret);
	if (moved != 0)
		engine->undo[engine->undo_place].caret = engine->expression.caret;

	/* A caret that stayed with no answer to let go changed nothing. */
	if (moved == 0 && answered == 0)
		return 0;

	/* Succeeded: the caret moved or the answer went. */
	return 1;
}

/*
 * Reads a text into the expression at the caret.
 */
int
calc_engine_paste(
	struct calc_engine *engine,
	const char *text,
	size_t length,
	const struct calc_locale *locale)
{
	struct calc_expression pasted;
	int taken;

	/* The text must be an expression on its own. */
	calc_expression_clear(&pasted);
	taken = calc_paste_read(&pasted, text, length, locale);
	if (taken == 0)
		return 0;

	/* After "=" it starts a new expression; else it goes in at the caret, all or none. */
	if (engine->answered != 0) {
		engine->expression = pasted;
	} else {
		taken = calc_expression_insert_all(&engine->expression, &pasted);
		if (taken == 0)
			return 0;
	}

	/* Follows the change. */
	engine_changed(engine);

	/* Succeeded: the text is in. */
	return 1;
}

/*
 * Shows an earlier expression again with its unit, in place of the present one.
 */
void
calc_engine_recall(
	struct calc_engine *engine,
	const struct calc_expression *expression,
	enum number_angle unit)
{
	/* The expression with its caret at the end, counted in its unit. */
	engine->expression = *expression;
	engine->expression.caret = engine->expression.count;
	engine->unit = unit;
	engine_changed(engine);
}

/*
 * Counts angles in another unit.
 */
void
calc_engine_set_unit(
	struct calc_engine *engine,
	enum number_angle unit)
{
	/* The same unit changes nothing. */
	if (engine->unit == unit)
		return;

	/* An answer worked out in the other unit no longer holds. */
	engine->unit = unit;
	engine_forget_answer(engine);
}

/*
 * Takes back the last change.
 */
int
calc_engine_undo(
	struct calc_engine *engine)
{
	/* The first kept expression has nothing before it. */
	if (engine->undo_place == 0)
		return 0;

	/* Goes one step back. */
	engine->undo_place--;
	engine_restore(engine);

	/* Succeeded: the one before is shown. */
	return 1;
}

/*
 * Makes the change taken back again.
 */
int
calc_engine_redo(
	struct calc_engine *engine)
{
	/* The last kept expression has nothing after it. */
	if (engine->undo_place + 1 >= engine->undo_count)
		return 0;

	/* Goes one step forward. */
	engine->undo_place++;
	engine_restore(engine);

	/* Succeeded: the one after is shown. */
	return 1;
}

/*
 * Tells whether undo has anything to do.
 */
int
calc_engine_can_undo(
	const struct calc_engine *engine)
{
	/* Something is kept before the present one. */
	if (engine->undo_place > 0)
		return 1;

	/* Succeeded: nothing is. */
	return 0;
}

/*
 * Tells whether redo has anything to do.
 */
int
calc_engine_can_redo(
	const struct calc_engine *engine)
{
	/* Something is kept after the present one. */
	if (engine->undo_place + 1 < engine->undo_count)
		return 1;

	/* Succeeded: nothing is. */
	return 0;
}

/* Follows a change of the expression. */
static void
engine_changed(
	struct calc_engine *engine)
{
	/* The answer and the failure belonged to the expression before. */
	engine->answered = 0;
	engine->failure = CALC_OK;
	engine_remember(engine);
	engine_live(engine);
}

/* Keeps the present expression for undo, dropping what could be made again. */
static void
engine_remember(
	struct calc_engine *engine)
{
	struct calc_expression *kept;
	int same;

	/* The same expression as the kept one only moves its caret. */
	kept = &engine->undo[engine->undo_place];
	same = calc_expression_same(kept, &engine->expression);
	if (same != 0) {
		kept->caret = engine->expression.caret;
		return;
	}

	/* What was taken back is dropped, and the oldest when the list is full. */
	engine->undo_count = engine->undo_place + 1;
	if (engine->undo_count == CALC_UNDO_MAX) {
		memmove(&engine->undo[0], &engine->undo[1], (CALC_UNDO_MAX - 1) * sizeof(engine->undo[0]));
		engine->undo_count--;
	}

	/* Keeps the present one at the end of the list. */
	engine->undo[engine->undo_count] = engine->expression;
	engine->undo_place = engine->undo_count;
	engine->undo_count++;
}

/* Works out the answer so far, when the expression has one. */
static void
engine_live(
	struct calc_engine *engine)
{
	enum calc_status status;
	int work;

	/* A lone number is shown by the expression itself. */
	engine->has_live = 0;
	work = calc_expression_has_work(&engine->expression);
	if (work == 0)
		return;

	/* An expression that makes sense has its answer so far. */
	status = calc_evaluate(&engine->live, &engine->expression, engine->unit);
	if (status == CALC_OK)
		engine->has_live = 1;
}

/* Shows the kept expression at the undo's place. */
static void
engine_restore(
	struct calc_engine *engine)
{
	/* The kept one comes back with its caret, without an answer. */
	engine->expression = engine->undo[engine->undo_place];
	engine_forget_answer(engine);
}

/* Lets the answer and the failure go, and works out the answer so far again. */
static void
engine_forget_answer(
	struct calc_engine *engine)
{
	/* The expression stays as it is. */
	engine->answered = 0;
	engine->failure = CALC_OK;
	engine_live(engine);
}

/* Tells whether a key after "=" goes on from the answer. */
static int
engine_takes_answer(
	enum calc_kind kind)
{
	/* The operators between operands and the marks after one. */
	switch (kind) {
	case CALC_ADD:
	case CALC_SUBTRACT:
	case CALC_MULTIPLY:
	case CALC_DIVIDE:
	case CALC_POWER:
	case CALC_ROOT:
	case CALC_PERCENT:
	case CALC_FACTORIAL:
	case CALC_SQUARE:
		return 1;
	default:
		break;
	}

	/* Succeeded: the key starts anew. */
	return 0;
}

/* Starts the expression a key after "=" begins, from the answer where the key follows one. */
static int
engine_begin(
	const struct calc_engine *engine,
	const struct calc_item *first,
	struct calc_expression *next)
{
	int takes;
	int changed;

	/* A closing parenthesis or an exponent has nothing to go on. */
	if (first->kind == CALC_CLOSE || first->kind == CALC_EXPONENT)
		return 0;

	/* The answer goes in first when the key follows an operand. */
	calc_expression_clear(next);
	takes = engine_takes_answer((enum calc_kind)first->kind);
	if (takes != 0) {
		changed = calc_expression_insert_value(next, &engine->answer);
		if (changed == 0)
			return 0;
	}

	/* Succeeded: the items go on from here. */
	return 1;
}

/* Puts one item of several in at the caret; CALC_VALUE stands for the last answer. */
static int
engine_put(
	const struct calc_engine *engine,
	struct calc_expression *expression,
	const struct calc_item *item)
{
	int changed;

	/* The last answer goes in as one value, when there is one. */
	if (item->kind == CALC_VALUE) {
		if (engine->has_last == 0)
			return 0;

		/* Puts the last answer in. */
		changed = calc_expression_insert_value(expression, &engine->last);
		return changed;
	}

	/* Any other item follows the rules of its key. */
	changed = calc_expression_insert(expression, (enum calc_kind)item->kind, item->detail);
	if (changed == 0)
		return 0;

	/* Succeeded: the item is in. */
	return 1;
}

/* Takes away the item before (before not 0) or after the caret. */
static int
engine_delete(
	struct calc_engine *engine,
	int before)
{
	int answered;
	int changed;

	/* The answer goes whether or not there is an item to take. */
	answered = engine->answered;
	if (before != 0)
		changed = calc_expression_delete_before(&engine->expression);
	else
		changed = calc_expression_delete_after(&engine->expression);

	/* A deleted item is a change. */
	if (changed != 0) {
		engine_changed(engine);

		/* Succeeded: one item is gone. */
		return 1;
	}

	/* With no item taken and no answer, nothing changed. */
	if (answered == 0)
		return 0;

	/* Lets the answer go. */
	engine_forget_answer(engine);

	/* Succeeded: the answer is gone. */
	return 1;
}
