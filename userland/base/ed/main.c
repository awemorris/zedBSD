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
static int editor_loop(struct ed_editor *editor, struct ed_input *input);
static int parse_suffix(const char *cursor, char *suffix);
static void editor_report_error(struct ed_editor *editor);
static int read_input_lines(struct ed_editor *editor, struct ed_input *input, size_t after_line);
static int print_line_escaped(const char *text, size_t length);
static int print_line_number(const struct ed_editor *editor, const struct ed_range *range);
static int join_lines(struct ed_editor *editor, size_t first, size_t last);
static void handle_sigint(int signo);
static void handle_sighup(int signo);

/*
 * Async-signal-safe flag set by SIGINT handler.
 * Cleared in the command loop when handling the interrupt.
 */
static volatile sig_atomic_t ed_sigint_flag;

/*
 * Async-signal-safe flag set by SIGHUP and SIGTERM handlers.
 * Checked in the command and input loops to save ed.hup and exit.
 */
static volatile sig_atomic_t ed_sighup_flag;

/* Records a pending SIGINT without performing unsafe work in the handler. */
static void
handle_sigint(
	int signo)
{
	(void)signo;
	ed_sigint_flag = 1;
}

/* Records a pending SIGHUP or SIGTERM without performing unsafe work. */
static void
handle_sighup(
	int signo)
{
	(void)signo;
	ed_sighup_flag = 1;
}

/*
 * Installs ed's signal handlers without SA_RESTART so reads return EINTR.
 */
void
ed_install_signals(
	void)
{
	struct sigaction sa;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = handle_sigint;
	(void)sigaction(SIGINT, &sa, NULL);

	sa.sa_handler = handle_sighup;
	(void)sigaction(SIGHUP, &sa, NULL);
	(void)sigaction(SIGTERM, &sa, NULL);

	sa.sa_handler = SIG_IGN;
	(void)sigaction(SIGQUIT, &sa, NULL);
}

/*
 * Restores default signal dispositions before spawning a child process.
 */
void
ed_restore_default_signals(
	void)
{
	struct sigaction sa;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = SIG_DFL;
	(void)sigaction(SIGINT, &sa, NULL);
	(void)sigaction(SIGQUIT, &sa, NULL);
	(void)sigaction(SIGHUP, &sa, NULL);
	(void)sigaction(SIGTERM, &sa, NULL);
}

/*
 * Reports whether an interactive interrupt signal is pending.
 */
int
ed_interrupted(
	void)
{
	if (ed_sigint_flag != 0)
		return 1;

	/* Reports no pending interrupt signal. */
	return 0;
}

/*
 * Reports whether a hangup or termination signal is pending.
 */
int
ed_hungup(
	void)
{
	if (ed_sighup_flag != 0)
		return 1;

	/* Reports no pending hangup or termination signal. */
	return 0;
}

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

	/* Inside a global command, one outer snapshot covers the whole operation. */
	if (editor->in_global != 0)
		return 0;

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
	ed_install_signals();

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
	if (initial != NULL)
		(void)ed_edit_file(&editor, initial, 1);

	memset(&input, 0, sizeof(input));
	input.stream = stdin;
	status = editor_loop(&editor, &input);

	/* Releases the remembered regular expression, replacement, and shell strings. */
	if (editor.pattern_valid)
		regfree(&editor.pattern);
	free(editor.last_replacement);
	free(editor.last_shell);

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
	length = 0;
	quit = 0;

	/* Reads and executes command lines until quit, signal, or end of input. */
	while (!quit) {
		if (ed_sighup_flag) {
			ed_save_hup(editor);
			editor->error = 1;
			break;
		}
		if (ed_sigint_flag) {
			ed_sigint_flag = 0;
			fputs("\n?\n", stdout);
			fflush(stdout);
			editor->error = 1;
		}

		/* Writes the command prompt when enabled. */
		if (editor->prompt_enabled && editor->prompt != NULL) {
			fputs(editor->prompt, stdout);
			fflush(stdout);
		}
		length = ed_input_line(input, &line, &capacity);

		if (ed_sighup_flag) {
			ed_save_hup(editor);
			editor->error = 1;
			break;
		}
		if (ed_sigint_flag) {
			ed_sigint_flag = 0;
			if (input->stream != NULL)
				clearerr(input->stream);
			fputs("\n?\n", stdout);
			fflush(stdout);
			editor->error = 1;
			continue;
		}

		/* Stops on EOF or read error, retrying on EINTR and warning if modified at EOF. */
		if (length <= 0) {
			if (length < 0 && errno == EINTR) {
				if (input->stream != NULL)
					clearerr(input->stream);
				continue;
			}
			if (length == 0 && editor->modified) {
				(void)ed_editor_fail(editor, "warning: file modified");
				editor_report_error(editor);
			}
			break;
		}

		/* Strips the trailing newline from the command line. */
		if (line[length - 1] == '\n')
			line[--length] = '\0';

		/* Executes the command and handles any signal or error. */
		if (ed_execute_command(editor, input, line, &quit) != 0) {
			if (ed_sighup_flag) {
				ed_save_hup(editor);
				editor->error = 1;
				break;
			}
			if (ed_sigint_flag) {
				ed_sigint_flag = 0;
				fputs("\n?\n", stdout);
				fflush(stdout);
				editor->error = 1;
				continue;
			}
			if (editor->last_error[0] == '\0')
				(void)ed_editor_fail(editor, strerror(errno));
			editor_report_error(editor);
		} else if (ed_sighup_flag) {
			ed_save_hup(editor);
			editor->error = 1;
			break;
		} else if (ed_sigint_flag) {
			ed_sigint_flag = 0;
			fputs("\n?\n", stdout);
			fflush(stdout);
			editor->error = 1;
		}
	}
	free(line);

	/* Reports a stream read error if the loop exited with length < 0. */
	if (length < 0 && !ed_sighup_flag && errno != EINTR) {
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

/*
 * Parses and executes one command line against editor.
 */
int
ed_execute_command(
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
		editor->warned_cmd = 0;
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

	/* Enforces nesting restrictions for g/v and G/V subcommands. */
	if (editor->in_global == 1 && strchr("gGvV!", command) != NULL) {
		errno = EINVAL;
		return ed_editor_fail(editor, "command not allowed in global");
	}
	if (editor->in_global == 2 && strchr("aicgGvV", command) != NULL) {
		errno = EINVAL;
		return ed_editor_fail(editor, "command not allowed in interactive global");
	}

	/* Resets the modified-warning latch for any command other than e or q. */
	if (command != 'e' && command != 'q')
		editor->warned_cmd = 0;

	/* Refuses wq, which would be read as a write to a file named q. */
	if (command == 'w' && *cursor == 'q') {
		errno = EINVAL;
		return ed_editor_fail(editor, "invalid command");
	}

	/* Skips spaces before arguments for commands that take filenames. */
	if (strchr("frweE", command) != NULL) {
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
	    strchr("aiQqHhPfrweE=u!", command) == NULL) {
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
		if (result < 0)
			return -1;
		if (result == 0 && editor->in_global == 0) {
			errno = EINVAL;
			return ed_editor_fail(editor, "no match");
		}
		return 0;
	case 'g':
		return ed_global_command(editor, input, range, cursor, 0, quit);
	case 'v':
		return ed_global_command(editor, input, range, cursor, 1, quit);
	case 'G':
		return ed_global_interactive(editor, input, range, cursor, 0, quit);
	case 'V':
		return ed_global_interactive(editor, input, range, cursor, 1, quit);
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
	case 'e':
	case 'E':
		if (range.addressed) {
			editor->warned_cmd = 0;
			errno = EINVAL;
			return ed_editor_fail(editor, "unexpected address");
		}
		if (command == 'e' && editor->modified &&
		    editor->warned_cmd != 'e') {
			editor->warned_cmd = 'e';
			return ed_editor_fail(editor, "warning: file modified");
		}
		editor->warned_cmd = 0;
		path = *cursor == '\0' ? editor->filename : cursor;
		if (path == NULL) {
			errno = EINVAL;
			return ed_editor_fail(editor, "no current filename");
		}
		return ed_edit_file(editor, path, 0);
	case 'r':
		path = *cursor == '\0' ? editor->filename : cursor;
		after_line = range.addressed ? range.last : editor->buffer.count;
		if (path == NULL) {
			errno = EINVAL;
			return ed_editor_fail(editor, "no current filename");
		}
		return ed_read_file_at(editor, path, after_line);
	case 'w':
		path = *cursor == '\0' ? editor->filename : cursor;
		if (path == NULL) {
			errno = EINVAL;
			return ed_editor_fail(editor, "no current filename");
		}
		if (editor->buffer.count == 0) {
			if (range.addressed) {
				errno = EINVAL;
				return ed_editor_fail(editor, "invalid address");
			}
			first = 0;
			last = 0;
		} else {
			first = range.addressed ? range.first : 1;
			last = range.addressed ? range.last : editor->buffer.count;
		}
		if (ed_write_file(editor, path, first, last) != 0)
			return -1;
		if (path[0] != '!') {
			if (editor->filename == NULL) {
				name = strdup(path);
				if (name == NULL)
					return ed_editor_fail(editor, "out of memory");
				editor->filename = name;
			}
			if (!range.addressed ||
			    (first == 1 && last == editor->buffer.count))
				editor->modified = 0;
		}
		return 0;
	case '!':
		if (range.addressed) {
			errno = EINVAL;
			return ed_editor_fail(editor, "unexpected address");
		}
		return ed_shell_command(editor, cursor);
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
			editor->warned_cmd = 0;
			errno = EINVAL;
			return ed_editor_fail(editor, "invalid command");
		}
		if (editor->modified && editor->warned_cmd != 'q') {
			editor->warned_cmd = 'q';
			return ed_editor_fail(editor, "warning: file modified");
		}
		editor->warned_cmd = 0;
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
	length = 0;

	/* Reads and inserts each input line until a lone dot, signal, or EOF. */
	while (!ed_sigint_flag && !ed_sighup_flag &&
	       (length = ed_input_line(input, &line, &capacity)) > 0) {
		if (ed_sigint_flag || ed_sighup_flag)
			break;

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

	/* Aborts input mode when interrupted by a signal, leaving entered lines intact. */
	if (ed_sigint_flag || ed_sighup_flag) {
		if (input->stream != NULL)
			clearerr(input->stream);
		return -1;
	}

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
