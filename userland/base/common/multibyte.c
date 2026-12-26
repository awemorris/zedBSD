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

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

static void shift_pending(struct multibyte_reader *reader, size_t consumed);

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
	unsigned char lead;

	/* Nothing is known of the character yet. */
	if (character != NULL)
		*character = 0;

	/* The end of the text has no character, but the caller moves past it. */
	if (position >= length)
		return position + 1U;

	/* Takes non-NUL ASCII directly without entering mbrtowc. */
	lead = (unsigned char)text[position];
	if (lead >= 1U && lead < 0x80U) {
		if (character != NULL)
			*character = (wchar_t)lead;
		return position + 1U;
	}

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

/*
 * Advances a display column by one decoded character or invalid byte.
 *
 * An invalid byte, an ASCII byte, any byte in a single-byte locale, and an
 * unprintable wide character each advance the column by one.
 */
size_t
multibyte_advance(
	size_t column,
	wchar_t character,
	int valid)
{
	int width;
	size_t cur_max;

	/* An invalid byte counts as one column. */
	if (!valid)
		return column + 1U;

	/* ASCII characters count as one column; control handling belongs to the caller. */
	if (character >= 0 && character < 0x80)
		return column + 1U;

	/* In a single-byte locale every byte counts as one column. */
	cur_max = (size_t)MB_CUR_MAX;
	if (cur_max == 1U)
		return column + 1U;

	/* Uses the locale display width, falling back to one column when unprintable. */
	width = wcwidth(character);
	if (width < 0)
		return column + 1U;

	/* Succeeded: advances by the display width of the character. */
	return column + (size_t)width;
}

/*
 * Reads one character of the locale or one invalid byte from a stream.
 *
 * Returns 1 when a unit was read, 0 at end-of-file, and -1 on a read error
 * with errno preserved.
 */
int
multibyte_read(
	struct multibyte_reader *reader,
	struct multibyte_unit *unit)
{
	mbstate_t state;
	wchar_t wide;
	size_t used;
	size_t cur_max;
	int byte;
	int failed;
	int saved_errno;

	/* Reads directly when no bytes are buffered from an earlier sequence. */
	if (reader->count == 0) {
		if (reader->ended)
			return 0;

		/* Fetches the next byte from the underlying stream. */
		byte = getc(reader->stream);
		if (byte == EOF) {
			saved_errno = errno;
			failed = ferror(reader->stream);
			if (failed) {
				errno = saved_errno;
				return -1;
			}

			/* Records end-of-file so later calls do not read past it. */
			reader->ended = 1;
			return 0;
		}

		/* Returns ASCII bytes immediately without decoding. */
		if (byte < 0x80) {
			unit->bytes[0] = (char)byte;
			unit->length = 1U;
			unit->character = (wchar_t)byte;
			unit->valid = 1;
			return 1;
		}

		/* In a single-byte locale every byte is a valid one-byte character. */
		cur_max = (size_t)MB_CUR_MAX;
		if (cur_max == 1U) {
			unit->bytes[0] = (char)byte;
			unit->length = 1U;
			unit->character = (wchar_t)byte;
			unit->valid = 1;
			return 1;
		}

		/* Buffers the leading non-ASCII byte to decode a multibyte sequence. */
		reader->pending[0] = (unsigned char)byte;
		reader->count = 1U;
	}

	/* Decodes from the buffered bytes, reading ahead only while incomplete. */
	cur_max = (size_t)MB_CUR_MAX;
	for (;;) {
		/* Returns a buffered ASCII byte or single-byte-locale byte directly. */
		if (reader->pending[0] < 0x80U || cur_max == 1U) {
			unit->bytes[0] = (char)reader->pending[0];
			unit->length = 1U;
			unit->character = (wchar_t)reader->pending[0];
			unit->valid = 1;
			shift_pending(reader, 1U);
			return 1;
		}

		/* Tries to decode the buffered prefix from the initial shift state. */
		memset(&state, 0, sizeof(state));
		used = mbrtowc(&wide, (const char *)reader->pending, reader->count, &state);

		/* A NUL byte forms a single valid character. */
		if (used == 0) {
			unit->bytes[0] = '\0';
			unit->length = 1U;
			unit->character = 0;
			unit->valid = 1;
			shift_pending(reader, 1U);
			return 1;
		}

		/* Emits a complete valid multibyte character. */
		if (used != (size_t)-1 && used != (size_t)-2) {
			memcpy(unit->bytes, reader->pending, used);
			unit->length = used;
			unit->character = wide;
			unit->valid = 1;
			shift_pending(reader, used);
			return 1;
		}

		/* Emits only the first byte as invalid so remaining bytes are retried. */
		if (used == (size_t)-1 || reader->ended ||
		    reader->count >= cur_max || reader->count >= MB_LEN_MAX) {
			unit->bytes[0] = (char)reader->pending[0];
			unit->length = 1U;
			unit->character = (wchar_t)reader->pending[0];
			unit->valid = 0;
			shift_pending(reader, 1U);
			return 1;
		}

		/* Fetches one more byte to complete the incomplete sequence. */
		byte = getc(reader->stream);
		if (byte == EOF) {
			saved_errno = errno;
			failed = ferror(reader->stream);
			if (failed) {
				errno = saved_errno;
				return -1;
			}

			/* End-of-file ends the incomplete sequence; emit its first byte. */
			reader->ended = 1;
			unit->bytes[0] = (char)reader->pending[0];
			unit->length = 1U;
			unit->character = (wchar_t)reader->pending[0];
			unit->valid = 0;
			shift_pending(reader, 1U);
			return 1;
		}

		/* Appends the new byte and tries decoding again. */
		reader->pending[reader->count] = (unsigned char)byte;
		reader->count++;
	}
}

/* Removes consumed bytes from the front of the reader's pending buffer. */
static void
shift_pending(
	struct multibyte_reader *reader,
	size_t consumed)
{
	/* Moves any remaining buffered bytes to the front. */
	reader->count -= consumed;
	if (reader->count > 0)
		memmove(reader->pending, reader->pending + consumed, reader->count);
}
