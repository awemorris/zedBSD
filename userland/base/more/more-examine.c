/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Examines other files, edits the file, tells where the screen is, and shows
 * the summary of the commands of the more command.
 */

#include "userland/base/more/more.h"
#include "userland/base/common/command.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#include <wordexp.h>

/* The name the help is shown under. */
#define MORE_HELP_NAME "help"

/*
 * What the screen of the more command stands at while the help is shown in
 * its place, kept to be put back.
 */
struct more_saved {
	struct more_file file;
	struct more_place top;
	struct more_place previous;
	int previous_valid;
	int clean;
	int operand_count;
	size_t mark_line[MORE_MARK_COUNT];
	int mark_set[MORE_MARK_COUNT];
};

/*
 * The lines of the summary of the commands the h command shows.
 *
 * The summary is written to a temporary file when it is wanted, so that it
 * is shown as any other file is.
 */
static const char *const more_help_lines[] = {
	"Commands (a count typed before a command is its argument):",
	"h             Show this summary",
	"q  :q  ZZ     Exit more",
	"f  ^F         Scroll forward a screenful, or count lines",
	"b  ^B         Scroll backward a screenful, or count lines",
	"space         Scroll forward a screenful, or count lines",
	"j  NL         Scroll forward a line, or count lines",
	"k             Scroll backward a line, or count lines",
	"d  ^D         Scroll forward half a screenful; a count is kept",
	"u  ^U         Scroll backward half a screenful; a count is kept",
	"s             Skip count lines past the screen (one by default)",
	"g             Go to line count (the first line by default)",
	"G             Go to line count (the last screen by default)",
	"r  ^L         Draw the screen again",
	"R             Read the file again and draw the screen",
	"m letter      Mark the current position with a lowercase letter",
	"' letter      Return to the mark of the letter",
	"''            Return to where the last large movement came from",
	"/pattern      Search forward for the count-th line with the pattern",
	"/!pattern     Search forward for lines without the pattern",
	"?pattern      Search backward for the count-th line with the pattern",
	"n  N          Repeat the search, or repeat it the other way",
	":e [file]     Examine a file: none is this file again, # the previous",
	":n  :p        Examine the next or the previous file, or count files on",
	"v             Edit the file with the editor named by EDITOR (vi if none)",
	"=  ^G         Tell the file, and where the screen is in it",
	NULL
};

static int more_examine_target(struct more_state *state, const char *target);
static int more_run_program(struct more_state *state, char *const argv[]);
static int more_help_open(struct more_file *file);
static int more_help_loop(struct more_state *state);
static void more_help_replay(struct more_state *state, const unsigned char *typed, size_t length);

/*
 * Runs the :e command: reads a file name and examines the file.  No name
 * is the file shown, and # is the file examined before it.
 */
int
more_examine_command(
	struct more_state *state)
{
	char text[MORE_INPUT_MAX];
	char target[MORE_NAME_MAX];
	wordexp_t words;
	const char *name;
	size_t length;
	int status;
	int error;

	/* Reads the line that follows the command. */
	status = more_line_input(state, ":e ", text, sizeof(text));
	if (status < 0)
		return MORE_CMD_QUIT;

	/* A line that was dropped does nothing. */
	if (status == 0) {
		more_input_cancel(state);
		return MORE_CMD_DONE;
	}

	/* The blanks around the name are not part of it. */
	name = text;
	while (*name == ' ' || *name == '\t')
		name++;

	/* Finds where the name ends, leaving out the blanks after it. */
	length = strlen(name);
	while (length > 0 && (name[length - 1U] == ' ' || name[length - 1U] == '\t'))
		length--;

	/* A file that is changed in this command is named by the target. */
	target[0] = '\0';

	/* No name is the file shown. */
	if (length == 0) {
		snprintf(target, sizeof(target), "%s", state->current_operand);
	} else if (length == 1U && name[0] == '#') {
		/* A number sign is the file examined before. */
		if (!state->previous_name_set) {
			more_report(state, "No previous file");
			return MORE_CMD_DONE;
		}

		/* The file examined before is the one to examine. */
		snprintf(target, sizeof(target), "%s", state->previous_name);
	} else {
		/* Any other name goes through the expansions of the shell, and must make one word. */
		text[name - text + (ptrdiff_t)length] = '\0';
		error = wordexp(name, &words, 0);
		if (error != 0) {
			more_report(state, "Cannot expand the file name");
			return MORE_CMD_DONE;
		}

		/* More than one word, or none, is not a file. */
		if (words.we_wordc != 1U) {
			wordfree(&words);
			more_report(state, "Too many files");
			return MORE_CMD_DONE;
		}

		/* Takes the word, if it fits. */
		length = strlen(words.we_wordv[0]);
		if (length >= sizeof(target)) {
			wordfree(&words);
			more_report(state, "File name too long");
			return MORE_CMD_DONE;
		}

		/* Takes the word as the name. */
		memcpy(target, words.we_wordv[0], length + 1U);
		wordfree(&words);
	}

	/* Examines the file. */
	status = more_examine_target(state, target);

	/* Succeeded: the file is examined, or the reason it is not is told. */
	return status;
}

/*
 * Runs the :n and :p commands: examines the file that is count files on in
 * the list, or the next that can be read when it cannot.
 */
int
more_examine_step(
	struct more_state *state,
	int forward,
	unsigned long count,
	int have_count)
{
	struct more_file opened;
	char text[MORE_NAME_MAX + 80];
	const char *operand;
	unsigned long step;
	long target;
	int is_stdin;
	int error;

	/* The count is how many files on. */
	step = 1;
	if (have_count)
		step = count;

	/* The help is not a file in the list. */
	if (state->in_help) {
		more_ring(state);
		return MORE_CMD_DONE;
	}

	/* The file the count names has to be in the list. */
	if (forward) {
		if (step >= (unsigned long)(state->operand_count - state->operand_index)) {
			more_report(state, "No next file");
			return MORE_CMD_DONE;
		}

		/* The file the count names is that many on in the list. */
		target = (long)state->operand_index + (long)step;
	} else {
		if (step > (unsigned long)state->operand_index) {
			more_report(state, "No previous file");
			return MORE_CMD_DONE;
		}

		/* The file the count names is that many back in the list. */
		target = (long)state->operand_index - (long)step;
	}

	/* Opens the file, or the next one in the direction when it cannot be read. */
	for (;;) {
		operand = state->operands[target];
		text[0] = '\0';
		error = -1;
		is_stdin = (strcmp(operand, "-") == 0);
		if (is_stdin && state->stdin_used)
			snprintf(text, sizeof(text), "Cannot re-examine standard input");
		else
			error = more_file_open(&opened, operand, state->options->squeeze);

		/* A file that opened is the one to show. */
		if (error == 0)
			break;

		/* A file that cannot be read is told, and the exit status says so. */
		if (error > 0)
			snprintf(text, sizeof(text), "%s: %s", operand, strerror(error));

		/* The exit status says that a file could not be read. */
		state->exit_status = 1;
		more_report(state, text);

		/* Tries the file after it, until the list ends. */
		if (forward)
			target++;
		else
			target--;

		/* The end of the list ends the search for a file that can be read. */
		if (target < 0 || target >= (long)state->operand_count)
			return MORE_CMD_DONE;
	}

	/* The new file replaces the one shown, and takes its place in the list. */
	state->operand_index = (int)target;
	more_note_file(state, operand);
	more_file_close(&state->file);
	state->file = opened;

	/* Succeeded: the new file is shown. */
	return MORE_CMD_FILE;
}

/*
 * Runs the :t command: reads a tag, which this system cannot find.
 */
int
more_tag_command(
	struct more_state *state)
{
	char text[MORE_INPUT_MAX];
	int status;

	/* Reads the line that follows the command. */
	status = more_line_input(state, ":t ", text, sizeof(text));
	if (status < 0)
		return MORE_CMD_QUIT;

	/* A line that was dropped does nothing. */
	if (status == 0) {
		more_input_cancel(state);
		return MORE_CMD_DONE;
	}

	/* Tags need a tags file, which this system does not make. */
	more_report(state, "Tags are not supported");

	/* Succeeded: the command is told to be unsupported. */
	return MORE_CMD_DONE;
}

/*
 * Runs the v command: edits the file with the editor EDITOR names, and
 * shows the file again, from the same line, when the editor ends.
 */
int
more_edit_file(
	struct more_state *state)
{
	struct termios current;
	struct more_place place;
	const char *editor;
	const char *word_end;
	const char *base;
	const char *scan;
	char *command;
	char *argv[7];
	char number[32];
	size_t size;
	int status;
	int named_vi;
	int mode_saved;

	/* The help is not a file, and neither is the standard input. */
	if (state->in_help || state->quiet) {
		more_ring(state);
		return MORE_CMD_DONE;
	}

	/* The standard input is not a file to edit. */
	if (state->file.is_stdin) {
		more_report(state, "Cannot edit standard input");
		return MORE_CMD_DONE;
	}

	/* Neither is a file that was copied as it was read. */
	if (!state->file.seekable) {
		more_report(state, "Cannot edit this file");
		return MORE_CMD_DONE;
	}

	/* Finds the editor: EDITOR, or vi when it is unset or empty. */
	editor = getenv("EDITOR");
	if (editor == NULL || editor[0] == '\0')
		editor = "vi";

	/* The last component of the first word of the editor tells whether it takes -c. */
	while (*editor == ' ' || *editor == '\t')
		editor++;

	/* Finds the end of the first word of the editor, and the last component of that word. */
	word_end = editor;
	while (*word_end != '\0' && *word_end != ' ' && *word_end != '\t')
		word_end++;


	/* The last component is what follows the last slash. */
	base = editor;
	for (scan = editor; scan < word_end; scan++) {
		if (*scan == '/')
			base = scan + 1;
	}

	/* Only vi and ex are told the line to start at. */
	named_vi = 0;
	if (word_end - base == 2) {
		if (base[0] == 'v' && base[1] == 'i')
			named_vi = 1;
		else if (base[0] == 'e' && base[1] == 'x')
			named_vi = 1;
	}

	/* Makes the command that runs the editor, at the line on the first row of the screen for vi and ex. */
	size = strlen(editor) + sizeof(" -c  \"$1\"") + sizeof(number);
	command = (char *)malloc(size);
	if (command == NULL) {
		more_report(state, "Out of memory");
		return MORE_CMD_DONE;
	}

	/* The editor is given the line when it is vi or ex. */
	if (named_vi) {
		snprintf(number, sizeof(number), "%lu", (unsigned long)state->top.line + 1UL);
		snprintf(command, size, "%s -c %s \"$1\"", editor, number);
	} else {
		snprintf(command, size, "%s \"$1\"", editor);
	}

	/* Builds the argument list: sh -c -- command more path. */
	argv[0] = "sh";
	argv[1] = "-c";
	argv[2] = "--";
	argv[3] = command;
	argv[4] = "more";
	argv[5] = (char *)state->file.name;
	argv[6] = NULL;

	/* Puts the terminal back as it was found while the editor has it. */
	mode_saved = (tcgetattr(state->screen.input, &current) == 0);
	tcsetattr(state->screen.input, TCSANOW, &state->screen.saved);
	command_write_all(state->screen.input, "\r\033[K", 4);
	state->prompt_shown = 0;

	/* Runs the editor and waits for it. */
	status = more_run_program(state, argv);
	free(command);

	/* Takes the terminal again. */
	if (mode_saved)
		tcsetattr(state->screen.input, TCSANOW, &current);

	/* An editor that could not be started is told. */
	if (status < 0) {
		more_move(state, state->top, MORE_SHOW_REDRAW);
		more_report(state, "Cannot run the editor");
		return MORE_CMD_DONE;
	}

	/* The file may have changed: it is read again, and the screen is drawn from the same line. */
	more_file_reload(&state->file);
	state->cache_valid = 0;
	more_line_place(state, (unsigned long)state->top.line, &place);
	more_move(state, place, MORE_SHOW_REDRAW);

	/* Succeeded: the file is shown again. */
	return MORE_CMD_DONE;
}

/*
 * Runs the = command: tells the name of the file, its place among the files,
 * and where the line after the screen is in the file.
 */
int
more_position_report(
	struct more_state *state)
{
	struct more_place place;
	struct more_place next;
	char text[MORE_NAME_MAX + 160];
	long long offset;
	long long total;
	size_t moved;
	size_t line;
	int short_screen;
	int at_end;

	/* Run quietly, nothing is said. */
	if (state->quiet)
		return MORE_CMD_DONE;

	/* A file that fits one screen is told briefly. */
	at_end = more_at_end(state);
	short_screen = (state->top.line == 0 && state->top.row == 0 && at_end);

	/* The standard input, a file that cannot be read again at will, and a short file have no position to tell. */
	if (state->file.is_stdin || !state->file.seekable || state->file.total <= 0 || short_screen) {
		snprintf(text, sizeof(text), "\"%s\" file %d/%d", state->file.name, state->operand_index + 1, state->operand_count);
		more_inform(state, text);
		return MORE_CMD_DONE;
	}

	/* The first byte of the line after the last row of the screen is what the position tells. */
	place = state->top;
	more_place_forward(state, &place, state->screen.body - 1U);
	next = place;
	moved = more_place_forward(state, &next, 1U);
	total = (long long)state->file.total;
	if (moved == 1U) {
		line = next.line + 1U;
		offset = (long long)state->file.line[next.line];
	} else {
		/* At the end the position is the end of the file. */
		line = state->file.lines;
		offset = total;
	}

	/* Writes the message. */
	snprintf(text, sizeof(text), "\"%s\" file %d/%d: line %lu, byte %lld of %lld (%lld%%)", state->file.name,
	    state->operand_index + 1, state->operand_count, (unsigned long)line, offset, total, (offset * 100LL) / total);
	more_inform(state, text);

	/* Succeeded: the position is told. */
	return MORE_CMD_DONE;
}

/*
 * Runs the h command: shows the summary of the commands as a file ended by
 * a prompt.  A command that goes on to the next file returns to the file and
 * screen the help was asked from; any other command returns there too, and is
 * then run on the file.
 */
int
more_help(
	struct more_state *state)
{
	struct more_saved saved;
	struct more_file help;
	int error;
	int result;

	/* The help cannot be asked from the help, nor from the -p commands. */
	if (state->in_help || state->quiet) {
		more_ring(state);
		return MORE_CMD_DONE;
	}

	/* Makes the file that holds the summary. */
	error = more_help_open(&help);
	if (error != 0) {
		more_report(state, "Cannot show the help");
		return MORE_CMD_DONE;
	}

	/* Keeps the file and the screen. */
	saved.file = state->file;
	saved.top = state->top;
	saved.previous = state->previous;
	saved.previous_valid = state->previous_valid;
	saved.clean = state->clean;
	saved.operand_count = state->operand_count;
	memcpy(saved.mark_line, state->mark_line, sizeof(saved.mark_line));
	memcpy(saved.mark_set, state->mark_set, sizeof(saved.mark_set));

	/* The help takes the place of the file; no file follows it. */
	state->file = help;
	state->in_help = 1;
	state->operand_count = state->operand_index + 1;
	more_marks_clear(state);
	state->top.line = 0;
	state->top.row = 0;
	state->previous = state->top;
	state->cache_valid = 0;
	state->clean = 1;

	/* Writes the first screen of the help, and its prompt. */
	more_show(state, state->top, MORE_SHOW_REDRAW);
	more_prompt(state);

	/* Reads commands until the person goes back to the file. */
	result = more_help_loop(state);

	/* The file and the screen take their place again. */
	more_file_close(&state->file);
	state->file = saved.file;
	state->top = saved.top;
	state->previous = saved.previous;
	state->previous_valid = saved.previous_valid;
	state->operand_count = saved.operand_count;
	memcpy(state->mark_line, saved.mark_line, sizeof(saved.mark_line));
	memcpy(state->mark_set, saved.mark_set, sizeof(saved.mark_set));
	state->in_help = 0;
	state->cache_valid = 0;
	state->message_shown = 0;

	/* A quit in the help ends the command. */
	if (result == MORE_CMD_QUIT)
		return MORE_CMD_QUIT;

	/* Writes the screen of the file again, as the first screen of a file is written. */
	state->clean = 1;
	more_show(state, state->top, MORE_SHOW_REDRAW);
	more_prompt(state);

	/* Succeeded: the file is shown again. */
	return MORE_CMD_DONE;
}

/*
 * Examines the file a name gives, which has to be a file that can be read
 * again at will.  When it cannot be, the file and the screen shown stay and
 * the reason is told.
 */
static int
more_examine_target(
	struct more_state *state,
	const char *target)
{
	struct more_file opened;
	struct stat status;
	char text[MORE_NAME_MAX + 80];
	size_t length;
	int slot;
	int error;
	int result;
	int is_stdin;
	int is_directory;
	int is_regular;

	/* The help is not a file to leave. */
	if (state->in_help) {
		more_ring(state);
		return MORE_CMD_DONE;
	}

	/* The standard input has been read, and cannot be read again. */
	is_stdin = (strcmp(target, "-") == 0);
	if (is_stdin) {
		more_report(state, "Cannot re-examine standard input");
		return MORE_CMD_DONE;
	}

	/* Only a file that can be read again at will is examined with :e. */
	result = stat(target, &status);
	if (result != 0) {
		snprintf(text, sizeof(text), "%s: %s", target, strerror(errno));
		more_report(state, text);
		return MORE_CMD_DONE;
	}

	/* A directory is not a file to show. */
	is_directory = S_ISDIR(status.st_mode);
	if (is_directory) {
		snprintf(text, sizeof(text), "%s: %s", target, strerror(EISDIR));
		more_report(state, text);
		return MORE_CMD_DONE;
	}

	/* Anything but a regular file cannot be read again at will. */
	is_regular = S_ISREG(status.st_mode);
	if (!is_regular) {
		snprintf(text, sizeof(text), "%s: %s", target, strerror(ESPIPE));
		more_report(state, text);
		return MORE_CMD_DONE;
	}

	/* Keeps the name in the slot the file shown does not use. */
	length = strlen(target);
	if (length >= MORE_NAME_MAX) {
		more_report(state, "File name too long");
		return MORE_CMD_DONE;
	}

	/* Takes the slot the file shown does not use. */
	slot = 1 - state->name_slot;
	memcpy(state->name_buffer[slot], target, length + 1U);

	/* Opens the file; a file that cannot be opened leaves the file and the screen as they are. */
	error = more_file_open(&opened, state->name_buffer[slot], state->options->squeeze);
	if (error != 0) {
		snprintf(text, sizeof(text), "%s: %s", target, strerror(error));
		more_report(state, text);
		return MORE_CMD_DONE;
	}

	/* The new file replaces the one shown; its place in the list stays. */
	state->name_slot = slot;
	more_note_file(state, state->name_buffer[slot]);
	more_file_close(&state->file);
	state->file = opened;

	/* Succeeded: the file is shown. */
	return MORE_CMD_FILE;
}

/*
 * Runs a program and waits for it, with the interrupt and quit keys ignored
 * while it has the terminal.  The program reads the terminal the commands are
 * read from.  Gives the wait status, or -1 when it could not be run.
 */
static int
more_run_program(
	struct more_state *state,
	char *const argv[])
{
	struct sigaction ignore;
	struct sigaction old_interrupt;
	struct sigaction old_quit;
	pid_t child;
	pid_t waited;
	int status;

	/* Ignores the interrupt and quit keys while the program runs. */
	memset(&ignore, 0, sizeof(ignore));
	ignore.sa_handler = SIG_IGN;
	sigemptyset(&ignore.sa_mask);
	sigaction(SIGINT, &ignore, &old_interrupt);
	sigaction(SIGQUIT, &ignore, &old_quit);

	/* Makes the child process. */
	child = fork();
	if (child < 0) {
		sigaction(SIGINT, &old_interrupt, NULL);
		sigaction(SIGQUIT, &old_quit, NULL);
		return -1;
	}

	/* In the child: takes back the signal handling, reads the terminal, and runs the program. */
	if (child == 0) {
		sigaction(SIGINT, &old_interrupt, NULL);
		sigaction(SIGQUIT, &old_quit, NULL);
		dup2(state->screen.input, STDIN_FILENO);
		execv("/bin/sh", argv);
		_exit(127);
	}

	/* Waits for the child, going on after an interrupted wait. */
	status = 0;
	waited = waitpid(child, &status, 0);
	while (waited < 0 && errno == EINTR)
		waited = waitpid(child, &status, 0);

	/* Takes back the signal handling. */
	sigaction(SIGINT, &old_interrupt, NULL);
	sigaction(SIGQUIT, &old_quit, NULL);

	/* A wait that failed is a program that could not be run. */
	if (waited < 0)
		return -1;

	/* Succeeded: reports how the program ended. */
	return status;
}

/*
 * Makes the file that holds the summary of the commands: an unlinked
 * temporary file that is read as a file that can be read again.
 */
static int
more_help_open(
	struct more_file *file)
{
	const char *directory;
	char path[1024];
	size_t index;
	size_t length;
	off_t total;
	int descriptor;
	int length_written;
	int error;

	/* Makes the name of the file in the directory for temporary files. */
	directory = getenv("TMPDIR");
	if (directory == NULL || directory[0] == '\0')
		directory = "/tmp";

	/* Names the file inside the directory. */
	length_written = snprintf(path, sizeof(path), "%s/more.XXXXXX", directory);
	if (length_written < 0 || (size_t)length_written >= sizeof(path))
		return ENAMETOOLONG;

	/* Creates the file and removes its name, so nothing is left behind. */
	descriptor = mkstemp(path);
	if (descriptor < 0)
		return errno;

	/* Removes the name, so nothing is left behind. */
	unlink(path);

	/* Writes each line of the summary. */
	total = 0;
	for (index = 0; more_help_lines[index] != NULL; index++) {
		length = strlen(more_help_lines[index]);
		error = command_write_all(descriptor, more_help_lines[index], length);
		if (error == 0)
			error = command_write_all(descriptor, "\n", 1);

		/* A line that could not be written is an error. */
		if (error != 0) {
			error = errno;
			close(descriptor);
			return error;
		}

		/* Counts the bytes written. */
		total += (off_t)length + 1;
	}

	/* The file is not inherited by a program the editor starts. */
	fcntl(descriptor, F_SETFD, FD_CLOEXEC);

	/* The help is read as any file that can be read again. */
	memset(file, 0, sizeof(*file));
	file->name = MORE_HELP_NAME;
	file->fd = descriptor;
	file->source = -1;
	file->seekable = 1;
	file->total = total;
	file->scan_at_start = 1;

	/* Succeeded: the help is ready to be shown. */
	return 0;
}

/*
 * Reads commands while the help is shown.  At the end of the help a command
 * that goes on returns to the file; any other command returns too, and is
 * kept to be run on the file.  Gives MORE_CMD_QUIT when the command ends.
 */
static int
more_help_loop(
	struct more_state *state)
{
	unsigned char typed[MORE_REPLAY_MAX];
	size_t typed_length;
	unsigned long count;
	int have_count;
	int key;
	int result;
	int at_end;
	int continues;

	/* Reads commands, each with an optional count before it. */
	for (;;) {
		key = more_key_next(state);
		if (key == MORE_KEY_NONE)
			return MORE_CMD_QUIT;

		/* A message that took the place of the prompt goes away with the next key. */
		if (state->message_shown) {
			state->message_shown = 0;
			more_prompt(state);
		}

		/* Collects the digits of a count, keeping the keys typed. */
		count = 0;
		have_count = 0;
		typed_length = 0;
		while (key >= '0' && key <= '9') {
			count = count * 10UL + (unsigned long)(key - '0');
			if (count > MORE_COUNT_MAX)
				count = MORE_COUNT_MAX;

			/* A digit makes a count, and is kept to be typed again. */
			have_count = 1;
			if (typed_length + 2U < sizeof(typed)) {
				typed[typed_length] = (unsigned char)key;
				typed_length++;
			}

			/* Reads the next key. */
			key = more_key_next(state);
			if (key == MORE_KEY_NONE)
				return MORE_CMD_QUIT;
		}

		/* A count of zero is no count. */
		if (count == 0)
			have_count = 0;

		/* At the end of the help, the person goes back to the file. */
		at_end = more_at_end(state);
		if (at_end) {
			continues = more_is_continue_key(key);
			if (!continues) {
				typed[typed_length] = (unsigned char)key;
				typed_length++;
				more_help_replay(state, typed, typed_length);
			}

			/* Back at the file. */
			return MORE_CMD_DONE;
		}

		/* Runs the command on the help. */
		result = more_command(state, key, count, have_count);
		if (result == MORE_CMD_QUIT)
			return MORE_CMD_QUIT;
	}
}

/*
 * Keeps keys to be taken again before any typed.
 */
static void
more_help_replay(
	struct more_state *state,
	const unsigned char *typed,
	size_t length)
{
	/* Takes the keys, as many as fit. */
	if (length > sizeof(state->replay))
		length = sizeof(state->replay);

	/* Keeps them, to be read before any key typed. */
	memcpy(state->replay, typed, length);
	state->replay_length = length;
	state->replay_at = 0;
}
