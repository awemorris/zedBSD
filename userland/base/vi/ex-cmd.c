/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The ex commands that change or show the text and the files: append,
 * insert, change, delete, yank, put, copy, move, join, the print family,
 * undo, the file commands and the shell commands.
 */

#include "userland/base/vi/vi.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <signal.h>
#include <unistd.h>
#endif

/* The number of lines a window shows when nothing says otherwise. */
#define EX_DEFAULT_WINDOW 23L

/* The width of the line of hyphens that z= draws. */
#define EX_MARKER_WIDTH 40U

static int adjust_after_insert(struct vi_editor *editor, size_t index, size_t count);
static void adjust_after_delete(struct vi_editor *editor, size_t index, size_t count);
static int raw_insert(struct vi_editor *editor, size_t index, const char *text, size_t length, size_t count);
static int raw_delete(struct vi_editor *editor, size_t index, size_t count);
static void report_edit_error(struct vi_editor *editor, int error);
static size_t count_newlines(const char *text, size_t length);
static int collect_lines(struct vi_editor *editor, size_t first, size_t last, struct ex_string *out);
static int register_store(struct vi_editor *editor, int letter, const char *text, size_t length);
static const struct vi_register *register_find(struct vi_editor *editor, int letter);
static void report_count(struct vi_editor *editor, size_t count, const char *what);
static int parse_flags(struct vi_editor *editor, struct ex_command *command, const char *text);
static int append_list_text(struct ex_string *out, const char *text, size_t length);
static void trim_blanks(char *text);
static int expand_names(struct vi_editor *editor, const char *text, int allow_bang, struct ex_string *out, int *changed);
static int run_shell(struct vi_editor *editor, const char *command, const char *input_path, const char *output_path);
static int append_quoted(struct ex_string *out, const char *text);
static int make_temporary(char *path, size_t size);
static int read_text_file(struct vi_editor *editor, const char *path, struct ex_string *text);
static int read_shell_output(struct vi_editor *editor, const char *command, struct ex_string *text);
static int write_range_to(struct vi_editor *editor, const char *path, size_t first, size_t last, int append, int own_name);
static int write_common(struct vi_editor *editor, struct ex_command *command, int only_if_modified);
static int pipe_range(struct vi_editor *editor, const char *shell_command, size_t first, size_t last);
static int prepare_to_leave(struct vi_editor *editor, int force);
static int edit_file(struct vi_editor *editor, const char *name, int force, const char *initial);
static int replace_args(struct vi_editor *editor, const char *text);
static int is_modified(struct vi_editor *editor);
static void set_text_current(struct vi_editor *editor, size_t line);

/*
 * Tells how many lines the buffer has as ex sees them: none for a buffer
 * that stands for an empty file.
 */
size_t
ex_line_count(
	const struct vi_editor *editor)
{
	/* The buffer holds one empty line to stand for no line at all. */
	if (editor->empty && editor->buffer.count == 1) {
		if (editor->buffer.lines[0].length == 0) {
			return 0;
		}
	}

	/* Reports the lines of the buffer. */
	return editor->buffer.count;
}

/*
 * Tells the number of the current line, counted from 1, or 0 for an
 * empty buffer.
 */
size_t
ex_current_line(
	const struct vi_editor *editor)
{
	size_t count;

	/* An empty buffer has no current line. */
	count = ex_line_count(editor);
	if (count == 0) {
		return 0;
	}

	/* The cursor's line, held to the buffer. */
	if (editor->cursor.line >= count) {
		return count;
	}

	/* Reports the cursor's line. */
	return editor->cursor.line + 1;
}

/*
 * Makes a line the current one, with the cursor at its first character
 * that is not a blank.
 *
 * Line 0 means the first line.  An empty buffer keeps the cursor where it is.
 */
void
ex_set_current(
	struct vi_editor *editor,
	size_t line)
{
	size_t count;

	/* An empty buffer has no line to be on. */
	count = ex_line_count(editor);
	if (count == 0) {
		editor->cursor.line = 0;
		editor->cursor.offset = 0;
		return;
	}

	/* The line, held to the buffer; line 0 is the first one. */
	if (line == 0) {
		line = 1;
	}
	if (line > count) {
		line = count;
	}

	/* Puts the cursor on the line, at its first non-blank character. */
	editor->cursor.line = line - 1;
	editor->cursor.offset = 0;
	vi_cursor_first_nonblank(editor);
}

/*
 * Adds lines to the buffer after a line (0 for the start).
 *
 * The text holds the lines, each ended by a newline.  The marks and the
 * lines a global command still has to visit move with the text.  Returns
 * 0, or -1 after an error was reported.
 */
int
ex_lines_insert(
	struct vi_editor *editor,
	size_t after,
	const char *text,
	size_t length)
{
	size_t count;
	size_t line_count;
	int error;

	/* The number of lines in the text. */
	count = count_newlines(text, length);
	if (count == 0) {
		return 0;
	}

	/* The place must exist. */
	line_count = ex_line_count(editor);
	if (after > line_count) {
		ex_error(editor, "Address out of range");
		return -1;
	}

	/* A buffer with no line gets the lines after its one empty line, which then goes. */
	if (line_count == 0) {
		error = raw_insert(editor, 1, text, length, count);
		if (error != 0) {
			report_edit_error(editor, error);
			return -1;
		}

		/* The empty line that stood for no line is not wanted any more. */
		error = raw_delete(editor, 0, 1);
		if (error != 0) {
			report_edit_error(editor, error);
			return -1;
		}

		/* Succeeded. */
		return 0;
	}

	/* Puts the lines in. */
	error = raw_insert(editor, after, text, length, count);
	if (error != 0) {
		report_edit_error(editor, error);
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Removes the lines from first to last, counted from 1.
 *
 * Removing every line leaves a buffer that ex sees as empty.  Returns 0,
 * or -1 after an error was reported.
 */
int
ex_lines_delete(
	struct vi_editor *editor,
	size_t first,
	size_t last)
{
	struct vi_line *line;
	size_t count;
	size_t line_count;
	int error;

	/* The lines must exist. */
	line_count = ex_line_count(editor);
	if (first < 1 || last > line_count || first > last) {
		ex_error(editor, "Address out of range");
		return -1;
	}

	/* Some lines stay: removes the ones asked for. */
	count = last - first + 1;
	if (count < line_count) {
		error = raw_delete(editor, first - 1, count);
		if (error != 0) {
			report_edit_error(editor, error);
			return -1;
		}

		/* Succeeded. */
		return 0;
	}

	/* Every line goes: all but the first are removed, and the first is emptied. */
	if (line_count > 1) {
		error = raw_delete(editor, 1, line_count - 1);
		if (error != 0) {
			report_edit_error(editor, error);
			return -1;
		}
	}

	/* An empty first line is still changed, so that the removal is a change that u can take back. */
	line = &editor->buffer.lines[0];
	if (line->length > 0) {
		error = vi_edit(editor, VI_CHANGE_DELETE_TEXT, 0, 0, "", line->length);
	} else {
		error = vi_edit(editor, VI_CHANGE_INSERT_TEXT, 0, 0, "x", 1);
		if (error == 0) {
			error = vi_edit(editor, VI_CHANGE_DELETE_TEXT, 0, 0, "", 1);
		}
	}

	if (error != 0) {
		report_edit_error(editor, error);
		return -1;
	}

	/* The buffer stands for a file with no line; no mark can point into it. */
	editor->empty = 1;
	ex_marks_clear(editor);
	if (editor->global_marks != NULL) {
		memset(editor->global_marks, 0, editor->global_length);
	}
	editor->cursor.line = 0;
	editor->cursor.offset = 0;

	/* Succeeded. */
	return 0;
}

/*
 * Replaces the text of one line, counted from 1.
 *
 * Returns 0, or -1 after an error was reported.
 */
int
ex_line_replace(
	struct vi_editor *editor,
	size_t line,
	const char *text,
	size_t length)
{
	struct vi_line *current;
	int error;

	/* Takes out the old text. */
	current = &editor->buffer.lines[line - 1];
	if (current->length > 0) {
		error = vi_edit(editor, VI_CHANGE_DELETE_TEXT, line - 1, 0, "", current->length);
		if (error != 0) {
			report_edit_error(editor, error);
			return -1;
		}
	}

	/* Puts in the new text. */
	if (length > 0) {
		error = vi_edit(editor, VI_CHANGE_INSERT_TEXT, line - 1, 0, text, length);
		if (error != 0) {
			report_edit_error(editor, error);
			return -1;
		}
	}

	/* Succeeded. */
	return 0;
}

/*
 * Writes lines to the standard output (or the message line) as print,
 * list or number would, and makes the last of them the current line.
 *
 * flags holds EX_PRINT_NUMBER and EX_PRINT_LIST; the options number and
 * list add to them.
 */
void
ex_print_lines(
	struct vi_editor *editor,
	size_t first,
	size_t last,
	int flags)
{
	struct ex_string out;
	const struct vi_line *line;
	char prefix[32];
	size_t number;
	int numbered;
	int listed;
	int error;

	/* The options turn the number and list forms on for every print. */
	numbered = 0;
	if ((flags & EX_PRINT_NUMBER) != 0 || editor->options.number) {
		numbered = 1;
	}
	listed = 0;
	if ((flags & EX_PRINT_LIST) != 0 || editor->options.list) {
		listed = 1;
	}

	/* Writes each line. */
	for (number = first; number <= last; number++) {
		/* An interrupt stops a long listing. */
		if (ex_interrupted()) {
			break;
		}

		/* Builds the text of the line: the number, the text, and for list the end mark. */
		ex_string_init(&out);
		line = &editor->buffer.lines[number - 1];
		error = 0;
		if (numbered) {
			(void)snprintf(prefix, sizeof(prefix), "%6lu\t", (unsigned long)number);
			error = ex_string_append(&out, prefix, strlen(prefix));
		}

		if (error == 0 && listed) {
			error = append_list_text(&out, line->text, line->length);
			if (error == 0) {
				error = ex_string_append(&out, "$", 1);
			}
		} else if (error == 0) {
			error = ex_string_append(&out, line->text, line->length);
		}

		/* Gives up on a line that cannot be held. */
		if (error != 0) {
			ex_string_free(&out);
			ex_error(editor, "Out of memory");
			return;
		}

		/* Writes it. */
		ex_write_line(editor, out.data, out.length);
		ex_string_free(&out);
		ex_set_current(editor, number);
	}
}

/*
 * Forgets every mark, as after the lines they pointed to were replaced.
 */
void
ex_marks_clear(
	struct vi_editor *editor)
{
	/* No mark is set. */
	memset(editor->mark_set, 0, sizeof(editor->mark_set));
	memset(editor->marks, 0, sizeof(editor->marks));
	editor->previous_context = 0;
}

/*
 * Replaces the argument list with the names in the arguments of a
 * command line.
 *
 * Returns 0, or ENOMEM.
 */
int
ex_args_set(
	struct vi_editor *editor,
	size_t count,
	char **names)
{
	char **list;
	size_t index;

	/* Gives back the old list. */
	for (index = 0; index < editor->arg_count; index++) {
		free(editor->args[index]);
	}
	free(editor->args);
	editor->args = NULL;
	editor->arg_count = 0;
	editor->arg_index = 0;

	/* An empty list needs nothing more. */
	if (count == 0) {
		return 0;
	}

	/* Copies the names. */
	list = calloc(count, sizeof(*list));
	if (list == NULL) {
		return ENOMEM;
	}
	for (index = 0; index < count; index++) {
		list[index] = strdup(names[index]);
		if (list[index] == NULL) {
			while (index > 0) {
				index--;
				free(list[index]);
			}

			free(list);
			return ENOMEM;
		}
	}

	/* Keeps the list. */
	editor->args = list;
	editor->arg_count = count;

	/* Succeeded. */
	return 0;
}

/*
 * Starts editing a file the way the edit command does, for the program's
 * first file.
 *
 * Returns 0 or an errno value; the message says what happened.
 */
int
ex_start_file(
	struct vi_editor *editor,
	const char *name)
{
	char *copy;
	int error;

	/* Reads the file, or starts a new one. */
	error = vi_file_load(editor, name);
	if (error != 0) {
		return error;
	}

	/* Takes the name as the buffer's file. */
	copy = strdup(name);
	if (copy == NULL) {
		return ENOMEM;
	}
	free(editor->file_name);
	editor->file_name = copy;
	ex_marks_clear(editor);

	/* Line mode starts on the last line of the file. */
	if (editor->ex_mode) {
		ex_set_current(editor, ex_line_count(editor));
	}

	/* Succeeded. */
	return 0;
}

/* Adds lines typed or read after a line: append. */
int
ex_cmd_append(
	struct vi_editor *editor,
	struct ex_command *command)
{
	size_t after;
	int count;

	/* The lines go after the addressed line. */
	after = command->last;
	count = ex_input_text(editor, after, command->bang);
	if (count < 0) {
		return -1;
	}

	/* The last line typed is the current one; with none the addressed line stays. */
	if (count > 0) {
		ex_set_current(editor, after + (size_t)count);
	} else {
		ex_set_current(editor, after);
	}

	/* Succeeded. */
	return 0;
}

/* Adds lines typed or read before a line: insert. */
int
ex_cmd_insert(
	struct vi_editor *editor,
	struct ex_command *command)
{
	size_t after;
	int count;

	/* The lines go before the addressed line, which is after the one above it. */
	after = 0;
	if (command->last > 0) {
		after = command->last - 1;
	}
	count = ex_input_text(editor, after, command->bang);
	if (count < 0) {
		return -1;
	}

	/* The last line typed is the current one; with none the line above stays. */
	if (count > 0) {
		ex_set_current(editor, after + (size_t)count);
	} else {
		ex_set_current(editor, after);
	}

	/* Succeeded. */
	return 0;
}

/* Replaces lines with lines typed or read: change. */
int
ex_cmd_change(
	struct vi_editor *editor,
	struct ex_command *command)
{
	struct ex_string text;
	size_t after;
	int count;
	int error;

	/* Keeps the lines that go in the unnamed buffer. */
	ex_string_init(&text);
	error = collect_lines(editor, command->first, command->last, &text);
	if (error == 0) {
		error = register_store(editor, 0, text.data, text.length);
	}
	ex_string_free(&text);
	if (error != 0) {
		ex_error(editor, "Out of memory");
		return -1;
	}

	/* Removes them. */
	after = command->first - 1;
	error = ex_lines_delete(editor, command->first, command->last);
	if (error != 0) {
		return -1;
	}

	/* Takes the new lines in their place. */
	count = ex_input_text(editor, after, command->bang);
	if (count < 0) {
		return -1;
	}

	/* The last line typed is the current one; with none the line after the removed ones. */
	if (count > 0) {
		ex_set_current(editor, after + (size_t)count);
	} else {
		ex_set_current(editor, after + 1);
	}

	/* Succeeded. */
	return 0;
}

/* Removes lines, keeping them in a buffer: delete. */
int
ex_cmd_delete(
	struct vi_editor *editor,
	struct ex_command *command)
{
	struct ex_string text;
	size_t count;
	int error;

	/* Keeps the lines in the buffer that was named, and in the unnamed one. */
	ex_string_init(&text);
	error = collect_lines(editor, command->first, command->last, &text);
	if (error == 0) {
		error = register_store(editor, command->buffer, text.data, text.length);
	}
	ex_string_free(&text);
	if (error != 0) {
		ex_error(editor, "Out of memory");
		return -1;
	}

	/* Removes them; the line after them becomes the current one. */
	count = command->last - command->first + 1;
	error = ex_lines_delete(editor, command->first, command->last);
	if (error != 0) {
		return -1;
	}
	ex_set_current(editor, command->first);

	/* Says how many lines went when it was many. */
	report_count(editor, count, "deleted");

	/* Succeeded. */
	return 0;
}

/* Keeps lines in a buffer: yank. */
int
ex_cmd_yank(
	struct vi_editor *editor,
	struct ex_command *command)
{
	struct ex_string text;
	int error;

	/* Keeps the lines in the buffer that was named, and in the unnamed one. */
	ex_string_init(&text);
	error = collect_lines(editor, command->first, command->last, &text);
	if (error == 0) {
		error = register_store(editor, command->buffer, text.data, text.length);
	}
	ex_string_free(&text);
	if (error != 0) {
		ex_error(editor, "Out of memory");
		return -1;
	}

	/* Says how many lines were kept when it was many. */
	report_count(editor, command->last - command->first + 1, "yanked");

	/* Succeeded. */
	return 0;
}

/* Puts the text of a buffer after a line, or before it with a bang: put. */
int
ex_cmd_put(
	struct vi_editor *editor,
	struct ex_command *command)
{
	const struct vi_register *buffer;
	struct ex_string text;
	size_t after;
	size_t count;
	int error;

	/* Finds what is to be put. */
	buffer = register_find(editor, command->buffer);
	if (buffer == NULL || buffer->text == NULL || buffer->length == 0) {
		ex_error(editor, "The buffer is empty");
		return -1;
	}

	/* The text must end its last line. */
	ex_string_init(&text);
	error = ex_string_append(&text, buffer->text, buffer->length);
	if (error == 0 && buffer->text[buffer->length - 1] != '\n') {
		error = ex_string_append(&text, "\n", 1);
	}
	if (error != 0) {
		ex_string_free(&text);
		ex_error(editor, "Out of memory");
		return -1;
	}

	/* After the addressed line, or before it with a bang. */
	after = command->last;
	if (command->bang && after > 0) {
		after--;
	}

	/* Puts the lines in; the last of them becomes the current line. */
	count = count_newlines(text.data, text.length);
	error = ex_lines_insert(editor, after, text.data, text.length);
	ex_string_free(&text);
	if (error != 0) {
		return -1;
	}
	ex_set_current(editor, after + count);

	/* Says how many lines came when it was many. */
	report_count(editor, count, "added");

	/* Succeeded. */
	return 0;
}

/* Copies lines to after another line: copy and t. */
int
ex_cmd_copy(
	struct vi_editor *editor,
	struct ex_command *command)
{
	struct ex_string text;
	const char *position;
	size_t destination;
	size_t count;
	int error;

	/* Reads where the copy goes and the flags after it. */
	position = command->argument;
	error = ex_parse_destination(editor, &position, &destination);
	if (error != 0) {
		return -1;
	}
	error = parse_flags(editor, command, position);
	if (error != 0) {
		return -1;
	}

	/* Takes the lines first, since the copy may go inside the range. */
	ex_string_init(&text);
	error = collect_lines(editor, command->first, command->last, &text);
	if (error != 0) {
		ex_string_free(&text);
		ex_error(editor, "Out of memory");
		return -1;
	}

	/* Puts them after the destination; the last of them is the current line. */
	count = command->last - command->first + 1;
	error = ex_lines_insert(editor, destination, text.data, text.length);
	ex_string_free(&text);
	if (error != 0) {
		return -1;
	}
	ex_set_current(editor, destination + count);

	/* Says how many lines were copied when it was many. */
	report_count(editor, count, "added");

	/* Succeeded. */
	return 0;
}

/* Moves lines to after another line: move. */
int
ex_cmd_move(
	struct vi_editor *editor,
	struct ex_command *command)
{
	struct ex_string text;
	const char *position;
	size_t destination;
	size_t count;
	size_t start;
	size_t offset;
	size_t saved_line[26];
	unsigned char saved_set[26];
	int index;
	int error;

	/* Reads where the lines go and the flags after it. */
	position = command->argument;
	error = ex_parse_destination(editor, &position, &destination);
	if (error != 0) {
		return -1;
	}
	error = parse_flags(editor, command, position);
	if (error != 0) {
		return -1;
	}

	/* The lines cannot go into the middle of themselves. */
	count = command->last - command->first + 1;
	if (destination >= command->first && destination < command->last) {
		ex_error(editor, "Destination is inside the lines to move");
		return -1;
	}

	/* Lines that would stay where they are need no move. */
	if (destination == command->last || destination + 1 == command->first) {
		ex_set_current(editor, command->last);
		return 0;
	}

	/* Takes the lines, and the marks on them, which travel with them. */
	ex_string_init(&text);
	error = collect_lines(editor, command->first, command->last, &text);
	if (error != 0) {
		ex_string_free(&text);
		ex_error(editor, "Out of memory");
		return -1;
	}

	memset(saved_set, 0, sizeof(saved_set));
	memset(saved_line, 0, sizeof(saved_line));
	for (index = 0; index < 26; index++) {
		if (editor->mark_set[index] && editor->marks[index] >= command->first && editor->marks[index] <= command->last) {
			saved_set[index] = 1;
			saved_line[index] = editor->marks[index] - command->first;
		}
	}

	/* Lines going down are put in after the destination first, those going up after the old ones are shifted. */
	if (destination > command->last) {
		error = ex_lines_insert(editor, destination, text.data, text.length);
		if (error == 0) {
			error = ex_lines_delete(editor, command->first, command->last);
		}
		start = destination - count + 1;
	} else {
		error = ex_lines_insert(editor, destination, text.data, text.length);
		if (error == 0) {
			error = ex_lines_delete(editor, command->first + count, command->last + count);
		}
		start = destination + 1;
	}

	ex_string_free(&text);
	if (error != 0) {
		return -1;
	}

	/* The marks that were on the lines are on them again. */
	for (index = 0; index < 26; index++) {
		if (saved_set[index]) {
			offset = saved_line[index];
			editor->marks[index] = start + offset;
			editor->mark_set[index] = 1;
		}
	}

	/* The last line moved is the current line. */
	ex_set_current(editor, start + count - 1);

	/* Says how many lines moved when it was many. */
	report_count(editor, count, "moved");

	/* Succeeded. */
	return 0;
}

/* Joins lines into one: join. */
int
ex_cmd_join(
	struct vi_editor *editor,
	struct ex_command *command)
{
	struct ex_string joined;
	const struct vi_line *line;
	const char *next;
	size_t next_length;
	size_t first;
	size_t last;
	size_t number;
	int error;

	/* A single line joins with the one after it. */
	first = command->first;
	last = command->last;
	if (first == last) {
		last = first + 1;
	}
	if (last > ex_line_count(editor)) {
		ex_error(editor, "There is no line after the last to join");
		return -1;
	}

	/* Starts with the first line. */
	ex_string_init(&joined);
	line = &editor->buffer.lines[first - 1];
	error = ex_string_append(&joined, line->text, line->length);

	/* Adds each following line after a single space, without the blanks it starts with. */
	for (number = first + 1; error == 0 && number <= last; number++) {
		line = &editor->buffer.lines[number - 1];
		next = line->text;
		next_length = line->length;
		if (!command->bang) {
			while (next_length > 0 && (*next == ' ' || *next == '\t')) {
				next++;
				next_length--;
			}

			/* An empty line adds nothing, and neither does a line that starts with a closing parenthesis need a space. */
			if (next_length == 0) {
				continue;
			}
			if (joined.length > 0 && joined.data[joined.length - 1] != ' ' && joined.data[joined.length - 1] != '\t' && *next != ')')
				error = ex_string_append(&joined, " ", 1);
		}

		if (error == 0) {
			error = ex_string_append(&joined, next, next_length);
		}
	}

	if (error != 0) {
		ex_string_free(&joined);
		ex_error(editor, "Out of memory");
		return -1;
	}

	/* Puts the joined text in the first line and removes the others. */
	error = ex_line_replace(editor, first, joined.data == NULL ? "" : joined.data, joined.length);
	ex_string_free(&joined);
	if (error != 0) {
		return -1;
	}
	error = ex_lines_delete(editor, first + 1, last);
	if (error != 0) {
		return -1;
	}
	ex_set_current(editor, first);

	/* Succeeded. */
	return 0;
}

/* Shows lines: print. */
int
ex_cmd_print(
	struct vi_editor *editor,
	struct ex_command *command)
{
	/* The flags that came after the name are what the command itself shows. */
	ex_print_lines(editor, command->first, command->last, command->print_flags);
	command->print_flags = 0;
	command->print_offset = 0;

	/* Succeeded. */
	return 0;
}

/* Shows lines with their ends marked: list. */
int
ex_cmd_list(
	struct vi_editor *editor,
	struct ex_command *command)
{
	/* The list form is asked for by the name. */
	ex_print_lines(editor, command->first, command->last, command->print_flags | EX_PRINT_LIST);
	command->print_flags = 0;
	command->print_offset = 0;

	/* Succeeded. */
	return 0;
}

/* Shows lines with their numbers: number and #. */
int
ex_cmd_number(
	struct vi_editor *editor,
	struct ex_command *command)
{
	/* The numbered form is asked for by the name. */
	ex_print_lines(editor, command->first, command->last, command->print_flags | EX_PRINT_NUMBER);
	command->print_flags = 0;
	command->print_offset = 0;

	/* Succeeded. */
	return 0;
}

/* Shows a window of lines around or after a line: z. */
int
ex_cmd_z(
	struct vi_editor *editor,
	struct ex_command *command)
{
	const char *position;
	char *end;
	char type;
	size_t line_count;
	size_t address;
	size_t amount;
	size_t first;
	size_t last;
	unsigned long number;
	char marker[EX_MARKER_WIDTH + 1];

	/* Reads the type and the count. */
	position = command->argument;
	while (*position == ' ' || *position == '\t') {
		position++;
	}
	type = '+';
	if (*position == '+' || *position == '-' || *position == '.' || *position == '^' || *position == '=') {
		type = *position;
		position++;
	}

	while (*position == ' ' || *position == '\t') {
		position++;
	}
	amount = (size_t)(editor->options.window - 1);
	if (editor->options.window < 2) {
		amount = 1;
	}
	if (*position >= '0' && *position <= '9') {
		number = strtoul(position, &end, 10);
		if (number > 0) {
			amount = (size_t)number;
		}
	}

	/* Without an address a window going on from the current line starts after it. */
	line_count = ex_line_count(editor);
	address = command->last;
	if (command->address_count == 0 && type == '+') {
		address = ex_current_line(editor) + 1;
	}
	if (address > line_count) {
		address = line_count;
	}

	/* Works out the lines of the window by its type. */
	if (type == '-') {
		last = address;
		first = 1;
		if (last >= amount) {
			first = last - amount + 1;
		}
	} else if (type == '.' || type == '=') {
		first = 1;
		if (address > amount / 2) {
			first = address - amount / 2;
		}
		last = first + amount - 1;
	} else if (type == '^') {
		if (address <= amount) {
			ex_error(editor, "Address out of range");
			return -1;
		}

		last = address - amount;
		first = 1;
		if (last >= amount) {
			first = last - amount + 1;
		}
	} else {
		first = address;
		last = first + amount - 1;
	}

	if (last > line_count) {
		last = line_count;
	}
	if (first < 1) {
		first = 1;
	}

	/* Shows the window; z= marks the addressed line with a row of hyphens after it. */
	if (type == '=') {
		ex_print_lines(editor, first, address, 0);
		memset(marker, '-', EX_MARKER_WIDTH);
		marker[EX_MARKER_WIDTH] = '\0';
		ex_write_line(editor, marker, EX_MARKER_WIDTH);
		if (address < last) {
			ex_print_lines(editor, address + 1, last, 0);
		}
		ex_set_current(editor, address);
	} else {
		ex_print_lines(editor, first, last, 0);
	}

	/* Succeeded. */
	return 0;
}

/* Shows the number of a line: =. */
int
ex_cmd_equals(
	struct vi_editor *editor,
	struct ex_command *command)
{
	char text[32];

	/* Writes the line number. */
	(void)snprintf(text, sizeof(text), "%lu", (unsigned long)command->last);
	ex_write_line(editor, text, strlen(text));

	/* Succeeded. */
	return 0;
}

/* Gives a line a name: mark and k. */
int
ex_cmd_mark(
	struct vi_editor *editor,
	struct ex_command *command)
{
	const char *position;
	int index;

	/* The name is one lower-case letter. */
	position = command->argument;
	while (*position == ' ' || *position == '\t') {
		position++;
	}
	if (*position < 'a' || *position > 'z' || position[1] != '\0') {
		ex_error(editor, "Invalid mark name");
		return -1;
	}

	/* Records the line. */
	index = *position - 'a';
	editor->marks[index] = command->last;
	editor->mark_set[index] = 1;

	/* Succeeded. */
	return 0;
}

/* Takes back the last change, or makes it again when the last command took one back: undo. */
int
ex_cmd_undo(
	struct vi_editor *editor,
	struct ex_command *command)
{
	struct vi_undo *undo;
	int error;

	UNUSED_PARAMETER(command);

	/* Another change since the last undo makes the next undo a plain one. */
	undo = &editor->undo;
	if (undo->current != editor->undo_current || undo->count != editor->undo_count || undo->next_serial != editor->undo_serial) {
		editor->undo_forward = 0;
	}

	/* Takes the last change back, or makes it again. */
	if (editor->undo_forward) {
		error = vi_undo_forward(editor);
	} else {
		error = vi_undo_back(editor);
	}

	if (error == ENOENT) {
		ex_error(editor, "There is nothing to undo");
		return -1;
	}

	if (error != 0) {
		ex_error(editor, "Undo failed: %s", strerror(error));
		return -1;
	}

	/* The next undo does the opposite. */
	if (editor->undo_forward) {
		editor->undo_forward = 0;
	} else {
		editor->undo_forward = 1;
	}
	editor->undo_current = undo->current;
	editor->undo_count = undo->count;
	editor->undo_serial = undo->next_serial;

	/* The lines may have changed under the marks. */
	ex_marks_clear(editor);
	vi_cursor_clamp(editor);

	/* Succeeded. */
	return 0;
}

/* Writes lines to a file or a command: write. */
int
ex_cmd_write(
	struct vi_editor *editor,
	struct ex_command *command)
{
	int result;

	/* Writes. */
	result = write_common(editor, command, 0);
	if (result != 0) {
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/* Writes the buffer and leaves: wq. */
int
ex_cmd_wq(
	struct vi_editor *editor,
	struct ex_command *command)
{
	int result;

	/* Writes first; the session ends only when that worked. */
	result = write_common(editor, command, 0);
	if (result != 0) {
		return -1;
	}
	editor->quit = 1;

	/* Succeeded. */
	return 0;
}

/* Writes the buffer if it changed and leaves: xit. */
int
ex_cmd_xit(
	struct vi_editor *editor,
	struct ex_command *command)
{
	int result;

	/* Writes only when something changed; the session ends when that worked. */
	result = write_common(editor, command, 1);
	if (result != 0) {
		return -1;
	}
	editor->quit = 1;

	/* Succeeded. */
	return 0;
}

/* Leaves the editor: quit. */
int
ex_cmd_quit(
	struct vi_editor *editor,
	struct ex_command *command)
{
	size_t more;
	int modified;

	/* Without a bang, unwritten changes and files not yet edited stop the quit. */
	if (!command->bang) {
		modified = is_modified(editor);
		if (modified) {
			ex_error(editor, "No write since last change (use ! to override)");
			return -1;
		}

		if (editor->arg_count > 0 && editor->arg_index + 1 < editor->arg_count) {
			more = editor->arg_count - editor->arg_index - 1;
			ex_error(editor, "%lu more files to edit", (unsigned long)more);
			return -1;
		}
	}

	/* Leaves: nothing is lost, or the loss was asked for. */
	editor->quit = 1;

	/* Succeeded. */
	return 0;
}

/* Edits another file, or the same one again: edit and ex. */
int
ex_cmd_edit(
	struct vi_editor *editor,
	struct ex_command *command)
{
	struct ex_string name;
	const char *position;
	const char *start;
	char *initial;
	size_t length;
	int changed;
	int result;
	int error;

	/* A + in front of the name is a command to run once the file is read. */
	position = command->argument;
	while (*position == ' ' || *position == '\t') {
		position++;
	}
	initial = NULL;
	if (*position == '+') {
		start = position + 1;
		while (*position != '\0' && *position != ' ' && *position != '\t') {
			position++;
		}
		length = (size_t)(position - start);
		initial = malloc(length + 1);
		if (initial == NULL) {
			ex_error(editor, "Out of memory");
			return -1;
		}

		memcpy(initial, start, length);
		initial[length] = '\0';
		while (*position == ' ' || *position == '\t') {
			position++;
		}
	}

	/* Expands % and # in the name. */
	ex_string_init(&name);
	error = expand_names(editor, position, 0, &name, &changed);
	if (error != 0) {
		free(initial);
		ex_string_free(&name);
		return -1;
	}

	/* Edits the named file, or the current one again. */
	trim_blanks(name.data);
	result = edit_file(editor, name.length == 0 ? NULL : name.data, command->bang, initial);
	free(initial);
	ex_string_free(&name);
	if (result != 0) {
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/* Shows or changes the name of the file: file. */
int
ex_cmd_file(
	struct vi_editor *editor,
	struct ex_command *command)
{
	struct ex_string name;
	char *copy;
	int changed;
	int error;

	/* A name given replaces the file's name. */
	if (command->argument[0] != '\0') {
		ex_string_init(&name);
		error = expand_names(editor, command->argument, 0, &name, &changed);
		if (error != 0) {
			ex_string_free(&name);
			return -1;
		}

		copy = strdup(name.data);
		ex_string_free(&name);
		if (copy == NULL) {
			ex_error(editor, "Out of memory");
			return -1;
		}

		free(editor->alternate_file);
		editor->alternate_file = editor->file_name;
		editor->file_name = copy;
	}

	/* Shows the name and the state. */
	vi_ex_file_status(editor);
	if (editor->ex_mode) {
		ex_info(editor, "%s", editor->message);
	}

	/* Succeeded. */
	return 0;
}

/* Reads a file or the output of a command into the buffer after a line: read. */
int
ex_cmd_read(
	struct vi_editor *editor,
	struct ex_command *command)
{
	struct ex_string text;
	struct ex_string name;
	const char *position;
	size_t after;
	size_t count;
	int changed;
	int error;

	/* Finds what to read: the output of a command, a named file, or the current file. */
	position = command->argument;
	while (*position == ' ' || *position == '\t') {
		position++;
	}
	ex_string_init(&text);
	ex_string_init(&name);
	if (*position == '!') {
		error = expand_names(editor, position + 1, 1, &name, &changed);
		if (error != 0) {
			ex_string_free(&name);
			return -1;
		}

		error = read_shell_output(editor, name.data == NULL ? "" : name.data, &text);
	} else {
		if (*position == '\0') {
			if (editor->file_name == NULL) {
				ex_error(editor, "There is no current file name");
				return -1;
			}

			error = ex_string_append(&name, editor->file_name, strlen(editor->file_name));
		} else {
			error = expand_names(editor, position, 0, &name, &changed);
		}

		if (error != 0) {
			ex_string_free(&name);
			return -1;
		}

		trim_blanks(name.data);
		error = read_text_file(editor, name.data, &text);
	}

	if (error != 0) {
		ex_string_free(&text);
		ex_string_free(&name);
		return -1;
	}

	/* Puts the lines in after the addressed line; the last of them is the current line. */
	after = command->last;
	count = count_newlines(text.data == NULL ? "" : text.data, text.length);
	if (count > 0) {
		error = ex_lines_insert(editor, after, text.data, text.length);
		if (error != 0) {
			ex_string_free(&text);
			ex_string_free(&name);
			return -1;
		}

		ex_set_current(editor, after + count);
	}

	/* Tells what was read. */
	if (*position != '!') {
		ex_info(editor, "\"%s\" %lu lines, %lu characters", name.data, (unsigned long)count, (unsigned long)text.length);
	}
	ex_string_free(&text);
	ex_string_free(&name);

	/* Succeeded. */
	return 0;
}

/* Edits the next file of the list, or the files of a new list: next. */
int
ex_cmd_next(
	struct vi_editor *editor,
	struct ex_command *command)
{
	struct ex_string names;
	int changed;
	int error;
	int result;

	/* The changes must be dealt with before the file is left. */
	result = prepare_to_leave(editor, command->bang);
	if (result != 0) {
		return -1;
	}

	/* Names given make a new list, and the first of them is edited. */
	if (command->argument[0] != '\0') {
		ex_string_init(&names);
		error = expand_names(editor, command->argument, 0, &names, &changed);
		if (error != 0) {
			ex_string_free(&names);
			return -1;
		}

		error = replace_args(editor, names.data);
		ex_string_free(&names);
		if (error != 0) {
			ex_error(editor, "Out of memory");
			return -1;
		}

		if (editor->arg_count == 0) {
			return 0;
		}
		result = edit_file(editor, editor->args[0], 1, NULL);
		if (result != 0) {
			return -1;
		}
		return 0;
	}

	/* Otherwise the next file of the list. */
	if (editor->arg_index + 1 >= editor->arg_count) {
		ex_error(editor, "There are no more files to edit");
		return -1;
	}

	editor->arg_index++;
	result = edit_file(editor, editor->args[editor->arg_index], 1, NULL);
	if (result != 0) {
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/* Shows the list of files: args. */
int
ex_cmd_args(
	struct vi_editor *editor,
	struct ex_command *command)
{
	struct ex_string list;
	size_t index;
	int error;

	UNUSED_PARAMETER(command);

	/* Builds the line with the file being edited in square brackets. */
	ex_string_init(&list);
	error = 0;
	for (index = 0; error == 0 && index < editor->arg_count; index++) {
		if (index > 0) {
			error = ex_string_append(&list, " ", 1);
		}
		if (error == 0 && index == editor->arg_index) {
			error = ex_string_append(&list, "[", 1);
		}
		if (error == 0) {
			error = ex_string_append(&list, editor->args[index], strlen(editor->args[index]));
		}
		if (error == 0 && index == editor->arg_index) {
			error = ex_string_append(&list, "]", 1);
		}
	}

	if (error != 0) {
		ex_string_free(&list);
		ex_error(editor, "Out of memory");
		return -1;
	}

	/* Writes it; with no list there is nothing to write. */
	if (list.length > 0) {
		ex_write_line(editor, list.data, list.length);
	}
	ex_string_free(&list);

	/* Succeeded. */
	return 0;
}

/* Goes back to the first file of the list: rewind. */
int
ex_cmd_rewind(
	struct vi_editor *editor,
	struct ex_command *command)
{
	int result;

	/* A list is needed. */
	if (editor->arg_count == 0) {
		ex_error(editor, "There is no list of files");
		return -1;
	}

	/* The changes must be dealt with before the file is left. */
	result = prepare_to_leave(editor, command->bang);
	if (result != 0) {
		return -1;
	}

	/* Edits the first file. */
	editor->arg_index = 0;
	result = edit_file(editor, editor->args[0], 1, NULL);
	if (result != 0) {
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/* Shifts the lines left or right by the shiftwidth: < and >. */
int
ex_cmd_shift(
	struct vi_editor *editor,
	struct ex_command *command)
{
	struct ex_string text;
	const struct vi_line *line;
	size_t number;
	size_t index;
	size_t column;
	size_t target;
	size_t tabs;
	size_t start;
	long width;
	int right;
	int error;

	/* The symbol typed, which the print flags may have followed; its repeats multiply the shift. */
	right = 0;
	if (command->definition->name[0] == '>') {
		right = 1;
	}
	width = editor->options.shiftwidth * (long)command->repeat;

	/* Changes each line's leading blanks. */
	for (number = command->first; number <= command->last; number++) {
		line = &editor->buffer.lines[number - 1];

		/* Measures the leading blanks in columns. */
		column = 0;
		for (index = 0; index < line->length; index++) {
			if (line->text[index] == ' ') {
				column++;
			} else if (line->text[index] == '\t') {
				column = column + (size_t)editor->options.tabstop - column % (size_t)editor->options.tabstop;
			} else {
				break;
			}
		}

		start = index;

		/* An empty line is left alone when shifting right; nothing is left of a line shifted left to the edge. */
		if (right && line->length == 0) {
			continue;
		}
		if (!right && column == 0) {
			continue;
		}

		/* The new indent. */
		if (right) {
			target = column + (size_t)width;
		} else if ((size_t)width >= column) {
			target = 0;
		} else {
			target = column - (size_t)width;
		}

		/* Builds the new leading blanks: tabs as far as they go, then spaces. */
		ex_string_init(&text);
		error = 0;
		column = 0;
		while (error == 0 && column + (size_t)editor->options.tabstop <= target) {
			error = ex_string_append(&text, "\t", 1);
			column += (size_t)editor->options.tabstop;
		}

		tabs = target - column;
		while (error == 0 && tabs > 0) {
			error = ex_string_append(&text, " ", 1);
			tabs--;
		}

		if (error == 0) {
			error = ex_string_append(&text, line->text + start, line->length - start);
		}
		if (error != 0) {
			ex_string_free(&text);
			ex_error(editor, "Out of memory");
			return -1;
		}

		/* Puts the new text in the line. */
		error = ex_line_replace(editor, number, text.data, text.length);
		ex_string_free(&text);
		if (error != 0) {
			return -1;
		}
	}

	/* The last line shifted is the current one. */
	ex_set_current(editor, command->last);

	/* Says how many lines were shifted when it was many. */
	report_count(editor, command->last - command->first + 1, "shifted");

	/* Succeeded. */
	return 0;
}

/* Runs a shell command, with the lines of a range as its input when there is a range: !. */
int
ex_cmd_bang(
	struct vi_editor *editor,
	struct ex_command *command)
{
	struct ex_string expanded;
	struct ex_string output;
	char input_path[PATH_MAX];
	char output_path[PATH_MAX];
	size_t first;
	size_t last;
	size_t line_count;
	size_t added;
	char *saved;
	int changed;
	int status;
	int descriptor;
	int error;
	int modified;

	/* Expands ! % and # in the command; a ! stands for the command run before. */
	ex_string_init(&expanded);
	error = expand_names(editor, command->argument, 1, &expanded, &changed);
	if (error != 0) {
		ex_string_free(&expanded);
		return -1;
	}

	/* A command that was changed by the expansion is shown as it will run. */
	if (changed) {
		ex_info(editor, "!%s", expanded.data);
	}

	/* Remembers it for the next !. */
	saved = strdup(expanded.data == NULL ? "" : expanded.data);
	if (saved == NULL) {
		ex_string_free(&expanded);
		ex_error(editor, "Out of memory");
		return -1;
	}

	free(editor->last_bang);
	editor->last_bang = saved;

	/* With no lines the command just runs. */
	if (command->address_count == 0) {
		modified = is_modified(editor);
		if (modified && editor->options.warn) {
			ex_info(editor, "[No write since last change]");
		}
		ex_flush(editor);
		status = run_shell(editor, expanded.data == NULL ? "" : expanded.data, NULL, NULL);
		ex_string_free(&expanded);
		if (status != 0) {
			ex_error(editor, "The command failed");
			return -1;
		}

		/* Succeeded. */
		return 0;
	}

	/* With lines, they go to the command and its output replaces them. */
	first = command->first;
	last = command->last;
	descriptor = make_temporary(input_path, sizeof(input_path));
	if (descriptor < 0) {
		ex_string_free(&expanded);
		ex_error(editor, "Cannot make a temporary file");
		return -1;
	}

	(void)close(descriptor);
	descriptor = make_temporary(output_path, sizeof(output_path));
	if (descriptor < 0) {
		(void)unlink(input_path);
		ex_string_free(&expanded);
		ex_error(editor, "Cannot make a temporary file");
		return -1;
	}

	(void)close(descriptor);
	error = write_range_to(editor, input_path, first, last, 0, 0);
	if (error != 0) {
		(void)unlink(input_path);
		(void)unlink(output_path);
		ex_string_free(&expanded);
		return -1;
	}

	ex_flush(editor);
	status = run_shell(editor, expanded.data == NULL ? "" : expanded.data, input_path, output_path);
	ex_string_free(&expanded);
	ex_string_init(&output);
	if (status != 0) {
		(void)unlink(input_path);
		(void)unlink(output_path);
		ex_error(editor, "The command failed");
		return -1;
	}

	error = read_text_file(editor, output_path, &output);
	(void)unlink(input_path);
	(void)unlink(output_path);
	if (error != 0) {
		ex_string_free(&output);
		return -1;
	}

	/* Puts the output in after the lines and removes the lines. */
	added = count_newlines(output.data == NULL ? "" : output.data, output.length);
	if (added > 0) {
		error = ex_lines_insert(editor, last, output.data, output.length);
		if (error != 0) {
			ex_string_free(&output);
			return -1;
		}
	}

	ex_string_free(&output);
	error = ex_lines_delete(editor, first, last);
	if (error != 0) {
		return -1;
	}

	/* The last line of the output is the current one. */
	line_count = ex_line_count(editor);
	set_text_current(editor, first + added - 1 < line_count ? first + added - 1 : line_count);

	/* Succeeded. */
	return 0;
}

/* Shows the lines after a line, a scroll's worth: CONTROL-D. */
int
ex_cmd_scroll(
	struct vi_editor *editor,
	struct ex_command *command)
{
	size_t line_count;
	size_t first;
	size_t last;
	size_t address;

	/* The lines after the addressed line, or after the current one. */
	address = command->last;
	if (command->address_count == 0) {
		address = ex_current_line(editor);
	}
	line_count = ex_line_count(editor);
	if (address >= line_count) {
		ex_error(editor, "Already at end of file");
		return -1;
	}

	/* Shows a scroll's worth of them. */
	first = address + 1;
	last = address + (size_t)editor->options.scroll;
	if (last > line_count) {
		last = line_count;
	}
	ex_print_lines(editor, first, last, 0);

	/* Succeeded. */
	return 0;
}

/* Goes on in visual mode: visual. */
int
ex_cmd_visual(
	struct vi_editor *editor,
	struct ex_command *command)
{
	int result;

	/* A file named is edited first. */
	if (command->argument[0] != '\0') {
		result = edit_file(editor, command->argument, command->bang, NULL);
		if (result != 0) {
			return -1;
		}
	}

	/* The visual command ends the open mode and draws the whole screen. */
	if (editor->open_mode) {
		editor->open_mode = 0;
		vi_screen_invalidate(editor);
	}

	/* Line mode hands over to the screen; the screen is already there otherwise. */
	if (editor->ex_mode) {
		editor->ex_visual = 1;
	}

	/* Succeeded. */
	return 0;
}

/* Makes a line the current one when only its address was typed. */
int
ex_cmd_goto(
	struct vi_editor *editor,
	struct ex_command *command)
{
	size_t line;
	size_t current;

	/* An empty buffer has no line to go to. */
	if (ex_line_count(editor) == 0) {
		ex_error(editor, "No lines in the buffer");
		return -1;
	}

	/* Goes to the line, remembering where it was; line 0 is the first line. */
	line = command->last;
	if (line == 0) {
		line = 1;
	}
	current = ex_current_line(editor);
	editor->previous_context = current;
	ex_set_current(editor, line);

	/* Line mode shows the line it went to. */
	if (editor->ex_mode) {
		ex_print_lines(editor, line, line, 0);
	}

	/* Succeeded. */
	return 0;
}

/* Reports a command that ex does not have yet. */
int
ex_cmd_unsupported(
	struct vi_editor *editor,
	struct ex_command *command)
{
	UNUSED_PARAMETER(command);

	/* Says so. */
	ex_error(editor, "Command not implemented");

	/* The command did not work. */
	return -1;
}

/* Changes the directory the editor works in: chdir and cd. */
int
ex_cmd_chdir(
	struct vi_editor *editor,
	struct ex_command *command)
{
	const char *directory;
	char *name;
	size_t length;
	int modified;
	int result;

	/* The directory is the argument, or the home directory. */
	name = command->argument;
	while (*name == ' ' || *name == '\t') {
		name++;
	}

	length = strlen(name);
	while (length > 0 && (name[length - 1] == ' ' || name[length - 1] == '\t')) {
		length--;
		name[length] = '\0';
	}

	directory = name;
	if (length == 0) {
		directory = getenv("HOME");
		if (directory == NULL || directory[0] == '\0') {
			ex_error(editor, "There is no home directory");
			return -1;
		}
	}

	/* Unwritten changes to a file with a relative name would be written to another place after the change. */
	modified = is_modified(editor);
	if (modified && !command->bang && editor->options.warn && editor->file_name != NULL && editor->file_name[0] != '/') {
		ex_error(editor, "No write since last change (use ! to override)");
		return -1;
	}

	/* Changes the directory. */
#ifdef _WIN32
	result = -1;
#else
	result = chdir(directory);
#endif
	if (result != 0) {
		ex_error(editor, "%s: %s", directory, strerror(errno));
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/* Runs the shell of the shell option for the user to type commands to: shell. */
int
ex_cmd_shell(
	struct vi_editor *editor,
	struct ex_command *command)
{
#ifdef _WIN32
	UNUSED_PARAMETER(command);

	/* A shell is not available here. */
	ex_error(editor, "The shell command is not available");
	return -1;
#else
	struct ex_string line;
	int status;
	int error;

	UNUSED_PARAMETER(command);

	/* Builds the command line: the shell alone, with no input from a script. */
	ex_string_init(&line);
	error = append_quoted(&line, editor->options.shell);
	if (error == 0 && editor->silent) {
		error = ex_string_append(&line, " < /dev/null", 12);
	}

	if (error != 0) {
		ex_string_free(&line);
		ex_error(editor, "Out of memory");
		return -1;
	}

	/* The screen goes to the shell, and comes back after it. */
	ex_flush(editor);
	if (!editor->ex_mode) {
		vi_terminal_leave(&editor->terminal);
	}

	status = system(line.data);
	ex_string_free(&line);
	if (!editor->ex_mode) {
		(void)vi_terminal_enter(&editor->terminal);
		vi_terminal_measure(&editor->terminal);
		vi_screen_invalidate(editor);
	}

	/* A shell that did not run is an error; its own status is not. */
	if (status == -1) {
		ex_error(editor, "The shell could not be run");
		return -1;
	}

	/* Succeeded. */
	return 0;
#endif
}

/* Stops the editor until the shell continues it: suspend and stop. */
int
ex_cmd_suspend(
	struct vi_editor *editor,
	struct ex_command *command)
{
#ifdef _WIN32
	UNUSED_PARAMETER(command);

	/* Not available here. */
	ex_error(editor, "The suspend command is not available");
	return -1;
#else
	int modified;
	int result;

	/* The autowrite option saves the changes first, unless the command is forced. */
	modified = is_modified(editor);
	if (!command->bang && editor->options.autowrite && modified && editor->file_name != NULL) {
		result = vi_file_write(editor, NULL, 0);
		if (result != 0) {
			ex_error(editor, "%s", editor->message);
			return -1;
		}
	}

	/* The screen editor gives its terminal back and draws again when it continues. */
	if (!editor->ex_mode) {
		vi_suspend(editor);
		return 0;
	}

	/* Line mode just stops with its whole process group. */
	ex_flush(editor);
	(void)kill(0, SIGTSTP);

	/* Succeeded: the editor runs again. */
	return 0;
#endif
}

/* Writes the version: version. */
int
ex_cmd_version(
	struct vi_editor *editor,
	struct ex_command *command)
{
	UNUSED_PARAMETER(command);

	/* One line of output. */
	ex_write_line(editor, "Version zedBSD ex 1.0", 21);

	/* Succeeded. */
	return 0;
}

/*
 * Runs the text of a buffer as ex commands: @buffer and *buffer.
 *
 * An @ or a * as the name stands for the buffer that was run last.
 */
int
ex_cmd_execute_buffer(
	struct vi_editor *editor,
	struct ex_command *command)
{
	const struct vi_register *buffer;
	char *name;
	char *text;
	int letter;
	int result;

	/* The buffer is named by one letter. */
	name = command->argument;
	while (*name == ' ' || *name == '\t') {
		name++;
	}

	letter = (unsigned char)name[0];
	if (letter == '\0') {
		ex_error(editor, "Usage: @ buffer");
		return -1;
	}

	/* @ and * run the buffer run last. */
	if (letter == '@' || letter == '*') {
		letter = editor->last_buffer;
		if (letter == 0) {
			ex_error(editor, "No previous buffer to execute");
			return -1;
		}
	}

	/* Only the named buffers hold text to run. */
	if (!((letter >= 'a' && letter <= 'z') || (letter >= 'A' && letter <= 'Z'))) {
		ex_error(editor, "The buffer name must be a letter");
		return -1;
	}

	if (letter >= 'A' && letter <= 'Z') {
		letter = letter - 'A' + 'a';
	}

	editor->last_buffer = letter;
	buffer = register_find(editor, letter);
	if (buffer->text == NULL || buffer->length == 0) {
		ex_error(editor, "The buffer %c is empty", letter);
		return -1;
	}

	/* Files and buffers that run each other stop at a depth. */
	if ((size_t)editor->source_depth >= EX_SOURCE_DEPTH_LIMIT) {
		ex_error(editor, "Buffers are nested too deeply");
		return -1;
	}

	/* Runs a copy, as the commands may change the buffer. */
	text = malloc(buffer->length + 1);
	if (text == NULL) {
		ex_error(editor, "Out of memory");
		return -1;
	}

	memcpy(text, buffer->text, buffer->length);
	text[buffer->length] = '\0';
	editor->source_depth++;
	result = ex_execute(editor, text, 1);
	editor->source_depth--;
	free(text);
	if (result != 0) {
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Edits in the one line of the open mode: open.
 *
 * The line addressed becomes the current one, and a pattern between
 * slashes puts the cursor at its first match in that line.
 */
int
ex_cmd_open(
	struct vi_editor *editor,
	struct ex_command *command)
{
	struct ex_regex regex;
	regmatch_t match[1];
	struct vi_line *line;
	const char *position;
	char *end;
	size_t length;
	int result;
	int found;

	/* A buffer without a line has nothing to open. */
	if (ex_line_count(editor) == 0) {
		ex_error(editor, "No lines in the buffer");
		return -1;
	}

	/* Goes to the line addressed. */
	if (command->address_count > 0 && command->last > 0) {
		ex_set_current(editor, command->last);
	}

	/* A pattern puts the cursor at the first match in the line. */
	position = command->argument;
	while (*position == ' ' || *position == '\t') {
		position++;
	}

	if (*position == '/') {
		position++;
		end = strrchr(command->argument, '/');
		length = strlen(position);
		if (end != NULL && end >= position) {
			length = (size_t)(end - position);
		}

		end = malloc(length + 1);
		if (end == NULL) {
			ex_error(editor, "Out of memory");
			return -1;
		}

		memcpy(end, position, length);
		end[length] = '\0';
		result = ex_use_pattern(editor, end, &regex);
		free(end);
		if (result != 0) {
			return -1;
		}

		line = &editor->buffer.lines[editor->cursor.line];
		found = ex_re_match(&regex, line->text, line->length, 0, match, 1);
		if (found == 0) {
			editor->cursor.offset = (size_t)match[0].rm_so;
			if (editor->cursor.offset > 0 && editor->cursor.offset >= line->length) {
				editor->cursor.offset = line->length - 1;
			}
		} else {
			ex_re_free(&regex);
			ex_error(editor, "Pattern not found");
			return -1;
		}

		ex_re_free(&regex);
	} else if (*position != '\0') {
		ex_error(editor, "Usage: open [/pattern/]");
		return -1;
	}

	/* The screen takes over, as the one line of the open mode. */
	vi_open_enter(editor);

	/* Succeeded. */
	return 0;
}

/* Tags are not supported: tag. */
int
ex_cmd_tag(
	struct vi_editor *editor,
	struct ex_command *command)
{
	UNUSED_PARAMETER(command);

	/* There is no tags file or ctags on this system yet. */
	ex_error(editor, "Tags are not supported");
	return -1;
}

/* Saves the buffer in a recovery file: preserve. */
int
ex_cmd_preserve(
	struct vi_editor *editor,
	struct ex_command *command)
{
	char path[PATH_MAX];
	int error;

	UNUSED_PARAMETER(command);

	/* Writes the recovery file. */
	error = vi_file_preserve(editor, path, sizeof(path));
	if (error != 0) {
		ex_error(editor, "Cannot preserve the file: %s", strerror(error));
		return -1;
	}

	/* Says so. */
	ex_info(editor, "File preserved.");

	/* Succeeded. */
	return 0;
}

/* Reads back the buffer of a file from its recovery file: recover. */
int
ex_cmd_recover(
	struct vi_editor *editor,
	struct ex_command *command)
{
	struct ex_string name;
	char *copy;
	char *old_name;
	int changed;
	int result;
	int error;

	/* Unwritten changes stop the command unless it is forced. */
	result = prepare_to_leave(editor, command->bang);
	if (result != 0) {
		return -1;
	}

	/* The file is named by the argument, or is the current one. */
	ex_string_init(&name);
	error = expand_names(editor, command->argument, 0, &name, &changed);
	if (error != 0) {
		ex_string_free(&name);
		return -1;
	}

	trim_blanks(name.data);
	if (name.length == 0) {
		if (editor->file_name == NULL) {
			ex_string_free(&name);
			ex_error(editor, "There is no file name");
			return -1;
		}

		error = ex_string_append(&name, editor->file_name, strlen(editor->file_name));
		if (error != 0) {
			ex_string_free(&name);
			ex_error(editor, "Out of memory");
			return -1;
		}
	}

	/* Replaces the buffer. */
	error = vi_file_recover_named(editor, name.data);
	if (error != 0) {
		ex_string_free(&name);
		ex_error(editor, "%s", editor->message);
		return -1;
	}

	/* The buffer is now the file that was named; the old name becomes the alternate file. */
	copy = strdup(name.data);
	ex_string_free(&name);
	if (copy == NULL) {
		ex_error(editor, "Out of memory");
		return -1;
	}

	old_name = editor->file_name;
	if (old_name != NULL && strcmp(old_name, copy) != 0) {
		free(editor->alternate_file);
		editor->alternate_file = old_name;
	} else {
		free(old_name);
	}

	editor->file_name = copy;
	ex_marks_clear(editor);
	editor->undo_forward = 0;
	if (editor->ex_mode) {
		ex_set_current(editor, ex_line_count(editor));
	}

	/* Tells what was recovered. */
	ex_info(editor, "%s", editor->message);

	/* Succeeded. */
	return 0;
}

/* Moves the marks and the global marks after lines were put in at an index. */
static int
adjust_after_insert(
	struct vi_editor *editor,
	size_t index,
	size_t count)
{
	unsigned char *grown;
	size_t mark;

	/* A mark below the new lines moves down. */
	for (mark = 0; mark < 26; mark++) {
		if (editor->mark_set[mark] && editor->marks[mark] > index) {
			editor->marks[mark] += count;
		}
	}

	/* The lines a global command still has to visit move too. */
	if (editor->global_marks != NULL) {
		grown = realloc(editor->global_marks, editor->global_length + count);
		if (grown == NULL) {
			return ENOMEM;
		}
		editor->global_marks = grown;
		memmove(grown + index + count, grown + index, editor->global_length - index);
		memset(grown + index, 0, count);
		editor->global_length += count;
		if (index < editor->global_hint) {
			editor->global_hint = index;
		}
	}

	/* Succeeded. */
	return 0;
}

/* Moves the marks and the global marks after lines were taken out at an index. */
static void
adjust_after_delete(
	struct vi_editor *editor,
	size_t index,
	size_t count)
{
	size_t mark;

	/* A mark on a removed line is gone; one below them moves up. */
	for (mark = 0; mark < 26; mark++) {
		if (!editor->mark_set[mark]) {
			continue;
		}
		if (editor->marks[mark] > index && editor->marks[mark] <= index + count) {
			editor->mark_set[mark] = 0;
		} else if (editor->marks[mark] > index + count) {
			editor->marks[mark] -= count;
		}
	}

	/* The lines a global command still has to visit move too. */
	if (editor->global_marks != NULL) {
		memmove(editor->global_marks + index, editor->global_marks + index + count, editor->global_length - index - count);
		editor->global_length -= count;
		if (index < editor->global_hint) {
			editor->global_hint = index;
		}
	}
}

/* Puts lines into the buffer at an index and moves the marks. */
static int
raw_insert(
	struct vi_editor *editor,
	size_t index,
	const char *text,
	size_t length,
	size_t count)
{
	int error;

	/* The buffer takes the lines. */
	error = vi_edit(editor, VI_CHANGE_INSERT_LINE, index, 0, text, length);
	if (error != 0) {
		return error;
	}

	/* The marks follow. */
	error = adjust_after_insert(editor, index, count);
	if (error != 0) {
		return error;
	}

	/* Succeeded. */
	return 0;
}

/* Takes lines out of the buffer at an index and moves the marks. */
static int
raw_delete(
	struct vi_editor *editor,
	size_t index,
	size_t count)
{
	int error;

	/* The buffer gives the lines up. */
	error = vi_edit(editor, VI_CHANGE_DELETE_LINE, index, 0, "", count);
	if (error != 0) {
		return error;
	}

	/* The marks follow. */
	adjust_after_delete(editor, index, count);

	/* Succeeded. */
	return 0;
}

/* Reports why an edit of the buffer failed. */
static void
report_edit_error(
	struct vi_editor *editor,
	int error)
{
	/* A file too large to edit has its own words. */
	if (error == EFBIG) {
		ex_error(editor, "The file would be too large");
		return;
	}

	/* Any other failure is told as the system words it. */
	ex_error(editor, "%s", strerror(error));
}

/* Counts the newlines in a text, which is the number of lines it holds. */
static size_t
count_newlines(
	const char *text,
	size_t length)
{
	size_t index;
	size_t count;

	/* Counts them. */
	count = 0;
	for (index = 0; index < length; index++) {
		if (text[index] == '\n') {
			count++;
		}
	}

	/* Reports the count. */
	return count;
}

/* Appends the lines from first to last, each with a newline, to a string. */
static int
collect_lines(
	struct vi_editor *editor,
	size_t first,
	size_t last,
	struct ex_string *out)
{
	const struct vi_line *line;
	size_t number;
	int error;

	/* Adds each line and its newline. */
	for (number = first; number <= last; number++) {
		line = &editor->buffer.lines[number - 1];
		error = ex_string_append(out, line->text, line->length);
		if (error != 0) {
			return error;
		}
		error = ex_string_append(out, "\n", 1);
		if (error != 0) {
			return error;
		}
	}

	/* Succeeded. */
	return 0;
}

/*
 * Keeps text in the buffer named by a letter, and in the unnamed buffer.
 *
 * A capital letter adds to the buffer of its lower-case letter; 0 names
 * only the unnamed buffer.
 */
static int
register_store(
	struct vi_editor *editor,
	int letter,
	const char *text,
	size_t length)
{
	struct vi_register *target;
	struct vi_register copy;
	char *grown;
	int index;

	/* Copies the text for the unnamed buffer. */
	copy.text = malloc(length + 1);
	if (copy.text == NULL) {
		return ENOMEM;
	}
	memcpy(copy.text, text, length);
	copy.text[length] = '\0';
	copy.length = length;
	copy.linewise = 1;
	free(editor->unnamed.text);
	editor->unnamed = copy;

	/* A named buffer is replaced, or for a capital letter added to. */
	if (letter >= 'a' && letter <= 'z') {
		target = &editor->named[letter - 'a'];
		free(target->text);
		target->text = malloc(length + 1);
		if (target->text == NULL) {
			target->length = 0;
			return ENOMEM;
		}

		memcpy(target->text, text, length);
		target->text[length] = '\0';
		target->length = length;
		target->linewise = 1;
	} else if (letter >= 'A' && letter <= 'Z') {
		index = letter - 'A';
		target = &editor->named[index];
		grown = realloc(target->text, target->length + length + 1);
		if (grown == NULL) {
			return ENOMEM;
		}
		memcpy(grown + target->length, text, length);
		target->text = grown;
		target->length += length;
		target->text[target->length] = '\0';
		target->linewise = 1;
	}

	/* Succeeded. */
	return 0;
}

/* Finds the buffer a letter names, or the unnamed one for no letter. */
static const struct vi_register *
register_find(
	struct vi_editor *editor,
	int letter)
{
	/* A letter names a buffer, in either case. */
	if (letter >= 'a' && letter <= 'z') {
		return &editor->named[letter - 'a'];
	}
	if (letter >= 'A' && letter <= 'Z') {
		return &editor->named[letter - 'A'];
	}

	/* No letter: the unnamed buffer. */
	return &editor->unnamed;
}

/* Says how many lines a command changed, when that is more than the report option. */
static void
report_count(
	struct vi_editor *editor,
	size_t count,
	const char *what)
{
	/* A few lines need no word. */
	if ((long)count <= editor->options.report) {
		return;
	}

	/* Says it. */
	ex_info(editor, "%lu lines %s", (unsigned long)count, what);
}

/* Reads the print flags that follow the destination of a copy or a move. */
static int
parse_flags(
	struct vi_editor *editor,
	struct ex_command *command,
	const char *text)
{
	/* Skips the blanks, then reads the flags. */
	while (*text == ' ' || *text == '\t') {
		text++;
	}
	while (*text == '#' || *text == 'p' || *text == 'l' || *text == '+' || *text == '-') {
		if (*text == '#') {
			command->print_flags |= EX_PRINT_NUMBER;
		} else if (*text == 'l') {
			command->print_flags |= EX_PRINT_LIST;
		} else if (*text == 'p') {
			command->print_flags |= EX_PRINT_PLAIN;
		} else if (*text == '+') {
			command->print_offset++;
		} else {
			command->print_offset--;
		}
		text++;
		while (*text == ' ' || *text == '\t') {
			text++;
		}
	}

	/* Anything else is not part of the command. */
	if (*text != '\0') {
		ex_error(editor, "Unexpected text after the address: %s", text);
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/* Adds a line's text as list shows it: tabs as ^I, other control bytes and backslashes in octal or doubled. */
static int
append_list_text(
	struct ex_string *out,
	const char *text,
	size_t length)
{
	char octal[8];
	size_t index;
	unsigned char byte;
	int error;

	/* Writes each byte as it is or as its escape. */
	for (index = 0; index < length; index++) {
		byte = (unsigned char)text[index];
		if (byte == '\t') {
			error = ex_string_append(out, "^I", 2);
		} else if (byte == '\\') {
			error = ex_string_append(out, "\\\\", 2);
		} else if (byte < 0x20 || byte == 0x7f) {
			(void)snprintf(octal, sizeof(octal), "\\%03o", (unsigned int)byte);
			error = ex_string_append(out, octal, strlen(octal));
		} else {
			error = ex_string_append(out, text + index, 1);
		}

		if (error != 0) {
			return error;
		}
	}

	/* Succeeded. */
	return 0;
}

/* Cuts the blanks and tabs off the end of a text. */
static void
trim_blanks(
	char *text)
{
	size_t length;

	/* Nothing to cut from no text. */
	if (text == NULL) {
		return;
	}

	/* Drops trailing blanks. */
	length = strlen(text);
	while (length > 0 && (text[length - 1] == ' ' || text[length - 1] == '\t')) {
		length--;
		text[length] = '\0';
	}
}

/*
 * Copies a text, replacing % with the name of the current file and # with
 * the name of the alternate file; a backslash before one of them keeps it.
 *
 * With allow_bang a ! is replaced by the command run before.  changed is
 * set when something was replaced.  Returns 0, or -1 after an error was
 * reported.
 */
static int
expand_names(
	struct vi_editor *editor,
	const char *text,
	int allow_bang,
	struct ex_string *out,
	int *changed)
{
	const char *replacement;
	int error;

	/* Walks the text. */
	*changed = 0;
	error = ex_string_append(out, "", 0);
	while (error == 0 && *text != '\0') {
		/* A backslash before one of the special characters makes it ordinary. */
		if (*text == '\\' && (text[1] == '%' || text[1] == '#' || (allow_bang && text[1] == '!'))) {
			error = ex_string_append(out, text + 1, 1);
			text += 2;
			continue;
		}

		/* Looks up what the character stands for. */
		replacement = NULL;
		if (*text == '%') {
			replacement = editor->file_name;
			if (replacement == NULL) {
				ex_error(editor, "There is no current file name");
				return -1;
			}
		} else if (*text == '#') {
			replacement = editor->alternate_file;
			if (replacement == NULL) {
				ex_error(editor, "There is no alternate file name");
				return -1;
			}
		} else if (allow_bang && *text == '!') {
			replacement = editor->last_bang;
			if (replacement == NULL) {
				ex_error(editor, "There is no previous command to replace the !");
				return -1;
			}
		}

		/* Puts in the replacement, or the character itself. */
		if (replacement != NULL) {
			error = ex_string_append(out, replacement, strlen(replacement));
			*changed = 1;
		} else {
			error = ex_string_append(out, text, 1);
		}

		text++;
	}

	if (error != 0) {
		ex_error(editor, "Out of memory");
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Runs a command with the shell of the shell option.
 *
 * The command may read from a file and write to a file instead of the
 * terminal.  In line mode of a script the standard input goes to
 * /dev/null so that the command cannot eat the script.  Returns 0 when
 * the command ran and exited with status 0, and another value otherwise.
 */
static int
run_shell(
	struct vi_editor *editor,
	const char *command,
	const char *input_path,
	const char *output_path)
{
#ifdef _WIN32
	UNUSED_PARAMETER(editor);
	UNUSED_PARAMETER(command);
	UNUSED_PARAMETER(input_path);
	UNUSED_PARAMETER(output_path);

	/* Shell commands are not available here. */
	return -1;
#else
	struct ex_string line;
	int status;
	int error;

	/* Builds the command line: the shell, -c, the command, and the redirections. */
	ex_string_init(&line);
	error = append_quoted(&line, editor->options.shell);
	if (error == 0) {
		error = ex_string_append(&line, " -c ", 4);
	}
	if (error == 0) {
		error = append_quoted(&line, command);
	}
	if (error == 0 && input_path != NULL) {
		error = ex_string_append(&line, " < ", 3);
		if (error == 0) {
			error = append_quoted(&line, input_path);
		}
	} else if (error == 0 && editor->silent) {
		error = ex_string_append(&line, " < /dev/null", 12);
	}

	if (error == 0 && output_path != NULL) {
		error = ex_string_append(&line, " > ", 3);
		if (error == 0) {
			error = append_quoted(&line, output_path);
		}
	}

	if (error != 0) {
		ex_string_free(&line);
		return -1;
	}

	/* The screen is given back to the shell while the command runs. */
	if (!editor->ex_mode) {
		vi_terminal_leave(&editor->terminal);
	}

	/* Runs it. */
	status = system(line.data);
	ex_string_free(&line);

	/* The screen is taken back and drawn again. */
	if (!editor->ex_mode) {
		(void)vi_terminal_enter(&editor->terminal);
		vi_terminal_measure(&editor->terminal);
		vi_screen_invalidate(editor);
	}

	/* A command that did not run or did not exit 0 is a failure. */
	if (status != 0) {
		return -1;
	}

	/* Succeeded. */
	return 0;
#endif
}

/* Adds a text in single quotes, so that the shell reads it as one word. */
static int
append_quoted(
	struct ex_string *out,
	const char *text)
{
	int error;

	/* The opening quote. */
	error = ex_string_append(out, "'", 1);
	if (error != 0) {
		return error;
	}

	/* A quote inside is closed, written escaped and opened again. */
	while (*text != '\0') {
		if (*text == '\'') {
			error = ex_string_append(out, "'\\''", 4);
		} else {
			error = ex_string_append(out, text, 1);
		}
		if (error != 0) {
			return error;
		}
		text++;
	}

	/* The closing quote. */
	error = ex_string_append(out, "'", 1);
	if (error != 0) {
		return error;
	}

	/* Succeeded. */
	return 0;
}

/* Makes a new temporary file and gives its descriptor and path. */
static int
make_temporary(
	char *path,
	size_t size)
{
#ifdef _WIN32
	UNUSED_PARAMETER(path);
	UNUSED_PARAMETER(size);

	/* Not available here. */
	return -1;
#else
	const char *directory;
	int length;
	int descriptor;

	/* The directory is TMPDIR, or /tmp. */
	directory = getenv("TMPDIR");
	if (directory == NULL || directory[0] == '\0') {
		directory = "/tmp";
	}

	/* Builds the template. */
	length = snprintf(path, size, "%s/ex.XXXXXX", directory);
	if (length < 0 || (size_t)length >= size) {
		return -1;
	}

	/* Makes the file. */
	descriptor = mkstemp(path);
	if (descriptor < 0) {
		return -1;
	}

	/* Succeeded: the file is open. */
	return descriptor;
#endif
}

/* Reads a whole file into a text, ending the last line with a newline if it lacks one. */
static int
read_text_file(
	struct vi_editor *editor,
	const char *path,
	struct ex_string *text)
{
	FILE *file;
	char block[4096];
	size_t count;
	int error;

	/* Opens the file. */
	file = fopen(path, "r");
	if (file == NULL) {
		ex_error(editor, "\"%s\": %s", path, strerror(errno));
		return -1;
	}

	/* Reads it block by block. */
	error = ex_string_append(text, "", 0);
	for (;;) {
		count = fread(block, 1, sizeof(block), file);
		if (count == 0) {
			break;
		}
		error = ex_string_append(text, block, count);
		if (error != 0) {
			break;
		}
		if (text->length > VI_FILE_SIZE_LIMIT) {
			error = EFBIG;
			break;
		}
	}

	(void)fclose(file);
	if (error != 0) {
		ex_error(editor, "\"%s\": the file is too large to read", path);
		return -1;
	}

	/* A last line without a newline gets one. */
	if (text->length > 0 && text->data[text->length - 1] != '\n') {
		error = ex_string_append(text, "\n", 1);
		if (error != 0) {
			ex_error(editor, "Out of memory");
			return -1;
		}
	}

	/* Succeeded. */
	return 0;
}

/* Runs a command and reads what it writes into a text. */
static int
read_shell_output(
	struct vi_editor *editor,
	const char *command,
	struct ex_string *text)
{
	char path[PATH_MAX];
	int descriptor;
	int status;
	int error;

	/* The output goes to a temporary file. */
	descriptor = make_temporary(path, sizeof(path));
	if (descriptor < 0) {
		ex_error(editor, "Cannot make a temporary file");
		return -1;
	}

#ifndef _WIN32
	(void)close(descriptor);
#endif

	/* Runs the command. */
	ex_flush(editor);
	status = run_shell(editor, command, NULL, path);
	if (status != 0) {
#ifndef _WIN32
		(void)unlink(path);
#endif
		ex_error(editor, "The command failed");
		return -1;
	}

	/* Reads the output and removes the file. */
	error = read_text_file(editor, path, text);
#ifndef _WIN32
	(void)unlink(path);
#endif
	if (error != 0) {
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Writes the lines from first to last to a file, adding to it when asked.
 *
 * Returns 0, or -1 after an error was reported.  The count of lines and
 * bytes is not told; the caller knows it.
 */
static int
write_range_to(
	struct vi_editor *editor,
	const char *path,
	size_t first,
	size_t last,
	int append,
	int own_name)
{
	FILE *file;
	const struct vi_line *line;
	size_t number;
	int error;

	UNUSED_PARAMETER(own_name);

	/* Opens the file for writing or adding. */
	file = fopen(path, append ? "a" : "w");
	if (file == NULL) {
		ex_error(editor, "\"%s\": %s", path, strerror(errno));
		return -1;
	}

	/* Writes each line and its newline. */
	error = 0;
	for (number = first; number >= 1 && number <= last; number++) {
		line = &editor->buffer.lines[number - 1];
		if (line->length > 0 && fwrite(line->text, 1, line->length, file) != line->length) {
			error = errno;
			break;
		}

		if (fputc('\n', file) == EOF) {
			error = errno;
			break;
		}
	}

	/* The file must close cleanly for the write to count. */
	if (fclose(file) != 0 && error == 0) {
		error = errno;
	}
	if (error != 0) {
		ex_error(editor, "\"%s\": write failed: %s", path, strerror(error));
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Does the work of write, wq and xit: writes a range to the file, adds to
 * it, or pipes it to a command.
 *
 * With only_if_modified (xit) an unchanged buffer is not written.  Returns
 * 0, or -1 after an error was reported.
 */
static int
write_common(
	struct vi_editor *editor,
	struct ex_command *command,
	int only_if_modified)
{
	struct ex_string name;
	const char *argument;
	const char *path;
	size_t line_count;
	size_t chars;
	size_t number;
	size_t first;
	size_t last;
	int whole;
	int own;
	int append;
	int force;
	int changed;
	int modified;
	int result;
	int error;

	/* Reads the argument: a command after !, >> to add to a file, or a name. */
	argument = command->argument;
	while (*argument == ' ' || *argument == '\t') {
		argument++;
	}
	first = command->first;
	last = command->last;
	line_count = ex_line_count(editor);
	force = command->bang;

	/* The lines go to a command. */
	if (*argument == '!') {
		ex_string_init(&name);
		error = expand_names(editor, argument + 1, 1, &name, &changed);
		if (error != 0) {
			ex_string_free(&name);
			return -1;
		}

		result = pipe_range(editor, name.data == NULL ? "" : name.data, first, last);
		ex_string_free(&name);
		if (result != 0) {
			return -1;
		}
		return 0;
	}

	/* >> adds to the file. */
	append = 0;
	if (argument[0] == '>' && argument[1] == '>') {
		append = 1;
		argument += 2;
		while (*argument == ' ' || *argument == '\t') {
			argument++;
		}
	}

	/* An unchanged buffer need not be written by xit, unless a name or a range was given. */
	modified = is_modified(editor);
	if (only_if_modified && !modified && *argument == '\0' && command->address_count == 0) {
		return 0;
	}

	/* The file's name: the one typed, or the current file's. */
	ex_string_init(&name);
	if (*argument == '\0') {
		if (editor->file_name == NULL) {
			ex_error(editor, "There is no file name to write to");
			return -1;
		}

		error = ex_string_append(&name, editor->file_name, strlen(editor->file_name));
	} else {
		error = expand_names(editor, argument, 0, &name, &changed);
		if (error != 0) {
			ex_string_free(&name);
			return -1;
		}

		trim_blanks(name.data);
	}

	if (error != 0) {
		ex_string_free(&name);
		ex_error(editor, "Out of memory");
		return -1;
	}

	path = name.data;
	own = 0;
	if (editor->file_name != NULL && strcmp(path, editor->file_name) == 0) {
		own = 1;
	}

	/* The readonly option protects the file being edited. */
	if (own && editor->options.readonly && !force) {
		ex_string_free(&name);
		ex_error(editor, "The file is read-only (use ! to override)");
		return -1;
	}

	/* Part of the file does not take the place of the file. */
	whole = 0;
	if (line_count == 0 || (first <= 1 && last >= line_count)) {
		whole = 1;
	}
	if (own && !whole && !append && !force) {
		ex_string_free(&name);
		ex_error(editor, "Use ! to write a part of the file over the file");
		return -1;
	}

	/* Another file that exists is not replaced without a bang. */
	if (!own && !append && !force && !editor->options.writeany) {
		if (access(path, F_OK) == 0) {
			ex_error(editor, "\"%s\": the file exists (use ! to override)", path);
			ex_string_free(&name);
			return -1;
		}
	}

	/* The whole buffer goes through the careful writer that replaces a file in one step. */
	if (whole && !append && line_count > 0) {
		result = vi_file_write(editor, path, force || editor->options.writeany);
		if (result != 0) {
			ex_error(editor, "%s", editor->message);
			ex_string_free(&name);
			return -1;
		}

		chars = editor->buffer.bytes;
		ex_info(editor, "\"%s\" %lu lines, %lu characters", path, (unsigned long)line_count, (unsigned long)chars);
		ex_string_free(&name);
		return 0;
	}

	/* A part, an addition or an empty buffer is written directly. */
	if (line_count == 0) {
		first = 1;
		last = 0;
	}

	result = write_range_to(editor, path, first, last, append, own);
	if (result != 0) {
		ex_string_free(&name);
		return -1;
	}

	/* Counts what was written. */
	chars = 0;
	if (line_count > 0) {
		for (number = first; number >= 1 && number <= last; number++) {
			chars += editor->buffer.lines[number - 1].length + 1;
		}
	}

	/* The whole buffer written to its own file makes it unchanged; a buffer without a name takes this one. */
	if (whole && !append) {
		if (editor->file_name == NULL) {
			editor->file_name = strdup(path);
			own = 1;
		}

		if (own) {
			vi_undo_mark_saved(editor);
		}
	}

	ex_info(editor, "\"%s\" %lu lines, %lu characters", path, (unsigned long)(line_count == 0 ? 0 : last - first + 1), (unsigned long)chars);
	ex_string_free(&name);

	/* Succeeded. */
	return 0;
}

/* Sends the lines of a range to a command, which writes to the terminal. */
static int
pipe_range(
	struct vi_editor *editor,
	const char *shell_command,
	size_t first,
	size_t last)
{
	char input_path[PATH_MAX];
	int descriptor;
	int status;
	int error;

	/* The lines go to a temporary file the command reads. */
	descriptor = make_temporary(input_path, sizeof(input_path));
	if (descriptor < 0) {
		ex_error(editor, "Cannot make a temporary file");
		return -1;
	}

#ifndef _WIN32
	(void)close(descriptor);
#endif
	if (first == 0) {
		first = 1;
	}
	error = write_range_to(editor, input_path, first, last, 0, 0);
	if (error != 0) {
#ifndef _WIN32
		(void)unlink(input_path);
#endif
		return -1;
	}

	/* Runs the command. */
	ex_flush(editor);
	status = run_shell(editor, shell_command, input_path, NULL);
#ifndef _WIN32
	(void)unlink(input_path);
#endif
	if (status != 0) {
		ex_error(editor, "The command failed");
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/* Tells whether the buffer was changed since it was read or written. */
static int
is_modified(
	struct vi_editor *editor)
{
	int modified;

	/* Asks the history of changes. */
	modified = vi_undo_modified(editor);

	/* Reports it. */
	return modified;
}

/*
 * Deals with unwritten changes before another file is edited: writes
 * them when autowrite is set, and refuses otherwise unless forced.
 */
static int
prepare_to_leave(
	struct vi_editor *editor,
	int force)
{
	int modified;
	int result;

	/* Nothing is lost when the buffer is unchanged or the loss was asked for. */
	modified = is_modified(editor);
	if (!modified || force) {
		return 0;
	}

	/* The autowrite option saves the changes first. */
	if (editor->options.autowrite && editor->file_name != NULL) {
		result = vi_file_write(editor, NULL, 0);
		if (result != 0) {
			ex_error(editor, "%s", editor->message);
			return -1;
		}

		return 0;
	}

	/* Otherwise the changes stop the command. */
	ex_error(editor, "No write since last change (use ! to override)");

	/* The command did not run. */
	return -1;
}

/*
 * Edits a file in place of the buffer: the named one, or the current one
 * read again when no name is given.
 *
 * The command initial, when there is one, runs once the file is read.
 * Returns 0, or -1 after an error was reported.
 */
static int
edit_file(
	struct vi_editor *editor,
	const char *name,
	int force,
	const char *initial)
{
	char *copy;
	char *old_name;
	int result;
	int error;

	/* The changes must be dealt with before the file is left. */
	result = prepare_to_leave(editor, force);
	if (result != 0) {
		return -1;
	}

	/* Without a name the current file is read again. */
	if (name == NULL) {
		name = editor->file_name;
		if (name == NULL) {
			ex_error(editor, "There is no file name");
			return -1;
		}
	}

	/* Keeps a copy of the name, as the buffer's name may be the one given. */
	copy = strdup(name);
	if (copy == NULL) {
		ex_error(editor, "Out of memory");
		return -1;
	}

	/* Reads the file; a failure leaves the buffer as it was. */
	error = vi_file_load(editor, copy);
	if (error != 0) {
		ex_error(editor, "%s", editor->message);
		free(copy);
		return -1;
	}

	/* The old name becomes the alternate file when the name changed. */
	old_name = editor->file_name;
	if (old_name != NULL && strcmp(old_name, copy) != 0) {
		free(editor->alternate_file);
		editor->alternate_file = old_name;
	} else {
		free(old_name);
	}

	editor->file_name = copy;
	ex_marks_clear(editor);
	editor->undo_forward = 0;

	/* Line mode starts on the last line of the file. */
	if (editor->ex_mode) {
		ex_set_current(editor, ex_line_count(editor));
	}

	/* Tells what was read. */
	ex_info(editor, "%s", editor->message);

	/* Runs the command that came with the name. */
	if (initial != NULL) {
		result = ex_execute(editor, initial, 1);
		if (result != 0) {
			return -1;
		}
	}

	/* Succeeded. */
	return 0;
}

/* Makes a new list of files from the names in a text separated by blanks. */
static int
replace_args(
	struct vi_editor *editor,
	const char *text)
{
	char **names;
	size_t count;
	size_t capacity;
	size_t length;
	const char *start;
	int error;

	/* Cuts the text into names. */
	names = NULL;
	count = 0;
	capacity = 0;
	error = 0;
	while (error == 0 && text != NULL && *text != '\0') {
		while (*text == ' ' || *text == '\t') {
			text++;
		}
		if (*text == '\0') {
			break;
		}
		start = text;
		while (*text != '\0' && *text != ' ' && *text != '\t') {
			text++;
		}
		length = (size_t)(text - start);

		if (count == capacity) {
			capacity = capacity == 0 ? 8 : capacity * 2;
			names = realloc(names, capacity * sizeof(*names));
			if (names == NULL) {
				return ENOMEM;
			}
		}

		names[count] = malloc(length + 1);
		if (names[count] == NULL) {
			error = ENOMEM;
			break;
		}

		memcpy(names[count], start, length);
		names[count][length] = '\0';
		count++;
	}

	/* Takes the names as the list. */
	if (error == 0) {
		error = ex_args_set(editor, count, names);
	}
	while (count > 0) {
		count--;
		free(names[count]);
	}

	free(names);

	/* Reports whether the list was made. */
	if (error != 0) {
		return error;
	}

	/* Succeeded. */
	return 0;
}

/* Makes a line the current one, or leaves the cursor alone in an empty buffer. */
static void
set_text_current(
	struct vi_editor *editor,
	size_t line)
{
	/* Delegates to the common routine. */
	ex_set_current(editor, line);
}
