/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The movements of vi that read the structure of the text: sentences,
 * paragraphs and sections, and the matching of brackets.
 *
 * A boundary is a place in the buffer.  A section boundary is the start
 * of a line that begins a section; a paragraph boundary is a section
 * boundary, the start of a line that begins a paragraph, or the start of
 * a run of empty lines; a sentence boundary is a paragraph boundary, the
 * first text after one, or the first text after the end of a sentence.
 */

#include "userland/base/vi/vi.h"

#include <string.h>

static const struct vi_line *text_line(const struct vi_editor *editor, size_t index);
static int blank_character(char byte);
static int line_is_blank(const struct vi_line *line);
static int macro_matches(const char *list, const struct vi_line *line);
static int section_line(const struct vi_editor *editor, size_t index);
static int blank_run_start(const struct vi_editor *editor, size_t index);
static int line_boundary(const struct vi_editor *editor, enum vi_boundary kind, size_t index);
static int previous_nonblank(const struct vi_editor *editor, struct vi_position position, struct vi_position *found);
static int first_text_after_boundary(const struct vi_editor *editor, struct vi_position position);
static int first_text_after_sentence(const struct vi_editor *editor, struct vi_position position);
static struct vi_position buffer_end(const struct vi_editor *editor, enum vi_boundary kind);
static int boundary_at(const struct vi_editor *editor, enum vi_boundary kind, struct vi_position position);
static int step_position(const struct vi_editor *editor, struct vi_position *position);
static int find_next(const struct vi_editor *editor, enum vi_boundary kind, struct vi_position from, struct vi_position *found);
static int find_previous(const struct vi_editor *editor, enum vi_boundary kind, struct vi_position from, struct vi_position *found);
static int position_equal(struct vi_position first, struct vi_position second);
static size_t last_character(const struct vi_line *line);
static size_t first_nonblank_offset(const struct vi_line *line);
static size_t last_nonblank_offset(const struct vi_line *line);
static int is_bracket(char byte);
static char bracket_partner(char byte);
static int bracket_is_opening(char byte);
static int find_match(const struct vi_editor *editor, struct vi_position start, struct vi_position *found);

/*
 * Moves to the count-th sentence, paragraph or section boundary after or
 * before the cursor.
 *
 * With an operator the result also says which text the operator takes: a
 * run of whole lines when the cursor is at the start of its line and the
 * boundary is at the start of its line, otherwise the characters between
 * the two.  Returns 0, or -1 when there is no boundary to move to.
 */
int
vi_motion_boundary(
	struct vi_editor *editor,
	enum vi_boundary kind,
	int forward,
	unsigned long count,
	int for_operator,
	struct vi_text_motion *result)
{
	struct vi_position position;
	struct vi_position found;
	struct vi_position end;
	const struct vi_line *line;
	int status;
	int moved;
	int at_end;

	/* Moves from boundary to boundary; a search that runs out stops at the last one it found. */
	position = editor->cursor;
	moved = 0;
	while (count > 0) {
		if (forward)
			status = find_next(editor, kind, position, &found);
		else
			status = find_previous(editor, kind, position, &found);

		/* Stops when no boundary lies in that direction any more. */
		if (status != 0)
			break;

		/* Remembers the boundary as the place to move on from. */
		position = found;
		moved = 1;
		count--;
	}

	/* Refuses a cursor that already stands on the last boundary in that direction. */
	if (!moved)
		return -1;

	/* Moves the cursor only: the boundary is where it goes. */
	memset(result, 0, sizeof(*result));
	result->target = position;
	if (!for_operator)
		return 0;

	/* An operator from the start of a line to the start of a line takes whole lines. */
	if (editor->cursor.offset == 0 && position.offset == 0) {
		result->linewise = 1;
		return 0;
	}

	/* A forward operator that reaches the end of the buffer takes the last character too. */
	end = buffer_end(editor, kind);
	at_end = position_equal(position, end);
	if (forward && at_end) {
		line = text_line(editor, end.line);
		result->target.offset = last_character(line);
		if (line->length != 0)
			result->inclusive = 1;
	}

	/* Succeeded: the characters between the cursor and the boundary. */
	return 0;
}

/*
 * Moves to the bracket that matches the one under the cursor, or the first
 * bracket after the cursor on the line.
 *
 * With an operator the result takes whole lines when the text runs from
 * the start of a line to the end of a line, and the characters between
 * the two brackets otherwise.  Returns 0, or -1 when there is no bracket
 * or no match.
 */
int
vi_motion_match(
	struct vi_editor *editor,
	int for_operator,
	struct vi_text_motion *result)
{
	struct vi_position bracket;
	struct vi_position found;
	const struct vi_line *line;
	const struct vi_line *other;
	size_t offset;
	size_t first;
	size_t last;
	int status;
	int before;
	int bracketed;

	/* Finds the bracket: the character under the cursor or the next one on the line. */
	line = text_line(editor, editor->cursor.line);
	offset = editor->cursor.offset;
	while (offset < line->length) {
		bracketed = is_bracket(line->text[offset]);
		if (bracketed)
			break;

		/* Goes on to the next byte. */
		offset++;
	}

	/* Refuses a line that has no bracket from the cursor on. */
	if (offset >= line->length)
		return -1;

	/* Takes the place of the bracket. */
	bracket.line = editor->cursor.line;
	bracket.offset = offset;

	/* Finds the bracket that closes or opens it. */
	status = find_match(editor, bracket, &found);
	if (status != 0)
		return -1;

	/* Moves the cursor only: the other bracket is where it goes. */
	memset(result, 0, sizeof(*result));
	result->target = found;
	if (!for_operator)
		return 0;

	/* The text between the brackets, with the last bracket in it. */
	result->inclusive = 1;

	/* Tells whether the match lies on an earlier line than the cursor. */
	before = 0;
	if (found.line < editor->cursor.line)
		before = 1;

	/* A match on the same line lies before the cursor when its offset is smaller. */
	if (found.line == editor->cursor.line && found.offset < editor->cursor.offset)
		before = 1;

	/* After the cursor, whole lines when the cursor starts its line and the match ends its line. */
	if (!before) {
		other = text_line(editor, found.line);
		first = first_nonblank_offset(line);
		last = last_nonblank_offset(other);
		if (editor->cursor.offset <= first && found.offset >= last) {
			result->linewise = 1;
			result->inclusive = 0;
		}

		/* Succeeded: the text from the cursor to the match. */
		return 0;
	}

	/* Backward, whole lines when the match starts its line and the cursor ends its line. */
	other = text_line(editor, found.line);
	first = first_nonblank_offset(other);
	last = last_nonblank_offset(line);
	if (found.offset <= first && editor->cursor.offset >= last) {
		result->linewise = 1;
		result->inclusive = 0;
	}

	/* Succeeded: the text from the match to the cursor. */
	return 0;
}

/* Gives the line at an index of the buffer. */
static const struct vi_line *
text_line(
	const struct vi_editor *editor,
	size_t index)
{
	/* The table holds the lines in order. */
	return &editor->buffer.lines[index];
}

/* Tells whether a byte is a space or a tab. */
static int
blank_character(
	char byte)
{
	/* Only these two separate words in the text of a line. */
	switch (byte) {
	case ' ':
	case '\t':
		return 1;
	default:
		return 0;
	}
}

/* Tells whether a line is empty or holds nothing but spaces and tabs. */
static int
line_is_blank(
	const struct vi_line *line)
{
	size_t offset;
	int blank;

	/* Looks at every byte until one is text. */
	offset = 0;
	while (offset < line->length) {
		blank = blank_character(line->text[offset]);
		if (!blank)
			return 0;

		/* Goes on to the next byte. */
		offset++;
	}

	/* Nothing but blanks, or nothing at all. */
	return 1;
}

/*
 * Tells whether a line is a macro line named by a list of two-character
 * names, as the sections and paragraphs options give.
 *
 * The line starts with a dot and the two characters after it.  A name of
 * one character is written with a space after it, and a line with only
 * that one character stands for it.
 */
static int
macro_matches(
	const char *list,
	const struct vi_line *line)
{
	size_t index;
	char first;
	char second;
	char listed_first;
	char listed_second;

	/* A macro line starts with a dot and has at least one character after it. */
	if (line->length < 2)
		return 0;

	/* A macro line starts with a dot. */
	if (line->text[0] != '.')
		return 0;

	/* Takes the two characters after the dot; a missing second one is a space. */
	first = line->text[1];
	second = ' ';
	if (line->length > 2)
		second = line->text[2];

	/* Compares them with each pair of the list. */
	index = 0;
	while (list[index] != '\0') {
		listed_first = list[index];
		listed_second = ' ';
		if (list[index + 1] != '\0')
			listed_second = list[index + 1];

		/* Names the line when both of its characters agree with the pair. */
		if (listed_first == first && listed_second == second)
			return 1;

		/* The last name of an odd list ends the list. */
		if (list[index + 1] == '\0')
			break;

		/* Goes on to the next pair. */
		index += 2;
	}

	/* No pair names it. */
	return 0;
}

/* Tells whether a line starts a section. */
static int
section_line(
	const struct vi_editor *editor,
	size_t index)
{
	const struct vi_line *line;
	int matched;

	/* A form feed or an opening brace in the first column starts a section. */
	line = text_line(editor, index);
	if (line->length > 0 && line->text[0] == '\f')
		return 1;

	/* An opening brace in the first column starts a section as well. */
	if (line->length > 0 && line->text[0] == '{')
		return 1;

	/* So does a macro the sections option names. */
	matched = macro_matches(editor->options.sections, line);
	if (matched)
		return 1;

	/* Any other line does not. */
	return 0;
}

/* Tells whether a line is the first of a run of empty lines. */
static int
blank_run_start(
	const struct vi_editor *editor,
	size_t index)
{
	const struct vi_line *line;
	int blank;

	/* The line itself must be empty. */
	line = text_line(editor, index);
	blank = line_is_blank(line);
	if (!blank)
		return 0;

	/* The first line of the buffer starts a run. */
	if (index == 0)
		return 1;

	/* A line after an empty line continues its run. */
	line = text_line(editor, index - 1);
	blank = line_is_blank(line);
	if (blank)
		return 0;

	/* The line before has text, so this line starts a run. */
	return 1;
}

/* Tells whether the start of a line is a boundary of the kind. */
static int
line_boundary(
	const struct vi_editor *editor,
	enum vi_boundary kind,
	size_t index)
{
	const struct vi_line *line;
	int matched;

	/* The first line of the buffer starts everything. */
	if (index == 0)
		return 1;

	/* A line that begins a section is a boundary of every kind. */
	matched = section_line(editor, index);
	if (matched)
		return 1;

	/* A section search wants no more than a section boundary. */
	if (kind == VI_BOUNDARY_SECTION)
		return 0;

	/* A paragraph also starts at a macro the paragraphs option names, and after text at an empty line. */
	line = text_line(editor, index);
	matched = macro_matches(editor->options.paragraphs, line);
	if (matched)
		return 1;

	/* A run of empty lines starts a paragraph as well. */
	matched = blank_run_start(editor, index);
	if (matched)
		return 1;

	/* Any other line is in the middle of a paragraph. */
	return 0;
}

/*
 * Finds the last byte before a position that is not a blank, looking back
 * through the ends of lines.  Returns 0, or -1 when only blanks lie before.
 */
static int
previous_nonblank(
	const struct vi_editor *editor,
	struct vi_position position,
	struct vi_position *found)
{
	const struct vi_line *line;
	size_t index;
	size_t offset;
	int blank;

	/* Walks back one byte at a time; the end of a line counts as a blank. */
	index = position.line;
	offset = position.offset;
	for (;;) {
		if (offset == 0) {
			if (index == 0)
				return -1;

			/* Goes up to the end of the line above. */
			index--;
			line = text_line(editor, index);
			offset = line->length;
			continue;
		}

		/* Steps back over one byte. */
		offset--;
		line = text_line(editor, index);
		blank = blank_character(line->text[offset]);
		if (!blank)
			break;
	}

	/* Succeeded: the byte of text. */
	found->line = index;
	found->offset = offset;
	return 0;
}

/*
 * Tells whether a position is the first text after a paragraph boundary
 * that is not itself on the position: only blanks and empty lines lie
 * between, and one of the lines is empty.
 */
static int
first_text_after_boundary(
	const struct vi_editor *editor,
	struct vi_position position)
{
	struct vi_position before;
	int status;

	/* Nothing but blanks before the position: the start of the buffer is the boundary. */
	status = previous_nonblank(editor, position, &before);
	if (status != 0)
		return 1;

	/* An empty line between the text and the position starts a run of empty lines. */
	if (position.line >= before.line + 2)
		return 1;

	/* The text before is on the line or the line above: no boundary lies between. */
	return 0;
}

/*
 * Tells whether a position is the first text after the end of a sentence:
 * a period, a question mark or an exclamation mark, then any number of
 * closing brackets and quotes, then the end of the line or two spaces.
 */
static int
first_text_after_sentence(
	const struct vi_editor *editor,
	struct vi_position position)
{
	struct vi_position before;
	const struct vi_line *line;
	size_t offset;
	char byte;
	int status;

	/* The text before is the end of the sentence. */
	status = previous_nonblank(editor, position, &before);
	if (status != 0)
		return 0;

	/* Reads the line that holds the text. */
	line = text_line(editor, before.line);

	/* Steps back over the closing brackets and quotes. */
	offset = before.offset;
	for (;;) {
		byte = line->text[offset];
		if (byte != ')' && byte != ']' && byte != '"' && byte != '\'')
			break;

		/* Stops at the first byte that is neither a closing bracket nor a quote. */
		if (offset == 0)
			return 0;

		/* A line that starts with closing brackets has no end of a sentence before them. */
		offset--;
	}

	/* What stands before them must end a sentence. */
	if (byte != '.' && byte != '!' && byte != '?')
		return 0;

	/* The end of the line, or two spaces, must follow. */
	offset = before.offset + 1;
	if (offset == line->length)
		return 1;

	/* Two spaces end the sentence as well. */
	if (offset + 1 < line->length && line->text[offset] == ' ' && line->text[offset + 1] == ' ')
		return 1;

	/* One space, or something else, does not end the sentence. */
	return 0;
}

/*
 * Gives the last boundary of the buffer.  A sentence ends on the last
 * character; a paragraph or a section at the start of the last line.
 */
static struct vi_position
buffer_end(
	const struct vi_editor *editor,
	enum vi_boundary kind)
{
	struct vi_position end;

	/* The last line of the buffer. */
	end.line = editor->buffer.count - 1;
	end.offset = 0;
	if (kind == VI_BOUNDARY_SENTENCE)
		end.offset = last_character(text_line(editor, end.line));

	/* Succeeded: the place. */
	return end;
}

/* Tells whether a place in the buffer is a boundary of the kind. */
static int
boundary_at(
	const struct vi_editor *editor,
	enum vi_boundary kind,
	struct vi_position position)
{
	const struct vi_line *line;
	struct vi_position end;
	int matched;

	/* The end of the buffer is always a boundary. */
	end = buffer_end(editor, kind);
	matched = position_equal(position, end);
	if (matched)
		return 1;

	/* The start of a line that begins a section, a paragraph or a run of empty lines. */
	if (position.offset == 0) {
		matched = line_boundary(editor, kind, position.line);
		if (matched)
			return 1;
	}

	/* Only a sentence has boundaries inside a line. */
	if (kind != VI_BOUNDARY_SENTENCE)
		return 0;

	/* A sentence also starts at the first text after a boundary or after the end of a sentence. */
	line = text_line(editor, position.line);
	if (position.offset >= line->length)
		return 0;

	/* Only text can start a sentence. */
	matched = blank_character(line->text[position.offset]);
	if (matched)
		return 0;

	/* The first text after a paragraph boundary starts a sentence. */
	matched = first_text_after_boundary(editor, position);
	if (matched)
		return 1;

	/* So does the first text after the end of a sentence. */
	matched = first_text_after_sentence(editor, position);
	if (matched)
		return 1;

	/* Any other place is inside a sentence. */
	return 0;
}

/*
 * Moves a position to the next character, or to the start of the next
 * line from the last character.  Returns 0, or -1 at the end of the buffer.
 */
static int
step_position(
	const struct vi_editor *editor,
	struct vi_position *position)
{
	const struct vi_line *line;
	size_t next;

	/* Within the line, steps over one character. */
	line = text_line(editor, position->line);
	if (position->offset < line->length) {
		next = vi_text_next(line->text, line->length, position->offset);
		if (next < line->length) {
			position->offset = next;
			return 0;
		}
	}

	/* Past the last character, goes to the start of the next line. */
	if (position->line + 1 >= editor->buffer.count)
		return -1;

	/* Moves to the start of the next line. */
	position->line++;
	position->offset = 0;

	/* Succeeded. */
	return 0;
}

/* Finds the first boundary of the kind after a position. */
static int
find_next(
	const struct vi_editor *editor,
	enum vi_boundary kind,
	struct vi_position from,
	struct vi_position *found)
{
	struct vi_position position;
	int status;
	int matched;

	/* Looks at each place after the position. */
	position = from;
	for (;;) {
		status = step_position(editor, &position);
		if (status != 0)
			return -1;

		/* Stops at the first boundary. */
		matched = boundary_at(editor, kind, position);
		if (matched)
			break;
	}

	/* Succeeded: the place. */
	*found = position;
	return 0;
}

/*
 * Finds the last boundary of the kind before a position.  Each line is
 * read forward, because the characters of a line cannot be read backward.
 */
static int
find_previous(
	const struct vi_editor *editor,
	enum vi_boundary kind,
	struct vi_position from,
	struct vi_position *found)
{
	struct vi_position position;
	struct vi_position last;
	const struct vi_line *line;
	size_t index;
	size_t next;
	int status;
	int matched;

	/* Reads the lines from the position's line up to the first. */
	index = from.line + 1;
	while (index > 0) {
		index--;
		line = text_line(editor, index);

		/* Notes the last boundary of the line that lies before the position. */
		status = -1;
		position.line = index;
		position.offset = 0;
		for (;;) {
			if (index == from.line && position.offset >= from.offset)
				break;

			/* Notes a boundary of the line that lies before the position. */
			matched = boundary_at(editor, kind, position);
			if (matched) {
				last = position;
				status = 0;
			}

			/* Goes on to the next character of the line. */
			if (position.offset >= line->length)
				break;

			/* Steps over the character. */
			next = vi_text_next(line->text, line->length, position.offset);
			if (next >= line->length)
				break;

			/* Moves on to the next character. */
			position.offset = next;
		}

		/* The nearest line that has one decides. */
		if (status == 0) {
			*found = last;
			return 0;
		}
	}

	/* No boundary lies before the position. */
	return -1;
}

/* Tells whether two places in the buffer are the same. */
static int
position_equal(
	struct vi_position first,
	struct vi_position second)
{
	/* The line and the offset must both agree. */
	if (first.line != second.line)
		return 0;

	/* The offsets must agree as well. */
	if (first.offset != second.offset)
		return 0;

	/* The same place. */
	return 1;
}

/* Gives the offset of the last character of a line, or 0 for an empty line. */
static size_t
last_character(
	const struct vi_line *line)
{
	size_t offset;

	/* An empty line has its cursor at 0. */
	if (line->length == 0)
		return 0;

	/* Steps back from the end over one character. */
	offset = vi_text_previous(line->text, line->length, line->length);

	/* Succeeded: the start of the last character. */
	return offset;
}

/* Gives the offset of the first byte of a line that is not a blank, or its length. */
static size_t
first_nonblank_offset(
	const struct vi_line *line)
{
	size_t offset;
	int blank;

	/* Skips the leading blanks. */
	offset = 0;
	while (offset < line->length) {
		blank = blank_character(line->text[offset]);
		if (!blank)
			break;

		/* Goes on to the next byte. */
		offset++;
	}

	/* Succeeded: the offset. */
	return offset;
}

/* Gives the offset of the last character of a line that is not a blank, or 0. */
static size_t
last_nonblank_offset(
	const struct vi_line *line)
{
	size_t offset;
	size_t before;
	int blank;

	/* Steps back over the trailing blanks. */
	offset = line->length;
	while (offset > 0) {
		before = vi_text_previous(line->text, line->length, offset);
		blank = blank_character(line->text[before]);
		if (!blank)
			return before;

		/* Steps back over the blank. */
		offset = before;
	}

	/* Nothing but blanks. */
	return 0;
}

/* Tells whether a byte is one of the brackets that % matches. */
static int
is_bracket(
	char byte)
{
	/* The three kinds, each opening and closing. */
	switch (byte) {
	case '(':
	case ')':
	case '[':
	case ']':
	case '{':
	case '}':
		return 1;
	default:
		return 0;
	}
}

/* Gives the bracket that pairs with a bracket. */
static char
bracket_partner(
	char byte)
{
	/* Each opening bracket pairs with the closing one of its kind and the other way round. */
	switch (byte) {
	case '(':
		return ')';
	case ')':
		return '(';
	case '[':
		return ']';
	case ']':
		return '[';
	case '{':
		return '}';
	default:
		return '{';
	}
}

/* Tells whether a bracket opens, so that its partner lies after it. */
static int
bracket_is_opening(
	char byte)
{
	/* The opening ones; the closing ones are the others. */
	switch (byte) {
	case '(':
	case '[':
	case '{':
		return 1;
	default:
		return 0;
	}
}

/*
 * Finds the bracket that pairs with the one at a place, counting only
 * brackets of the same kind so that each opening one is closed by one.
 */
static int
find_match(
	const struct vi_editor *editor,
	struct vi_position start,
	struct vi_position *found)
{
	const struct vi_line *line;
	size_t index;
	size_t offset;
	size_t depth;
	char byte;
	char partner;
	int opening;

	/* Looks for the partner, forward from an opening bracket and backward from a closing one. */
	line = text_line(editor, start.line);
	byte = line->text[start.offset];
	partner = bracket_partner(byte);
	opening = bracket_is_opening(byte);
	depth = 1;
	index = start.line;
	offset = start.offset;
	for (;;) {
		/* Takes the next byte in the direction, moving to the next line at the end of this one. */
		line = text_line(editor, index);
		if (opening) {
			offset++;
			while (offset >= line->length) {
				if (index + 1 >= editor->buffer.count)
					return -1;

				/* Goes on to the next line. */
				index++;
				line = text_line(editor, index);
				offset = 0;
			}
		} else {
			while (offset == 0) {
				if (index == 0)
					return -1;

				/* Goes up to the end of the line above. */
				index--;
				line = text_line(editor, index);
				offset = line->length;
			}

			/* Steps back over one byte. */
			offset--;
		}

		/* A bracket of the same kind nests, and its partner closes one level. */
		if (line->text[offset] == byte) {
			depth++;
		} else if (line->text[offset] == partner) {
			depth--;
			if (depth == 0)
				break;
		}
	}

	/* Succeeded: the place of the partner. */
	found->line = index;
	found->offset = offset;
	return 0;
}
