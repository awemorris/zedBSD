/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text a paste puts in a one-line field.
 *
 * A clipboard's text may have several lines, control characters or broken
 * UTF-8, and a field takes one line.  A byte sequence that is not UTF-8
 * (a stray or missing continuation, an overlong form, a surrogate, past
 * U+10FFFF) loses its first byte only.  NUL and the other control
 * characters, and the byte order mark, are left out.  Spaces, tabs,
 * vertical tabs and form feeds are white; a line feed, a carriage return,
 * U+0085, U+2028 and U+2029 break a line.  A run of white characters and
 * breaks at the start or the end is left out.  Inside the text, a run
 * without a break stays, each of its characters a space.  A run with a
 * break goes away when every run between the text's characters has a break
 * (a URL wrapped over lines joins up again), and becomes one space when a
 * run without a break is among them (words on lines).
 */

#include "field-text.h"

#include <errno.h>
#include <stdint.h>
#include <string.h>

/* What a character does to the line. */
enum field_text_kind {
	FIELD_TEXT_DROPPED,
	FIELD_TEXT_WHITE,
	FIELD_TEXT_BREAK,
	FIELD_TEXT_PRINTED
};

/*
 * One character of the text: its number, the bytes it takes, and what it
 * does to the line.  A broken byte sequence is one dropped byte.
 */
struct field_text_character {
	uint32_t code;
	size_t bytes;
	enum field_text_kind kind;
};

static void field_text_read(const char *text, size_t length, struct field_text_character *character);
static int field_text_is_spaced(const char *text, size_t length);
static enum field_text_kind field_text_kind_of(uint32_t code);

/*
 * Writes a text's one line into line, at most room bytes, without a NUL, and
 * gives the bytes written in made.  Returns 0, or EMSGSIZE with made 0 when
 * the whole line does not fit (a cut text is not put in: a cut address may
 * lead elsewhere).
 */
int
kwl_field_text_line(
	char *line,
	size_t room,
	const char *text,
	size_t length,
	size_t *made)
{
	struct field_text_character character;
	size_t at;
	size_t written;
	size_t white;
	size_t spaces;
	unsigned broken;
	unsigned started;
	int spaced;

	/* Nothing is made until the whole line fits. */
	*made = 0U;

	/* A run with a break is one space only when some run between characters has none. */
	spaced = field_text_is_spaced(text, length);

	/* Each character, the white run before it written once a printed one follows. */
	written = 0U;
	white = 0U;
	broken = 0U;
	started = 0U;
	for (at = 0U; at < length; at += character.bytes) {
		field_text_read(text + at, length - at, &character);

		/* A character left out does not end a run. */
		if (character.kind == FIELD_TEXT_DROPPED)
			continue;

		/* A white character adds to the run. */
		if (character.kind == FIELD_TEXT_WHITE) {
			white++;
			continue;
		}

		/* A break marks the run. */
		if (character.kind == FIELD_TEXT_BREAK) {
			broken = 1U;
			continue;
		}

		/* The run's spaces: none at the start of the text. */
		spaces = 0U;
		if (started != 0U) {
			if (broken == 0U) {
				spaces = white;
			} else if (spaced != 0) {
				spaces = 1U;
			}
		}

		/* The run and the character must fit. */
		if (spaces + character.bytes > room - written)
			return EMSGSIZE;

		/* They are written, and a new run begins. */
		memset(line + written, ' ', spaces);
		written += spaces;
		memcpy(line + written, text + at, character.bytes);
		written += character.bytes;
		white = 0U;
		broken = 0U;
		started = 1U;
	}

	/* Succeeded: the run at the end is left out. */
	*made = written;
	return 0;
}

/* Tells whether a run of white characters without a break stands between two printed characters of the text. */
static int
field_text_is_spaced(
	const char *text,
	size_t length)
{
	struct field_text_character character;
	size_t at;
	unsigned white;
	unsigned broken;
	unsigned started;

	/* Each character; a run is judged when a printed character ends it. */
	white = 0U;
	broken = 0U;
	started = 0U;
	for (at = 0U; at < length; at += character.bytes) {
		field_text_read(text + at, length - at, &character);

		/* A character left out does not end a run. */
		if (character.kind == FIELD_TEXT_DROPPED)
			continue;

		/* The run grows. */
		if (character.kind == FIELD_TEXT_WHITE) {
			white = 1U;
			continue;
		}
		if (character.kind == FIELD_TEXT_BREAK) {
			broken = 1U;
			continue;
		}

		/* A run between two printed characters without a break. */
		if (started != 0U && white != 0U && broken == 0U)
			return 1;
		white = 0U;
		broken = 0U;
		started = 1U;
	}

	/* Succeeded: none. */
	return 0;
}

/* Reads the character at the start of some bytes (at least one). */
static void
field_text_read(
	const char *text,
	size_t length,
	struct field_text_character *character)
{
	const unsigned char *bytes;
	uint32_t code;
	uint32_t least;
	size_t need;
	size_t index;

	/* A broken sequence is its first byte, left out. */
	bytes = (const unsigned char *)text;
	character->code = 0U;
	character->bytes = 1U;
	character->kind = FIELD_TEXT_DROPPED;

	/* The first byte tells the length and the least value of that length. */
	if (bytes[0] < 0x80U) {
		code = bytes[0];
		least = 0U;
		need = 1U;
	} else if (bytes[0] >= 0xc0U && bytes[0] < 0xe0U) {
		code = bytes[0] & 0x1fU;
		least = 0x80U;
		need = 2U;
	} else if (bytes[0] >= 0xe0U && bytes[0] < 0xf0U) {
		code = bytes[0] & 0x0fU;
		least = 0x800U;
		need = 3U;
	} else if (bytes[0] >= 0xf0U && bytes[0] < 0xf8U) {
		code = bytes[0] & 0x07U;
		least = 0x10000U;
		need = 4U;
	} else {
		return;
	}

	/* The sequence must be all there. */
	if (need > length)
		return;

	/* Each continuation byte adds six bits. */
	for (index = 1U; index < need; index++) {
		if ((bytes[index] & 0xc0U) != 0x80U)
			return;
		code = (code << 6) | (bytes[index] & 0x3fU);
	}

	/* An overlong form, a surrogate and a number past the last are broken too. */
	if (code < least ||
	    (code >= 0xd800U && code <= 0xdfffU) ||
	    code > 0x10ffffU)
		return;

	/* Succeeded: the character. */
	character->code = code;
	character->bytes = need;
	character->kind = field_text_kind_of(code);
}

/* Tells what a character does to a one-line field's text. */
static enum field_text_kind
field_text_kind_of(
	uint32_t code)
{
	/* The white characters and the line breaks. */
	switch (code) {
	case 0x09U:
	case 0x0bU:
	case 0x0cU:
	case 0x20U:
		return FIELD_TEXT_WHITE;
	case 0x0aU:
	case 0x0dU:
	case 0x85U:
	case 0x2028U:
	case 0x2029U:
		return FIELD_TEXT_BREAK;
	default:
		break;
	}

	/* The other controls, and the byte order mark, are left out. */
	if (code < 0x20U ||
	    (code >= 0x7fU && code <= 0x9fU) ||
	    code == 0xfeffU)
		return FIELD_TEXT_DROPPED;

	/* Succeeded: a printed character. */
	return FIELD_TEXT_PRINTED;
}
