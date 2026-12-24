/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Text counted in characters of the locale, which is what the built-in
 * functions of awk take positions and lengths in.
 *
 * A value stays a string of bytes with its length in bytes; only what goes
 * into and comes out of those functions is counted here.  A byte that begins
 * no character, or ends none, is a character of its own.
 */

#include "userland/base/awk/awk.h"
#include "userland/base/common/multibyte.h"

#include <limits.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

/*
 * Returns whether every character of a text is one byte: the locale has one
 * byte to a character, or the text is all ASCII.
 */
int
text_is_bytes(
	const char *text,
	size_t length)
{
	size_t position;
	unsigned char seen;

	/* A locale of one byte to a character. */
	if (!awk.multibyte)
		return 1;

	/* Gathers the bits of every byte; with no early exit a compiler can take many bytes at once. */
	seen = 0;
	for (position = 0; position < length; position++)
		seen |= (unsigned char)text[position];

	/* A byte that is not ASCII has the top bit. */
	if (seen >= 0x80U)
		return 0;

	/* Succeeded: one byte to a character. */
	return 1;
}

/*
 * Returns where the character at a position ends; position must be before
 * the end of the text.
 */
size_t
text_next(
	const char *text,
	size_t length,
	size_t position)
{
	unsigned char byte;
	size_t next;

	/* A byte that is a character by itself needs no decoding. */
	byte = (unsigned char)text[position];
	if (!awk.multibyte || byte < 0x80U)
		return position + 1U;

	/* Succeeded: the end of the character, decoded. */
	next = multibyte_next(text, length, position, NULL);
	return next;
}

/*
 * Counts the characters of a text.
 */
size_t
text_count(
	const char *text,
	size_t length)
{
	size_t position;
	size_t count;
	int bytes;

	/* One byte to a character needs no stepping. */
	bytes = text_is_bytes(text, length);
	if (bytes)
		return length;

	/* Steps over each character. */
	count = 0;
	position = 0;
	while (position < length) {
		position = text_next(text, length, position);
		count++;
	}

	/* Succeeded: the number of characters. */
	return count;
}

/*
 * Returns the byte position after a number of characters, or the length of
 * the text when it has fewer.
 */
size_t
text_offset(
	const char *text,
	size_t length,
	size_t characters)
{
	size_t position;
	size_t passed;
	int bytes;

	/* One byte to a character: the number is the position, up to the end. */
	bytes = text_is_bytes(text, length);
	if (bytes) {
		if (characters > length)
			return length;
		return characters;
	}

	/* Steps over that many characters, or up to the end. */
	position = 0;
	for (passed = 0; passed < characters && position < length; passed++)
		position = text_next(text, length, position);

	/* Succeeded: where the next character starts. */
	return position;
}

/*
 * Appends a text with its letters changed to upper case, or to lower case.
 *
 * An ASCII letter changes by the ASCII rule, as in a text of ASCII alone, and
 * any other character by the locale.  A character with no partner, or whose
 * partner the locale cannot write, and a byte of no character stay as they
 * are.
 */
void
text_case(
	struct buffer *out,
	const char *text,
	size_t length,
	int upper)
{
	mbstate_t state;
	wchar_t character;
	wint_t mapped;
	char encoded[MB_LEN_MAX];
	size_t position;
	size_t end;
	size_t written;
	unsigned char byte;

	/* Changes one character at a time. */
	position = 0;
	while (position < length) {
		byte = (unsigned char)text[position];

		/* An ASCII byte, changed without decoding. */
		if (byte < 0x80U) {
			if (upper &&
			    byte >= 'a' &&
			    byte <= 'z') {
				byte = (unsigned char)(byte - 'a' + 'A');
			} else if (!upper &&
				   byte >= 'A' &&
				   byte <= 'Z') {
				byte = (unsigned char)(byte - 'A' + 'a');
			}
			buffer_append_byte(out, (char)byte);
			position++;
			continue;
		}

		/* Decodes the character; 0 is a byte of no character. */
		end = multibyte_next(text, length, position, &character);

		/* Looks up its partner of the other case. */
		mapped = (wint_t)character;
		if (character != 0) {
			if (upper)
				mapped = towupper((wint_t)character);
			else
				mapped = towlower((wint_t)character);
		}

		/* Encodes a partner that differs. */
		written = (size_t)-1;
		if (mapped != (wint_t)character) {
			memset(&state, 0, sizeof(state));
			written = wcrtomb(encoded, (wchar_t)mapped, &state);
		}

		/* Writes the partner, or the bytes as they were. */
		if (written == (size_t)-1)
			buffer_append(out, text + position, end - position);
		else
			buffer_append(out, encoded, written);
		position = end;
	}
}
