/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Input mode: the text typed after i, a, I, A, o, O, R and c, the erasing
 * keys, the indent of the lines it makes, and the count that repeats it.
 */

#include "userland/base/vi/vi.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <poll.h>
#include <unistd.h>
#endif

/* The most bytes of blanks one indent is made of. */
#define INPUT_BLANKS_LIMIT 512U

/* The class of a blank character, which ends a word. */
#define INPUT_CLASS_BLANK 0

/* The most characters R remembers the characters it wrote over of. */
#define INPUT_SAVED_LIMIT 65536U

static int input_loop(struct vi_editor *editor, size_t indent_start, int replace);
static void input_reset(struct vi_editor *editor, size_t indent_start, int replace);
static void input_finish(struct vi_editor *editor, int expand);
static void input_leave(struct vi_editor *editor);
static int input_key(struct vi_editor *editor, int key);
static int input_last(struct vi_editor *editor, int first);
static int input_type(struct vi_editor *editor, const char *text, size_t length);
static int input_type_text(struct vi_editor *editor, const char *text, size_t length);
static int input_put(struct vi_editor *editor, const char *text, size_t length);
static int input_newline(struct vi_editor *editor);
static int input_split(struct vi_editor *editor, const char *indent, size_t used);
static int input_control_t(struct vi_editor *editor);
static int input_control_d(struct vi_editor *editor);
static int input_literal(struct vi_editor *editor);
static int input_erase(struct vi_editor *editor);
static int input_kill(struct vi_editor *editor);
static int input_erase_indent(struct vi_editor *editor);
static int input_delete_under(struct vi_editor *editor);
static int input_word(struct vi_editor *editor);
static int input_quoted_erase(struct vi_editor *editor, int key);
static int input_quotable(struct vi_editor *editor, int previous);
static int input_delete_before(struct vi_editor *editor);
static int input_delete_autoindent(struct vi_editor *editor);
static int input_join_previous(struct vi_editor *editor);
static void input_save(struct vi_editor *editor, const char *bytes, size_t length);
static void input_restart_here(struct vi_editor *editor);
static void input_move(struct vi_editor *editor, int key);
static void input_part(struct vi_editor *editor, size_t index, size_t *from, size_t *to);
static int input_collect(struct vi_editor *editor, char **text, size_t *length);
static void input_remember(struct vi_editor *editor);
static void input_repeat(struct vi_editor *editor, unsigned long count);
static void input_repeat_lines(struct vi_editor *editor, size_t first, unsigned long count);
static size_t input_blanks(char *out, size_t size, size_t from, size_t to, long tabstop);
static int insert_text(struct vi_editor *editor, const char *text, size_t length);
static struct vi_line *current_line(struct vi_editor *editor);
static int is_word_key(int byte);
static void expand_abbreviation(struct vi_editor *editor);
static void insert_indent(struct vi_editor *editor, size_t line, size_t columns);
static void remove_supplied_indent(struct vi_editor *editor);
static void show_match(struct vi_editor *editor, int closing);
static void wrap_line(struct vi_editor *editor);

/*
 * Gives the erase character of the terminal.
 *
 * Returns the character, or -1 when the terminal has none or vi cannot know it.
 */
int
vi_input_erase_char(
	const struct vi_editor *editor)
{
#ifdef _WIN32
	UNUSED_PARAMETER(editor);

	/* There is no terminal setting to ask. */
	return -1;
#else
	unsigned char code;

	/* The modes of the terminal are known once vi has put it in its own. */
	if (!editor->terminal.modes_saved)
		return -1;

	/* A terminal may have no erase character. */
	code = editor->terminal.saved_modes.c_cc[VERASE];
	if (code == (unsigned char)_POSIX_VDISABLE)
		return -1;

	/* The character. */
	return (int)code;
#endif
}

/*
 * Gives the kill character of the terminal.
 *
 * Returns the character, or -1 when the terminal has none or vi cannot know it.
 */
int
vi_input_kill_char(
	const struct vi_editor *editor)
{
#ifdef _WIN32
	UNUSED_PARAMETER(editor);

	/* There is no terminal setting to ask. */
	return -1;
#else
	unsigned char code;

	/* The modes of the terminal are known once vi has put it in its own. */
	if (!editor->terminal.modes_saved)
		return -1;

	/* A terminal may have no kill character. */
	code = editor->terminal.saved_modes.c_cc[VKILL];
	if (code == (unsigned char)_POSIX_VDISABLE)
		return -1;

	/* The character. */
	return (int)code;
#endif
}

/*
 * Lets go of what input mode keeps between two inputs.
 */
void
vi_input_free(
	struct vi_editor *editor)
{
	/* The characters R wrote over, the indent a CONTROL-D took away, and the last text typed. */
	free(editor->typing.saved);
	editor->typing.saved = NULL;
	editor->typing.saved_count = 0;
	editor->typing.saved_capacity = 0;
	free(editor->typing.indent_override);
	editor->typing.indent_override = NULL;
	editor->typing.indent_override_length = 0;
	free(editor->last_input);
	editor->last_input = NULL;
	editor->last_input_length = 0;
}

/*
 * Takes typed text into the buffer at the cursor until ESC.
 *
 * With a count the text typed is put in count times in all (5i- makes
 * -----).  With replace the typed characters take the place of the ones
 * under the cursor (R).
 */
void
vi_input_start(
	struct vi_editor *editor,
	unsigned long count,
	int replace)
{
	int key;

	/* Takes the typed text. */
	key = input_loop(editor, editor->cursor.offset, replace);

	/* A count puts the typed text in again. */
	if (count > 1 && key != VI_KEY_STOP)
		input_repeat(editor, count);

	/* Back in command mode. */
	input_leave(editor);
}

/*
 * Opens a new line below the cursor's (o) or above it (O) and takes typed
 * text there until ESC.
 *
 * With a count the lines typed are put in count times in all.
 */
void
vi_input_open(
	struct vi_editor *editor,
	int above,
	unsigned long count)
{
	struct vi_line *line;
	size_t index;
	size_t columns;
	int error;
	int key;

	/* The autoindent option gives the new line the indent of the line it is opened from. */
	columns = 0;
	if (editor->options.autoindent) {
		line = current_line(editor);
		columns = vi_indent_columns(line->text, line->length, editor->options.tabstop);
	}

	/* Adds the empty line. */
	index = editor->cursor.line + 1;
	if (above)
		index = editor->cursor.line;

	/* Makes the line in the buffer. */
	error = vi_edit(editor, VI_CHANGE_INSERT_LINE, index, 0, "\n", 1);
	if (error != 0) {
		vi_report_error(editor, error);
		return;
	}

	/* Types into the new line, after the indent that was supplied. */
	editor->cursor.line = index;
	editor->cursor.offset = 0;
	if (columns > 0)
		insert_indent(editor, index, columns);

	/* The showmode option names the command. */
	editor->insert_label = "-- INSERT --";
	key = input_loop(editor, 0, 0);

	/* A count puts the lines typed in again. */
	if (count > 1 && key != VI_KEY_STOP)
		input_repeat_lines(editor, index, count);

	/* Back in command mode. */
	input_leave(editor);
}

/*
 * Counts the bytes of blanks a line starts with.
 */
size_t
vi_indent_bytes(
	const char *text,
	size_t length)
{
	size_t index;

	/* A blank is a space or a tab. */
	index = 0;
	while (index < length && (text[index] == ' ' || text[index] == '\t'))
		index++;

	/* How many. */
	return index;
}

/*
 * Counts the columns the blanks a line starts with take, where a tab
 * reaches the next multiple of the tab stop.
 */
size_t
vi_indent_columns(
	const char *text,
	size_t length,
	long tabstop)
{
	size_t index;
	size_t columns;
	size_t stop;

	/* A tab stop is a positive number. */
	stop = 8;
	if (tabstop > 0)
		stop = (size_t)tabstop;

	/* Adds the width of each leading blank. */
	columns = 0;
	for (index = 0; index < length; index++) {
		if (text[index] == ' ')
			columns++;
		else if (text[index] == '\t')
			columns += stop - columns % stop;
		else
			break;
	}

	/* The columns. */
	return columns;
}

/*
 * Writes the blanks that make up an indent of some columns: as many tabs
 * as fit, then spaces.  Returns how many bytes were written (at most
 * size - 1; the text is ended by a NUL).
 */
size_t
vi_indent_text(
	char *out,
	size_t size,
	size_t columns,
	long tabstop)
{
	size_t stop;
	size_t used;

	/* A tab stop is a positive number. */
	stop = 8;
	if (tabstop > 0)
		stop = (size_t)tabstop;

	/* Tabs first, then the spaces that are left. */
	used = 0;
	while (columns >= stop && used + 1 < size) {
		out[used] = '\t';
		used++;
		columns -= stop;
	}

	/* The columns that are left are spaces. */
	while (columns > 0 && used + 1 < size) {
		out[used] = ' ';
		used++;
		columns--;
	}

	/* Ends the text. */
	if (size > 0)
		out[used] = '\0';

	/* The bytes written. */
	return used;
}

/*
 * Gives the indent after one CONTROL-D takes off: it goes back to the
 * previous multiple of the shiftwidth.
 */
size_t
vi_indent_decrease(
	size_t columns,
	long shiftwidth)
{
	size_t width;
	size_t part;

	/* A shiftwidth of nothing changes nothing. */
	if (shiftwidth <= 0)
		return columns;

	/* The shiftwidth as a size. */
	width = (size_t)shiftwidth;

	/* Nothing is left of no indent. */
	if (columns == 0)
		return 0;

	/* To the multiple below, or one whole shiftwidth when already on one. */
	part = columns % width;
	if (part == 0)
		part = width;

	/* An indent cannot go below nothing. */
	if (part > columns)
		return 0;

	/* The new indent. */
	return columns - part;
}

/* Gives the line the cursor is on. */
static struct vi_line *
current_line(
	struct vi_editor *editor)
{
	/* The table holds the lines in order. */
	return &editor->buffer.lines[editor->cursor.line];
}

/*
 * Takes keys until ESC or CONTROL-C, or until the editor stops, and
 * returns the key that ended the input.
 *
 * indent_start is where the blanks autoindent gave the cursor's line begin.
 */
static int
input_loop(
	struct vi_editor *editor,
	size_t indent_start,
	int replace)
{
	int key;
	int done;
	int ended;

	/* The cursor may now rest at the end of the line; the typed text starts here. */
	editor->mode = VI_MODE_INSERT;
	input_reset(editor, indent_start, replace);

	/* Takes keys until the input ends. */
	for (;;) {
		key = vi_editor_key(editor);
		done = vi_key_ends_input(key);
		if (done) {
			/* A word typed last may be an abbreviation, and an indent nothing was typed after is taken back. */
			if (key != VI_KEY_STOP)
				input_finish(editor, 1);

			break;
		}

		/* A NUL that put the last text in ends the input as ESC does, without the abbreviations. */
		ended = input_key(editor, key);
		if (ended) {
			input_finish(editor, 0);
			key = VI_KEY_ESCAPE;
			break;
		}
	}

	/* Succeeded: the key that ended the input. */
	return key;
}

/* Starts the state of an input at the cursor. */
static void
input_reset(
	struct vi_editor *editor,
	size_t indent_start,
	int replace)
{
	struct vi_input *typing;

	/* An indent that a CONTROL-D took away belongs to the input it was typed in. */
	typing = &editor->typing;
	free(typing->indent_override);
	typing->indent_override = NULL;
	typing->indent_override_length = 0;

	/* Nothing has been typed yet, and what lies before the cursor was not typed. */
	typing->session_start = editor->cursor;
	typing->line_start = editor->cursor.offset;
	typing->indent_start = indent_start;
	typing->indent_end = editor->cursor.offset;
	typing->lines_made = 0;
	typing->replace = replace;
	typing->overwrite = replace;
	typing->saved_count = 0;
	typing->first_key = 1;
	typing->previous_typed = 0;
}

/* Does what ends an input: the last word may be an abbreviation, an indent alone is taken back, and the text is kept. */
static void
input_finish(
	struct vi_editor *editor,
	int expand)
{
	/* A word typed last may be an abbreviation. */
	if (expand)
		expand_abbreviation(editor);

	/* An indent that nothing followed is taken back. */
	remove_supplied_indent(editor);

	/* The text typed is what a NUL typed later puts in. */
	input_remember(editor);
}

/* Leaves input mode: the cursor steps back onto the last character typed. */
static void
input_leave(
	struct vi_editor *editor)
{
	struct vi_line *line;

	/* Back in command mode the cursor rests on the character before the end. */
	editor->mode = VI_MODE_COMMAND;
	line = current_line(editor);
	if (editor->cursor.offset > 0)
		editor->cursor.offset = vi_text_previous(line->text, line->length, editor->cursor.offset);

	/* The cursor must rest on a character. */
	vi_cursor_clamp(editor);
}

/*
 * Does what one key typed in input mode does.
 *
 * Returns 1 when the key ended the input (a NUL that put the last text in),
 * and 0 when the input goes on.
 */
static int
input_key(
	struct vi_editor *editor,
	int key)
{
	struct vi_input *typing;
	char text[8];
	size_t length;
	int action;
	int erase_key;
	int kill_key;
	int previous;
	int first;
	int quoted;
	int keep;
	int ended;
	int status;
	int word;
	int error;

	/* What the keys before were decides what this key means. */
	typing = &editor->typing;
	previous = typing->previous_typed;
	first = typing->first_key;
	typing->previous_typed = 0;
	typing->first_key = 0;
	ended = 0;
	keep = 0;
	error = 0;

	/* The erase and kill characters of the terminal act as the keys that erase. */
	action = key;
	erase_key = vi_input_erase_char(editor);
	kill_key = vi_input_kill_char(editor);
	if (key == erase_key)
		action = VI_KEY_ERASE;

	/* The kill character does what CONTROL-U does. */
	if (key == kill_key)
		action = VI_KEY_CONTROL_U;

	/* A backslash typed before an erase or kill character makes it text; CONTROL-H does not count. */
	quoted = 0;
	if (key != VI_KEY_BACKSPACE && (action == VI_KEY_ERASE || action == VI_KEY_CONTROL_U))
		quoted = input_quotable(editor, previous);

	/* Chooses what the key does. */
	switch (action) {
	case 0:
		/* A NUL as the first key puts in the text of the last input. */
		ended = input_last(editor, first);
		break;
	case VI_KEY_RETURN:
	case VI_KEY_NEWLINE:
		/* A word typed last may be an abbreviation; then splits the line at the cursor. */
		expand_abbreviation(editor);
		error = input_newline(editor);
		break;
	case VI_KEY_CONTROL_D:
		/* Takes a shiftwidth off the indent, or a 0 or a ^ typed after it takes it all off. */
		error = input_control_d(editor);
		break;
	case VI_KEY_CONTROL_T:
		/* Puts in blanks up to the next shiftwidth. */
		error = input_control_t(editor);
		break;
	case VI_KEY_CONTROL_V:
	case VI_KEY_CONTROL_Q:
		/* The next key is typed as it is. */
		keep = 1;
		error = input_literal(editor);
		break;
	case VI_KEY_BACKSPACE:
	case VI_KEY_ERASE:
		/* Erases the character before the cursor, if it was typed. */
		keep = 1;
		if (quoted) {
			error = input_quoted_erase(editor, key);
		} else {
			error = input_erase(editor);
		}

		break;
	case VI_KEY_CONTROL_U:
		/* Erases what was typed before the cursor on the line. */
		keep = 1;
		if (quoted) {
			error = input_quoted_erase(editor, key);
		} else {
			error = input_kill(editor);
		}

		break;
	case VI_KEY_CONTROL_W:
		/* Erases the word typed before the cursor, and the blanks after it. */
		keep = 1;
		error = input_word(editor);
		break;
	case VI_KEY_DELETE:
		/* Deletes the character under the cursor, or joins with the line below. */
		error = input_delete_under(editor);
		break;
	case VI_KEY_LEFT:
	case VI_KEY_RIGHT:
	case VI_KEY_UP:
	case VI_KEY_DOWN:
	case VI_KEY_HOME:
	case VI_KEY_END:
		/* A movement ends one undoable change and starts the next. */
		input_move(editor, key);
		break;
	default:
		/* A typed character goes in at the cursor; other control keys are refused. */
		status = vi_key_is_text(key);
		if (!status) {
			vi_bell(editor);
			break;
		}

		/* A word ends at a character that is not part of a word; it may be an abbreviation. */
		word = is_word_key(key);
		if (!word)
			expand_abbreviation(editor);

		/* Reads the whole character the key starts. */
		status = vi_read_character(editor, key, text, &length);
		if (status != 0)
			break;

		/* The character goes in. */
		keep = 1;
		error = input_type(editor, text, length);
		if (length == 1)
			typing->previous_typed = (int)(unsigned char)text[0];

		/* A closing bracket shows its partner for a moment; a long line is broken at the margin. */
		if (error == 0) {
			if (editor->options.showmatch && length == 1 && (text[0] == ')' || text[0] == ']' || text[0] == '}'))
				show_match(editor, (unsigned char)text[0]);

			/* A long line is broken at the margin. */
			if (editor->options.wrapmargin > 0 && key != ' ' && key != VI_KEY_TAB)
				wrap_line(editor);
		}

		break;
	}

	/* What R wrote over is remembered only while the keys are the ones that write and erase. */
	if (!keep)
		typing->saved_count = 0;

	/* Tells of an edit the buffer could not take. */
	if (error != 0)
		vi_report_error(editor, error);

	/* Whether the input is over. */
	return ended;
}

/*
 * Puts in the text of the last input, for a NUL typed as the first key.
 *
 * Returns 1 when it did, and the input ends; 0 when it could not.
 */
static int
input_last(
	struct vi_editor *editor,
	int first)
{
	int error;

	/* Only the first key of an input asks for the last text, and there must be one. */
	if (!first || editor->last_input == NULL) {
		vi_bell(editor);
		return 0;
	}

	/* The text goes in as typed, without maps and abbreviations. */
	error = input_type_text(editor, editor->last_input, editor->last_input_length);
	if (error != 0) {
		vi_report_error(editor, error);
		return 0;
	}

	/* Succeeded: the input ends. */
	return 1;
}

/*
 * Puts a typed character in at the cursor, writing over the character
 * under it in the R command.
 *
 * Returns 0 or an error number.
 */
static int
input_type(
	struct vi_editor *editor,
	const char *text,
	size_t length)
{
	struct vi_input *typing;
	struct vi_line *line;
	char original[8];
	size_t next;
	size_t taken;
	int error;

	/* R takes away the character the typed one is written over. */
	typing = &editor->typing;
	taken = 0;
	if (typing->overwrite) {
		line = current_line(editor);
		if (editor->cursor.offset < line->length) {
			next = vi_text_next(line->text, line->length, editor->cursor.offset);
			taken = next - editor->cursor.offset;
			if (taken > sizeof(original))
				taken = sizeof(original);

			/* The character taken away is kept for the erase key. */
			memcpy(original, line->text + editor->cursor.offset, taken);
			error = vi_edit(editor, VI_CHANGE_DELETE_TEXT, editor->cursor.line, editor->cursor.offset, "", taken);
			if (error != 0)
				return error;
		}

		/* What it replaced is kept for the erase key. */
		input_save(editor, original, taken);
	}

	/* Puts the character in. */
	error = insert_text(editor, text, length);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Puts text in as it is typed: each newline splits the line, with no
 * indent given, and the characters go in one by one.
 *
 * Returns 0 or an error number.
 */
static int
input_type_text(
	struct vi_editor *editor,
	const char *text,
	size_t length)
{
	size_t position;
	size_t next;
	int error;

	/* Goes through the text a character at a time. */
	position = 0;
	while (position < length) {
		if (text[position] == '\n') {
			error = input_split(editor, NULL, 0);
			position++;
		} else {
			next = vi_text_next(text, length, position);
			error = input_type(editor, text + position, next - position);
			position = next;
		}

		/* A failed edit ends the text. */
		if (error != 0)
			return error;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Puts text, which may hold newlines, in at the cursor and leaves the
 * cursor after it.  The text is not typed: nothing is written over and no
 * indent is given.
 *
 * Returns 0 or an error number.
 */
static int
input_put(
	struct vi_editor *editor,
	const char *text,
	size_t length)
{
	size_t position;
	size_t end;
	int error;

	/* Puts in the text a line at a time. */
	position = 0;
	while (position < length) {
		end = position;
		while (end < length && text[end] != '\n')
			end++;

		/* The characters of the line go in at the cursor. */
		if (end > position) {
			error = insert_text(editor, text + position, end - position);
			if (error != 0)
				return error;
		}

		/* A newline splits the line at the cursor. */
		if (end < length) {
			error = vi_edit(editor, VI_CHANGE_SPLIT_LINE, editor->cursor.line, editor->cursor.offset, "", 0);
			if (error != 0)
				return error;

			/* The cursor goes to the new line. */
			editor->cursor.line++;
			editor->cursor.offset = 0;
		}

		/* The next line of the text. */
		position = end + 1;
	}

	/* Succeeded. */
	return 0;
}

/* Inserts text without newlines at the cursor and moves the cursor after it. */
static int
insert_text(
	struct vi_editor *editor,
	const char *text,
	size_t length)
{
	int error;

	/* Puts the text in at the cursor. */
	error = vi_edit(editor, VI_CHANGE_INSERT_TEXT, editor->cursor.line, editor->cursor.offset, text, length);
	if (error != 0)
		return error;

	/* Moves the cursor past the text. */
	editor->cursor.offset += length;

	/* Succeeded. */
	return 0;
}

/*
 * Remembers the character R wrote a typed one over, so that erasing the
 * typed one puts it back.  A character written at the end of the line
 * took the place of nothing.
 */
static void
input_save(
	struct vi_editor *editor,
	const char *bytes,
	size_t length)
{
	struct vi_input *typing;
	struct vi_input_saved *grown;
	size_t capacity;

	/* A history that cannot grow any more is dropped, and erasing then only deletes. */
	typing = &editor->typing;
	if (typing->saved_count >= INPUT_SAVED_LIMIT) {
		typing->saved_count = 0;
		return;
	}

	/* Makes room for one more. */
	if (typing->saved_count >= typing->saved_capacity) {
		capacity = typing->saved_capacity * 2;
		if (capacity == 0)
			capacity = 64;

		/* Grows the table. */
		grown = realloc(typing->saved, capacity * sizeof(*grown));
		if (grown == NULL) {
			typing->saved_count = 0;
			return;
		}

		/* The grown table is used from now on. */
		typing->saved = grown;
		typing->saved_capacity = capacity;
	}

	/* Keeps the characters. */
	memset(&typing->saved[typing->saved_count], 0, sizeof(typing->saved[0]));
	memcpy(typing->saved[typing->saved_count].bytes, bytes, length);
	typing->saved[typing->saved_count].length = (unsigned char)length;
	typing->saved_count++;
}

/*
 * Splits the line at the cursor for RETURN; with autoindent the new line
 * starts with the indent of the line it came from, or with the indent a
 * CONTROL-D after ^ took away.
 *
 * Returns 0 or an error number.
 */
static int
input_newline(
	struct vi_editor *editor)
{
	struct vi_input *typing;
	struct vi_line *line;
	char indent[INPUT_BLANKS_LIMIT];
	size_t used;
	size_t blanks;
	size_t columns;
	int error;

	/* Without autoindent the new line starts empty. */
	typing = &editor->typing;
	used = 0;
	if (editor->options.autoindent) {
		if (typing->indent_override != NULL) {
			/* The indent that ^ and CONTROL-D took away comes back, once. */
			used = typing->indent_override_length;
			if (used >= sizeof(indent))
				used = sizeof(indent) - 1;

			/* Copies the indent. */
			memcpy(indent, typing->indent_override, used);
		} else {
			/* The indent of the new line is the one the line has before the cursor. */
			line = current_line(editor);
			blanks = vi_indent_bytes(line->text, line->length);
			if (blanks > editor->cursor.offset)
				blanks = editor->cursor.offset;

			/* Writes the indent as blanks. */
			columns = vi_indent_columns(line->text, blanks, editor->options.tabstop);
			used = vi_indent_text(indent, sizeof(indent), columns, editor->options.tabstop);
		}
	}

	/* An indent taken away by CONTROL-D is used once or not at all. */
	free(typing->indent_override);
	typing->indent_override = NULL;
	typing->indent_override_length = 0;

	/* A line that holds only the indent autoindent gave loses it. */
	remove_supplied_indent(editor);

	/* Splits the line and gives the new one its indent. */
	error = input_split(editor, indent, used);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Splits the line at the cursor and puts the indent, of used bytes, at the
 * start of the new line.  The new line is the one the cursor is on, and
 * the characters on it are no longer written over.
 *
 * Returns 0 or an error number.
 */
static int
input_split(
	struct vi_editor *editor,
	const char *indent,
	size_t used)
{
	struct vi_input *typing;
	int error;

	/* Splits the line at the cursor. */
	error = vi_edit(editor, VI_CHANGE_SPLIT_LINE, editor->cursor.line, editor->cursor.offset, "", 0);
	if (error != 0)
		return error;

	/* The cursor goes to the new line. */
	editor->cursor.line++;
	editor->cursor.offset = 0;

	/* Nothing of the new line has been typed yet, and what it holds after the cursor was not written over. */
	typing = &editor->typing;
	typing->lines_made++;
	typing->overwrite = 0;
	typing->saved_count = 0;
	typing->line_start = 0;
	typing->indent_start = 0;
	typing->indent_end = 0;

	/* The new line starts with the indent, which was not typed. */
	if (used > 0) {
		error = vi_edit(editor, VI_CHANGE_INSERT_TEXT, editor->cursor.line, 0, indent, used);
		if (error != 0)
			return error;

		/* The indent is not typed text. */
		editor->cursor.offset = used;
		typing->line_start = used;
		typing->indent_end = used;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Writes the blanks that carry a line from one column to another: a tab
 * where it ends at or before the target, a space otherwise.  Returns how
 * many bytes were written.
 */
static size_t
input_blanks(
	char *out,
	size_t size,
	size_t from,
	size_t to,
	long tabstop)
{
	size_t stop;
	size_t next;
	size_t used;

	/* A tab stop is a positive number. */
	stop = 8;
	if (tabstop > 0)
		stop = (size_t)tabstop;

	/* Puts a tab for each tab stop that is reached, and spaces for the rest. */
	used = 0;
	while (from < to && used < size) {
		next = (from / stop + 1) * stop;
		if (next <= to) {
			out[used] = '\t';
			from = next;
		} else {
			out[used] = ' ';
			from++;
		}

		/* One more byte is written. */
		used++;
	}

	/* The bytes written. */
	return used;
}

/*
 * Does CONTROL-T: puts in the fewest blanks that carry the cursor to the
 * next multiple of the shiftwidth.  Blanks put in right after the indent
 * autoindent gave are part of that indent.
 *
 * Returns 0 or an error number.
 */
static int
input_control_t(
	struct vi_editor *editor)
{
	struct vi_input *typing;
	struct vi_line *line;
	char blanks[INPUT_BLANKS_LIMIT];
	size_t width;
	size_t column;
	size_t target;
	size_t used;
	int in_indent;
	int error;

	/* Finds the column the cursor is at and the multiple of the shiftwidth after it. */
	typing = &editor->typing;
	width = 8;
	if (editor->options.shiftwidth > 0)
		width = (size_t)editor->options.shiftwidth;

	/* Finds the cursor's line. */
	line = current_line(editor);
	column = vi_text_column(line->text, line->length, editor->cursor.offset);
	target = (column / width + 1) * width;
	used = input_blanks(blanks, sizeof(blanks), column, target, editor->options.tabstop);

	/* The blanks go in without a change to what is already there. */
	in_indent = editor->cursor.offset == typing->indent_end;
	error = insert_text(editor, blanks, used);
	if (error != 0)
		return error;

	/* Blanks put in where only the indent lies before the cursor are part of it. */
	if (in_indent) {
		typing->indent_end = editor->cursor.offset;
		typing->line_start = editor->cursor.offset;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Does CONTROL-D: after a 0 or a ^ typed right after the indent it takes
 * the whole indent away (the ^ makes the next line start with it again);
 * right after the indent it goes back to the previous multiple of the
 * shiftwidth; at the start of the line it is dropped; anywhere else it is
 * a character of its own.
 *
 * Returns 0 or an error number.
 */
static int
input_control_d(
	struct vi_editor *editor)
{
	struct vi_input *typing;
	struct vi_line *line;
	char blanks[INPUT_BLANKS_LIMIT];
	char *saved_indent;
	size_t first_column;
	size_t column;
	size_t target;
	size_t used;
	size_t indent_length;
	int has_indent;
	int usable;
	int error;

	/* At the start of the line there is nothing to take off. */
	typing = &editor->typing;
	line = current_line(editor);
	if (editor->cursor.offset == 0)
		return 0;

	/* The indent is the blanks autoindent gave, or CONTROL-T put in. */
	has_indent = typing->indent_end > typing->indent_start;
	usable = editor->options.autoindent || has_indent;

	/* A 0 or a ^ typed right after the indent asks to take it all away. */
	if (usable && editor->cursor.offset == typing->indent_end + 1 && editor->cursor.offset > typing->line_start) {
		if (line->text[typing->indent_end] == '0' || line->text[typing->indent_end] == '^') {
			indent_length = typing->indent_end - typing->indent_start;
			if (line->text[typing->indent_end] == '^') {
				/* The indent comes back on the next line, once. */
				saved_indent = malloc(indent_length + 1);
				if (saved_indent == NULL)
					return ENOMEM;

				/* Keeps the indent. */
				memcpy(saved_indent, line->text + typing->indent_start, indent_length);
				free(typing->indent_override);
				typing->indent_override = saved_indent;
				typing->indent_override_length = indent_length;
			}

			/* Takes the indent and the key away. */
			error = vi_edit(editor, VI_CHANGE_DELETE_TEXT, editor->cursor.line, typing->indent_start, "", editor->cursor.offset - typing->indent_start);
			if (error != 0)
				return error;

			/* The cursor goes where the indent began. */
			editor->cursor.offset = typing->indent_start;
			typing->indent_end = typing->indent_start;
			typing->line_start = typing->indent_start;
			return 0;
		}
	}

	/* Right after the indent it goes back to the previous multiple of the shiftwidth. */
	if (usable && has_indent && editor->cursor.offset == typing->indent_end) {
		column = vi_text_column(line->text, line->length, editor->cursor.offset);
		target = vi_indent_decrease(column, editor->options.shiftwidth);
		first_column = vi_text_column(line->text, line->length, typing->indent_start);
		used = 0;
		if (target > first_column)
			used = input_blanks(blanks, sizeof(blanks), first_column, target, editor->options.tabstop);

		/* Takes the old indent away. */
		error = vi_edit(editor, VI_CHANGE_DELETE_TEXT, editor->cursor.line, typing->indent_start, "", editor->cursor.offset - typing->indent_start);
		if (error != 0)
			return error;

		/* The cursor goes where the indent began. */
		editor->cursor.offset = typing->indent_start;
		if (used > 0) {
			error = insert_text(editor, blanks, used);
			if (error != 0)
				return error;
		}

		/* The new indent is the indent now. */
		typing->indent_end = editor->cursor.offset;
		typing->line_start = editor->cursor.offset;
		return 0;
	}

	/* Anywhere else the key has no special meaning and is typed. */
	error = input_type(editor, "\004", 1);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Does CONTROL-V and CONTROL-Q: the next key is put in as the character it
 * is, whatever it would do.  A newline stays a newline, and a key that has
 * no byte is dropped.
 *
 * Returns 0 or an error number.
 */
static int
input_literal(
	struct vi_editor *editor)
{
	char text[8];
	size_t length;
	int key;
	int status;
	int error;

	/* The next key goes past the maps. */
	key = vi_editor_literal_key(editor);
	if (key == VI_KEY_STOP)
		return 0;

	/* A newline means a newline all the same. */
	if (key == VI_KEY_NEWLINE) {
		error = input_newline(editor);
		if (error != 0)
			return error;

		/* Succeeded. */
		return 0;
	}

	/* Keys that are no byte, and a NUL that the buffer cannot hold, are dropped. */
	if (key > 0xff || key == 0)
		return 0;

	/* ESC is a character here; any other key may start a longer one. */
	text[0] = (char)key;
	length = 1;
	if (key != VI_KEY_ESCAPE) {
		status = vi_read_character(editor, key, text, &length);
		if (status != 0)
			return 0;
	}

	/* The character goes in as typed text. */
	error = input_type(editor, text, length);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Tells whether the key just typed, an erase or kill character, is made
 * text by the backslash typed before it.
 */
static int
input_quotable(
	struct vi_editor *editor,
	int previous)
{
	struct vi_line *line;

	/* The key before must have been a backslash. */
	if (previous != '\\')
		return 0;

	/* It must still be there, and typed. */
	if (editor->cursor.offset <= editor->typing.line_start)
		return 0;

	/* Finds the cursor's line. */
	line = current_line(editor);
	if (line->text[editor->cursor.offset - 1] != '\\')
		return 0;

	/* It quotes the key. */
	return 1;
}

/*
 * Takes the backslash away and types the erase or kill character in its
 * place, as the character it is.
 *
 * Returns 0 or an error number.
 */
static int
input_quoted_erase(
	struct vi_editor *editor,
	int key)
{
	char text[2];
	int error;

	/* The backslash goes. */
	error = input_delete_before(editor);
	if (error != 0)
		return error;

	/* The key is typed in its place. */
	text[0] = (char)key;
	error = input_type(editor, text, 1);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Erases one character before the cursor, putting back the character R
 * wrote it over.
 *
 * Returns 0 or an error number.
 */
static int
input_delete_before(
	struct vi_editor *editor)
{
	struct vi_input *typing;
	struct vi_input_saved *record;
	struct vi_line *line;
	char original[8];
	size_t start;
	size_t length;
	int error;

	/* The character before the cursor. */
	typing = &editor->typing;
	line = current_line(editor);
	start = vi_text_previous(line->text, line->length, editor->cursor.offset);

	/* What the character wrote over, if it did. */
	length = 0;
	if (typing->overwrite && typing->saved_count > 0) {
		typing->saved_count--;
		record = &typing->saved[typing->saved_count];
		length = record->length;
		memcpy(original, record->bytes, length);
	}

	/* Takes the character away. */
	error = vi_edit(editor, VI_CHANGE_DELETE_TEXT, editor->cursor.line, start, "", editor->cursor.offset - start);
	if (error != 0)
		return error;

	/* The cursor goes where the character was. */
	editor->cursor.offset = start;

	/* The character it was written over comes back, after the cursor. */
	if (length > 0) {
		error = vi_edit(editor, VI_CHANGE_INSERT_TEXT, editor->cursor.line, start, original, length);
		if (error != 0)
			return error;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Takes one blank of the indent away, when the cursor is just after it
 * and the indent is the last thing before the cursor.
 *
 * Returns 0 or an error number.
 */
static int
input_delete_autoindent(
	struct vi_editor *editor)
{
	struct vi_input *typing;
	struct vi_line *line;
	size_t start;
	int error;

	/* The last blank of the indent. */
	typing = &editor->typing;
	line = current_line(editor);
	start = vi_text_previous(line->text, line->length, editor->cursor.offset);

	/* Takes it away. */
	error = vi_edit(editor, VI_CHANGE_DELETE_TEXT, editor->cursor.line, start, "", editor->cursor.offset - start);
	if (error != 0)
		return error;

	/* The cursor goes where the character was. */
	editor->cursor.offset = start;
	typing->indent_end = start;
	typing->line_start = start;

	/* Succeeded. */
	return 0;
}

/*
 * Joins the line to the one above it, when the cursor is at the start of
 * a line this input made.
 *
 * Returns 0 or an error number.
 */
static int
input_join_previous(
	struct vi_editor *editor)
{
	struct vi_input *typing;
	size_t length;
	int error;

	/* The cursor goes to where the lines meet. */
	typing = &editor->typing;
	length = editor->buffer.lines[editor->cursor.line - 1].length;
	error = vi_edit(editor, VI_CHANGE_JOIN_LINE, editor->cursor.line - 1, 0, "", 0);
	if (error != 0)
		return error;

	/* The cursor goes to where the lines meet. */
	editor->cursor.line--;
	editor->cursor.offset = length;
	typing->lines_made--;

	/* What the line above held before this input is not to be erased; the rest of it, which is not known, is. */
	typing->line_start = 0;
	if (editor->cursor.line == typing->session_start.line)
		typing->line_start = typing->session_start.offset;

	/* No indent is known for the line. */
	typing->indent_start = typing->line_start;
	typing->indent_end = typing->line_start;
	typing->saved_count = 0;

	/* Succeeded. */
	return 0;
}

/*
 * Does an erase key: takes away the character typed before the cursor.  At
 * the start of what was typed on the line it takes one blank of the indent
 * away, or joins with the line above when this input made it, and
 * rings the bell otherwise.
 *
 * Returns 0 or an error number.
 */
static int
input_erase(
	struct vi_editor *editor)
{
	struct vi_input *typing;
	int error;

	/* The typed text, one character. */
	typing = &editor->typing;
	if (editor->cursor.offset > typing->line_start) {
		error = input_delete_before(editor);
		return error;
	}

	/* The indent that autoindent gave goes a blank at a time. */
	if (editor->cursor.offset == typing->indent_end && typing->indent_end > typing->indent_start) {
		error = input_delete_autoindent(editor);
		return error;
	}

	/* The start of a line this input made joins with the line above. */
	if (editor->cursor.offset == 0 && typing->lines_made > 0) {
		error = input_join_previous(editor);
		return error;
	}

	/* What was there before the input is not to be erased. */
	vi_bell(editor);

	/* Succeeded. */
	return 0;
}

/*
 * Does a kill key: takes away what was typed on the line before the
 * cursor, or else the indent autoindent gave.
 *
 * Returns 0 or an error number.
 */
static int
input_kill(
	struct vi_editor *editor)
{
	struct vi_input *typing;
	int error;

	/* Everything typed on the line before the cursor goes. */
	typing = &editor->typing;
	if (editor->cursor.offset > typing->line_start) {
		while (editor->cursor.offset > typing->line_start) {
			error = input_delete_before(editor);
			if (error != 0)
				return error;
		}

		/* Succeeded. */
		return 0;
	}

	/* The indent goes up to the start of the line. */
	error = input_erase_indent(editor);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Takes away the indent that autoindent gave, when the cursor is right
 * after it, up to the start of the line; rings the bell otherwise.
 *
 * Returns 0 or an error number.
 */
static int
input_erase_indent(
	struct vi_editor *editor)
{
	struct vi_input *typing;
	int error;

	/* Only an indent right before the cursor can go. */
	typing = &editor->typing;
	if (editor->cursor.offset != typing->indent_end || typing->indent_end <= typing->indent_start) {
		vi_bell(editor);
		return 0;
	}

	/* Takes the whole indent away. */
	error = vi_edit(editor, VI_CHANGE_DELETE_TEXT, editor->cursor.line, typing->indent_start, "", editor->cursor.offset - typing->indent_start);
	if (error != 0)
		return error;

	/* The cursor goes where the indent began. */
	editor->cursor.offset = typing->indent_start;
	typing->indent_end = typing->indent_start;
	typing->line_start = typing->indent_start;

	/* Succeeded. */
	return 0;
}

/*
 * Does CONTROL-W: takes away the word typed before the cursor and the
 * blanks between it and the cursor, but nothing that was there before the
 * input.
 *
 * Returns 0 or an error number.
 */
static int
input_word(
	struct vi_editor *editor)
{
	struct vi_input *typing;
	struct vi_line *line;
	struct vi_position probe;
	size_t start;
	size_t previous;
	int word_class;
	int class;
	int error;

	/* With nothing typed before the cursor it works as the kill key does. */
	typing = &editor->typing;
	if (editor->cursor.offset <= typing->line_start) {
		error = input_erase_indent(editor);
		return error;
	}

	/* Steps back over the blanks before the cursor, not past what was typed. */
	line = current_line(editor);
	probe.line = editor->cursor.line;
	start = editor->cursor.offset;
	while (start > typing->line_start) {
		previous = vi_text_previous(line->text, line->length, start);
		probe.offset = previous;
		class = vi_char_class(editor, probe);
		if (class != INPUT_CLASS_BLANK)
			break;

		/* Steps back over the character. */
		start = previous;
	}

	/* Steps back over the word, the characters of one class. */
	if (start > typing->line_start) {
		probe.offset = vi_text_previous(line->text, line->length, start);
		word_class = vi_char_class(editor, probe);
		while (start > typing->line_start) {
			previous = vi_text_previous(line->text, line->length, start);
			probe.offset = previous;
			class = vi_char_class(editor, probe);
			if (class != word_class)
				break;

			/* Steps back over the character. */
			start = previous;
		}
	}

	/* Takes the characters away one at a time, so that R puts back what it wrote over. */
	while (editor->cursor.offset > start) {
		error = input_delete_before(editor);
		if (error != 0)
			return error;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Deletes the character under the cursor, or joins with the line below
 * at the end of the line.
 *
 * Returns 0 or an error number.
 */
static int
input_delete_under(
	struct vi_editor *editor)
{
	struct vi_line *line;
	size_t next;
	int error;

	/* Finds the cursor's line. */
	line = current_line(editor);
	error = 0;
	if (editor->cursor.offset < line->length) {
		/* The character under the cursor goes. */
		next = vi_text_next(line->text, line->length, editor->cursor.offset);
		error = vi_edit(editor, VI_CHANGE_DELETE_TEXT, editor->cursor.line, editor->cursor.offset, "", next - editor->cursor.offset);
	} else if (editor->cursor.line + 1 < editor->buffer.count) {
		/* The line below joins this one. */
		error = vi_edit(editor, VI_CHANGE_JOIN_LINE, editor->cursor.line, 0, "", 0);
	} else {
		/* There is nothing to delete. */
		vi_bell(editor);
	}

	/* Reports what the edit made of it. */
	return error;
}

/*
 * Starts the typed text again at the cursor: what was typed before a
 * movement is no longer what a count repeats or an erase key may take away.
 */
static void
input_restart_here(
	struct vi_editor *editor)
{
	struct vi_input *typing;

	/* The cursor is where the typed text begins. */
	typing = &editor->typing;
	typing->session_start = editor->cursor;
	typing->line_start = editor->cursor.offset;
	typing->indent_start = editor->cursor.offset;
	typing->indent_end = editor->cursor.offset;
	typing->lines_made = 0;
	typing->saved_count = 0;
}

/* Does what an arrow, HOME or END key does in input mode: moves the cursor. */
static void
input_move(
	struct vi_editor *editor,
	int key)
{
	struct vi_line *line;
	struct vi_position target;
	int status;

	/* A movement ends one undoable change and starts the next. */
	vi_undo_end(editor);
	(void)vi_undo_begin(editor);

	/* Moves the cursor, which may rest at the end of the line. */
	line = current_line(editor);
	if (key == VI_KEY_LEFT) {
		editor->cursor.offset = vi_text_previous(line->text, line->length, editor->cursor.offset);
	} else if (key == VI_KEY_RIGHT) {
		editor->cursor.offset = vi_text_next(line->text, line->length, editor->cursor.offset);
	} else if (key == VI_KEY_HOME) {
		editor->cursor.offset = 0;
	} else if (key == VI_KEY_END) {
		editor->cursor.offset = line->length;
	} else {
		status = vi_input_motion(editor, key, &target);
		if (status == 0)
			editor->cursor = target;
	}

	/* Remembers the column, except after a vertical movement, which keeps aiming at the old one. */
	if (key != VI_KEY_UP && key != VI_KEY_DOWN) {
		line = current_line(editor);
		editor->want_column = vi_text_column(line->text, line->length, editor->cursor.offset);
	}

	/* Text typed after a movement is what a count repeats. */
	input_restart_here(editor);
}

/*
 * Finds the part of a line that lies in the text typed: from the start of
 * the typed text, or the line's start, to the cursor, or the line's end.
 */
static void
input_part(
	struct vi_editor *editor,
	size_t index,
	size_t *from,
	size_t *to)
{
	struct vi_position start;
	struct vi_line *line;

	/* The first line of the text begins at the start. */
	start = editor->typing.session_start;
	line = &editor->buffer.lines[index];
	*from = 0;
	*to = line->length;
	if (index == start.line) {
		*from = start.offset;
	}

	/* The last line ends at the cursor. */
	if (index == editor->cursor.line) {
		*to = editor->cursor.offset;
	}

	/* The part stays within the line. */
	if (*from > line->length) {
		*from = line->length;
	}

	/* The end stays within the line too. */
	if (*to > line->length) {
		*to = line->length;
	}

	/* The part is never backwards. */
	if (*to < *from) {
		*to = *from;
	}
}

/*
 * Copies the text typed since the input began, from its start to the
 * cursor and with a newline where a line ends, into allocated memory.
 *
 * Returns 0 with the text (NULL and a length of 0 when nothing was typed),
 * or ENOMEM.
 */
static int
input_collect(
	struct vi_editor *editor,
	char **text,
	size_t *length)
{
	struct vi_position start;
	struct vi_line *line;
	char *block;
	size_t index;
	size_t from;
	size_t to;
	size_t size;
	int typed;

	/* Nothing is typed when the cursor is not after the start. */
	*text = NULL;
	*length = 0;
	start = editor->typing.session_start;
	typed = 1;
	if (start.line > editor->cursor.line) {
		typed = 0;
	} else if (start.line == editor->cursor.line && start.offset >= editor->cursor.offset) {
		typed = 0;
	} else if (editor->cursor.line >= editor->buffer.count) {
		typed = 0;
	}

	/* Nothing to copy. */
	if (!typed) {
		return 0;
	}

	/* Measures the text: each line's part, and a newline after the lines that are not the last. */
	size = 0;
	for (index = start.line;
	     index <= editor->cursor.line;
	     index++) {
		input_part(editor, index, &from, &to);
		size += to - from;
		if (index != editor->cursor.line) {
			size++;
		}
	}

	/* Allocates the copy, never empty so that it can always be released. */
	block = malloc(size + 1);
	if (block == NULL)
		return ENOMEM;

	/* Copies each line's part. */
	size = 0;
	for (index = start.line;
	     index <= editor->cursor.line;
	     index++) {
		line = &editor->buffer.lines[index];
		input_part(editor, index, &from, &to);
		memcpy(block + size, line->text + from, to - from);
		size += to - from;
		if (index != editor->cursor.line) {
			block[size] = '\n';
			size++;
		}
	}

	/* Hands the copy to the caller. */
	block[size] = '\0';
	*text = block;
	*length = size;

	/* Succeeded: the caller owns the copy. */
	return 0;
}

/* Keeps the text typed in this input, if there is any, for the NUL key to put in. */
static void
input_remember(
	struct vi_editor *editor)
{
	char *text;
	size_t length;
	int error;

	/* Takes the text typed. */
	error = input_collect(editor, &text, &length);
	if (error != 0)
		return;

	/* An input that typed nothing leaves the last text as it was. */
	if (length == 0) {
		free(text);
		return;
	}

	/* The new text takes the place of the old. */
	free(editor->last_input);
	editor->last_input = text;
	editor->last_input_length = length;
}

/*
 * Puts the text typed in count - 1 more times after it, for a count given
 * to i, a, I, A, c or R.  Text typed over several lines is repeated whole;
 * for R the copies write over the characters after the cursor as the first
 * did.
 */
static void
input_repeat(
	struct vi_editor *editor,
	unsigned long count)
{
	char *text;
	char *block;
	size_t length;
	size_t extra;
	size_t index;
	int error;

	/* Takes the text typed. */
	error = input_collect(editor, &text, &length);
	if (error != 0) {
		vi_report_error(editor, error);
		return;
	}

	/* Nothing typed repeats nothing. */
	if (length == 0) {
		free(text);
		return;
	}

	/* The copies must stay within the file size limit. */
	extra = (size_t)count - 1;
	if (length > VI_FILE_SIZE_LIMIT / extra) {
		free(text);
		vi_report_error(editor, EFBIG);
		return;
	}

	/* R writes the copies over the characters after the cursor. */
	error = 0;
	if (editor->typing.replace) {
		editor->typing.overwrite = 1;
		for (index = 0;
		     index < extra && error == 0;
		     index++)
			error = input_type_text(editor, text, length);
		free(text);
		if (error != 0)
			vi_report_error(editor, error);

		/* The copies were written over the characters after the cursor. */
		return;
	}

	/* The copies go in as one block. */
	block = malloc(length * extra + 1);
	if (block == NULL) {
		free(text);
		vi_report_error(editor, ENOMEM);
		return;
	}

	/* Fills the block with the copies. */
	for (index = 0;
	     index < extra;
	     index++)
		memcpy(block + index * length, text, length);
	free(text);

	/* Puts the block in after the typed text. */
	error = input_put(editor, block, length * extra);
	free(block);
	if (error != 0)
		vi_report_error(editor, error);
}

/*
 * Puts the lines typed after o or O, from the line opened to the cursor's,
 * in count - 1 more times below them.
 */
static void
input_repeat_lines(
	struct vi_editor *editor,
	size_t first,
	unsigned long count)
{
	struct vi_line *line;
	char *block;
	size_t last;
	size_t size;
	size_t extra;
	size_t index;
	size_t copy;
	size_t used;
	int error;

	/* The lines typed are those from the one opened to the one the cursor is on. */
	last = editor->cursor.line;
	if (last < first)
		return;

	/* Measures them, a newline after each. */
	size = 0;
	for (index = first;
	     index <= last;
	     index++)
		size += editor->buffer.lines[index].length + 1;

	/* The copies must stay within the file size limit. */
	extra = (size_t)count - 1;
	if (size > VI_FILE_SIZE_LIMIT / extra) {
		vi_report_error(editor, EFBIG);
		return;
	}

	/* Makes the block of the copies. */
	block = malloc(size * extra + 1);
	if (block == NULL) {
		vi_report_error(editor, ENOMEM);
		return;
	}

	/* Makes the block of the lines. */
	used = 0;
	for (copy = 0;
	     copy < extra;
	     copy++) {
		for (index = first;
		     index <= last;
		     index++) {
			line = &editor->buffer.lines[index];
			memcpy(block + used, line->text, line->length);
			used += line->length;
			block[used] = '\n';
			used++;
		}
	}

	/* The copies go in below the lines typed. */
	error = vi_edit(editor, VI_CHANGE_INSERT_LINE, last + 1, 0, block, used);
	free(block);
	if (error != 0) {
		vi_report_error(editor, error);
		return;
	}

	/* The cursor goes to the end of the last line made. */
	editor->cursor.line = last + (last - first + 1) * extra;
	editor->cursor.offset = editor->buffer.lines[editor->cursor.line].length;
}

/* Tells whether a key is a byte of a word: a letter, a digit, an underscore, or part of a UTF-8 character. */
static int
is_word_key(
	int byte)
{
	/* The keys without a byte of their own are no part of a word. */
	if (byte > 0xff)
		return 0;

	/* Small letters. */
	if (byte >= 'a' && byte <= 'z')
		return 1;

	/* Capital letters. */
	if (byte >= 'A' && byte <= 'Z')
		return 1;

	/* Digits. */
	if (byte >= '0' && byte <= '9')
		return 1;

	/* The underscore and the bytes of a UTF-8 character. */
	if (byte == '_' || byte >= 0x80)
		return 1;

	/* Anything else ends a word. */
	return 0;
}

/*
 * Puts an abbreviation in place of the word before the cursor when the
 * word was typed in this insertion and an abbreviation stands for it.
 */
static void
expand_abbreviation(
	struct vi_editor *editor)
{
	struct vi_line *line;
	const char *replacement;
	size_t replacement_length;
	size_t start;
	size_t end;
	size_t previous;
	int word;
	int error;

	/* Nothing to do without abbreviations. */
	if (editor->abbreviation_count == 0)
		return;

	/* Finds the word that ends at the cursor. */
	line = current_line(editor);
	end = editor->cursor.offset;
	start = end;
	while (start > 0) {
		previous = vi_text_previous(line->text, line->length, start);
		word = is_word_key((unsigned char)line->text[previous]);
		if (!word)
			break;

		/* Steps back over the character. */
		start = previous;
	}

	/* A word must have been typed. */
	if (start == end)
		return;

	/* A word that began before what was typed is not abbreviated. */
	if (editor->cursor.line == editor->typing.session_start.line && start < editor->typing.session_start.offset)
		return;

	/* Looks the word up. */
	replacement = ex_abbreviation_lookup(editor, line->text + start, end - start, &replacement_length);
	if (replacement == NULL)
		return;

	/* Replaces the word. */
	error = vi_edit(editor, VI_CHANGE_DELETE_TEXT, editor->cursor.line, start, "", end - start);
	if (error == 0)
		error = vi_edit(editor, VI_CHANGE_INSERT_TEXT, editor->cursor.line, start, replacement, replacement_length);

	/* Reports an edit the buffer could not take. */
	if (error != 0) {
		vi_report_error(editor, error);
		return;
	}

	/* The cursor goes after the abbreviation's text. */
	editor->cursor.offset = start + replacement_length;
}

/* Puts an indent of some columns at the start of a line and the cursor after it. */
static void
insert_indent(
	struct vi_editor *editor,
	size_t line,
	size_t columns)
{
	char indent[512];
	size_t used;
	int error;

	/* Writes the blanks. */
	used = vi_indent_text(indent, sizeof(indent), columns, editor->options.tabstop);
	if (used == 0)
		return;

	/* Puts them in. */
	error = vi_edit(editor, VI_CHANGE_INSERT_TEXT, line, 0, indent, used);
	if (error != 0) {
		vi_report_error(editor, error);
		return;
	}

	/* The cursor is after the indent. */
	editor->cursor.line = line;
	editor->cursor.offset = used;
}

/*
 * Takes the indent off a line that autoindent gave and nothing was typed
 * after: the line is left empty.
 */
static void
remove_supplied_indent(
	struct vi_editor *editor)
{
	struct vi_input *typing;
	struct vi_line *line;
	size_t length;
	int error;

	/* Only a line that holds the indent and nothing else is emptied. */
	typing = &editor->typing;
	if (typing->indent_start != 0 || typing->indent_end == 0)
		return;

	/* Finds the cursor's line. */
	line = current_line(editor);
	length = line->length;
	if (length != typing->indent_end)
		return;

	/* Empties the line. */
	error = vi_edit(editor, VI_CHANGE_DELETE_TEXT, editor->cursor.line, 0, "", length);
	if (error != 0) {
		vi_report_error(editor, error);
		return;
	}

	/* The line is empty now. */
	editor->cursor.offset = 0;
	typing->indent_end = 0;
	typing->line_start = 0;
}

/*
 * Shows the partner of the bracket just typed: the cursor goes to the
 * matching opening bracket for a second (a key typed ends the wait), then
 * returns.  A bracket with no partner rings the bell.
 */
static void
show_match(
	struct vi_editor *editor,
	int closing)
{
#ifdef _WIN32
	UNUSED_PARAMETER(editor);
	UNUSED_PARAMETER(closing);
#else
	struct pollfd entry;
	struct vi_position saved;
	struct vi_position found;
	const struct vi_line *line;
	size_t line_index;
	size_t offset;
	long depth;
	int opening;
	int pending;

	/* The bracket that opens what the typed one closes. */
	opening = '(';
	if (closing == ']')
		opening = '[';
	else if (closing == '}')
		opening = '{';

	/* Looks back from the bracket just typed, counting the pairs between. */
	depth = 1;
	found.line = 0;
	found.offset = 0;
	line_index = editor->cursor.line;
	offset = editor->cursor.offset - 1;
	for (;;) {
		line = &editor->buffer.lines[line_index];
		while (offset > 0) {
			offset--;
			if (line->text[offset] == closing) {
				depth++;
			} else if (line->text[offset] == opening) {
				depth--;
				if (depth == 0) {
					found.line = line_index;
					found.offset = offset;
					break;
				}
			}
		}

		/* The search ends at the partner or at the start of the buffer. */
		if (depth == 0 || line_index == 0)
			break;

		/* Goes on in the line above. */
		line_index--;
		offset = editor->buffer.lines[line_index].length;
	}

	/* No partner. */
	if (depth != 0) {
		vi_bell(editor);
		return;
	}

	/* Typed-ahead keys or a replay do not wait for the show. */
	pending = vi_terminal_input_pending(&editor->terminal);
	if (pending || editor->replay.position < editor->replay.length)
		return;

	/* The cursor rests on the partner for a second, or until a key is typed. */
	saved = editor->cursor;
	editor->cursor = found;
	vi_screen_update(editor);
	memset(&entry, 0, sizeof(entry));
	entry.fd = editor->terminal.input;
	entry.events = POLLIN;
	(void)poll(&entry, 1, 1000);
	editor->cursor = saved;
#endif
}


/*
 * Breaks the line at the last blank before the word being typed when the
 * word reaches past the margin the wrapmargin option leaves at the right
 * edge of the screen.
 */
static void
wrap_line(
	struct vi_editor *editor)
{
	struct vi_input *typing;
	struct vi_line *line;
	size_t column;
	size_t limit;
	size_t word_start;
	size_t run_start;
	size_t columns;
	size_t after;
	int error;

	/* The margin only counts on a screen of known width. */
	if (editor->terminal.columns <= editor->options.wrapmargin)
		return;

	/* The limit is the column the margin leaves. */
	limit = (size_t)editor->terminal.columns - (size_t)editor->options.wrapmargin;

	/* The typed character must end past the limit. */
	line = current_line(editor);
	column = vi_text_column(line->text, line->length, editor->cursor.offset);
	if (column <= limit)
		return;

	/* The word being typed starts after the last blank before the cursor. */
	word_start = editor->cursor.offset;
	while (word_start > 0 && line->text[word_start - 1] != ' ' && line->text[word_start - 1] != '\t')
		word_start--;

	/* A word that starts the line cannot be moved. */
	if (word_start == 0)
		return;

	/* The blanks before the word are taken out; nothing but an indent before them means no place to break. */
	run_start = word_start;
	while (run_start > 0 && (line->text[run_start - 1] == ' ' || line->text[run_start - 1] == '\t'))
		run_start--;

	/* Nothing but an indent before the blanks means no place to break. */
	if (run_start == 0)
		return;

	/* The new line gets the indent of this one when autoindent is on. */
	columns = 0;
	if (editor->options.autoindent)
		columns = vi_indent_columns(line->text, line->length, editor->options.tabstop);

	/* Remembers how much of the word is before the cursor. */
	after = editor->cursor.offset - word_start;

	/* Removes the blanks and splits the line there. */
	error = vi_edit(editor, VI_CHANGE_DELETE_TEXT, editor->cursor.line, run_start, "", word_start - run_start);
	if (error == 0)
		error = vi_edit(editor, VI_CHANGE_SPLIT_LINE, editor->cursor.line, run_start, "", 0);

	/* Reports an edit the buffer could not take. */
	if (error != 0) {
		vi_report_error(editor, error);
		return;
	}

	/* The cursor goes to the new line. */
	editor->cursor.line++;
	editor->cursor.offset = after;

	/* The line made starts with what was typed of the word, and the indent before it was not typed. */
	typing = &editor->typing;
	typing->lines_made++;
	typing->overwrite = 0;
	typing->saved_count = 0;
	typing->line_start = 0;
	typing->indent_start = 0;
	typing->indent_end = 0;
	if (columns > 0) {
		insert_indent(editor, editor->cursor.line, columns);
		typing->line_start = editor->cursor.offset;
		typing->indent_end = editor->cursor.offset;
		editor->cursor.offset = after + (editor->cursor.offset);
	}
}
