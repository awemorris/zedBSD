/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the calculator does.
 */

#include "engine.h"

/*
 * Not written yet.
 */
void
calc_engine_init(
	struct calc_engine *engine)
{
	/* Not written yet. */
	(void)engine;
}

/*
 * Not written yet.
 */
int
calc_engine_press(
	struct calc_engine *engine,
	enum calc_kind kind,
	unsigned detail)
{
	/* Not written yet. */
	(void)engine;
	(void)kind;
	(void)detail;

	return 0;
}

/*
 * Not written yet.
 */
int
calc_engine_press_parenthesis(
	struct calc_engine *engine)
{
	/* Not written yet. */
	(void)engine;

	return 0;
}

/*
 * Not written yet.
 */
int
calc_engine_insert_value(
	struct calc_engine *engine,
	const struct number *value)
{
	/* Not written yet. */
	(void)engine;
	(void)value;

	return 0;
}

/*
 * Not written yet.
 */
int
calc_engine_equals(
	struct calc_engine *engine)
{
	/* Not written yet. */
	(void)engine;

	return 0;
}

/*
 * Not written yet.
 */
int
calc_engine_clear(
	struct calc_engine *engine)
{
	/* Not written yet. */
	(void)engine;

	return 0;
}

/*
 * Not written yet.
 */
int
calc_engine_delete_before(
	struct calc_engine *engine)
{
	/* Not written yet. */
	(void)engine;

	return 0;
}

/*
 * Not written yet.
 */
int
calc_engine_delete_after(
	struct calc_engine *engine)
{
	/* Not written yet. */
	(void)engine;

	return 0;
}

/*
 * Not written yet.
 */
int
calc_engine_set_caret(
	struct calc_engine *engine,
	int caret)
{
	/* Not written yet. */
	(void)engine;
	(void)caret;

	return 0;
}

/*
 * Not written yet.
 */
int
calc_engine_paste(
	struct calc_engine *engine,
	const char *text,
	size_t length,
	const struct calc_locale *locale)
{
	/* Not written yet. */
	(void)engine;
	(void)text;
	(void)length;
	(void)locale;

	return 0;
}

/*
 * Not written yet.
 */
void
calc_engine_recall(
	struct calc_engine *engine,
	const struct calc_expression *expression,
	enum number_angle unit)
{
	/* Not written yet. */
	(void)engine;
	(void)expression;
	(void)unit;
}

/*
 * Not written yet.
 */
void
calc_engine_set_unit(
	struct calc_engine *engine,
	enum number_angle unit)
{
	/* Not written yet. */
	(void)engine;
	(void)unit;
}

/*
 * Not written yet.
 */
int
calc_engine_undo(
	struct calc_engine *engine)
{
	/* Not written yet. */
	(void)engine;

	return 0;
}

/*
 * Not written yet.
 */
int
calc_engine_redo(
	struct calc_engine *engine)
{
	/* Not written yet. */
	(void)engine;

	return 0;
}

/*
 * Not written yet.
 */
int
calc_engine_can_undo(
	const struct calc_engine *engine)
{
	/* Not written yet. */
	(void)engine;

	return 0;
}

/*
 * Not written yet.
 */
int
calc_engine_can_redo(
	const struct calc_engine *engine)
{
	/* Not written yet. */
	(void)engine;

	return 0;
}
