/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Steps through text one character of the locale at a time.
 */

#include "userland/base/common/multibyte.h"

#include <limits.h>
#include <string.h>
#include <wchar.h>

/*
 * Returns where the character at position ends.
 *
 * The result is always past position, also at the end of the text.  The
 * character is stored when character is not NULL: 0 for a NUL, for a byte
 * that begins no character, and at the end of the text.
 */
size_t
multibyte_next(
	const char *text,
	size_t length,
	size_t position,
	wchar_t *character)
{
	mbstate_t state;
	wchar_t wide;
	size_t used;

	/* Nothing is known of the character yet. */
	if (character != NULL)
		*character = 0;

	/* The end of the text has no character, but the caller moves past it. */
	if (position >= length)
		return position + 1U;

	/* Reads one character, from the initial state. */
	memset(&state, 0, sizeof(state));
	used = mbrtowc(&wide, text + position, length - position, &state);

	/* A NUL, or a byte that begins no character. */
	if (used == 0 || used == (size_t)-1 || used == (size_t)-2)
		return position + 1U;

	/* Succeeded: the character and its end. */
	if (character != NULL)
		*character = wide;
	return position + used;
}

/*
 * Returns where the character that ends at position starts.
 *
 * position must not be 0.  The character is stored when character is not
 * NULL: 0 for a NUL and for a byte that ends no character.
 */
size_t
multibyte_before(
	const char *text,
	size_t position,
	wchar_t *character)
{
	mbstate_t state;
	wchar_t wide;
	size_t length;
	size_t used;

	/* Tries each length the character can have, the shortest first. */
	for (length = 1; length <= MB_LEN_MAX && length <= position; length++) {
		memset(&state, 0, sizeof(state));
		used = mbrtowc(&wide, text + position - length, length, &state);
		if (used != length)
			continue;

		/* Succeeded: the character and its start. */
		if (character != NULL)
			*character = wide;
		return position - length;
	}

	/* No character ends there: the byte alone. */
	if (character != NULL)
		*character = 0;
	return position - 1U;
}
