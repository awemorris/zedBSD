/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The line mode of ex: reading commands one line at a time, the input
 * mode that append, insert and change use, the messages, and the strings
 * that the commands build their text in.
 */

#include "userland/base/vi/vi.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The longest message ex writes; a longer one is cut. */
#define EX_LINE_MESSAGE_LENGTH 1024U

/*
 * How ex_read_line ended: a line was read, the input is over, or a
 * signal cut the read short.
 */
#define EX_READ_LINE 0
#define EX_READ_END 1
#define EX_READ_SIGNAL 2

/*
 * Which signals reached the process while ex waited for a command.
 *
 * The handler only sets them; the loop that reads commands looks at them
 * between two lines.  They are zero whenever no ex command loop runs.
 */
static volatile sig_atomic_t ex_interrupt_requested;
static volatile sig_atomic_t ex_hangup_requested;

/*
 * The bytes of the line last read from the standard input.
 *
 * One storage serves every read, so that a long line costs one allocation
 * for the whole session.  It lives until the program ends.
 */
static char *ex_line_storage;
static size_t ex_line_capacity;

#ifndef _WIN32
static void ex_signal_handler(int number);
#else
static ssize_t read_stdin_line(char **storage, size_t *capacity);
#endif
static int input_from_feed(struct vi_editor *editor, struct ex_string *text, int *finished);
static int input_from_terminal(struct vi_editor *editor, struct ex_string *text, int *finished);
static int input_from_stdin(struct vi_editor *editor, struct ex_string *text, int *finished);
static void handle_end_of_input(struct vi_editor *editor);
static int apply_input_options(struct vi_editor *editor, size_t after_line, int toggle, struct ex_string *text);

/*
 * Runs ex commands read a line at a time from the standard input until
 * one of them quits, asks for the screen, or the input ends.
 *
 * Returns 0.  quit is set when the session is over, and ex_visual when
 * the caller is to go on in visual mode.
 */
int
ex_run(
	struct vi_editor *editor)
{
#ifndef _WIN32
	struct sigaction action;
	struct sigaction old_interrupt;
	struct sigaction old_hangup;
	struct sigaction old_terminate;
	sigset_t unblock;
	sigset_t old_mask;
#endif
	struct ex_string line;
	int status;
	int is_terminal;
	int result;

	/* Starts with no signal noted and no request to go to the screen. */
	ex_interrupt_requested = 0;
	ex_hangup_requested = 0;
	editor->ex_visual = 0;

#ifndef _WIN32
	/* Takes the signals that end a command or the session, without restarting a read. */
	memset(&action, 0, sizeof(action));
	action.sa_handler = ex_signal_handler;
	(void)sigemptyset(&action.sa_mask);
	action.sa_flags = 0;
	(void)sigaction(SIGINT, &action, &old_interrupt);
	(void)sigaction(SIGHUP, &action, &old_hangup);
	(void)sigaction(SIGTERM, &action, &old_terminate);

	/* The visual editor blocks these signals, so they are let through while commands are read. */
	(void)sigemptyset(&unblock);
	(void)sigaddset(&unblock, SIGINT);
	(void)sigaddset(&unblock, SIGHUP);
	(void)sigaddset(&unblock, SIGTERM);
	(void)sigprocmask(SIG_UNBLOCK, &unblock, &old_mask);
#endif

	/* An interactive session writes the prompt; a script does not. */
	is_terminal = isatty(STDIN_FILENO);
	ex_string_init(&line);

	/* Reads and runs one command line at a time. */
	while (!editor->quit && !editor->ex_visual) {
		/* Asks for the next command. */
		if (editor->options.prompt && !editor->silent) {
			(void)fputs(":", stdout);
			(void)fflush(stdout);
		}

		/* Reads the line. */
		status = ex_read_line(editor, &line);

		/* A hangup or a termination ends the session at once. */
		if (ex_hangup_requested) {
			handle_end_of_input(editor);
			break;
		}

		/* An interrupt stops a session that no person types into, and only the line in a terminal. */
		if (ex_interrupt_requested) {
			ex_interrupt_requested = 0;
			if (!is_terminal) {
				editor->quit = 1;
				editor->exit_status = 1;
				break;
			}

			(void)fputs("Interrupt\n", stderr);
		}

		/* A signal that needs no action only cut the read short; the line is read again. */
		if (status == EX_READ_SIGNAL) {
			continue;
		}

		/* The end of the input is a hangup. */
		if (status == EX_READ_END) {
			handle_end_of_input(editor);
			break;
		}

		/* Runs the command as one change for u. */
		(void)vi_undo_begin(editor);
		result = ex_execute(editor, line.data, 0);
		vi_undo_end(editor);
		(void)fflush(stdout);

		/* A script stops at the first command that failed. */
		if (result != 0 && editor->silent) {
			editor->quit = 1;
			editor->exit_status = 1;
			break;
		}
	}

	/* Gives the signals back as they were. */
	ex_string_free(&line);
#ifndef _WIN32
	(void)sigprocmask(SIG_SETMASK, &old_mask, NULL);
	(void)sigaction(SIGINT, &old_interrupt, NULL);
	(void)sigaction(SIGHUP, &old_hangup, NULL);
	(void)sigaction(SIGTERM, &old_terminate, NULL);
#endif

	/* Succeeded: the caller reads quit and ex_visual. */
	return 0;
}

/*
 * Reads the lines of an append, an insert or a change, up to a line that
 * holds only a period, and adds them after a line.
 *
 * after_line is the line they follow (0 for the start of the buffer).
 * toggle is set when the command had a bang, which turns the autoindent
 * option the other way for these lines.  The autoindent and beautify
 * options change the lines as they are taken in.  Returns the number of
 * lines added, or -1 when they could not be.
 */
int
ex_input_text(
	struct vi_editor *editor,
	size_t after_line,
	int toggle)
{
	struct ex_string text;
	size_t lines;
	size_t index;
	int finished;
	int error;
	int result;

	/* Collects the lines in one text so that the buffer changes only once. */
	ex_string_init(&text);
	finished = 0;
	while (!finished) {
		if (editor->feed != NULL) {
			error = input_from_feed(editor, &text, &finished);
		} else if (editor->ex_mode) {
			error = input_from_stdin(editor, &text, &finished);
		} else {
			error = input_from_terminal(editor, &text, &finished);
		}

		/* Gives up the lines when the text could not be held. */
		if (error != 0) {
			ex_string_free(&text);
			ex_error(editor, "Out of memory");
			return -1;
		}
	}

	/* The autoindent and beautify options change what was typed. */
	error = apply_input_options(editor, after_line, toggle, &text);
	if (error != 0) {
		ex_string_free(&text);
		ex_error(editor, "Out of memory");
		return -1;
	}

	/* Counts the lines that were typed. */
	lines = 0;
	for (index = 0; index < text.length; index++) {
		if (text.data[index] == '\n') {
			lines++;
		}
	}

	/* No line was typed: nothing is added. */
	if (lines == 0) {
		ex_string_free(&text);
		return 0;
	}

	/* Puts the lines into the buffer after the given line. */
	result = ex_lines_insert(editor, after_line, text.data, text.length);
	ex_string_free(&text);
	if (result != 0) {
		return -1;
	}

	/* Succeeded: the number of lines added. */
	return (int)lines;
}

/*
 * Reads the line that continues a command whose last character was a
 * backslash: the next line of the commands being run, or the next line
 * typed in line mode.
 *
 * Returns 0 with the line, or 1 when there is no more input (as on the
 * screen, where a command line is one line).
 */
int
ex_continue_line(
	struct vi_editor *editor,
	struct ex_string *line)
{
	const char *start;
	const char *end;
	int status;
	int error;

	/* The commands being run carry their own following lines. */
	if (editor->feed != NULL) {
		start = *editor->feed;
		if (*start == '\0') {
			return 1;
		}

		/* Takes the line out of the text being run. */
		end = strchr(start, '\n');
		if (end == NULL) {
			end = start + strlen(start);
		}
		line->length = 0;
		error = ex_string_append(line, start, (size_t)(end - start));
		if (error != 0) {
			return 1;
		}
		*editor->feed = end;
		if (*end == '\n') {
			*editor->feed = end + 1;
		}

		/* Succeeded. */
		return 0;
	}

	/* Line mode reads the next line from the input. */
	if (!editor->ex_mode) {
		return 1;
	}
	status = ex_read_line(editor, line);
	if (status != EX_READ_LINE) {
		return 1;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Reports an error: on the standard error in line mode, or as the
 * message line of the screen.
 *
 * The command that fails sets ex_failed, and in a script (-s) the status
 * of the program becomes 1.
 */
void
ex_error(
	struct vi_editor *editor,
	const char *format,
	...)
{
	char text[EX_LINE_MESSAGE_LENGTH];
	va_list arguments;
	char *hint;

	/* Builds the message. */
	va_start(arguments, format);
	(void)vsnprintf(text, sizeof(text), format, arguments);
	va_end(arguments);

	/* The terse option drops the hint in parentheses that ends a message. */
	if (editor->options.terse) {
		hint = strstr(text, " (");
		if (hint != NULL) {
			*hint = '\0';
		}
	}

	/* Notes the failure for the command line that runs. */
	editor->ex_failed = 1;

	/* The errorbells option rings the bell of the terminal. */
	if (editor->options.errorbells) {
		if (editor->ex_mode) {
			(void)fputc('\007', stderr);
		} else {
			vi_bell(editor);
		}
	}

	/* The screen shows the message on its last line. */
	if (!editor->ex_mode) {
		vi_message(editor, text);
		return;
	}

	/* Line mode writes it to the standard error, after what is already written. */
	(void)fflush(stdout);
	(void)fprintf(stderr, "%s\n", text);
	if (editor->silent) {
		editor->exit_status = 1;
	}
}

/*
 * Reports something that happened: on the standard output in line mode
 * unless the session is a script, or as the message line of the screen.
 */
void
ex_info(
	struct vi_editor *editor,
	const char *format,
	...)
{
	char text[EX_LINE_MESSAGE_LENGTH];
	va_list arguments;

	/* Builds the message. */
	va_start(arguments, format);
	(void)vsnprintf(text, sizeof(text), format, arguments);
	va_end(arguments);

	/* The screen shows the message on its last line. */
	if (!editor->ex_mode) {
		vi_message(editor, text);
		return;
	}

	/* A script does not want the information. */
	if (editor->silent) {
		return;
	}

	/* Line mode writes it to the standard output. */
	(void)fprintf(stdout, "%s\n", text);
}

/*
 * Writes one line of the output of a command such as print.
 *
 * Line mode writes it to the standard output.  The screen has room for
 * one message line, so it shows the last line written; all of the lines
 * are kept for the typed : line that wrote them to show.
 */
void
ex_write_line(
	struct vi_editor *editor,
	const char *text,
	size_t length)
{
	size_t room;

	/* The screen keeps the line as its message, cut to fit, and in the list of lines the command wrote. */
	if (!editor->ex_mode) {
		if (editor->output_count < EX_OUTPUT_LINE_LIMIT) {
			if (ex_string_append(&editor->output, text, length) == 0) {
				if (ex_string_append(&editor->output, "\n", 1) == 0)
					editor->output_count++;
			}
		}

		room = sizeof(editor->message) - 1;
		if (length > room) {
			length = room;
		}
		memcpy(editor->message, text, length);
		editor->message[length] = '\0';
		return;
	}

	/* Line mode writes the line and its newline. */
	(void)fwrite(text, 1, length, stdout);
	(void)fputc('\n', stdout);
}

/*
 * Writes what is waiting in the standard output, before another program
 * writes to the same place.
 */
void
ex_flush(
	struct vi_editor *editor)
{
	UNUSED_PARAMETER(editor);

	/* The output is complete before the other program starts. */
	(void)fflush(stdout);
}

/*
 * Tells whether the interrupt key was pressed while a command ran.
 */
int
ex_interrupted(void)
{
	/* The flag is set by the signal handler. */
	if (ex_interrupt_requested) {
		return 1;
	}

	/* No interrupt arrived. */
	return 0;
}

/*
 * Reads one line from the standard input, without its newline, into a
 * string that the caller owns.
 *
 * Returns EX_READ_LINE, EX_READ_END at the end of the input, or
 * EX_READ_SIGNAL when a signal cut the read short.
 */
int
ex_read_line(
	struct vi_editor *editor,
	struct ex_string *line)
{
	ssize_t count;
	int error;
	int result;

	UNUSED_PARAMETER(editor);

	/*
	 * Reads up to the newline.  The end of the input does not set errno, so
	 * an old EINTR has to go first.
	 */
	errno = 0;
#ifndef _WIN32
	count = getline(&ex_line_storage, &ex_line_capacity, stdin);
#else
	count = read_stdin_line(&ex_line_storage, &ex_line_capacity);
#endif
	if (count < 0) {
		/* A signal cut the read short; the caller looks at which one. */
		error = errno;
		if (error == EINTR) {
			clearerr(stdin);
			return EX_READ_SIGNAL;
		}

		/*
		 * The end of the input, or a read that cannot go on.  An end
		 * typed at a terminal answers this read only: the text or the
		 * question it ends is followed by more commands.
		 */
		clearerr(stdin);
		return EX_READ_END;
	}

	/* The newline is not part of the line. */
	if (count > 0) {
		if (ex_line_storage[count - 1] == '\n') {
			count--;
		}
	}

	/* Hands the line to the caller. */
	line->length = 0;
	if (line->data != NULL) {
		line->data[0] = '\0';
	}
	result = ex_string_append(line, ex_line_storage, (size_t)count);
	if (result != 0) {
		return EX_READ_END;
	}

	/* Succeeded: one line was read. */
	return EX_READ_LINE;
}

/*
 * Starts an empty string.
 */
void
ex_string_init(
	struct ex_string *string)
{
	/* No storage until the first text arrives. */
	string->data = NULL;
	string->length = 0;
	string->capacity = 0;
}

/*
 * Releases a string and leaves it empty.
 */
void
ex_string_free(
	struct ex_string *string)
{
	/* Gives back the storage. */
	free(string->data);
	ex_string_init(string);
}

/*
 * Adds bytes to the end of a string, which stays ended by a NUL.
 *
 * Returns 0, or ENOMEM with the string unchanged.
 */
int
ex_string_append(
	struct ex_string *string,
	const char *text,
	size_t length)
{
	char *grown;
	size_t needed;
	size_t capacity;

	/* Makes room for the bytes and the NUL. */
	needed = string->length + length + 1;
	if (needed > string->capacity) {
		capacity = string->capacity * 2;
		if (capacity < needed) {
			capacity = needed;
		}
		if (capacity < 64) {
			capacity = 64;
		}
		grown = realloc(string->data, capacity);
		if (grown == NULL) {
			return ENOMEM;
		}
		string->data = grown;
		string->capacity = capacity;
	}

	/* Adds the bytes. */
	if (length != 0) {
		memcpy(string->data + string->length, text, length);
	}
	string->length += length;
	string->data[string->length] = '\0';

	/* Succeeded. */
	return 0;
}

#ifndef _WIN32
/* Notes a signal that ends a command or the session. */
static void
ex_signal_handler(
	int number)
{
	/* An interrupt stops the command; the others end the session. */
	if (number == SIGINT) {
		ex_interrupt_requested = 1;
	} else {
		ex_hangup_requested = 1;
	}
}
#else
/* Reads one line of the standard input with its newline, as getline does. */
static ssize_t
read_stdin_line(
	char **storage,
	size_t *capacity)
{
	size_t length;
	size_t grown;
	char *bigger;
	int c;

	length = 0;
	for (;;) {
		c = getc(stdin);
		if (c == EOF) {
			break;
		}
		if (length + 2 > *capacity) {
			grown = *capacity < 128 ? 128 : *capacity * 2;
			bigger = realloc(*storage, grown);
			if (bigger == NULL) {
				errno = ENOMEM;
				return -1;
			}
			*storage = bigger;
			*capacity = grown;
		}
		(*storage)[length++] = (char)c;
		if (c == '\n') {
			break;
		}
	}
	if (length == 0) {
		return -1;
	}
	(*storage)[length] = '\0';
	return (ssize_t)length;
}
#endif

/* Takes the next line of the text being run into the lines of an append, up to the period. */
static int
input_from_feed(
	struct vi_editor *editor,
	struct ex_string *text,
	int *finished)
{
	const char *start;
	const char *end;
	size_t length;
	int error;

	/* The text ended: the input is over. */
	start = *editor->feed;
	if (*start == '\0') {
		*finished = 1;
		return 0;
	}

	/* Finds the end of the line. */
	end = strchr(start, '\n');
	if (end == NULL) {
		end = start + strlen(start);
	}
	length = (size_t)(end - start);

	/* Takes the line out of the text being run. */
	*editor->feed = end;
	if (*end == '\n') {
		*editor->feed = end + 1;
	}

	/* A period alone ends the input. */
	if (length == 1 && start[0] == '.') {
		*finished = 1;
		return 0;
	}

	/* Keeps the line, with its newline. */
	error = ex_string_append(text, start, length);
	if (error != 0) {
		return error;
	}
	error = ex_string_append(text, "\n", 1);
	if (error != 0) {
		return error;
	}

	/* Succeeded: one line taken. */
	return 0;
}

/* Reads a line of an append from the screen's command line, up to the period. */
static int
input_from_terminal(
	struct vi_editor *editor,
	struct ex_string *text,
	int *finished)
{
	int accepted;
	int error;

	/* An abandoned line ends the input. */
	accepted = vi_read_line(editor, '>');
	if (!accepted) {
		*finished = 1;
		return 0;
	}

	/* A period alone ends the input. */
	if (editor->input[0] == '.' && editor->input[1] == '\0') {
		*finished = 1;
		return 0;
	}

	/* Keeps the line, with its newline. */
	error = ex_string_append(text, editor->input, strlen(editor->input));
	if (error != 0) {
		return error;
	}
	error = ex_string_append(text, "\n", 1);
	if (error != 0) {
		return error;
	}

	/* Succeeded: one line taken. */
	return 0;
}

/* Reads a line of an append from the standard input, up to the period. */
static int
input_from_stdin(
	struct vi_editor *editor,
	struct ex_string *text,
	int *finished)
{
	struct ex_string line;
	int status;
	int error;

	/* Reads one line. */
	ex_string_init(&line);
	status = ex_read_line(editor, &line);
	if (status == EX_READ_END) {
		ex_string_free(&line);
		*finished = 1;
		return 0;
	}

	/* A signal ends the input; the loop that reads commands handles it. */
	if (status == EX_READ_SIGNAL) {
		ex_string_free(&line);
		*finished = 1;
		return 0;
	}

	/* A period alone ends the input. */
	if (line.length == 1 && line.data[0] == '.') {
		ex_string_free(&line);
		*finished = 1;
		return 0;
	}

	/* Keeps the line, with its newline. */
	error = ex_string_append(text, line.data, line.length);
	if (error == 0) {
		error = ex_string_append(text, "\n", 1);
	}
	ex_string_free(&line);
	if (error != 0) {
		return error;
	}

	/* Succeeded: one line taken. */
	return 0;
}

/* Ends the session after the input ended or a hangup came, keeping unwritten changes. */
static void
handle_end_of_input(
	struct vi_editor *editor)
{
	int modified;

	/* Changes that were never written go to a recovery file and the status says so. */
	modified = vi_undo_modified(editor);
	if (modified) {
		vi_file_recover(editor);
		editor->exit_status = 1;
	}

	/* The session is over. */
	editor->quit = 1;
}

/*
 * Changes the lines of an append, an insert or a change after they were
 * taken in, as the options ask.
 *
 * With autoindent each line starts with the indent of the line before it
 * (the first, with the indent of the line it follows).  A line with
 * nothing but what autoindent supplied is left empty.  A CONTROL-D at the
 * start of a line takes one shiftwidth off the indent, a 0 and then a
 * CONTROL-D takes it all off, and a ^ and then a CONTROL-D takes it off
 * for the line only.  With beautify the control characters that print
 * nothing are dropped, tab, newline and form feed excepted.
 *
 * Returns 0, or ENOMEM.
 */
static int
apply_input_options(
	struct vi_editor *editor,
	size_t after_line,
	int toggle,
	struct ex_string *text)
{
	struct ex_string result;
	const struct vi_line *above;
	char indent[512];
	size_t start;
	size_t end;
	size_t position;
	size_t columns;
	size_t restore;
	size_t used;
	size_t scan;
	size_t out_start;
	int autoindent;
	int zero_once;
	int empty;
	int error;

	/* Nothing to do when neither option is in effect. */
	autoindent = editor->options.autoindent;
	if (toggle) {
		autoindent = !autoindent;
	}

	if (!autoindent && !editor->options.beautify) {
		return 0;
	}

	/* The indent of the line the text follows is where the lines start. */
	columns = 0;
	if (autoindent && after_line >= 1 && after_line <= editor->buffer.count && ex_line_count(editor) > 0) {
		above = &editor->buffer.lines[after_line - 1];
		columns = vi_indent_columns(above->text, above->length, editor->options.tabstop);
	}

	/* Builds the new text line by line. */
	ex_string_init(&result);
	error = ex_string_append(&result, "", 0);
	start = 0;
	while (error == 0 && start < text->length) {
		end = start;
		while (end < text->length && text->data[end] != '\n') {
			end++;
		}

		/* The keys at the start of a line that change the indent. */
		position = start;
		zero_once = 0;
		restore = columns;
		if (autoindent && position < end) {
			if (text->data[position] == 0x04) {
				columns = vi_indent_decrease(columns, editor->options.shiftwidth);
				position++;
			} else if (position + 1 < end && text->data[position] == '0' && text->data[position + 1] == 0x04) {
				columns = 0;
				position += 2;
			} else if (position + 1 < end && text->data[position] == '^' && text->data[position + 1] == 0x04) {
				zero_once = 1;
				columns = 0;
				position += 2;
			}
		}

		/* The text of the line, with its dropped characters not counted. */
		empty = 1;
		for (scan = position; scan < end; scan++) {
			if (!editor->options.beautify || (unsigned char)text->data[scan] >= 0x20 || text->data[scan] == '\t' || text->data[scan] == '\f') {
				empty = 0;
				break;
			}
		}

		/* An empty line keeps no indent. */
		out_start = result.length;
		if (!empty && autoindent) {
			used = vi_indent_text(indent, sizeof(indent), columns, editor->options.tabstop);
			error = ex_string_append(&result, indent, used);
		}

		for (; error == 0 && !empty && position < end; position++) {
			if (editor->options.beautify && (unsigned char)text->data[position] < 0x20 && text->data[position] != '\t' && text->data[position] != '\f') {
				continue;
			}

			error = ex_string_append(&result, text->data + position, 1);
		}

		if (error == 0) {
			error = ex_string_append(&result, "\n", 1);
		}

		/* The next line starts with the indent this line ended up with. */
		if (autoindent && !empty) {
			if (zero_once) {
				columns = restore;
			} else {
				columns = vi_indent_columns(result.data + out_start, result.length - out_start, editor->options.tabstop);
			}
		} else if (zero_once) {
			columns = restore;
		}

		start = end + 1;
	}

	/* Takes the new text in place of the old. */
	if (error != 0) {
		ex_string_free(&result);
		return error;
	}

	ex_string_free(text);
	*text = result;

	/* Succeeded. */
	return 0;
}
