/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The editing of the text of the title bar's box (edit-text.h), with the
 * rules of the library's fields (ui/field.c): the selection is replaced by
 * what is put in, Left and Right go by a character, and a text put in loses
 * its control characters, which a one-line box does not hold, and the bytes
 * that are not a whole character of UTF-8.
 */

#include "apps/libkeiland/linux/edit-text.h"

#include "userland/desktop/libkeiland/ui/internal.h"

#include <string.h>

static size_t edit_text_character(const char *string, size_t *at, size_t *start);
static size_t edit_text_sequence(unsigned char first);
static int edit_text_continues(const char *text, size_t at);

/*
 * Sets the whole text, cut at a character's start, with the caret at its end
 * and nothing selected.
 */
void
keiui_chrome_text_set(
	struct chrome_text *line,
	const char *string)
{
	/* An empty text, which the string is then put into. */
	line->text[0] = '\0';
	line->length = 0U;
	line->caret = 0U;
	line->anchor = 0U;

	(void)keiui_chrome_text_insert(line, string);
}

/*
 * Puts a string in place of the selection, without its control characters,
 * as much of it as fits (cut at a character's start).  Returns 1 when the
 * text changed.
 */
int
keiui_chrome_text_insert(
	struct chrome_text *line,
	const char *string)
{
	size_t room;
	size_t take;
	size_t size;
	size_t start;
	size_t at;
	size_t put;
	int erased;

	/* The selection goes first. */
	erased = keiui_chrome_text_erase(line);

	/* How many bytes of the string's characters fit the room left. */
	room = KEIUI_CHROME_TEXT_MOST - line->length;
	take = 0U;
	at = 0U;
	for (;;) {
		size = edit_text_character(string, &at, &start);
		if (size == 0U || take + size > room)
			break;
		take += size;
	}

	/* Nothing fits, or nothing of it is a character to hold. */
	if (take == 0U)
		return erased;

	/* The bytes after the caret move on, with the ending 0. */
	memmove(line->text + line->caret + take, line->text + line->caret, line->length - line->caret + 1U);

	/* The same characters go in before them. */
	put = 0U;
	at = 0U;
	while (put < take) {
		size = edit_text_character(string, &at, &start);
		memcpy(line->text + line->caret + put, string + start, size);
		put += size;
	}

	/* The caret follows what went in. */
	line->length += take;
	line->caret += take;
	line->anchor = line->caret;

	/* Succeeded: the text changed. */
	return 1;
}

/*
 * Erases the selection.  Returns 1 when there was one.
 */
int
keiui_chrome_text_erase(
	struct chrome_text *line)
{
	size_t start;
	size_t end;

	/* Nothing selected. */
	keiui_chrome_text_selection(line, &start, &end);
	if (start == end)
		return 0;

	/* The bytes after it close up, with the ending 0. */
	memmove(line->text + start, line->text + end, line->length - end + 1U);
	line->length -= end - start;
	line->caret = start;
	line->anchor = start;

	/* Succeeded: the selection is gone. */
	return 1;
}

/*
 * Erases the selection, else the character before the caret.  Returns 1 when
 * the text changed.
 */
int
keiui_chrome_text_backspace(
	struct chrome_text *line)
{
	int erased;

	/* Without a selection, the character before is selected. */
	if (line->caret == line->anchor)
		line->anchor = keiui_chrome_text_previous(line, line->caret);

	/* Succeeded: what is selected goes. */
	erased = keiui_chrome_text_erase(line);
	return erased;
}

/*
 * Erases the selection, else the character after the caret.  Returns 1 when
 * the text changed.
 */
int
keiui_chrome_text_delete(
	struct chrome_text *line)
{
	int erased;

	/* Without a selection, the character after is selected. */
	if (line->caret == line->anchor)
		line->anchor = keiui_chrome_text_next(line, line->caret);

	/* Succeeded: what is selected goes. */
	erased = keiui_chrome_text_erase(line);
	return erased;
}

/*
 * Erases bytes before and after the selection, whole characters, as an input
 * method asks; the selection stays.  Returns 1 when the text changed.
 */
int
keiui_chrome_text_delete_around(
	struct chrome_text *line,
	size_t before,
	size_t after)
{
	size_t start;
	size_t end;
	size_t low;
	size_t high;
	int continues;

	/* The bytes are counted out from the selection's ends. */
	keiui_chrome_text_selection(line, &start, &end);

	/* The first byte erased before it, back to a character's start. */
	low = 0U;
	if (before < start)
		low = start - before;
	while (low > 0U) {
		continues = edit_text_continues(line->text, low);
		if (!continues)
			break;
		low--;
	}

	/* The first byte kept after it, on to a character's start. */
	high = line->length;
	if (after < line->length - end)
		high = end + after;
	while (high < line->length) {
		continues = edit_text_continues(line->text, high);
		if (!continues)
			break;
		high++;
	}

	/* Nothing around it to erase. */
	if (low == start && high == end)
		return 0;

	/* The bytes after the selection close up first, then those before it. */
	memmove(line->text + end, line->text + high, line->length - high + 1U);
	line->length -= high - end;
	memmove(line->text + low, line->text + start, line->length - start + 1U);
	line->length -= start - low;

	/* The selection moves back by what went before it. */
	line->caret -= start - low;
	line->anchor -= start - low;

	/* Succeeded: the text changed. */
	return 1;
}

/*
 * Moves the caret; with extend the anchor stays where it is, so that the
 * selection grows or shrinks.  Without extend, Left over a selection made
 * rightwards and Right over one made leftwards go back to where it started,
 * as in the library's fields.
 */
void
keiui_chrome_text_move(
	struct chrome_text *line,
	enum keiui_chrome_motion motion,
	int extend)
{
	size_t at;

	/* Where the caret goes. */
	at = line->caret;
	switch (motion) {
	case KEIUI_CHROME_LEFT:
		at = keiui_chrome_text_previous(line, line->caret);
		if (!extend && line->anchor < line->caret)
			at = line->anchor;
		break;
	case KEIUI_CHROME_RIGHT:
		at = keiui_chrome_text_next(line, line->caret);
		if (!extend && line->anchor > line->caret)
			at = line->anchor;
		break;
	case KEIUI_CHROME_WORD_LEFT:
		at = keiui_edit_word(line->text, line->length, line->caret, 0);
		break;
	case KEIUI_CHROME_WORD_RIGHT:
		at = keiui_edit_word(line->text, line->length, line->caret, 1);
		break;
	case KEIUI_CHROME_HOME:
		at = 0U;
		break;
	case KEIUI_CHROME_END:
		at = line->length;
		break;
	default:
		break;
	}

	/* The caret, and the anchor with it unless the selection is extended. */
	line->caret = at;
	if (!extend)
		line->anchor = at;
}

/*
 * Selects the whole text, with the caret at its end.
 */
void
keiui_chrome_text_select_all(
	struct chrome_text *line)
{
	/* From the start to the end. */
	line->anchor = 0U;
	line->caret = line->length;
}

/*
 * Gives the selection's ends in order (equal when nothing is selected).
 */
void
keiui_chrome_text_selection(
	const struct chrome_text *line,
	size_t *start,
	size_t *end)
{
	/* The anchor before the caret. */
	*start = line->anchor;
	*end = line->caret;

	/* Or after it. */
	if (line->caret < line->anchor) {
		*start = line->caret;
		*end = line->anchor;
	}
}

/*
 * Reports the start of the character before an offset (0 at the start).
 */
size_t
keiui_chrome_text_previous(
	const struct chrome_text *line,
	size_t at)
{
	int continues;

	/* Nothing before the start. */
	if (at == 0U)
		return 0U;

	/* Back over the continuation bytes. */
	at--;
	while (at > 0U) {
		continues = edit_text_continues(line->text, at);
		if (!continues)
			break;
		at--;
	}

	/* The character's start. */
	return at;
}

/*
 * Reports the offset after the character at an offset (the length at the
 * end).
 */
size_t
keiui_chrome_text_next(
	const struct chrome_text *line,
	size_t at)
{
	int continues;

	/* Nothing after the end. */
	if (at >= line->length)
		return line->length;

	/* On over the continuation bytes. */
	at++;
	while (at < line->length) {
		continues = edit_text_continues(line->text, at);
		if (!continues)
			break;
		at++;
	}

	/* The next character's start. */
	return at;
}

/*
 * Reads the next character of a string that a box holds, from *at: passes
 * over control characters and bytes that are not a whole character of UTF-8.
 * Returns its size with its start in *start and *at past it, or 0 at the
 * string's end.
 */
static size_t
edit_text_character(
	const char *string,
	size_t *at,
	size_t *start)
{
	unsigned char first;
	size_t size;
	size_t index;
	int continues;

	/* Each character until one a box holds. */
	while (string[*at] != '\0') {
		/* The size its first byte says. */
		first = (unsigned char)string[*at];
		size = edit_text_sequence(first);

		/* The bytes it goes on with; an ending 0 stops them. */
		for (index = 1U; index < size; index++) {
			continues = edit_text_continues(string, *at + index);
			if (!continues)
				break;
		}

		/* A byte that starts no character, or a character cut short, is passed over. */
		if (size == 0U || index < size) {
			(*at)++;
			continue;
		}

		/* So is a control character. */
		*start = *at;
		*at += size;
		if (first < 0x20U || first == 0x7fU)
			continue;

		/* Succeeded: one character. */
		return size;
	}

	/* The string's end. */
	return 0U;
}

/* Reports the bytes of the UTF-8 character a first byte starts; 0 for a byte that starts none. */
static size_t
edit_text_sequence(
	unsigned char first)
{
	/* ASCII's. */
	if (first < 0x80U)
		return 1U;

	/* Two, three and four bytes. */
	if (first >= 0xc2U && first <= 0xdfU)
		return 2U;
	if (first >= 0xe0U && first <= 0xefU)
		return 3U;
	if (first >= 0xf0U && first <= 0xf4U)
		return 4U;

	/* A continuation byte, or one UTF-8 never has. */
	return 0U;
}

/* Reports whether the byte at an offset continues a character. */
static int
edit_text_continues(
	const char *text,
	size_t at)
{
	/* Its two highest bits are one and zero. */
	if (((unsigned char)text[at] & 0xc0U) == 0x80U)
		return 1;

	/* It starts one, or ends the string. */
	return 0;
}
