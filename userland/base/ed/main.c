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

struct editor {
	struct ed_buffer buffer;
	struct ed_buffer undo;
	int have_undo;
	int modified;
	int error;
	int verbose;
	int silent;
	const char *prompt;
	char *filename;
	regex_t pattern;
	int pattern_valid;
};

struct range {
	size_t first;
	size_t last;
	int addressed;
};

struct text_builder {
	char *text;
	size_t length;
	size_t capacity;
};

static void usage(void);
static int read_file_at(struct editor *editor, const char *path, size_t position);
static void print_byte_count(const struct editor *editor, size_t bytes);
static int editor_loop(struct editor *editor, FILE *stream);
static int execute_command(struct editor *editor, FILE *stream, char *line, int *quit);
static int parse_range(struct editor *editor, const char **cursor, struct range *range);
static int parse_address(struct editor *editor, const char **cursor, size_t *address);
static int parse_number(const char **cursor, size_t *value);
static int compile_pattern(struct editor *editor, const char *text);
static int search_address(struct editor *editor, int backward, size_t *address);
static int editor_snapshot(struct editor *editor);
static void editor_error(struct editor *editor, const char *message);
static int read_input_lines(struct editor *editor, FILE *stream, size_t position);
static int print_range(struct editor *editor, size_t first, size_t last, int numbered);
static int print_line_number(const struct editor *editor, struct range range);
static int substitute_range(struct editor *editor, struct range range, const char *command, int snapshot, int in_global);
static char *delimited_copy(const char **cursor, char delimiter, int is_pattern, int may_end);
static int builder_append(struct text_builder *builder, const char *text, size_t length);
static int substitute_line(struct editor *editor, size_t index, regex_t *expression, const char *replacement, int global);
static int append_replacement(struct text_builder *builder, const char *replacement, const char *source, const regmatch_t matches[10]);
static int global_command(struct editor *editor, struct range range, const char *command, int invert);
static int write_file(struct editor *editor, const char *path, size_t first, size_t last);

/*
 * Runs the ed command.
 */
int
main(
	int argc,
	char **argv)
{
	struct editor editor;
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
		/* Handles the selected command-line operation. */
		if (strcmp(argv[index], "--") == 0) {
			index++;
			break;
		}

		/* Handles the selected command-line operation. */
		if (strcmp(argv[index], "-s") == 0 ||
		    strcmp(argv[index], "-") == 0) {
			editor.silent = 1;
			index++;
		} else if (strcmp(argv[index], "-p") == 0 && index + 1 < argc) {
			editor.prompt = argv[index + 1];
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

	/* Validates the command-line arguments. */
	if (index != argc) {
		usage();

		/* Reports operation failure. */
		return 2;
	}

	/* Handles the initial availability. */
	if (initial != NULL) {
		editor.filename = strdup(initial);

		/* Handles a failed read file at operation. */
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
	status = editor_loop(&editor, stdin);

	/* Releases the remembered regular expression when one was compiled. */
	if (editor.pattern_valid)
		regfree(&editor.pattern);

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

/* Supports the usage operation. */
static void
usage(
	void)
{
	fprintf(stderr, "usage: ed [-s] [-p string] [file]\n");
}

/* Supports the read file at operation. */
static int
read_file_at(
	struct editor *editor,
	const char *path,
	size_t position)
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

	/* Handles the stream availability. */
	if (stream == NULL)
		return -1;

	/* Process each remaining element. */
	while ((length = command_read_line(stream, &line, &capacity)) > 0) {
		/* Counts what the file holds, its newlines included. */
		bytes += (size_t)length;

		/* Handles the line condition. */
		if (line[length - 1] == '\n')
			line[--length] = '\0';

		/* Inserts the line with its exact byte length, preserving NULs. */
		if (ed_buffer_insert(&editor->buffer, position++, line, (size_t)length) != 0) {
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

	/* Returns the computed result. */
	return status;
}

/* Writes the number of bytes read or written, unless -s was given. */
static void
print_byte_count(
	const struct editor *editor,
	size_t bytes)
{
	/* With -s nothing is reported. */
	if (editor->silent)
		return;

	printf("%zu\n", bytes);
}

/* Supports the editor loop operation. */
static int
editor_loop(
	struct editor *editor,
	FILE *stream)
{
	char *line;
	size_t capacity;
	long length;
	int quit;

	line = NULL;
	capacity = 0;
	quit = 0;

	/* Continue while the operation condition remains true. */
	while (!quit) {
		/* Handles the prompt availability. */
		if (editor->prompt != NULL) {
			fputs(editor->prompt, stdout);
			fflush(stdout);
		}
		length = command_read_line(stream, &line, &capacity);

		/* Checks the current data length. */
		if (length <= 0)
			break;

		/* Handles the line condition. */
		if (line[length - 1] == '\n')
			line[--length] = '\0';

		/* Handles a failed execute command operation. */
		if (execute_command(editor, stream, line, &quit) != 0)
			editor_error(editor, strerror(errno));
	}
	free(line);

	/* Checks the current data length. */
	if (length < 0)
		editor_error(editor, strerror(errno));

	/* Returns the computed result. */
	return editor->error ? 1 : 0;
}

/* Supports the execute command operation. */
static int
execute_command(
	struct editor *editor,
	FILE *stream,
	char *line,
	int *quit)
{
	int function_result;
	size_t position_local;
	size_t position_local1;
	const char *path_local;
	size_t position_local2;
	const char *path_local3;
	struct ed_buffer previous;
	size_t first;
	size_t last;
	char *name;
	const char *cursor;
	struct range range;
	char command;

	cursor = line;

	/* Handles a failed parse range operation. */
	if (parse_range(editor, &cursor, &range) != 0)
		return -1;

	/* An empty line prints the line after the current one. */
	if (!range.addressed && *cursor == '\0') {
		if (editor->buffer.current == SIZE_MAX ||
		    editor->buffer.current + 1 >= editor->buffer.count) {
			errno = EINVAL;
			return -1;
		}

		function_result = print_range(editor,
					      editor->buffer.current + 1,
					      editor->buffer.current + 1,
					      0);
		if (function_result != 0)
			return function_result;

		/* Succeeded: the next line was written. */
		return 0;
	}

	/* Takes the command letter; a line with none prints. */
	command = *cursor == '\0' ? 'p' : *cursor++;

	/* Refuses wq, which would be read as a write to a file named q. */
	if (command == 'w' && *cursor == 'q') {
		errno = EINVAL;
		return -1;
	}

	/* The argument starts after the blanks. */
	while (*cursor == ' ' || *cursor == '\t')
		cursor++;

	/* Handles a failed strchr operation. */
	if (!range.addressed && editor->buffer.current == SIZE_MAX &&
	    strchr("aiQqHhfrweE", command) == NULL)

		/* Reports operation failure. */
		return -1;

	/* Dispatch the selected operation case. */
	switch (command) {
	case 'a':
				position_local = editor->buffer.current == SIZE_MAX ? 0 : range.last + 1;

	/* Handles a failed editor snapshot operation. */
	if (editor_snapshot(editor) != 0 ||
		    read_input_lines(editor, stream, position_local) != 0)

		/* Reports operation failure. */
		return -1;
	editor->modified = 1;

	/* Reports successful completion. */
	return 0;
	case 'i':
				position_local1 = editor->buffer.current == SIZE_MAX ? 0 : range.first;

	/* Handles a failed editor snapshot operation. */
	if (editor_snapshot(editor) != 0 ||
		    read_input_lines(editor, stream, position_local1) != 0)

		/* Reports operation failure. */
		return -1;
	editor->modified = 1;

	/* Reports successful completion. */
	return 0;
	case 'c':
		/* Takes the old lines out, keeping them for u. */
		if (editor_snapshot(editor) != 0 ||
		    ed_buffer_delete(&editor->buffer, range.first,
				     range.last) != 0)

			/* Reports operation failure. */
			return -1;

		/* The buffer has changed, also when the new lines cannot be read. */
		editor->modified = 1;

		/* Reads the new lines into their place. */
		if (read_input_lines(editor, stream, range.first) != 0)
			return -1;

		/* Reports successful completion. */
		return 0;
	case 'd':
		/* Handles a failed editor snapshot operation. */
		if (editor_snapshot(editor) != 0 ||
		    ed_buffer_delete(&editor->buffer, range.first,
				     range.last) != 0)

			/* Reports operation failure. */
			return -1;
		editor->modified = 1;

		/* Reports successful completion. */
		return 0;
	case 'p':
		/* Obtains the print range result. */
		function_result = print_range(editor, range.first, range.last, 0);

		/* Returns the computed result. */
		return function_result;
	case 'n':
		/* Obtains the print range result. */
		function_result = print_range(editor, range.first, range.last, 1);

		/* Returns the computed result. */
		return function_result;
	case '=':
		/* Writes the addressed line number or the last line number. */
		function_result = print_line_number(editor, range);
		if (function_result != 0)
			return function_result;

		/* Succeeded: the line number was written. */
		return 0;
	case 's':
		/* Obtains the substitute range result. */
		function_result = substitute_range(editor, range, cursor, 1, 0);

		/* Returns the computed result. */
		return function_result;
	case 'g':
		/* Runs the global command over the addressed range. */
		function_result = global_command(editor, range, cursor, 0);
		if (function_result != 0)
			return function_result;

		/* Succeeded: the global command completed. */
		return 0;
	case 'v':
		/* Runs the inverted global command over the addressed range. */
		function_result = global_command(editor, range, cursor, 1);
		if (function_result != 0)
			return function_result;

		/* Succeeded: the inverted global command completed. */
		return 0;
	case 'u':

	/* Handles the editor condition. */
	if (!editor->have_undo)
		return -1;
	ed_buffer_init(&previous);

	/* Handles a failed ed buffer copy operation. */
	if (ed_buffer_copy(&previous, &editor->buffer) != 0)
		return -1;
	ed_buffer_move(&editor->buffer, &editor->undo);
	ed_buffer_move(&editor->undo, &previous);
	editor->modified = 1;

	/* Reports successful completion. */
	return 0;
	case 'r':
		/* A shell command in the place of the file is not supported. */
		if (*cursor == '!') {
			errno = EINVAL;
			return -1;
		}
				path_local = *cursor == '\0' ? editor->filename : cursor;
				position_local2 = editor->buffer.current == SIZE_MAX ? 0 : range.last + 1;

		/* Handles a failed editor snapshot operation. */
		if (path_local == NULL || editor_snapshot(editor) != 0 ||
		    read_file_at(editor, path_local, position_local2) != 0)

		/* Reports operation failure. */
		return -1;
	editor->modified = 1;

	/* Reports successful completion. */
	return 0;
	case 'w':
		/* A shell command in the place of the file is not supported. */
		if (*cursor == '!') {
			errno = EINVAL;
			return -1;
		}
				path_local3 = *cursor == '\0' ? editor->filename : cursor;
			first = range.addressed ? range.first : 0;
			last = range.addressed ? range.last : editor->buffer.count - 1;

		/* Handles a failed write file operation. */
		if (path_local3 == NULL || editor->buffer.count == 0 ||
		    write_file(editor, path_local3, first, last) != 0)

		/* Reports operation failure. */
		return -1;

	/* Handles the range condition. */
	if (!range.addressed) {
		name = strdup(path_local3);

		/* Handles the name availability. */
		if (name == NULL)
			return -1;

		/* The path may be the old name, so that is freed last. */
		free(editor->filename);
		editor->filename = name;
		editor->modified = 0;
	}

	/* Reports successful completion. */
	return 0;
	case 'f':
		/* Checks the current cursor position. */
		if (*cursor != '\0') {
			name = strdup(cursor);

			/* Handles the name availability. */
			if (name == NULL)
				return -1;
			free(editor->filename);
			editor->filename = name;
		}

		/* Handles the filename availability. */
		if (editor->filename == NULL)
			return -1;
		puts(editor->filename);

		/* Computes the function result. */
		function_result = ferror(stdout) ? -1 : 0;

		/* Returns the computed result. */
		return function_result;
	case 'H':
		editor->verbose = !editor->verbose;

		/* Reports successful completion. */
		return 0;
	case 'h':
		/* Reports successful completion. */
		return 0;
	case 'q':
		/* Handles the editor condition. */
		if (editor->modified)
			return -1;
		*quit = 1;
		/* Reports successful completion. */
		return 0;
	case 'Q':
		*quit = 1;
		/* Reports successful completion. */
		return 0;
	default:
		/* Reports operation failure. */
		return -1;
	}
}

/* Parses a comma- or semicolon-separated address range into *range. */
static int
parse_range(
	struct editor *editor,
	const char **cursor,
	struct range *range)
{
	const char *text;
	size_t saved_current;
	size_t first;
	size_t last;
	size_t address;
	int count;
	int parsed;
	int had_previous;
	char separator;

	/* Saves the current line so a failed range leaves it unchanged. */
	text = *cursor;
	saved_current = editor->buffer.current;
	first = 0;
	last = 0;
	count = 0;
	memset(range, 0, sizeof(*range));

	/* Accepts % as a shorthand for the whole buffer. */
	if (*text == '%') {
		if (editor->buffer.count == 0) {
			errno = EINVAL;
			return -1;
		}
		range->first = 0;
		range->last = editor->buffer.count - 1;
		range->addressed = 1;
		*cursor = text + 1;

		/* Succeeded: the whole buffer is addressed. */
		return 0;
	}

	/* Parses an optional leading address before any separator. */
	parsed = parse_address(editor, &text, &address);
	if (parsed < 0)
		goto fail;
	if (parsed > 0) {
		first = address;
		last = address;
		count = 1;
	}

	/* Parses each separator and its following address, keeping the last two. */
	while (*text == ',' || *text == ';') {
		separator = *text++;
		had_previous = 0;
		if (count > 0)
			had_previous = 1;

		/* Supplies the default leading address when one was omitted. */
		if (count == 0) {
			if (separator == ',') {
				if (editor->buffer.count == 0) {
					errno = EINVAL;
					goto fail;
				}
				last = 0;
			} else {
				if (editor->buffer.current == SIZE_MAX) {
					errno = EINVAL;
					goto fail;
				}
				last = editor->buffer.current;
			}
			count = 1;
		}

		/* Updates the current line before evaluating the right side of a semicolon. */
		if (separator == ';')
			editor->buffer.current = last;

		/* Parses the address after the separator, or applies its default. */
		parsed = parse_address(editor, &text, &address);
		if (parsed < 0)
			goto fail;
		if (parsed == 0) {
			if (had_previous) {
				address = last;
			} else {
				if (editor->buffer.count == 0) {
					errno = EINVAL;
					goto fail;
				}
				address = editor->buffer.count - 1;
			}
		}

		/* Shifts the pair so only the last two addresses are kept. */
		first = last;
		last = address;
		count = 2;
	}

	/* Returns the unaddressed default when no address or separator appeared. */
	if (count == 0) {
		range->first = editor->buffer.current;
		range->last = editor->buffer.current;
		range->addressed = 0;
		*cursor = text;

		/* Succeeded: no address was present. */
		return 0;
	}

	/* Rejects a final pair whose start comes after its end. */
	if (count == 2 && first > last) {
		errno = EINVAL;
		goto fail;
	}

	/* Publishes the resolved single address or range. */
	if (count == 1)
		range->first = last;
	else
		range->first = first;
	range->last = last;
	range->addressed = 1;
	*cursor = text;

	/* Succeeded: the address range was parsed. */
	return 0;

fail:
	editor->buffer.current = saved_current;

	/* Reports a malformed or out-of-range address list. */
	return -1;
}

/* Parses one line address with optional offsets; returns 1, 0 if absent, or -1 on error. */
static int
parse_address(
	struct editor *editor,
	const char **cursor,
	size_t *address)
{
	const char *text;
	char *pattern;
	size_t line;
	size_t delta;
	size_t found;
	int have;
	int saw_blank;
	int sign;
	int status;
	char delimiter;

	/* Skips leading blanks before checking for an address. */
	text = *cursor;
	while (*text == ' ' || *text == '\t')
		text++;

	line = 0;
	have = 0;

	/* Parses the optional base address: current, last, line number, or search. */
	if (*text == '.') {
		if (editor->buffer.current == SIZE_MAX) {
			errno = EINVAL;
			return -1;
		}
		line = editor->buffer.current + 1;
		text++;
		have = 1;
	} else if (*text == '$') {
		if (editor->buffer.count == 0) {
			errno = EINVAL;
			return -1;
		}
		line = editor->buffer.count;
		text++;
		have = 1;
	} else if (*text >= '0' && *text <= '9') {
		status = parse_number(&text, &line);
		if (status != 0)
			return -1;
		have = 1;
	} else if (*text == '/' || *text == '?') {
		delimiter = *text++;

		/* Extracts the search pattern, allowing an omitted closing delimiter at EOL. */
		pattern = delimited_copy(&text, delimiter, 1, 1);
		if (pattern == NULL) {
			errno = EINVAL;
			return -1;
		}

		/* Compiles or reuses the remembered regular expression. */
		status = compile_pattern(editor, pattern);
		free(pattern);
		if (status != 0)
			return -1;

		/* Searches forward for / or backward for ? from the current line. */
		status = search_address(editor, delimiter == '?', &found);
		if (status != 0)
			return -1;

		line = found + 1;
		have = 1;
	}

	/* Parses zero or more signed offsets or blank-separated positive offsets. */
	for (;;) {
		saw_blank = 0;
		while (*text == ' ' || *text == '\t') {
			saw_blank = 1;
			text++;
		}

		/* Reads an explicit +/- offset or a bare number after blanks. */
		if (*text == '+' || *text == '-') {
			sign = 1;
			if (*text == '-')
				sign = -1;
			text++;

			/* An offset without a base starts from the current line. */
			if (!have) {
				if (editor->buffer.current == SIZE_MAX) {
					errno = EINVAL;
					return -1;
				}
				line = editor->buffer.current + 1;
				have = 1;
			}

			/* Reads the magnitude, defaulting to 1 when omitted. */
			if (*text >= '0' && *text <= '9') {
				status = parse_number(&text, &delta);
				if (status != 0)
					return -1;
			} else {
				delta = 1;
			}
		} else if (have && saw_blank && *text >= '0' && *text <= '9') {
			sign = 1;
			status = parse_number(&text, &delta);
			if (status != 0)
				return -1;
		} else {
			break;
		}

		/* Applies the offset while guarding against underflow and overflow. */
		if (sign < 0) {
			if (delta > line) {
				errno = EINVAL;
				return -1;
			}
			line -= delta;
		} else {
			if (delta > SIZE_MAX - line) {
				errno = EINVAL;
				return -1;
			}
			line += delta;
		}
	}

	/* Reports that no address was present without advancing the caller's cursor. */
	if (!have)
		return 0;

	/* Rejects addresses outside the buffer's 1..count line range. */
	if (line == 0 || line > editor->buffer.count) {
		errno = EINVAL;
		return -1;
	}

	*address = line - 1;
	*cursor = text;

	/* Succeeded: one address was parsed. */
	return 1;
}

/* Parses an unsigned decimal integer with overflow detection. */
static int
parse_number(
	const char **cursor,
	size_t *value)
{
	const char *text;
	size_t result;
	unsigned digit;

	text = *cursor;
	result = 0;

	/* Accumulates consecutive ASCII digits into result. */
	while (*text >= '0' && *text <= '9') {
		digit = (unsigned)(*text - '0');
		if (result > (SIZE_MAX - digit) / 10U) {
			errno = EINVAL;
			return -1;
		}
		result = result * 10U + digit;
		text++;
	}

	*value = result;
	*cursor = text;

	/* Succeeded: parsed a non-overflowing decimal integer. */
	return 0;
}

/* Compiles a BRE into editor->pattern, or reuses the previous one when text is empty. */
static int
compile_pattern(
	struct editor *editor,
	const char *text)
{
	regex_t compiled;
	int status;

	/* An empty pattern reuses the last compiled BRE if one exists. */
	if (*text == '\0') {
		if (!editor->pattern_valid) {
			errno = EINVAL;
			return -1;
		}

		/* Succeeded: the previously compiled BRE remains active. */
		return 0;
	}

	/* Compiles into a temporary object so a failed compile keeps the old BRE. */
	status = regcomp(&compiled, text, 0);
	if (status != 0) {
		errno = EINVAL;
		return -1;
	}

	/* Replaces the remembered BRE only after the new one compiles cleanly. */
	if (editor->pattern_valid)
		regfree(&editor->pattern);
	editor->pattern = compiled;
	editor->pattern_valid = 1;

	/* Succeeded: the new BRE is stored in editor->pattern. */
	return 0;
}

/* Searches forward or backward from the current line with wrap-around. */
static int
search_address(
	struct editor *editor,
	int backward,
	size_t *address)
{
	regmatch_t match;
	size_t index;
	size_t step;
	int status;

	/* Refuses a search when the buffer has no lines. */
	if (editor->buffer.count == 0 || editor->buffer.current == SIZE_MAX) {
		errno = EINVAL;
		return -1;
	}

	/* Steps through every line once, ending on the current line last. */
	index = editor->buffer.current;
	for (step = 0; step < editor->buffer.count; step++) {
		if (backward) {
			if (index == 0)
				index = editor->buffer.count - 1;
			else
				index--;
		} else {
			index++;
			if (index == editor->buffer.count)
				index = 0;
		}

		/* Passes the full byte span so embedded NULs do not truncate matching. */
		match.rm_so = 0;
		match.rm_eo = (regoff_t)editor->buffer.line[index].length;
		status = regexec(&editor->pattern,
				 editor->buffer.line[index].text,
				 1,
				 &match,
				 REG_STARTEND);
		if (status == 0) {
			*address = index;

			/* Succeeded: found a matching line. */
			return 0;
		}
	}

	/* Reports that no line matched the search pattern. */
	errno = EINVAL;
	return -1;
}

/* Supports the editor snapshot operation. */
static int
editor_snapshot(
	struct editor *editor)
{
	struct ed_buffer snapshot;

	ed_buffer_init(&snapshot);

	/* Handles a failed ed buffer copy operation. */
	if (ed_buffer_copy(&snapshot, &editor->buffer) != 0) {
		editor_error(editor, "out of memory");

		/* Reports operation failure. */
		return -1;
	}
	ed_buffer_move(&editor->undo, &snapshot);
	editor->have_undo = 1;

	/* Reports successful completion. */
	return 0;
}

/* Supports the editor error operation. */
static void
editor_error(
	struct editor *editor,
	const char *message)
{
	puts("?");

	/* Handles the message availability. */
	if (editor->verbose && message != NULL)
		fprintf(stderr, "ed: %s\n", message);
	editor->error = 1;
}

/* Reads input lines for a, i, or c until a lone dot or end of file. */
static int
read_input_lines(
	struct editor *editor,
	FILE *stream,
	size_t position)
{
	char *line;
	size_t capacity;
	long length;
	int status;

	line = NULL;
	capacity = 0;

	/* Reads and inserts each input line until a lone dot or EOF. */
	while ((length = command_read_line(stream, &line, &capacity)) > 0) {
		/* Strips the line terminator before storing the payload bytes. */
		if (length != 0 && line[length - 1] == '\n')
			line[--length] = '\0';

		/* A single dot ends input; a dot followed by NUL is data. */
		if (length == 1 && line[0] == '.')
			break;

		/* Inserts the line with its exact byte length, preserving NULs. */
		status = ed_buffer_insert(&editor->buffer,
					  position++,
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
	if (length == 0)
		clearerr(stream);

	/* Reports a read error from the command stream. */
	if (length < 0)
		return -1;

	/* Succeeded: input mode ended cleanly. */
	return 0;
}

/* Writes the inclusive range [first, last] to standard output, optionally numbered. */
static int
print_range(
	struct editor *editor,
	size_t first,
	size_t last,
	int numbered)
{
	size_t index;
	size_t written;
	int status;

	/* Refuses an empty buffer or an invalid range. */
	if (editor->buffer.count == 0 || first > last ||
	    last >= editor->buffer.count)
		return -1;

	/* Writes each line's exact bytes followed by a newline. */
	for (index = first; index <= last; index++) {
		if (numbered) {
			status = printf("%zu\t", index + 1);
			if (status < 0)
				return -1;
		}

		if (editor->buffer.line[index].length != 0) {
			written = fwrite(editor->buffer.line[index].text,
					 1,
					 editor->buffer.line[index].length,
					 stdout);
			if (written != editor->buffer.line[index].length)
				return -1;
		}

		status = fputc('\n', stdout);
		if (status == EOF)
			return -1;
	}
	editor->buffer.current = last;

	/* Succeeded: the addressed lines were written. */
	return 0;
}

/* Writes the addressed line number, or the last line number when unaddressed. */
static int
print_line_number(
	const struct editor *editor,
	struct range range)
{
	size_t number;
	int status;

	/* Uses the last line of the buffer when no address was given. */
	if (range.addressed)
		number = range.last + 1;
	else
		number = editor->buffer.count;

	/* Writes the line number to standard output. */
	status = printf("%zu\n", number);
	if (status < 0)
		return -1;

	/* Succeeded: the line number was written. */
	return 0;
}

/* Supports the substitute range operation. */
static int
substitute_range(
	struct editor *editor,
	struct range range,
	const char *command,
	int snapshot,
	int in_global)
{
	char delimiter;
	char *pattern;
	char *replacement;
	int global;
	int print;
	int status;
	size_t index;
	size_t last_changed;
	int changed;

	delimiter = *command++;
	changed = 0;
	last_changed = range.last;

	/* Handles the delimiter condition. */
	if (delimiter == '\0' || delimiter == '\\' || delimiter == '\n')
		return -1;
	pattern = delimited_copy(&command, delimiter, 1, 0);
	replacement =
	    pattern == NULL ? NULL : delimited_copy(&command, delimiter, 0, 0);

	/* Handles the pattern availability. */
	if (pattern == NULL || replacement == NULL) {
		free(pattern);
		free(replacement);

		/* Reports operation failure. */
		return -1;
	}
	global = strchr(command, 'g') != NULL;
	print = strchr(command, 'p') != NULL;

	/* Compiles or reuses the remembered regular expression. */
	status = compile_pattern(editor, pattern);
	free(pattern);
	if (status != 0) {
		free(replacement);

		/* Reports operation failure. */
		return -1;
	}

	/* Handles a failed editor snapshot operation. */
	if (snapshot && editor_snapshot(editor) != 0) {
		free(replacement);

		/* Reports operation failure. */
		return -1;
	}

	/* Process each remaining element. */
	for (index = range.first; index <= range.last; index++) {
		status = substitute_line(editor, index, &editor->pattern,
					 replacement, global);

		/* Checks the operation status. */
		if (status < 0)
			break;

		/* Marks the buffer modified as soon as a line changes. */
		if (status > 0) {
			changed = 1;
			last_changed = index;
			editor->modified = 1;

			/* Prints the substituted line when the p flag was given. */
			if (print &&
			    print_range(editor, index, index, 0) != 0) {
				status = -1;
				break;
			}
		}
	}
	free(replacement);

	/* Reports a substitution error; inside g/v, a non-matching line is skipped. */
	if (status < 0)
		return -1;
	if (!changed) {
		if (in_global)
			return 0;
		return -1;
	}
	editor->modified = 1;
	editor->buffer.current = last_changed;

	/* Reports successful completion. */
	return 0;
}

/* Copies text up to delimiter, unescaping delimiter in patterns when non-BRE-special. */
static char *
delimited_copy(
	const char **cursor,
	char delimiter,
	int is_pattern,
	int may_end)
{
	struct text_builder builder = {0};
	const char *text;
	int status;

	text = *cursor;

	/* Copies characters until the closing delimiter or end of line. */
	while (*text != '\0' && *text != delimiter) {
		if (*text == '\\' && text[1] != '\0') {
			/* Strips the escape before a non-special BRE delimiter. */
			if (is_pattern &&
			    text[1] == delimiter &&
			    strchr(".[]*^$", delimiter) == NULL)
				status = builder_append(&builder, text + 1, 1);
			else
				status = builder_append(&builder, text, 2);
			if (status != 0)
				goto fail;
			text += 2;
		} else {
			status = builder_append(&builder, text, 1);
			if (status != 0)
				goto fail;
			text++;
		}
	}

	/* Consumes the delimiter, or accepts end of line when permitted. */
	if (*text == delimiter) {
		*cursor = text + 1;
	} else if (may_end && *text == '\0') {
		*cursor = text;
	} else {
		errno = EINVAL;
		goto fail;
	}

	/* Returns an empty string when nothing lay between the delimiters. */
	if (builder.text == NULL)
		builder.text = strdup("");

	/* Succeeded: returns the allocated copy. */
	return builder.text;

fail:
	free(builder.text);

	/* Reports that no delimited string could be copied. */
	return NULL;
}

/* Supports the builder append operation. */
static int
builder_append(
	struct text_builder *builder,
	const char *text,
	size_t length)
{
	size_t capacity;
	size_t needed;
	char *grown;

	/* Checks the current data length. */
	if (length > SIZE_MAX - builder->length - 1) {
		errno = EOVERFLOW;

		/* Reports operation failure. */
		return -1;
	}
	needed = builder->length + length + 1;

	/* Handles the needed condition. */
	if (needed > builder->capacity) {
		capacity = builder->capacity == 0 ? 128 : builder->capacity;

		/* Continue while the operation condition remains true. */
		while (capacity < needed) {
			/* Handles the capacity condition. */
			if (capacity > SIZE_MAX / 2) {
				capacity = needed;
				break;
			}
			capacity *= 2;
		}
		grown = realloc(builder->text, capacity);

		/* Handles the grown availability. */
		if (grown == NULL)
			return -1;
		builder->text = grown;
		builder->capacity = capacity;
	}
	memcpy(builder->text + builder->length, text, length);
	builder->length += length;
	builder->text[builder->length] = '\0';

	/* Reports successful completion. */
	return 0;
}

/* Supports the substitute line operation. */
static int
substitute_line(
	struct editor *editor,
	size_t index,
	regex_t *expression,
	const char *replacement,
	int global)
{
	int flags;
	regmatch_t matches[10];
	int status;
	const char *line = editor->buffer.line[index].text;
	size_t offset = 0;
	size_t length;
	size_t match_start;
	size_t match_end;
	size_t previous_end = 0;
	size_t next;
	struct text_builder output = {0};
	int have_previous = 0;
	int changed = 0;

	/* Uses the stored byte length so embedded NULs remain part of the line. */
	length = editor->buffer.line[index].length;

	/* Continue until the operation reaches a terminal state. */
	for (;;) {
		/*
		 * The next match; ^ matches only at the start of the line.  The
		 * whole line is given, so that the regex sees the character
		 * before offset.
		 */
		flags = REG_STARTEND;
		if (offset > 0)
			flags |= REG_NOTBOL;
		matches[0].rm_so = (regoff_t)offset;
		matches[0].rm_eo = (regoff_t)length;
		status = regexec(expression, line, 10, matches, flags);

		/* Stops when nothing more matches. */
		if (status == REG_NOMATCH)
			break;

		/* Gives up on a match that could not be made. */
		if (status != 0)
			goto fail;
		match_start = (size_t)matches[0].rm_so;
		match_end = (size_t)matches[0].rm_eo;

		/* An empty match right after the previous one is skipped. */
		if (match_start == match_end && have_previous && match_start == previous_end) {
			if (match_start >= length)
				break;

			/* Keeps the character it stood before and goes on after it. */
			next = multibyte_next(line, length, match_start, NULL);
			if (builder_append(&output, line + match_start, next - match_start) != 0)
				goto fail;
			offset = next;
			continue;
		}

		/* Adds the text before the match, then its replacement. */
		if (builder_append(&output, line + offset, match_start - offset) != 0 ||
		    append_replacement(&output, replacement, line, matches) != 0)
			goto fail;
		offset = match_end;
		changed = 1;

		/* The match, which an empty match right after it cannot be. */
		have_previous = 1;
		previous_end = match_end;

		/* Handles the global condition. */
		if (!global)
			break;

		/* Past an empty match, the next one starts after the character it stood before. */
		if (match_start == match_end) {
			/* Stops once the empty match sat at the end of the line. */
			if (offset >= length)
				break;

			/* Keeps that character, all of its bytes, and goes on after it. */
			next = multibyte_next(line, length, offset, NULL);
			if (builder_append(&output, line + offset, next - offset) != 0)
				goto fail;
			offset = next;
		}
	}

	/* Leaves the line untouched when nothing matched. */
	if (!changed) {
		free(output.text);

		/* Succeeded: no substitution was made on this line. */
		return 0;
	}

	/* Appends the remaining bytes of the line after the last match. */
	if (builder_append(&output, line + offset, length - offset) != 0)
		goto fail;

	/* Replaces the line with the built output bytes. */
	if (ed_buffer_replace(&editor->buffer, index, output.text, output.length) != 0)
		goto fail;
	free(output.text);

	/* Reports operation failure. */
	return 1;

fail:
	free(output.text);

	/* Reports operation failure. */
	return -1;
}

/* Supports the append replacement operation. */
static int
append_replacement(
	struct text_builder *builder,
	const char *replacement,
	const char *source,
	const regmatch_t matches[10])
{
	int group;
	const char *cursor;

	cursor = replacement;

	/* Continue while the operation condition remains true. */
	while (*cursor != '\0') {
		group = -1;

		/* Checks the current cursor position. */
		if (*cursor == '&')
			group = 0;
		else if (*cursor == '\\' && cursor[1] >= '0' &&
			 cursor[1] <= '9') {
			group = cursor[1] - '0';
			cursor++;
		} else if (*cursor == '\\' && cursor[1] != '\0') {
			cursor++;

			/* Handles a failed builder append operation. */
			if (builder_append(builder, cursor++, 1) != 0)
				return -1;
			continue;
		}

		/* Handles the group condition. */
		if (group >= 0) {
			/* Handles a failed builder append operation. */
			if (matches[group].rm_so >= 0 &&
			    builder_append(builder,
					   source + matches[group].rm_so,
					   (size_t)(matches[group].rm_eo -
						    matches[group].rm_so)) != 0)

				/* Reports operation failure. */
				return -1;
			cursor++;
		} else if (builder_append(builder, cursor++, 1) != 0)

			/* Reports operation failure. */
			return -1;
	}

	/* Reports successful completion. */
	return 0;
}

/* Marks matching lines in range and runs the subcommand on each one. */
static int
global_command(
	struct editor *editor,
	struct range range,
	const char *command,
	int invert)
{
	const char *sub;
	char delimiter;
	char subcmd;
	char *pattern;
	size_t *selected;
	size_t start;
	size_t end;
	size_t count;
	size_t index;
	int matched;
	int status;
	regmatch_t match;
	struct range subrange;

	delimiter = *command++;
	count = 0;

	/* Rejects an empty, backslash, or newline delimiter. */
	if (delimiter == '\0' || delimiter == '\\' || delimiter == '\n')
		return -1;

	/* Extracts and compiles the pattern used to mark matching lines. */
	pattern = delimited_copy(&command, delimiter, 1, 0);
	if (pattern == NULL)
		return -1;
	status = compile_pattern(editor, pattern);
	free(pattern);
	if (status != 0)
		return -1;

	/* Selects the addressed range, or the entire buffer when unaddressed. */
	if (range.addressed) {
		if (editor->buffer.count == 0 ||
		    range.first > range.last ||
		    range.last >= editor->buffer.count) {
			errno = EINVAL;
			return -1;
		}
		start = range.first;
		end = range.last;
	} else {
		start = 0;
		end = editor->buffer.count > 0 ? editor->buffer.count - 1 : 0;
	}

	/* Allocates the list of marked line indices before running any subcommand. */
	selected = calloc(editor->buffer.count, sizeof(*selected));
	if (selected == NULL && editor->buffer.count != 0)
		return -1;

	/* Marks every matching (or non-matching for v) line in the range. */
	if (editor->buffer.count != 0) {
		for (index = start; index <= end; index++) {
			match.rm_so = 0;
			match.rm_eo = (regoff_t)editor->buffer.line[index].length;
			status = regexec(&editor->pattern,
					 editor->buffer.line[index].text,
					 1,
					 &match,
					 REG_STARTEND);
			matched = 0;
			if (status == 0)
				matched = 1;
			if (matched != invert)
				selected[count++] = index;
		}
	}

	/* Dispatches s, d, or addressed p/n/=/empty over the marked lines. */
	if (*command == 's') {
		status = editor_snapshot(editor);
		if (status != 0)
			goto fail;

		/* Runs the substitution on each marked line, skipping non-matches. */
		for (index = 0; index < count; index++) {
			editor->buffer.current = selected[index];
			subrange.first = selected[index];
			subrange.last = selected[index];
			subrange.addressed = 1;

			status = substitute_range(editor, subrange,
						  command + 1, 0, 1);
			if (status != 0)
				goto fail;
		}
	} else if (strcmp(command, "d") == 0) {
		status = editor_snapshot(editor);
		if (status != 0)
			goto fail;

		/* Deletes marked lines from bottom to top so indices stay valid. */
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
		/* Runs p, n, =, or empty (with optional address) on each marked line. */
		for (index = 0; index < count; index++) {
			editor->buffer.current = selected[index];
			sub = command;
			status = parse_range(editor, &sub, &subrange);
			if (status != 0)
				goto fail;

			if (*sub == '\0')
				subcmd = 'p';
			else
				subcmd = *sub++;

			while (*sub == ' ' || *sub == '\t')
				sub++;
			if (*sub != '\0')
				goto fail;

			/* Executes the single subcommand on its resolved range. */
			if (subcmd == 'p') {
				status = print_range(editor, subrange.first,
						     subrange.last, 0);
			} else if (subcmd == 'n') {
				status = print_range(editor, subrange.first,
						     subrange.last, 1);
			} else if (subcmd == '=') {
				status = print_line_number(editor, subrange);
			} else {
				status = -1;
			}
			if (status != 0)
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
 * Writes a range of lines to a file and reports the number of bytes.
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
	struct editor *editor,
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
	size_t index;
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
	for (index = first; error == 0 && index <= last; index++) {
		length = editor->buffer.line[index].length;
		error = command_write_all(descriptor, editor->buffer.line[index].text, length);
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
