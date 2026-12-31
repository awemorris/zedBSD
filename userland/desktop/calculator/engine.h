/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the calculator does: the expression being typed, its answers and the
 * changes that can be taken back, driven by the keys, menus and clipboard.
 */

#ifndef CALCULATOR_ENGINE_H
#define CALCULATOR_ENGINE_H

#include "evaluate.h"
#include "format.h"

/* How many changes can be taken back. */
#define CALC_UNDO_MAX	64

/*
 * One calculator: the expression being typed, its answer once "=" was pressed,
 * the answer so far while it is typed, and the earlier expressions "undo" goes
 * back to.  About 100 KB: it is kept in static storage, not on a stack.
 */
struct calc_engine {
	struct calc_expression expression;
	enum number_angle unit;

	/* After "=": the answer, until the expression changes. */
	int answered;
	struct number answer;

	/* Why the last "=" gave none, or CALC_OK. */
	enum calc_status failure;

	/* The answer so far, when the expression makes sense as it stands. */
	int has_live;
	struct number live;

	/* The answer of the last "=", for "ans". */
	int has_last;
	struct number last;

	/* The expressions taken back and those before: undo[0] to undo[undo_count - 1], the present one at undo_place. */
	struct calc_expression undo[CALC_UNDO_MAX];
	int undo_count;
	int undo_place;
};

/* Starts an empty calculator that counts angles in degrees. */
void calc_engine_init(struct calc_engine *engine);

/* Presses the key of an item other than CALC_VALUE.  Returns 1 when anything changed. */
int calc_engine_press(struct calc_engine *engine, enum calc_kind kind, unsigned detail);

/* Presses the one key of both parentheses: closes one that is open after an operand, else opens. */
int calc_engine_press_parenthesis(struct calc_engine *engine);

/*
 * Takes away the take items before the caret and puts items in there, as one
 * change to take back: all or, with 0, nothing.  An item of the kind
 * CALC_VALUE stands for the last answer.  After "=" with take 0 the first item
 * decides whether the answer is gone on from, as calc_engine_press does.
 */
int calc_engine_press_items(struct calc_engine *engine, int take, const struct calc_item *items, int count);

/* Puts a number in at the caret, as pressing its key would. */
int calc_engine_insert_value(struct calc_engine *engine, const struct number *value);

/*
 * Presses "=": closes the parentheses and works the expression out.  Returns 1
 * when a calculation was made, which belongs in the history; 0 when there was
 * nothing to do, a lone number, or a failure (failure tells which).
 */
int calc_engine_equals(struct calc_engine *engine);

/* Empties the expression; 0 when it was empty. */
int calc_engine_clear(struct calc_engine *engine);

/* Takes away the item before or after the caret. */
int calc_engine_delete_before(struct calc_engine *engine);
int calc_engine_delete_after(struct calc_engine *engine);

/* Puts the caret before an item, and lets the answer go. */
int calc_engine_set_caret(struct calc_engine *engine, int caret);

/* Reads a text into the expression at the caret; 0 leaves everything as it was. */
int calc_engine_paste(struct calc_engine *engine, const char *text, size_t length, const struct calc_locale *locale);

/* Shows an earlier expression again with its unit, in place of the present one. */
void calc_engine_recall(struct calc_engine *engine, const struct calc_expression *expression, enum number_angle unit);

/* Counts angles in another unit. */
void calc_engine_set_unit(struct calc_engine *engine, enum number_angle unit);

/* Takes back the last change, or makes it again; 0 when there is none. */
int calc_engine_undo(struct calc_engine *engine);
int calc_engine_redo(struct calc_engine *engine);

/* Tells whether undo and redo have anything to do. */
int calc_engine_can_undo(const struct calc_engine *engine);
int calc_engine_can_redo(const struct calc_engine *engine);

#endif
