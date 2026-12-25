/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The subject of a match, its window of characters, and the conditions of the anchors.
 */

#include "src/libc/regex/rx-text.h"
#include "src/libc/regex/rx-tree.h"

#include <stdlib.h>

/*
 * Decodes part of a subject into a window of characters.
 *
 * Positions lie between the characters, so a window of count characters has
 * count + 1 offsets, the last one being the end of the decoded bytes.
 */
int
__zed_rx_window_load(struct zed_rx_window *window,
		const struct zed_rx_subject *subject, size_t from, size_t to,
		zed_rx_code before)
{
	size_t length;
	size_t position;
	size_t count;
	size_t size;
	zed_rx_code code;

	/* Starts from an empty window that owns nothing, which is what a failure leaves. */
	window->count = 0;
	window->code = NULL;
	window->offset = NULL;
	window->before = ZED_RX_CODE_NONE;
	window->after = ZED_RX_CODE_NONE;
	window->at_start = 0;
	window->at_end = 0;

	/* A character takes one byte or more, so the number of bytes bounds the number of characters. */
	length = to - from;

	/* Refuses a range whose offsets, one more than the bytes, would not fit in memory. */
	if (length >= SIZE_MAX / sizeof *window->offset)
		return REG_ESPACE;

	/* Refuses a range whose characters would not fit in memory. */
	if (length > SIZE_MAX / sizeof *window->code)
		return REG_ESPACE;

	/* Allocates the offsets, one for each position; there is at least one position. */
	window->offset = (size_t *)malloc((length + 1) * sizeof *window->offset);
	if (window->offset == NULL)
		return REG_ESPACE;

	/* Allocates the characters; an empty range has none. */
	if (length != 0) {
		window->code = (zed_rx_code *)malloc(length * sizeof *window->code);
		if (window->code == NULL) {
			__zed_rx_window_free(window);
			return REG_ESPACE;
		}
	}

	/* Decodes one character after another, noting the byte where each begins. */
	position = from;
	count = 0;
	while (position < to) {
		/* Reads the next character, which does not reach past the range. */
		size = __zed_rx_decode(subject->bytes + position, to - position, &code);

		/* Records the character and where it begins, then moves past it. */
		window->code[count] = code;
		window->offset[count] = position;
		count++;
		position += size;
	}

	/* The last position is the end of the range. */
	window->offset[count] = to;
	window->count = count;

	/* Keeps the character before the range as the caller gives it. */
	window->before = before;

	/* Reads the character that follows the range where the subject goes on. */
	if (to < subject->end) {
		(void)__zed_rx_decode(subject->bytes + to, subject->end - to, &code);
		window->after = code;
	}

	/* Notes whether the range begins where the subject does. */
	if (from == subject->start)
		window->at_start = 1;

	/* Notes whether the range ends where the subject does. */
	if (to == subject->end)
		window->at_end = 1;

	/* Succeeded: the window holds the characters of the range. */
	return REG_OK;
}

/*
 * Frees the arrays of a window.
 */
void
__zed_rx_window_free(struct zed_rx_window *window)
{
	/* Gives the arrays back; an empty window owns none, which free allows. */
	free(window->code);
	free(window->offset);

	/* Leaves the window empty so that a second free does nothing. */
	window->code = NULL;
	window->offset = NULL;
	window->count = 0;
}

/*
 * Reads the character that ends just before a position.
 *
 * A character of more than one byte can only be read from its start, so the
 * longest start the locale allows is tried first; a byte that ends no such
 * character is a character of one byte, or a byte that begins none.  No byte
 * before floor is read.
 */
size_t
__zed_rx_decode_before(
	const char *bytes,
	size_t floor,
	size_t position,
	zed_rx_code *code)
{
	size_t longest;
	size_t width;
	size_t size;
	unsigned char last;

	/* A byte below 0x80 is a character of its own. */
	last = (unsigned char)bytes[position - 1];
	if (last < 0x80U) {
		*code = (zed_rx_code)last;
		return 1;
	}

	/* A character is at most MB_CUR_MAX bytes, and none may begin before the floor. */
	longest = (size_t)MB_CUR_MAX;
	if (longest > position - floor)
		longest = position - floor;

	/* Looks for a character of two bytes or more that ends exactly at the position. */
	for (width = longest; width >= 2; width--) {
		size = __zed_rx_decode(bytes + position - width, width, code);
		if (size == width)
			return width;
	}

	/* The last byte alone is a character of a one-byte locale, or else a byte that begins none. */
	(void)__zed_rx_decode(bytes + position - 1, 1, code);

	/* Succeeded: one byte makes the character. */
	return 1;
}

/*
 * Tells whether an assertion holds between two characters.
 *
 * Either character may be ZED_RX_CODE_NONE, which stands for the edge of the
 * subject and, like a byte that begins no character, is no word character.
 */
int
__zed_rx_assert_holds(int assertion, zed_rx_code previous, zed_rx_code next,
		int at_start, int at_end, const struct zed_rx_subject *subject)
{
	int previous_word;
	int next_word;

	/*
	 * A line begins at the subject's start unless REG_NOTBOL denies it, and
	 * with REG_NEWLINE after every newline.
	 *
	 * Procedure referenced: POSIX.1-2024 XBD 9.3.8 and 9.4.9 (anchoring of
	 * the circumflex) and XSH regcomp (REG_NEWLINE, REG_NOTBOL).
	 */
	if (assertion == ZED_RX_AT_LINE_START) {
		/* The start of the subject is the start of a line unless REG_NOTBOL says not. */
		if (at_start != 0 && subject->not_bol == 0)
			return 1;

		/* With REG_NEWLINE a newline before the position begins a line. */
		if (subject->newline != 0 && previous == (zed_rx_code)'\n')
			return 1;

		/* The position is not at the start of a line. */
		return 0;
	}

	/*
	 * A line ends at the subject's end unless REG_NOTEOL denies it, and with
	 * REG_NEWLINE before every newline.
	 *
	 * Procedure referenced: POSIX.1-2024 XBD 9.3.8 and 9.4.9 (anchoring of
	 * the dollar sign) and XSH regcomp (REG_NEWLINE, REG_NOTEOL).
	 */
	if (assertion == ZED_RX_AT_LINE_END) {
		/* The end of the subject is the end of a line unless REG_NOTEOL says not. */
		if (at_end != 0 && subject->not_eol == 0)
			return 1;

		/* With REG_NEWLINE a newline after the position ends a line. */
		if (subject->newline != 0 && next == (zed_rx_code)'\n')
			return 1;

		/* The position is not at the end of a line. */
		return 0;
	}

	/* The word assertions look at which side of the position is a word character. */
	previous_word = __zed_rx_is_word(previous);
	next_word = __zed_rx_is_word(next);

	/* Tests the word assertion asked for; these are extensions of POSIX. */
	switch (assertion) {
	case ZED_RX_AT_WORD_START:
		/* A word starts where the next character belongs to one and the previous one does not. */
		if (previous_word == 0 && next_word != 0)
			return 1;

		break;
	case ZED_RX_AT_WORD_END:
		/* A word ends where the previous character belongs to one and the next one does not. */
		if (previous_word != 0 && next_word == 0)
			return 1;

		break;
	case ZED_RX_AT_WORD_EDGE:
		/* A word boundary lies where the two sides differ. */
		if (previous_word != next_word)
			return 1;

		break;
	case ZED_RX_AT_NOT_WORD_EDGE:
		/* Inside a word, or outside of words, the two sides agree. */
		if (previous_word == next_word)
			return 1;

		break;
	default:
		/* An assertion that is not known never holds. */
		break;
	}

	/* The assertion does not hold here. */
	return 0;
}
