/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the zedBSD ed userland command.
 */

#include "userland/base/common/command.h"
#include "userland/base/common/multibyte.h"
#include "userland/base/ed/editor.h"

#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <regex.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>

static void usage(void);
static int read_file_at(struct ed_editor *editor, const char *path, size_t after_line);
static void print_byte_count(const struct ed_editor *editor, size_t bytes);
static int editor_loop(struct ed_editor *editor, struct ed_input *input);
static int parse_suffix(const char *cursor, char *suffix);
static int execute_command(struct ed_editor *editor, struct ed_input *input, char *line, int *quit);
static void editor_report_error(struct ed_editor *editor);
static int read_input_lines(struct ed_editor *editor, struct ed_input *input, size_t after_line);
static int print_line_escaped(const char *text, size_t length);
static int print_line_number(const struct ed_editor *editor, const struct ed_range *range);
static int join_lines(struct ed_editor *editor, size_t first, size_t last);
static int global_print(struct ed_editor *editor, const char *command);
static int global_command(struct ed_editor *editor, struct ed_input *input, struct ed_range range, const char *command, int invert);
static int write_file(struct ed_editor *editor, const char *path, size_t first, size_t last);

/*
 * Records an error message on editor and returns -1.
 */
int
ed_editor_fail(
	struct ed_editor *editor,
	const char *message)
{
	/* Falls back to a generic message when none was supplied. */
	if (message == NULL)
		message = "invalid command";

	snprintf(editor->last_error, sizeof(editor->last_error), "%s", message);

	/* Reports command failure. */
	return -1;
}

/*
 * Reads the next line from input (either a FILE stream or an in-memory string).
 */
long
ed_input_line(
	struct ed_input *input,
	char **line,
	size_t *capacity)
{
	const char *start;
	const char *newline;
	size_t length;
	char *grown;

	/* Reads from a FILE stream using command_read_line so NUL bytes survive. */
	if (input->stream != NULL)
		return command_read_line(input->stream, line, capacity);

	/* Returns EOF when an in-memory command list has been exhausted. */
	if (input->text == NULL || input->text[input->offset] == '\0')
		return 0;

	/* Measures up to and including the next newline in the in-memory string. */
	start = input->text + input->offset;
	newline = strchr(start, '\n');
	if (newline != NULL)
		length = (size_t)(newline - start) + 1;
	else
		length = strlen(start);

	/* Grows the caller's line buffer if the next line does not fit. */
	if (length + 1 > *capacity) {
		grown = realloc(*line, length + 1);
		if (grown == NULL)
			return -1;
		*line = grown;
		*capacity = length + 1;
	}

	/* Copies the line into *line and advances the input offset. */
	memcpy(*line, start, length);
	(*line)[length] = '\0';
	input->offset += length;

	/* Reports the number of bytes read. */
	return (long)length;
}

/*
 * Saves a copy of the current buffer and marks for undo.
 */
int
ed_editor_snapshot(
	struct ed_editor *editor)
{
	struct ed_buffer snapshot;

	ed_buffer_init(&snapshot);

	/* Copies the buffer; reports out of memory on allocation failure. */
	if (ed_buffer_copy(&snapshot, &editor->buffer) != 0)
		return ed_editor_fail(editor, "out of memory");
	ed_buffer_move(&editor->undo, &snapshot);
	memcpy(editor->undo_marks, editor->marks, sizeof(editor->undo_marks));
	editor->have_undo = 1;

	/* Reports successful completion. */
	return 0;
}

/*
 * Prints lines in the inclusive 1-based range [first, last] in mode p, n, or l.
 */
int
ed_print_lines(
	struct ed_editor *editor,
	size_t first,
	size_t last,
	char mode)
{
	size_t line_no;
	size_t written;
	int status;

	/* Refuses an empty buffer or an invalid 1-based range. */
	if (editor->buffer.count == 0 || first == 0 || first > last ||
	    last > editor->buffer.count) {
		errno = EINVAL;
		return ed_editor_fail(editor, "invalid address");
	}

	/* Prints each line according to the requested format. */
	for (line_no = first; line_no <= last; line_no++) {
		if (mode == 'l') {
			if (print_line_escaped(editor->buffer.lines[line_no - 1].text,
					       editor->buffer.lines[line_no - 1].length) != 0)
				return -1;
		} else {
			if (mode == 'n') {
				status = printf("%zu\t", line_no);
				if (status < 0)
					return -1;
			}
			if (editor->buffer.lines[line_no - 1].length != 0) {
				written = fwrite(editor->buffer.lines[line_no - 1].text,
						 1,
						 editor->buffer.lines[line_no - 1].length,
						 stdout);
				if (written != editor->buffer.lines[line_no - 1].length)
					return -1;
			}
			status = fputc('\n', stdout);
			if (status == EOF)
				return -1;
		}
	}

	editor->buffer.current = last;

	/* Succeeded: the addressed lines were written. */
	return 0;
}

/*
 * Runs the ed command.
 */
int
main(
	int argc,
	char **argv)
{
	struct ed_editor editor;
	struct ed_input input;
	const char *initial;
	int index;
	int status;

	/* Characters are those of the locale of the environment. */
	(void)setlocale(LC_ALL, "");

	initial = NULL;
	index = 1;

	memset(&editor, 0, sizeof(editor));
	ed_buffer_init(&editor.buffer);
	ed_buffer_init(&editor.undo);

	/* Process each remaining command-line operand. */
	while (index < argc && argv[index][0] == '-') {
		/* Stops option parsing at --. */
		if (strcmp(argv[index], "--") == 0) {
			index++;
			break;
		}

		/* Handles -s, -, and -p options. */
		if (strcmp(argv[index], "-s") == 0 ||
		    strcmp(argv[index], "-") == 0) {
			editor.silent = 1;
			index++;
		} else if (strcmp(argv[index], "-p") == 0 && index + 1 < argc) {
			editor.prompt = argv[index + 1];
			editor.prompt_enabled = 1;
			index += 2;
		} else {
			usage();

			/* Reports operation failure. */
			return 2;
		}
	}

	/* Validates the command-line arguments. */
	if (index < argc)
		initial = argv[index++];

	/* Rejects unexpected extra operands. */
	if (index != argc) {
		usage();

		/* Reports operation failure. */
		return 2;
	}

	/* Loads the initial file when one was specified on the command line. */
	if (initial != NULL) {
		editor.filename = strdup(initial);

		/* Fails startup when the initial file cannot be read. */
		if (editor.filename == NULL ||
		    read_file_at(&editor, initial, 0) != 0) {
			fprintf(stderr, "ed: %s: %s\n", initial,
				strerror(errno));
			ed_buffer_free(&editor.buffer);
			free(editor.filename);

			/* Reports operation failure. */
			return 1;
		}
		editor.modified = 0;
	}

	memset(&input, 0, sizeof(input));
	input.stream = stdin;
	status = editor_loop(&editor, &input);

	/* Releases the remembered regular expression and replacement string. */
	if (editor.pattern_valid)
		regfree(&editor.pattern);
	free(editor.last_replacement);

	ed_buffer_free(&editor.buffer);
	ed_buffer_free(&editor.undo);
	free(editor.filename);

	/* Writes out standard output, reporting a write failure. */
	status = command_finish_output(status);
	if (status != 0)
		return status;

	/* Succeeded: the editor finished without error. */
	return 0;
}

/* Prints command-line usage to stderr. */
static void
usage(
	void)
{
	fprintf(stderr, "usage: ed [-s] [-p string] [file]\n");
}

/* Reads path into the buffer after 1-based line after_line. */
static int
read_file_at(
	struct ed_editor *editor,
	const char *path,
	size_t after_line)
{
	FILE *stream;
	char *line;
	size_t capacity;
	size_t bytes;
	long length;
	int status;
	int read_error;
	int closed;

	stream = fopen(path, "r");
	line = NULL;
	capacity = 0;
	bytes = 0;
	status = 0;

	/* Fails when the file cannot be opened. */
	if (stream == NULL)
		return ed_editor_fail(editor, strerror(errno));

	/* Reads and inserts each line while preserving embedded NUL bytes. */
	while ((length = command_read_line(stream, &line, &capacity)) > 0) {
		/* Counts what the file holds, its newlines included. */
		bytes += (size_t)length;

		/* Strips the trailing newline before storing the line. */
		if (line[length - 1] == '\n')
			line[--length] = '\0';

		/* Inserts the line with its exact byte length, preserving NULs. */
		if (ed_buffer_insert(&editor->buffer, after_line++, line, (size_t)length) != 0) {
			status = -1;
			break;
		}

		/* The line stays in the buffer also when a later one fails. */
		editor->modified = 1;
	}

	/* A line that cannot be read fails the whole read. */
	read_error = ferror(stream);
	if (length < 0 || read_error != 0)
		status = -1;

	/* Closes the stream after a failure too, so that it is not lost. */
	closed = fclose(stream);
	if (closed != 0)
		status = -1;
	free(line);

	/* Reports the size of a file that was read to its end. */
	if (status == 0)
		print_byte_count(editor, bytes);
	else if (editor->last_error[0] == '\0')
		(void)ed_editor_fail(editor, strerror(errno));

	/* Returns the computed result. */
	return status;
}

/* Writes the number of bytes read or written, unless -s was given. */
static void
print_byte_count(
	const struct ed_editor *editor,
	size_t bytes)
{
	/* With -s nothing is reported. */
	if (editor->silent)
		return;

	printf("%zu\n", bytes);
}

/* Runs the main command read-eval loop. */
static int
editor_loop(
	struct ed_editor *editor,
	struct ed_input *input)
{
	char *line;
	size_t capacity;
	long length;
	int quit;

	line = NULL;
	capacity = 0;
	quit = 0;

	/* Reads and executes command lines until quit or end of input. */
	while (!quit) {
		/* Writes the command prompt when enabled. */
		if (editor->prompt_enabled && editor->prompt != NULL) {
			fputs(editor->prompt, stdout);
			fflush(stdout);
		}
		length = ed_input_line(input, &line, &capacity);

		/* Stops on EOF or read error. */
		if (length <= 0)
			break;

		/* Strips the trailing newline from the command line. */
		if (line[length - 1] == '\n')
			line[--length] = '\0';

		/* Executes the command and reports any failure. */
		if (execute_command(editor, input, line, &quit) != 0) {
			if (editor->last_error[0] == '\0')
				(void)ed_editor_fail(editor, strerror(errno));
			editor_report_error(editor);
		}
	}
	free(line);

	/* Reports a stream read error if the loop exited with length < 0. */
	if (length < 0) {
		(void)ed_editor_fail(editor, strerror(errno));
		editor_report_error(editor);
	}

	/* Returns 1 if any command error occurred during the session. */
	return editor->error ? 1 : 0;
}

/* Parses an optional p, l, or n print suffix and rejects any trailing garbage. */
static int
parse_suffix(
	const char *cursor,
	char *suffix)
{
	*suffix = '\0';

	/* Skips blanks before an optional single p, l, or n suffix. */
	while (*cursor == ' ' || *cursor == '\t')
		cursor++;
	if (*cursor == 'p' || *cursor == 'l' || *cursor == 'n') {
		*suffix = *cursor++;
		while (*cursor == ' ' || *cursor == '\t')
			cursor++;
	}

	/* Rejects unexpected trailing characters. */
	if (*cursor != '\0') {
		errno = EINVAL;
		return -1;
	}

	/* Succeeded: suffix parsed cleanly. */
	return 0;
}

/* Executes one parsed command line. */
static int
execute_command(
	struct ed_editor *editor,
	struct ed_input *input,
	char *line,
	int *quit)
{
	int result;
	size_t after_line;
	const char *path;
	struct ed_buffer previous;
	unsigned long saved_marks[26];
	unsigned char mark_ch;
	size_t first;
	size_t last;
	size_t dest;
	char *name;
	const char *cursor;
	struct ed_range range;
	char command;
	char suffix;
	int parsed_dest;

	cursor = line;

	/* Parses any optional leading address range. */
	if (ed_parse_range(editor, &cursor, &range) != 0)
		return -1;

	/* Empty line without address prints .+1; addressed line with no command prints range.last. */
	if (*cursor == '\0') {
		if (!range.addressed) {
			if (editor->buffer.current == 0 ||
			    editor->buffer.current >= editor->buffer.count) {
				errno = EINVAL;
				return ed_editor_fail(editor, "invalid address");
			}
			return ed_print_lines(editor,
					      editor->buffer.current + 1,
					      editor->buffer.current + 1,
					      'p');
		}
		if (range.last == 0) {
			errno = EINVAL;
			return ed_editor_fail(editor, "invalid address");
		}
		return ed_print_lines(editor, range.last, range.last, 'p');
	}

	/* Takes the command letter. */
	command = *cursor++;

	/* Refuses wq, which would be read as a write to a file named q. */
	if (command == 'w' && *cursor == 'q') {
		errno = EINVAL;
		return ed_editor_fail(editor, "invalid command");
	}

	/* Skips spaces before arguments for commands that take filenames or shell commands. */
	if (strchr("frweE!", command) != NULL) {
		while (*cursor == ' ' || *cursor == '\t')
			cursor++;
	}

	/* Address 0 is accepted only by a, i, c, r, m, t, and =. */
	if (range.addressed && range.first == 0 &&
	    strchr("aicrmt=", command) == NULL) {
		errno = EINVAL;
		return ed_editor_fail(editor, "invalid address");
	}

	/* Rejects unaddressed commands that require a non-empty buffer. */
	if (!range.addressed && editor->buffer.current == 0 &&
	    strchr("aiQqHhPfrweE=u", command) == NULL) {
		errno = EINVAL;
		return ed_editor_fail(editor, "invalid address");
	}

	suffix = '\0';

	/* Dispatches the command letter. */
	switch (command) {
	case 'a':
		if (parse_suffix(cursor, &suffix) != 0)
			return ed_editor_fail(editor, "invalid suffix");
		after_line = range.addressed ? range.last : editor->buffer.current;
		if (ed_editor_snapshot(editor) != 0)
			return -1;
		if (range.addressed && range.last > 0)
			editor->buffer.current = range.last;
		if (read_input_lines(editor, input, after_line) != 0)
			return ed_editor_fail(editor, strerror(errno));
		if (suffix != '\0' && editor->buffer.current != 0)
			return ed_print_lines(editor, editor->buffer.current,
					      editor->buffer.current, suffix);
		return 0;
	case 'i':
		if (parse_suffix(cursor, &suffix) != 0)
			return ed_editor_fail(editor, "invalid suffix");
		if (range.addressed)
			after_line = range.first == 0 ? 0 : range.first - 1;
		else
			after_line = editor->buffer.current == 0 ? 0 : editor->buffer.current - 1;
		if (ed_editor_snapshot(editor) != 0)
			return -1;
		if (range.addressed && range.first > 0)
			editor->buffer.current = range.first;
		if (read_input_lines(editor, input, after_line) != 0)
			return ed_editor_fail(editor, strerror(errno));
		if (suffix != '\0' && editor->buffer.current != 0)
			return ed_print_lines(editor, editor->buffer.current,
					      editor->buffer.current, suffix);
		return 0;
	case 'c':
		if (parse_suffix(cursor, &suffix) != 0)
			return ed_editor_fail(editor, "invalid suffix");
		first = range.addressed ? (range.first == 0 ? 1 : range.first) : editor->buffer.current;
		last = range.addressed ? (range.last == 0 ? 1 : range.last) : editor->buffer.current;

		/* When the buffer is empty, c inserts at position 0. */
		if (editor->buffer.count == 0) {
			if (ed_editor_snapshot(editor) != 0)
				return -1;
			if (read_input_lines(editor, input, 0) != 0)
				return ed_editor_fail(editor, strerror(errno));
			if (suffix != '\0' && editor->buffer.current != 0)
				return ed_print_lines(editor, editor->buffer.current,
						      editor->buffer.current, suffix);
			return 0;
		}
		if (ed_editor_snapshot(editor) != 0 ||
		    ed_buffer_delete(&editor->buffer, first, last) != 0)
			return ed_editor_fail(editor, "invalid address");
		editor->modified = 1;
		if (read_input_lines(editor, input, first - 1) != 0)
			return ed_editor_fail(editor, strerror(errno));
		if (suffix != '\0' && editor->buffer.current != 0)
			return ed_print_lines(editor, editor->buffer.current,
					      editor->buffer.current, suffix);
		return 0;
	case 'd':
		if (parse_suffix(cursor, &suffix) != 0)
			return ed_editor_fail(editor, "invalid suffix");
		if (ed_editor_snapshot(editor) != 0 ||
		    ed_buffer_delete(&editor->buffer, range.first, range.last) != 0)
			return ed_editor_fail(editor, "invalid address");
		editor->modified = 1;
		if (suffix != '\0' && editor->buffer.current != 0)
			return ed_print_lines(editor, editor->buffer.current,
					      editor->buffer.current, suffix);
		return 0;
	case 'j':
		if (parse_suffix(cursor, &suffix) != 0)
			return ed_editor_fail(editor, "invalid suffix");
		if (range.addressed && range.count == 1) {
			if (suffix != '\0')
				return ed_print_lines(editor, editor->buffer.current,
						      editor->buffer.current, suffix);
			return 0;
		}
		if (!range.addressed) {
			if (editor->buffer.current == 0 ||
			    editor->buffer.current >= editor->buffer.count) {
				errno = EINVAL;
				return ed_editor_fail(editor, "invalid address");
			}
			first = editor->buffer.current;
			last = editor->buffer.current + 1;
		} else {
			first = range.first;
			last = range.last;
		}
		if (join_lines(editor, first, last) != 0)
			return -1;
		if (suffix != '\0')
			return ed_print_lines(editor, editor->buffer.current,
					      editor->buffer.current, suffix);
		return 0;
	case 'k':
		mark_ch = (unsigned char)*cursor;
		if (mark_ch < 'a' || mark_ch > 'z') {
			errno = EINVAL;
			return ed_editor_fail(editor, "invalid mark");
		}
		cursor++;
		if (parse_suffix(cursor, &suffix) != 0)
			return ed_editor_fail(editor, "invalid suffix");
		first = range.addressed ? range.last : editor->buffer.current;
		if (first == 0 || first > editor->buffer.count) {
			errno = EINVAL;
			return ed_editor_fail(editor, "invalid address");
		}
		editor->marks[mark_ch - 'a'] = editor->buffer.lines[first - 1].id;
		if (suffix != '\0')
			return ed_print_lines(editor, editor->buffer.current,
					      editor->buffer.current, suffix);
		return 0;
	case 'm':
		parsed_dest = ed_parse_address(editor, &cursor, &dest);
		if (parsed_dest < 0)
			return -1;
		if (parsed_dest == 0)
			dest = editor->buffer.current;
		if (parse_suffix(cursor, &suffix) != 0)
			return ed_editor_fail(editor, "invalid suffix");
		if (range.first == 0 || (dest >= range.first && dest < range.last)) {
			errno = EINVAL;
			return ed_editor_fail(editor, "invalid destination");
		}
		if (ed_editor_snapshot(editor) != 0 ||
		    ed_buffer_move_lines(&editor->buffer, range.first, range.last, dest) != 0)
			return ed_editor_fail(editor, "invalid destination");
		editor->modified = 1;
		if (suffix != '\0')
			return ed_print_lines(editor, editor->buffer.current,
					      editor->buffer.current, suffix);
		return 0;
	case 't':
		parsed_dest = ed_parse_address(editor, &cursor, &dest);
		if (parsed_dest < 0)
			return -1;
		if (parsed_dest == 0)
			dest = editor->buffer.current;
		if (parse_suffix(cursor, &suffix) != 0)
			return ed_editor_fail(editor, "invalid suffix");
		if (range.first == 0) {
			errno = EINVAL;
			return ed_editor_fail(editor, "invalid address");
		}
		if (ed_editor_snapshot(editor) != 0 ||
		    ed_buffer_copy_lines(&editor->buffer, range.first, range.last, dest) != 0)
			return ed_editor_fail(editor, "invalid destination");
		editor->modified = 1;
		if (suffix != '\0')
			return ed_print_lines(editor, editor->buffer.current,
					      editor->buffer.current, suffix);
		return 0;
	case 'p':
	case 'n':
	case 'l':
		if (parse_suffix(cursor, &suffix) != 0)
			return ed_editor_fail(editor, "invalid suffix");
		result = ed_print_lines(editor, range.first, range.last, command);
		if (result != 0)
			return -1;
		if (suffix != '\0')
			return ed_print_lines(editor, editor->buffer.current,
					      editor->buffer.current, suffix);
		return 0;
	case '=':
		if (parse_suffix(cursor, &suffix) != 0)
			return ed_editor_fail(editor, "invalid suffix");
		result = print_line_number(editor, &range);
		if (result != 0)
			return ed_editor_fail(editor, strerror(errno));
		if (suffix != '\0' && editor->buffer.current != 0)
			return ed_print_lines(editor, editor->buffer.current,
					      editor->buffer.current, suffix);
		return 0;
	case 's':
		result = ed_substitute_range(editor, input, range, cursor, 1);
		if (result == 0) {
			errno = EINVAL;
			return ed_editor_fail(editor, "no match");
		}
		if (result < 0)
			return -1;
		return 0;
	case 'g':
		result = global_command(editor, input, range, cursor, 0);
		return result;
	case 'v':
		result = global_command(editor, input, range, cursor, 1);
		return result;
	case 'u':
		if (parse_suffix(cursor, &suffix) != 0)
			return ed_editor_fail(editor, "invalid suffix");
		if (!editor->have_undo) {
			errno = EINVAL;
			return ed_editor_fail(editor, "nothing to undo");
		}
		ed_buffer_init(&previous);
		if (ed_buffer_copy(&previous, &editor->buffer) != 0)
			return ed_editor_fail(editor, "out of memory");
		memcpy(saved_marks, editor->marks, sizeof(saved_marks));
		ed_buffer_move(&editor->buffer, &editor->undo);
		ed_buffer_move(&editor->undo, &previous);
		memcpy(editor->marks, editor->undo_marks, sizeof(editor->marks));
		memcpy(editor->undo_marks, saved_marks, sizeof(editor->undo_marks));
		editor->modified = 1;
		if (suffix != '\0' && editor->buffer.current != 0)
			return ed_print_lines(editor, editor->buffer.current,
					      editor->buffer.current, suffix);
		return 0;
	case 'r':
		if (*cursor == '!') {
			errno = EINVAL;
			return ed_editor_fail(editor, "invalid command");
		}
		path = *cursor == '\0' ? editor->filename : cursor;
		after_line = range.addressed ? range.last : editor->buffer.count;
		if (path == NULL) {
			errno = EINVAL;
			return ed_editor_fail(editor, "no current filename");
		}
		if (ed_editor_snapshot(editor) != 0 ||
		    read_file_at(editor, path, after_line) != 0)
			return -1;
		editor->modified = 1;
		return 0;
	case 'w':
		if (*cursor == '!') {
			errno = EINVAL;
			return ed_editor_fail(editor, "invalid command");
		}
		path = *cursor == '\0' ? editor->filename : cursor;
		first = range.addressed ? range.first : 1;
		last = range.addressed ? range.last : editor->buffer.count;
		if (path == NULL) {
			errno = EINVAL;
			return ed_editor_fail(editor, "no current filename");
		}
		if (editor->buffer.count == 0) {
			errno = EINVAL;
			return ed_editor_fail(editor, "empty buffer");
		}
		if (write_file(editor, path, first, last) != 0)
			return ed_editor_fail(editor, strerror(errno));
		if (!range.addressed) {
			name = strdup(path);
			if (name == NULL)
				return ed_editor_fail(editor, "out of memory");
			free(editor->filename);
			editor->filename = name;
			editor->modified = 0;
		}
		return 0;
	case 'f':
		if (range.addressed) {
			errno = EINVAL;
			return ed_editor_fail(editor, "unexpected address");
		}
		if (*cursor != '\0') {
			name = strdup(cursor);
			if (name == NULL)
				return ed_editor_fail(editor, "out of memory");
			free(editor->filename);
			editor->filename = name;
		}
		if (editor->filename == NULL) {
			errno = EINVAL;
			return ed_editor_fail(editor, "no current filename");
		}
		puts(editor->filename);
		result = ferror(stdout) ? -1 : 0;
		if (result != 0)
			return ed_editor_fail(editor, strerror(errno));
		return 0;
	case 'P':
		if (range.addressed || parse_suffix(cursor, &suffix) != 0) {
			errno = EINVAL;
			return ed_editor_fail(editor, "invalid command");
		}
		editor->prompt_enabled = !editor->prompt_enabled;
		if (editor->prompt == NULL)
			editor->prompt = "*";
		if (suffix != '\0' && editor->buffer.current != 0)
			return ed_print_lines(editor, editor->buffer.current,
					      editor->buffer.current, suffix);
		return 0;
	case 'H':
		if (range.addressed || parse_suffix(cursor, &suffix) != 0) {
			errno = EINVAL;
			return ed_editor_fail(editor, "invalid command");
		}
		editor->verbose = !editor->verbose;
		if (editor->verbose && editor->last_error[0] != '\0')
			printf("%s\n", editor->last_error);
		if (suffix != '\0' && editor->buffer.current != 0)
			return ed_print_lines(editor, editor->buffer.current,
					      editor->buffer.current, suffix);
		return 0;
	case 'h':
		if (range.addressed || parse_suffix(cursor, &suffix) != 0) {
			errno = EINVAL;
			return ed_editor_fail(editor, "invalid command");
		}
		if (editor->last_error[0] != '\0')
			printf("%s\n", editor->last_error);
		if (suffix != '\0' && editor->buffer.current != 0)
			return ed_print_lines(editor, editor->buffer.current,
					      editor->buffer.current, suffix);
		return 0;
	case 'q':
		while (*cursor == ' ' || *cursor == '\t')
			cursor++;
		if (range.addressed || *cursor != '\0') {
			errno = EINVAL;
			return ed_editor_fail(editor, "invalid command");
		}
		if (editor->modified)
			return ed_editor_fail(editor, "warning: file modified");
		*quit = 1;
		return 0;
	case 'Q':
		while (*cursor == ' ' || *cursor == '\t')
			cursor++;
		if (range.addressed || *cursor != '\0') {
			errno = EINVAL;
			return ed_editor_fail(editor, "invalid command");
		}
		*quit = 1;
		return 0;
	default:
		errno = EINVAL;
		return ed_editor_fail(editor, "unknown command");
	}
}

/* Writes the ? error indicator and optional verbose explanation to stdout. */
static void
editor_report_error(
	struct ed_editor *editor)
{
	puts("?");

	/* Prints the remembered explanation on stdout when H mode is active. */
	if (editor->verbose && editor->last_error[0] != '\0')
		printf("%s\n", editor->last_error);
	editor->error = 1;
}

/* Reads input lines for a, i, or c until a lone dot or end of file. */
static int
read_input_lines(
	struct ed_editor *editor,
	struct ed_input *input,
	size_t after_line)
{
	char *line;
	size_t capacity;
	long length;
	int status;

	line = NULL;
	capacity = 0;

	/* Reads and inserts each input line until a lone dot or EOF. */
	while ((length = ed_input_line(input, &line, &capacity)) > 0) {
		/* Strips the line terminator before storing the payload bytes. */
		if (length != 0 && line[length - 1] == '\n')
			line[--length] = '\0';

		/* A single dot ends input; a dot followed by NUL is data. */
		if (length == 1 && line[0] == '.')
			break;

		/* Inserts the line with its exact byte length, preserving NULs. */
		status = ed_buffer_insert(&editor->buffer,
					  after_line++,
					  line,
					  (size_t)length);
		if (status != 0) {
			free(line);
			return -1;
		}

		/* The line stays in the buffer even if a later input line fails. */
		editor->modified = 1;
	}
	free(line);

	/* Forgets that the input ended, so that commands follow ^D at a terminal. */
	if (length == 0 && input->stream != NULL)
		clearerr(input->stream);

	/* Reports a read error from the command stream. */
	if (length < 0)
		return -1;

	/* Succeeded: input mode ended cleanly. */
	return 0;
}

/* Prints one line of length bytes in unambiguous l format, folding at 72 columns. */
static int
print_line_escaped(
	const char *text,
	size_t length)
{
	size_t offset;
	size_t step;
	int col;
	int width;
	unsigned char byte;
	wchar_t wc;
	mbstate_t state;
	size_t n;
	char esc[8];
	size_t esc_len;

	offset = 0;
	col = 0;
	memset(&state, 0, sizeof(state));

	/* Emits escaped bytes and locale-printable characters with 72-column wrapping. */
	while (offset < length) {
		byte = (unsigned char)text[offset];
		esc_len = 0;

		if (byte == '\\') {
			esc[0] = '\\';
			esc[1] = '\\';
			esc_len = 2;
		} else if (byte == '$') {
			esc[0] = '\\';
			esc[1] = '$';
			esc_len = 2;
		} else if (byte == '\a') {
			esc[0] = '\\';
			esc[1] = 'a';
			esc_len = 2;
		} else if (byte == '\b') {
			esc[0] = '\\';
			esc[1] = 'b';
			esc_len = 2;
		} else if (byte == '\f') {
			esc[0] = '\\';
			esc[1] = 'f';
			esc_len = 2;
		} else if (byte == '\r') {
			esc[0] = '\\';
			esc[1] = 'r';
			esc_len = 2;
		} else if (byte == '\t') {
			esc[0] = '\\';
			esc[1] = 't';
			esc_len = 2;
		} else if (byte == '\v') {
			esc[0] = '\\';
			esc[1] = 'v';
			esc_len = 2;
		}

		if (esc_len != 0) {
			if (col + (int)esc_len > 72 && col > 0) {
				if (fputs("\\\n", stdout) == EOF)
					return -1;
				col = 0;
			}
			if (fwrite(esc, 1, esc_len, stdout) != esc_len)
				return -1;
			col += (int)esc_len;
			offset++;
			continue;
		}

		/* Decodes one multibyte character; NUL yields n == 0 and prints as \000. */
		memset(&state, 0, sizeof(state));
		n = mbrtowc(&wc, text + offset, length - offset, &state);
		if (n == (size_t)-1 || n == (size_t)-2 || n == 0 ||
		    !iswprint((wint_t)wc)) {
			step = (n == (size_t)-1 || n == (size_t)-2 || n == 0) ? 1 : n;
			while (step > 0) {
				byte = (unsigned char)text[offset++];
				snprintf(esc, sizeof(esc), "\\%03o", (unsigned)byte);
				if (col + 4 > 72 && col > 0) {
					if (fputs("\\\n", stdout) == EOF)
						return -1;
					col = 0;
				}
				if (fwrite(esc, 1, 4, stdout) != 4)
					return -1;
				col += 4;
				step--;
			}
			continue;
		}

		/* Emits printable multibyte characters without splitting them across folds. */
		width = wcwidth(wc);
		if (width < 0)
			width = 1;
		if (col + width > 72 && col > 0) {
			if (fputs("\\\n", stdout) == EOF)
				return -1;
			col = 0;
		}
		if (fwrite(text + offset, 1, n, stdout) != n)
			return -1;
		col += width;
		offset += n;
	}

	/* Appends the end-of-line $ marker, wrapping if column 72 was reached. */
	if (col + 1 > 72 && col > 0) {
		if (fputs("\\\n", stdout) == EOF)
			return -1;
	}
	if (fputs("$\n", stdout) == EOF)
		return -1;

	/* Succeeded: escaped line written. */
	return 0;
}

/* Writes the addressed line number, or the last line number when unaddressed. */
static int
print_line_number(
	const struct ed_editor *editor,
	const struct ed_range *range)
{
	size_t number;
	int status;

	/* Uses the last line of the buffer when no address was given. */
	if (range->addressed)
		number = range->last;
	else
		number = editor->buffer.count;

	/* Writes the line number to standard output. */
	status = printf("%zu\n", number);
	if (status < 0)
		return -1;

	/* Succeeded: the line number was written. */
	return 0;
}

/* Joins lines in [first, last] into line first (preserving its id and selected). */
static int
join_lines(
	struct ed_editor *editor,
	size_t first,
	size_t last)
{
	struct ed_text_builder joined;
	size_t line_no;

	/* Validates the 1-based range to join. */
	if (first == 0 || first > last || last > editor->buffer.count) {
		errno = EINVAL;
		return ed_editor_fail(editor, "invalid address");
	}

	/* Joining a single line is a no-op that sets current to that line. */
	if (first == last) {
		editor->buffer.current = first;
		return 0;
	}

	/* Concatenates the exact byte contents of each line, preserving NULs. */
	memset(&joined, 0, sizeof(joined));
	for (line_no = first; line_no <= last; line_no++) {
		if (ed_builder_append(&joined,
				      editor->buffer.lines[line_no - 1].text,
				      editor->buffer.lines[line_no - 1].length) != 0) {
			free(joined.text);
			return ed_editor_fail(editor, "out of memory");
		}
	}

	/* Snapshots undo state only after the joined bytes are ready. */
	if (ed_editor_snapshot(editor) != 0) {
		free(joined.text);
		return -1;
	}

	/* Installs the joined text on line first and deletes lines first+1..last. */
	if (ed_buffer_replace(&editor->buffer, first,
			      joined.text != NULL ? joined.text : "",
			      joined.length) != 0) {
		free(joined.text);
		return -1;
	}
	free(joined.text);

	if (ed_buffer_delete(&editor->buffer, first + 1, last) != 0)
		return -1;

	editor->buffer.current = first;
	editor->modified = 1;

	/* Succeeded: lines joined into line first. */
	return 0;
}

/* Executes a print/number/escape subcommand inside g/v for the current line. */
static int
global_print(
	struct ed_editor *editor,
	const char *command)
{
	struct ed_range range;
	const char *cursor;
	char subcmd;

	/* Parses any optional leading address range on the subcommand. */
	cursor = command;
	if (ed_parse_range(editor, &cursor, &range) != 0)
		return -1;

	/* Defaults an empty subcommand to p and rejects trailing garbage. */
	subcmd = *cursor == '\0' ? 'p' : *cursor++;
	while (*cursor == ' ' || *cursor == '\t')
		cursor++;
	if (*cursor != '\0') {
		errno = EINVAL;
		return ed_editor_fail(editor, "invalid command");
	}

	/* Dispatches p, n, l, or = on the resolved range. */
	if (subcmd == 'p' || subcmd == 'n' || subcmd == 'l')
		return ed_print_lines(editor, range.first, range.last, subcmd);
	if (subcmd == '=')
		return print_line_number(editor, &range);

	/* Reports an unsupported subcommand inside g/v. */
	errno = EINVAL;
	return ed_editor_fail(editor, "invalid command");
}

/* Marks matching 1-based lines in range and runs the subcommand on each one. */
static int
global_command(
	struct ed_editor *editor,
	struct ed_input *input,
	struct ed_range range,
	const char *command,
	int invert)
{
	char delimiter;
	char *pattern;
	size_t *selected;
	size_t start;
	size_t end;
	size_t count;
	size_t index;
	size_t line_no;
	int matched;
	int status;
	regmatch_t match;
	struct ed_range subrange;

	delimiter = *command++;
	count = 0;

	/* Rejects an empty, backslash, or newline delimiter. */
	if (delimiter == '\0' || delimiter == '\\' || delimiter == '\n') {
		errno = EINVAL;
		return ed_editor_fail(editor, "invalid delimiter");
	}

	/* Extracts and compiles the pattern used to mark matching lines. */
	pattern = ed_delimited_copy(&command, delimiter, 1, 0);
	if (pattern == NULL) {
		errno = EINVAL;
		return ed_editor_fail(editor, "invalid pattern");
	}
	status = ed_compile_pattern(editor, pattern);
	free(pattern);
	if (status != 0)
		return -1;

	/* Returns immediately when the buffer is empty. */
	if (editor->buffer.count == 0)
		return 0;

	/* Selects the addressed range, or the entire buffer when unaddressed. */
	if (range.addressed) {
		if (range.first == 0 ||
		    range.first > range.last ||
		    range.last > editor->buffer.count) {
			errno = EINVAL;
			return ed_editor_fail(editor, "invalid address");
		}
		start = range.first;
		end = range.last;
	} else {
		start = 1;
		end = editor->buffer.count;
	}

	/* Allocates the list of marked 1-based line numbers before running any subcommand. */
	selected = calloc(end - start + 1, sizeof(*selected));
	if (selected == NULL)
		return ed_editor_fail(editor, "out of memory");

	/* Marks every matching (or non-matching for v) line in the range. */
	for (line_no = start; line_no <= end; line_no++) {
		match.rm_so = 0;
		match.rm_eo = (regoff_t)editor->buffer.lines[line_no - 1].length;
		status = regexec(&editor->pattern,
				 editor->buffer.lines[line_no - 1].text,
				 1,
				 &match,
				 REG_STARTEND);
		matched = 0;
		if (status == 0)
			matched = 1;
		if (matched != invert)
			selected[count++] = line_no;
	}

	/* Dispatches s, d, or addressed p/n/l/=/empty over the marked lines. */
	if (*command == 's') {
		status = ed_editor_snapshot(editor);
		if (status != 0)
			goto fail;

		/* Runs the substitution on each marked line, skipping non-matches. */
		for (index = 0; index < count; index++) {
			editor->buffer.current = selected[index];
			subrange.first = selected[index];
			subrange.last = selected[index];
			subrange.addressed = 1;
			subrange.count = 1;

			status = ed_substitute_range(editor, input, subrange,
						     command + 1, 0);
			if (status < 0)
				goto fail;
		}
	} else if (strcmp(command, "d") == 0) {
		status = ed_editor_snapshot(editor);
		if (status != 0)
			goto fail;

		/* Deletes marked lines from bottom to top so line numbers stay valid. */
		index = count;
		while (index != 0) {
			index--;
			status = ed_buffer_delete(&editor->buffer,
						  selected[index],
						  selected[index]);
			if (status != 0)
				goto fail;
		}

		/* A command that matched no line leaves earlier changes unsaved. */
		if (count != 0)
			editor->modified = 1;
	} else {
		/* Runs p, n, l, =, or empty (with optional address) on each marked line. */
		for (index = 0; index < count; index++) {
			editor->buffer.current = selected[index];
			if (global_print(editor, command) != 0)
				goto fail;
		}
	}

	free(selected);

	/* Succeeded: all marked lines were processed. */
	return 0;

fail:
	free(selected);

	/* Reports a failed global command. */
	return -1;
}

/*
 * Writes a 1-based inclusive range of lines to a file and reports the number of bytes.
 *
 * The file itself is opened and truncated, not replaced by a new one, so that
 * its owner, mode and links stay as they are and a device can be written.  A
 * file that cannot be opened is not touched; an error after that leaves it
 * short, so the buffer then counts as modified.  A name such as /dev/stdout,
 * which gives a descriptor that is held already, is written where that stands.
 *
 * SIGINT, SIGHUP and SIGTERM wait until a regular file is whole.  They do not
 * wait for another kind of file, whose writing may never end.  A pipe without
 * a reader and the limit of the file size are errors of the write.
 */
static int
write_file(
	struct ed_editor *editor,
	const char *path,
	size_t first,
	size_t last)
{
	struct stat information;
	struct sigaction ignore;
	struct sigaction previous_pipe;
	struct sigaction previous_size;
	sigset_t blocked;
	sigset_t previous_mask;
	int descriptor;
	int regular;
	int error;
	int saved;
	int closed;
	int fresh;
	int flags;
	off_t offset;
	size_t line_no;
	size_t length;
	size_t bytes;

	/* Sends what was printed so far first, as the file may be the same place. */
	(void)fflush(stdout);

	/* Opens the file, which is made when there is none, and leaves its contents for now. */
	descriptor = open(path, O_WRONLY | O_CREAT, 0666);
	if (descriptor < 0)
		return -1;

	/* Asks what kind of file it is, before anything in it changes. */
	error = fstat(descriptor, &information);
	if (error != 0) {
		saved = errno;
		(void)close(descriptor);
		errno = saved;
		return -1;
	}
	regular = S_ISREG(information.st_mode);

	/*
	 * Only a regular file that was opened afresh is emptied.  The open of a
	 * name such as /dev/stdout or /dev/fd/N may give a descriptor that is held
	 * already: its offset or append mode says where the text goes, and what
	 * its file holds before that is to be kept.  When that cannot be asked,
	 * nothing is written, and the file stays as it is.
	 */
	fresh = 0;
	if (regular) {
		offset = lseek(descriptor, 0, SEEK_CUR);
		if (offset < 0) {
			error = -1;
		} else if (offset == 0) {
			flags = fcntl(descriptor, F_GETFL);
			if (flags < 0)
				error = -1;
			else if ((flags & O_APPEND) == 0)
				fresh = 1;
		}
	}

	/* Holds the signals that end ed back while a regular file is not whole. */
	(void)sigemptyset(&blocked);
	if (regular) {
		(void)sigaddset(&blocked, SIGINT);
		(void)sigaddset(&blocked, SIGHUP);
		(void)sigaddset(&blocked, SIGTERM);
	}
	(void)sigprocmask(SIG_BLOCK, &blocked, &previous_mask);

	/* Makes a lost reader and a file size limit errors of the write, not the end of ed. */
	memset(&ignore, 0, sizeof(ignore));
	ignore.sa_handler = SIG_IGN;
	(void)sigaction(SIGPIPE, &ignore, &previous_pipe);
	(void)sigaction(SIGXFSZ, &ignore, &previous_size);

	/* Takes the old contents out of the file. */
	if (fresh)
		error = ftruncate(descriptor, 0);

	/* Writes each line and its newline, as long as nothing failed. */
	bytes = 0;
	for (line_no = first; error == 0 && line_no <= last; line_no++) {
		length = editor->buffer.lines[line_no - 1].length;
		error = command_write_all(descriptor, editor->buffer.lines[line_no - 1].text, length);
		if (error == 0)
			error = command_write_all(descriptor, "\n", 1);
		bytes += length + 1;
	}

	/* Puts it on the disk; EINVAL is from a file that has none, such as a device. */
	if (error == 0) {
		error = fsync(descriptor);
		if (error != 0 && errno == EINVAL)
			error = 0;
	}

	/* Closes the file; an error that is only known at the close counts too. */
	saved = errno;
	closed = close(descriptor);
	if (closed != 0 && error == 0) {
		error = -1;
		saved = errno;
	}

	/* Gives the signals back; one that was held back arrives here. */
	(void)sigaction(SIGXFSZ, &previous_size, NULL);
	(void)sigaction(SIGPIPE, &previous_pipe, NULL);
	(void)sigprocmask(SIG_SETMASK, &previous_mask, NULL);

	/* The buffer may now hold the only copy of the text. */
	if (error != 0) {
		editor->modified = 1;
		errno = saved;
		return -1;
	}

	/* Succeeded: reports the size. */
	print_byte_count(editor, bytes);
	return 0;
}
