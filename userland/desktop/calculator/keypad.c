/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The held keys and the focus.
 */

#include "keypad.h"

/*
 * Not written yet.
 */
int
calc_keypad_down(
	struct calc_keypad *keypad,
	const struct calc_layout *layout,
	int32_t id,
	double x,
	double y,
	uint64_t now_us)
{
	/* Not written yet. */
	(void)keypad;
	(void)layout;
	(void)id;
	(void)x;
	(void)y;
	(void)now_us;

	return 0;
}

/*
 * Not written yet.
 */
int
calc_keypad_motion(
	struct calc_keypad *keypad,
	const struct calc_layout *layout,
	int32_t id,
	double x,
	double y)
{
	/* Not written yet. */
	(void)keypad;
	(void)layout;
	(void)id;
	(void)x;
	(void)y;

	return 0;
}

/*
 * Not written yet.
 */
enum calc_key
calc_keypad_up(
	struct calc_keypad *keypad,
	const struct calc_layout *layout,
	int32_t id,
	double x,
	double y,
	int *took)
{
	/* Not written yet. */
	(void)keypad;
	(void)layout;
	(void)id;
	(void)x;
	(void)y;
	(void)took;

	return CALC_KEY_NONE;
}

/*
 * Not written yet.
 */
void
calc_keypad_cancel(
	struct calc_keypad *keypad)
{
	/* Not written yet. */
	(void)keypad;
}

/*
 * Not written yet.
 */
enum calc_key
calc_keypad_repeat(
	struct calc_keypad *keypad,
	uint64_t now_us)
{
	/* Not written yet. */
	(void)keypad;
	(void)now_us;

	return CALC_KEY_NONE;
}

/*
 * Not written yet.
 */
int
calc_keypad_wait(
	const struct calc_keypad *keypad,
	uint64_t now_us)
{
	/* Not written yet. */
	(void)keypad;
	(void)now_us;

	return 0;
}

/*
 * Not written yet.
 */
int
calc_keypad_pressed(
	const struct calc_keypad *keypad,
	enum calc_key key)
{
	/* Not written yet. */
	(void)keypad;
	(void)key;

	return 0;
}

/*
 * Not written yet.
 */
void
calc_keypad_focus_move(
	struct calc_keypad *keypad,
	const struct calc_layout *layout,
	int columns,
	int rows)
{
	/* Not written yet. */
	(void)keypad;
	(void)layout;
	(void)columns;
	(void)rows;
}
