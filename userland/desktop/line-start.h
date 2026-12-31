/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Where a line of a text without spaces, such as Japanese, may start: its
 * full stops, commas, closing brackets, small kana and long sound marks
 * stay on the line of the character before them.  libkeiland and the
 * compositor break their lines with this.
 */

#ifndef DESKTOP_LINE_START_H
#define DESKTOP_LINE_START_H

#include <stddef.h>
#include <string.h>

/* The least first byte of a character of scripts written without spaces (the kana, the Chinese characters and the full-width forms). */
#define DESKTOP_LINE_WIDE	0xe3U

/* The characters that do not start a line, in UTF-8. */
#define DESKTOP_LINE_START_NOT \
	"、。，．：；？！・ー゛゜ゝゞヽヾ々」』】〕〉》）］｝’”…％" \
	"ぁぃぅぇぉっゃゅょゎァィゥェォッャュョヮヵヶ"

/*
 * Moves a line's end back from byte end (where the character that did not
 * fit starts) to the last place whose character may start the next line.
 * It stays at end when that would leave less than half of the line.
 */
static inline size_t
desktop_line_start_back(
	const char *text,
	size_t end)
{
	char character[5];
	const char *found;
	size_t at;
	size_t size;

	/* Each place back from the end, over half of the line. */
	at = end;
	while (at > 0U && at * 2U >= end) {
		/* The character there, whole. */
		memset(character, 0, sizeof(character));
		character[0] = text[at];
		for (size = 1U; size < 4U && ((unsigned char)text[at + size - 1U] != 0U) && ((unsigned char)text[at + size] & 0xc0U) == 0x80U; size++)
			character[size] = text[at + size];

		/* ASCII, and what is not among those characters, may start a line. */
		if ((unsigned char)character[0] < 0x80U)
			return at;
		found = strstr(DESKTOP_LINE_START_NOT, character);
		if (found == NULL)
			return at;

		/* Otherwise the character before goes along with it. */
		at--;
		while (at > 0U && ((unsigned char)text[at] & 0xc0U) == 0x80U)
			at--;
	}

	/* No such place: the line ends where it was full. */
	return end;
}

#endif
