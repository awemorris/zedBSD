/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The / and ? searches: a regular expression matched within each line,
 * going round the ends of the buffer when the wrapscan option is set.
 * The expression is the one ex uses, so a search and the s and g commands
 * share the last expression.
 */

#include "userland/base/vi/vi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int match_after(struct ex_regex *pattern, const struct vi_line *line, size_t start, size_t *found);
static int match_before(struct ex_regex *pattern, const struct vi_line *line, size_t limit, size_t *found);

/*
 * Splits what was typed after / or ? into the expression and what follows
 * the closing delimiter.
 *
 * The expression ends at the first delimiter that no backslash protects;
 * a protected delimiter stands for itself.  After the delimiter comes
 * nothing (the search takes whole lines), a number of lines to move, a
 * sign alone, or z with an optional window size and one of . - + ^.
 * Without a closing delimiter there is no offset at all.  Returns 0, or
 * -1 with a message when the offset or the expression is not valid.
 */
int
vi_search_parse(
	const char *input,
	int delimiter,
	char *pattern,
	size_t size,
	struct vi_search_offset *offset)
{
	const char *position;
	char *end;
	size_t length;
	long number;
	int sign;

	/* Starts with no offset. */
	memset(offset, 0, sizeof(*offset));

	/* Copies the expression up to the delimiter that ends it. */
	position = input;
	length = 0;
	while (*position != '\0') {
		/* A protected delimiter is an ordinary character of the expression. */
		if (*position == '\\' && position[1] == (char)delimiter) {
			if (length + 1 >= size) {
				return -1;
			}

			/* Keeps the delimiter itself. */
			pattern[length] = (char)delimiter;
			length++;
			position += 2;
			continue;
		}

		/* Any other escape is kept as it is, with the character it protects. */
		if (*position == '\\' && position[1] != '\0') {
			if (length + 2 >= size) {
				return -1;
			}

			/* Keeps the backslash and the character. */
			pattern[length] = position[0];
			pattern[length + 1] = position[1];
			length += 2;
			position += 2;
			continue;
		}

		/* The delimiter that is not protected ends the expression. */
		if (*position == (char)delimiter) {
			break;
		}

		/* Any other character belongs to the expression. */
		if (length + 1 >= size) {
			return -1;
		}

		/* Keeps the character. */
		pattern[length] = *position;
		length++;
		position++;
	}

	/* Ends the expression. */
	pattern[length] = '\0';

	/* Without a closing delimiter the movement is by characters. */
	if (*position == '\0') {
		return 0;
	}

	/* The delimiter makes the movement act on whole lines, by an offset that may be nothing. */
	position++;
	offset->present = 1;
	if (*position == '\0') {
		return 0;
	}

	/* z runs a screen command on the line of the match, with an optional window size and place. */
	if (*position == 'z') {
		position++;
		offset->z = 1;
		if (*position >= '0' && *position <= '9') {
			offset->z_window = strtoul(position, &end, 10);
			offset->z_has_window = 1;
			position = end;
		}

		/* The character after it says where the line goes. */
		if (*position == '.' || *position == '-' || *position == '+' || *position == '^') {
			offset->z_key = (unsigned char)*position;
			position++;
		}

		/* Nothing else may follow. */
		if (*position != '\0') {
			return -1;
		}

		/* Succeeded: a z command. */
		return 0;
	}

	/* A sign alone moves one line; a sign and a number move that many; a number alone moves down. */
	sign = 1;
	number = 0;
	if (*position == '+' || *position == '-') {
		if (*position == '-') {
			sign = -1;
		}

		/* A sign alone is one line. */
		position++;
		number = 1;
	}

	/* The number, when there is one; without a sign or a number the offset is not valid. */
	if (*position >= '0' && *position <= '9') {
		number = strtol(position, &end, 10);
		position = end;
	} else if (number == 0) {
		return -1;
	}

	/* Nothing else may follow. */
	if (*position != '\0') {
		return -1;
	}

	/* Succeeded: the lines to move. */
	offset->lines = sign * number;
	return 0;
}

/*
 * Makes an expression the one / ? n and N search for, and the last one for
 * the ex commands too.
 *
 * An empty expression keeps the last one and only takes the new direction.
 * Returns 0, or -1 with a message when there is no last expression or the
 * expression is not valid.
 */
int
vi_search_set(
	struct vi_editor *editor,
	const char *pattern,
	int backward)
{
	struct ex_regex regex;
	int status;

	/* Compiles the expression, or takes the last one for an empty expression, and remembers it. */
	status = ex_use_pattern(editor, pattern, &regex);
	if (status != 0)
		return -1;

	/* The compiled form is made again when a search runs, so that the options of that time apply. */
	ex_re_free(&regex);
	editor->search_backward = backward;

	/* Succeeded. */
	return 0;
}

/*
 * Finds the next match of the last expression after a position, or the
 * previous one before it, going round the end of the buffer when the
 * wrapscan option is set.
 *
 * Returns 0 with the start of the match, or -1 with a message when the
 * pattern matches nowhere.
 */
int
vi_search_find(
	struct vi_editor *editor,
	struct vi_position from,
	int backward,
	struct vi_position *found)
{
	const struct vi_line *line;
	struct ex_regex regex;
	size_t index;
	size_t visited;
	size_t start;
	size_t offset;
	int returned;
	int matched;
	int status;

	/* A search needs an expression, from this search or from an ex command. */
	if (editor->last_pattern == NULL) {
		vi_message(editor, "No previous pattern");
		return -1;
	}

	/* Compiles the expression with the options as they are now. */
	status = ex_re_compile(editor, editor->last_pattern, &regex);
	if (status != 0)
		return -1;

	/* Tries every line once, starting with the one the search starts on. */
	matched = 0;
	index = from.line;
	for (visited = 0; visited <= editor->buffer.count; visited++) {
		/* Finds the line to look in. */
		line = &editor->buffer.lines[index];

		/* The last turn is the start line again, after the search has gone round the buffer. */
		returned = 0;
		if (visited == editor->buffer.count)
			returned = 1;

		/* The first line is searched only beyond the start; on coming back, only before it. */
		if (!backward) {
			/* Starts after the character under the start, or at the line's beginning on other lines. */
			start = 0;
			if (visited == 0) {
				start = vi_text_next(line->text, line->length, from.offset);
				if (line->length == 0)
					start = 1;
			}

			/* Looks for a match from there on. */
			status = -1;
			if (start <= line->length)
				status = match_after(&regex, line, start, &offset);

			/* On coming back, a match beyond the start was already seen on the first turn. */
			if (status == 0 && returned) {
				if (offset > from.offset)
					status = -1;
			}
		} else {
			/* Looks for the last match before the start, or anywhere on other lines. */
			start = line->length + 1;
			if (visited == 0)
				start = from.offset;
			status = match_before(&regex, line, start, &offset);

			/* On coming back, a match before the start was already seen on the first turn. */
			if (status == 0 && returned) {
				if (offset < from.offset)
					status = -1;
			}
		}

		/* A match ends the search, with a note when it went round the end. */
		if (status == 0) {
			found->line = index;
			found->offset = offset;
			if (returned) {
				vi_message(editor, "Search wrapped");
			} else if (!backward) {
				if (index < from.line)
					vi_message(editor, "Search wrapped");
			} else {
				if (index > from.line)
					vi_message(editor, "Search wrapped");
			}

			/* Ends the search with the match found. */
			matched = 1;
			break;
		}

		/* Goes to the next line in the direction of the search, round the ends when wrapscan allows. */
		if (!backward) {
			index++;
			if (index == editor->buffer.count) {
				/* Without wrapscan the search ends at the end of the buffer. */
				if (!editor->options.wrapscan) {
					break;
				}

				/* Starts again at the first line. */
				index = 0;
			}
		} else {
			if (index == 0) {
				/* Without wrapscan the search ends at the start of the buffer. */
				if (!editor->options.wrapscan) {
					break;
				}

				/* Starts again past the last line. */
				index = editor->buffer.count;
			}

			/* Steps up to the line before. */
			index--;
		}
	}

	/* The compiled expression is not needed any more. */
	ex_re_free(&regex);

	/* Reports a pattern that matched nowhere. */
	if (!matched) {
		vi_message(editor, "Pattern not found");
		return -1;
	}

	/* Succeeded: found holds the start of the match. */
	return 0;
}

/* Finds the first match in a line that starts at or after an offset. */
static int
match_after(
	struct ex_regex *pattern,
	const struct vi_line *line,
	size_t start,
	size_t *found)
{
	regmatch_t match[1];
	int status;

	/* Matches against the rest of the line; a match that does not start the line cannot match ^. */
	status = ex_re_match(pattern, line->text, line->length, start, match, 1);
	if (status != 0)
		return -1;

	/* Tells the caller where the match starts in the line. */
	*found = (size_t)match[0].rm_so;

	/* Succeeded: the start of the match. */
	return 0;
}

/* Finds the last match in a line that starts before a limit. */
static int
match_before(
	struct ex_regex *pattern,
	const struct vi_line *line,
	size_t limit,
	size_t *found)
{
	size_t position;
	size_t offset;
	int matched;
	int status;

	/* Walks the matches of the line from its start, keeping the last before the limit. */
	matched = 0;
	position = 0;
	while (position <= line->length) {
		status = match_after(pattern, line, position, &offset);
		if (status != 0)
			break;
		if (offset >= limit)
			break;

		/* Keeps this match; a later one before the limit replaces it. */
		*found = offset;
		matched = 1;

		/* The next match must start at least one character later. */
		position = vi_text_next(line->text, line->length, offset);
		if (position == offset)
			position = offset + 1;
	}

	/* No match before the limit. */
	if (!matched)
		return -1;

	/* Succeeded: the start of the last match. */
	return 0;
}
