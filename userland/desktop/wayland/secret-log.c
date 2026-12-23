/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Which key's lines the log leaves out, and the text of a place in a line
 * (secret-log.h).  It touches nothing but what it is given.
 */

#include "secret-log.h"

#include <stdio.h>

/*
 * Notes a key event: a press (state 1) made while a secret is typed marks
 * the key, any other press clears the mark.  A release and a repeat leave
 * the mark as it is.
 */
void
kwl_secret_key(
	struct kwl_secret_keys *keys,
	uint32_t key,
	uint32_t state,
	int secret)
{
	uint8_t bit;

	/* Only a press changes a mark, and only of a key code there is. */
	if (state != 1U || key >= KWL_SECRET_KEYS)
		return;

	/* The mark follows what is being typed at the press. */
	bit = (uint8_t)(1U << (key % 8U));
	if (secret) {
		keys->pressed[key / 8U] |= bit;
	} else {
		keys->pressed[key / 8U] &= (uint8_t)~bit;
	}
}

/*
 * Tells whether a key's lines are left out: its last press was made while a
 * secret was typed.
 */
int
kwl_secret_key_hidden(
	const struct kwl_secret_keys *keys,
	uint32_t key)
{
	/* A key code there is not has no mark. */
	if (key >= KWL_SECRET_KEYS)
		return 0;

	/* The key's mark. */
	if ((keys->pressed[key / 8U] & (1U << (key % 8U))) != 0U)
		return 1;

	/* Succeeded: not marked. */
	return 0;
}

/*
 * Gives the text a log line says a place with (" x=%d y=%d"), written into
 * text (KWL_SECRET_PLACE bytes), or nothing when the place is hidden.
 */
const char *
kwl_secret_place(
	char *text,
	int hidden,
	int32_t x,
	int32_t y)
{
	/* A hidden place is not said at all. */
	if (hidden)
		return "";

	/* The place, in one text so that the line stays one call. */
	(void)snprintf(text, KWL_SECRET_PLACE, " x=%d y=%d", x, y);

	/* Succeeded: the place's text. */
	return text;
}
