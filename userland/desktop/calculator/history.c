/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The history of calculations and its file (not written yet).
 */

#include "history.h"

#include <errno.h>
#include <string.h>

/*
 * Starts a history.
 */
int
calc_history_open(
	struct calc_history *history,
	const char *folder)
{
	(void)folder;
	memset(history, 0, sizeof(*history));
	return ENOSYS;
}

/*
 * Adds a calculation.
 */
void
calc_history_add(
	struct calc_history *history,
	int64_t when,
	enum number_angle unit,
	const struct calc_expression *expression,
	const struct number *answer)
{
	(void)history;
	(void)when;
	(void)unit;
	(void)expression;
	(void)answer;
}

/*
 * Takes one calculation away.
 */
void
calc_history_remove(
	struct calc_history *history,
	int index)
{
	(void)history;
	(void)index;
}

/*
 * Takes all away.
 */
void
calc_history_clear(
	struct calc_history *history)
{
	(void)history;
}

/*
 * Saves.
 */
int
calc_history_save(
	struct calc_history *history)
{
	(void)history;
	return ENOSYS;
}

/*
 * Empties the file.
 */
int
calc_history_forget_file(
	struct calc_history *history)
{
	(void)history;
	return ENOSYS;
}
