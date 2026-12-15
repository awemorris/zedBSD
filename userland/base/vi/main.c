/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The vi program: a small screen editor written for zedBSD.
 *
 * This file reads the command line, sets up the terminal and the
 * signals, and runs the loop that takes one command at a time.
 */

#include "userland/base/vi/vi.h"

#include <errno.h>
#include <locale.h>
#include <unistd.h>
#ifndef _WIN32
#include <signal.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
/*
 * The signals that arrived since they were last handled.
 *
 * The handlers only set these; the main loop sees them when a read of the
 * terminal is cut short, and does the work outside the handler.
 */
static volatile sig_atomic_t vi_resize_requested;
static volatile sig_atomic_t vi_continue_requested;
static volatile sig_atomic_t vi_suspend_requested;
static volatile sig_atomic_t vi_stop_requested;
#endif

/* The most commands -c and the + form may give on one command line. */
#define VI_START_COMMAND_LIMIT 32U

/*
 * The editing session, which is large and lives for the whole run.  The
 * exit handler reaches the terminal through it to give the terminal back.
 */
static struct vi_editor vi_session;

/*
 * What the command line asked for.
 *
 * ex_program is set when the program was started as ex, which reads
 * commands a line at a time; visual says ex was asked to show the screen
 * editor (-v).  commands holds the -c commands, and the + commands of the
 * old form, in the order given.  operands are the file names that follow
 * the options.
 */
struct start_options {
	int ex_program;
	int silent;
	int visual;
	int readonly;
	int recover;
	int mikuterm;
	long window;
	int window_set;
	const char *tag;
	const char *commands[VI_START_COMMAND_LIMIT];
	size_t command_count;
	char **words;
	char **operands;
	int operand_count;
};

static int parse_arguments(int argc, char **argv, struct start_options *options);
static int add_command(struct start_options *options, const char *command);
static void usage(const struct start_options *options);
static int start_buffer(struct vi_editor *editor, const struct start_options *options);
static int start_terminal(struct vi_editor *editor, const struct start_options *options);
static int run_commands(struct vi_editor *editor, const struct start_options *options);
static void run_visual(struct vi_editor *editor);
#ifndef _WIN32
static void install_handlers(struct vi_terminal *terminal);
static void install_handler(int number, void (*handler)(int));
static void resize_handler(int number);
static void continue_handler(int number);
static void suspend_handler(int number);
static void stop_handler(int number);
#endif
static void restore_at_exit(void);

/*
 * Edits the files named on the command line, as the screen editor vi or
 * as the line editor ex, by the name the program was started with.
 */
int
main(
	int argc,
	char **argv)
{
	struct start_options options;
	struct vi_editor *editor;
	int modified;
	int status;

	/* Uses the one session this program has. */
	editor = &vi_session;

	/* Text is UTF-8 whatever the environment says; this gives wcwidth its tables. */
#ifdef _WIN32
	(void)setlocale(LC_CTYPE, ".UTF-8");
#else
	(void)setlocale(LC_CTYPE, "C.UTF-8");
#endif

	/* Reads the options and the file names. */
	status = parse_arguments(argc, argv, &options);
	if (status != 0)
		return status;

	/* -r with no file names lists the recovery files and does nothing else. */
	if (options.recover && options.operand_count == 0) {
		memset(editor, 0, sizeof(*editor));
		ex_options_init(editor);
		(void)vi_file_recover_list(editor);
		(void)fflush(stdout);
		free(options.words);
		return 0;
	}

	/* Reads the first file. */
	status = start_buffer(editor, &options);
	free(options.words);
	options.words = NULL;
	if (status != 0)
		return status;

	/* Line mode runs commands from the input until they ask for the screen. */
	if (editor->ex_mode) {
		status = run_commands(editor, &options);
		if (status == 0 && !editor->quit)
			(void)ex_run(editor);

		/* The screen editor takes over when ex was asked to show it. */
		if (editor->ex_visual && !editor->quit) {
			editor->ex_mode = 0;
			status = start_terminal(editor, &options);
			if (status != 0)
				return status;
			run_visual(editor);
			vi_terminal_leave(&editor->terminal);
		}
	} else {
		/* The screen editor puts the terminal into the editing mode, then runs its commands. */
		status = start_terminal(editor, &options);
		if (status != 0)
			return status;
		status = run_commands(editor, &options);
		if (status == 0)
			run_visual(editor);

		/* Gives the terminal back. */
		vi_terminal_leave(&editor->terminal);
	}

	/* A session cut short by a hangup or a termination keeps unwritten changes in a recovery file. */
	if (editor->exit_status != 0 && !editor->silent) {
		modified = vi_undo_modified(editor);
		if (modified)
			vi_file_recover(editor);
	}

	/* Releases the session. */
	(void)fflush(stdout);
	vi_screen_free(editor);
	vi_undo_free(&editor->undo);
	vi_buffer_free(&editor->buffer);
	vi_registers_free(editor);
	vi_line_undo_free(editor);
	vi_input_free(editor);
	(void)ex_args_set(editor, 0, NULL);
	free(editor->file_name);
	ex_maps_free(editor);
	ex_string_free(&editor->output);

	/* Succeeded: 0 after a quit, 1 after a hangup, a termination or a failed script. */
	return editor->exit_status;
}

/* Runs the screen editor's commands one at a time until a command or a signal ends the session. */
static void
run_visual(
	struct vi_editor *editor)
{
	int key;

	/* Takes one command at a time. */
	while (!editor->quit) {
		/* A command typed, and not fed by an @ command, starts a new count of nested @ commands. */
		if (!vi_execute_pending(editor))
			editor->execute_depth = 0;

		/* Starts recording the keys of the next command for the . command. */
		editor->record.length = 0;
		editor->record.count_start = 0;
		editor->record.count_end = 0;
		editor->record.overflow = 0;
		editor->recording = 1;
		editor->changed = 0;

		/* Waits for the command's first key; the message shown so far then goes. */
		key = vi_editor_key(editor);
		if (key == VI_KEY_STOP)
			break;
		editor->message[0] = '\0';

		/* U may need the line the cursor is on. */
		vi_line_undo_note(editor);

		/* Runs the command as one change for u. */
		(void)vi_undo_begin(editor);
		vi_command(editor, key);
		vi_undo_end(editor);
		vi_command_finish(editor);
	}
}

/*
 * Handles the signals that arrived while a key was awaited.
 *
 * Returns 1 when the editor must stop, or 0 to go on waiting.
 */
int
vi_signal_pending(
	struct vi_editor *editor)
{
#ifdef _WIN32
	if (editor->terminal.stop_pending) {
		editor->quit = 1;
		editor->exit_status = 1;
		return 1;
	}

	/* Handles a pending resize from the console or parent pipe. */
	if (editor->terminal.resize_pending) {
		editor->terminal.resize_pending = 0;
		vi_terminal_measure(&editor->terminal);
		vi_terminal_command(&editor->terminal, editor->terminal.clear_string);
		vi_screen_invalidate(editor);
	}

	/* Continues waiting for the next key. */
	return 0;
#else
	int error;

	/* A hangup or a termination ends the session; unwritten changes go to a recovery file. */
	if (vi_stop_requested) {
		editor->quit = 1;
		editor->exit_status = 1;
		return 1;
	}

	/* A stop from outside suspends the editor as CONTROL-Z does. */
	if (vi_suspend_requested) {
		vi_suspend_requested = 0;
		vi_suspend(editor);
	}

	/* After a continue the shell may have changed the modes, so they are set again. */
	if (vi_continue_requested) {
		vi_continue_requested = 0;
		error = vi_terminal_enter(&editor->terminal);
		if (error != 0) {
			editor->quit = 1;
			editor->exit_status = 1;
			return 1;
		}

		/* The terminal may have changed size while the editor was stopped. */
		vi_resize_requested = 1;
	}

	/* A new window size redraws everything. */
	if (vi_resize_requested) {
		vi_resize_requested = 0;
		vi_terminal_measure(&editor->terminal);
		vi_terminal_command(&editor->terminal, editor->terminal.clear_string);
		vi_screen_invalidate(editor);
	}

	/* Goes on waiting for a key. */
	return 0;
#endif
}

/*
 * Stops the editor until the shell continues it, giving the terminal back
 * in between.
 */
void
vi_suspend(
	struct vi_editor *editor)
{
#ifdef _WIN32
	vi_bell(editor);
#else
	sigset_t stop_set;
	int error;

	/* The shell gets the terminal as it was before vi. */
	vi_terminal_leave(&editor->terminal);

	/*
	 * Stops the whole process group with the default action, so that a
	 * program waiting for vi, such as one that started it as an editor,
	 * stops with it and the shell gets control.
	 */
	install_handler(SIGTSTP, SIG_DFL);
	(void)sigemptyset(&stop_set);
	(void)sigaddset(&stop_set, SIGTSTP);
	(void)sigprocmask(SIG_UNBLOCK, &stop_set, NULL);
	(void)kill(0, SIGTSTP);

	/* Running again: blocks the stop signal again, takes the terminal back and draws everything. */
	(void)sigprocmask(SIG_BLOCK, &stop_set, NULL);
	install_handler(SIGTSTP, suspend_handler);
	vi_continue_requested = 0;
	error = vi_terminal_enter(&editor->terminal);
	if (error != 0) {
		editor->quit = 1;
		editor->exit_status = 1;
		return;
	}

	/* Draws everything again, on a terminal that may have changed size. */
	vi_terminal_measure(&editor->terminal);
	vi_terminal_command(&editor->terminal, editor->terminal.clear_string);
	vi_screen_invalidate(editor);
#endif
}

/*
 * Reads the command line:
 *   vi [-rR] [-c command] [-t tag] [-w size] [+command] [file ...]
 *   ex [-rRsv] [-c command] [-t tag] [-w size] [+command] [file ...]
 *
 * A + command of the old form is the same as -c.  Returns 0, or the
 * exit status when the line is wrong.
 */
static int
parse_arguments(
	int argc,
	char **argv,
	struct start_options *options)
{
	char **words;
	const char *name;
	const char *slash;
	char *end;
	long size;
	int count;
	int index;
	int option;
	int compare;
	int status;

	/* Starts with nothing asked for. */
	memset(options, 0, sizeof(*options));

	/* The name the program was started with says whether it is ex or vi. */
	name = argv[0];
	slash = strrchr(name, '/');
	if (slash != NULL)
		name = slash + 1;
	compare = strcmp(name, "ex");
	if (compare == 0)
		options->ex_program = 1;
	compare = strcmp(name, "view");
	if (compare == 0)
		options->readonly = 1;

	/* Takes the commands of the old + form out of the arguments, and --mikuterm. */
	words = malloc(((size_t)argc + 1) * sizeof(*words));
	if (words == NULL) {
		(void)fprintf(stderr, "%s: %s\n", name, strerror(ENOMEM));
		return 1;
	}

	count = 0;
	words[count] = argv[0];
	count++;
	for (index = 1; index < argc; index++) {
		/* Everything after -- is a file. */
		compare = strcmp(argv[index], "--");
		if (compare == 0) {
			while (index < argc) {
				words[count] = argv[index];
				count++;
				index++;
			}

			break;
		}

#ifdef _WIN32
		compare = strcmp(argv[index], "--mikuterm");
		if (compare == 0) {
			options->mikuterm = 1;
			continue;
		}
#endif

		/* A + before the files is a command; + alone is the last line. */
		if (argv[index][0] == '+' && argv[index][1] == '\0') {
			status = add_command(options, "$");
			if (status != 0) {
				free(words);
				return status;
			}

			continue;
		}

		if (argv[index][0] == '+') {
			status = add_command(options, argv[index] + 1);
			if (status != 0) {
				free(words);
				return status;
			}

			continue;
		}

		words[count] = argv[index];
		count++;
	}

	words[count] = NULL;

	/* Reads the options. */
	opterr = 1;
	optind = 1;
	while ((option = getopt(count, words, "rRsvc:t:w:")) != -1) {
		if (option == 'r') {
			options->recover = 1;
		} else if (option == 'R') {
			options->readonly = 1;
		} else if (option == 's' && options->ex_program) {
			options->silent = 1;
		} else if (option == 'v' && options->ex_program) {
			options->visual = 1;
		} else if (option == 'c') {
			status = add_command(options, optarg);
			if (status != 0) {
				free(words);
				return status;
			}
		} else if (option == 't') {
			options->tag = optarg;
		} else if (option == 'w') {
			size = strtol(optarg, &end, 10);
			if (*end != '\0' || size < 1) {
				(void)fprintf(stderr, "%s: the window size must be a positive number\n", name);
				free(words);
				return 2;
			}

			options->window = size;
			options->window_set = 1;
		} else {
			usage(options);
			free(words);
			return 2;
		}
	}

	/* The rest are the files; the first of them is edited first. */
	options->words = words;
	options->operands = words + optind;
	options->operand_count = count - optind;

	/* Succeeded. */
	return 0;
}

/* Adds a command to run after the first file is read. */
static int
add_command(
	struct start_options *options,
	const char *command)
{
	/* Only so many commands fit. */
	if (options->command_count >= VI_START_COMMAND_LIMIT) {
		(void)fprintf(stderr, "vi: too many commands\n");
		return 2;
	}

	/* Keeps it. */
	options->commands[options->command_count] = command;
	options->command_count++;

	/* Succeeded. */
	return 0;
}

/* Writes the usage line. */
static void
usage(
	const struct start_options *options)
{
	/* The forms the two programs accept. */
	if (options->ex_program)
		(void)fprintf(stderr, "usage: ex [-rRsv] [-c command] [-t tag] [-w size] [+command] [file ...]\n");
	else
		(void)fprintf(stderr, "usage: vi [-rR] [-c command] [-t tag] [-w size] [+command] [file ...]\n");
}

/*
 * Sets up the session, the options and the argument list, and reads the
 * first file (or starts with one empty line).
 *
 * Returns the exit status on failure and 0 otherwise.
 */
static int
start_buffer(
	struct vi_editor *editor,
	const struct start_options *options)
{
	int error;

	/* An empty session in command mode. */
	memset(editor, 0, sizeof(*editor));
	(void)vi_buffer_init(&editor->buffer);
	vi_undo_init(&editor->undo);
	editor->mode = VI_MODE_COMMAND;
	ex_options_init(editor);

	/* ex reads commands a line at a time; a script (or a pipe) is silent. */
	editor->ex_mode = options->ex_program;
	if (options->visual)
		editor->ex_mode = 0;
	editor->silent = options->silent;
#ifndef _WIN32
	if (options->ex_program && !isatty(STDIN_FILENO))
		editor->silent = 1;
#endif

	/* The options that came with the command line. */
	if (options->readonly)
		editor->options.readonly = 1;
	if (options->window_set) {
		editor->options.window = options->window;
		editor->options.scroll = options->window / 2;
	}

	/* A tag needs a tags file and ctags, which this system does not have. */
	if (options->tag != NULL) {
		(void)fprintf(stderr, "%s: tags are not supported\n", options->ex_program ? "ex" : "vi");
		return 1;
	}

	/* The files named are the list the next command walks through. */
	error = ex_args_set(editor, (size_t)options->operand_count, options->operands);
	if (error != 0) {
		(void)fprintf(stderr, "vi: %s\n", strerror(error));
		return 1;
	}

	/* Reads the first file, or starts with one empty line. */
	if (options->operand_count > 0) {
		error = ex_start_file(editor, options->operands[0]);
		if (error != 0) {
			(void)fprintf(stderr, "vi: %s\n", editor->message);
			return 1;
		}
	} else {
		error = vi_buffer_append_line(&editor->buffer, "", 0);
		if (error != 0) {
			(void)fprintf(stderr, "vi: %s\n", strerror(error));
			return 1;
		}

		editor->empty = 1;
		vi_context_save(editor);
	}

	/* ex tells what it read; a script does not. */
	if (editor->ex_mode && !editor->silent && editor->message[0] != '\0')
		(void)fprintf(stdout, "%s\n", editor->message);

	/* The commands of the start files come before the commands of the command line, except with -s. */
	if (!options->silent)
		(void)ex_init_run(editor);

	/* -r with a file name brings back what was kept of it. */
	if (options->recover && options->operand_count > 0) {
		error = vi_file_recover_named(editor, options->operands[0]);
		if (error != 0) {
			(void)fprintf(stderr, "%s: %s\n", options->ex_program ? "ex" : "vi", editor->message);
			return 1;
		}

		editor->message[0] = '\0';
	}

	/* Succeeded. */
	return 0;
}

/*
 * Readies the terminal and sets the signals for the screen editor.
 *
 * Returns the exit status on failure and 0 otherwise.
 */
static int
start_terminal(
	struct vi_editor *editor,
	const struct start_options *options)
{
	int error;

#ifdef _WIN32
	editor->terminal.mikuterm_mode = options->mikuterm;
#else
	UNUSED_PARAMETER(options);
#endif

	/* The terminal must be one vi can draw on. */
	error = vi_terminal_open(&editor->terminal);
	if (error == ENOTTY) {
		(void)fprintf(stderr, "vi: standard input and output must be a terminal\n");
		return 1;
	}

	/* A terminal that cannot move the cursor cannot show a screen editor. */
	if (error == ENOTSUP) {
		(void)fprintf(stderr, "vi: terminal '%s' cannot move the cursor\n", getenv("TERM"));
		return 1;
	}

	/* Any other failure to open the terminal is reported as the system words it. */
	if (error != 0) {
		(void)fprintf(stderr, "vi: %s\n", strerror(error));
		return 1;
	}

	/* The open mode draws on the screen the shell left; it takes no other screen. */
	if (editor->open_mode) {
		editor->terminal.enter_string[0] = '\0';
		editor->terminal.leave_string[0] = '\0';
	}

	/* Gives the terminal back however vi ends, and takes the signals vi handles. */
	(void)atexit(restore_at_exit);
#ifndef _WIN32
	install_handlers(&editor->terminal);
#endif

	/* Puts the terminal into the editing mode. */
	error = vi_terminal_enter(&editor->terminal);
	if (error != 0) {
		vi_terminal_leave(&editor->terminal);
		(void)fprintf(stderr, "vi: %s\n", strerror(error));
		return 1;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Runs the commands the command line gave, now that the first file is
 * read.  Returns 0, or 1 when a command of a script failed.
 */
static int
run_commands(
	struct vi_editor *editor,
	const struct start_options *options)
{
	size_t index;
	int error;

	/* Each command is one change for u. */
	for (index = 0; index < options->command_count; index++) {
		(void)vi_undo_begin(editor);
		error = ex_execute(editor, options->commands[index], 0);
		vi_undo_end(editor);
		(void)fflush(stdout);

		/* A script stops at the first command that failed. */
		if (error != 0 && editor->silent) {
			editor->exit_status = 1;
			editor->quit = 1;
			return 1;
		}

		if (editor->quit)
			break;
	}

	/* Succeeded. */
	return 0;
}

/* Gives the terminal back when the program exits by any path. */
static void
restore_at_exit(
	void)
{
	/* Leaving twice is harmless; only the first call changes the terminal. */
	vi_terminal_leave(&vi_session.terminal);
}

#ifndef _WIN32
/*
 * Sets the handlers of the signals vi takes, and blocks those signals
 * except while waiting for a key, so that none can arrive between the
 * check of what arrived and the wait.
 */
static void
install_handlers(
	struct vi_terminal *terminal)
{
	sigset_t handled;

	/* The window size, a continue, a stop, and the signals that end the session. */
	install_handler(SIGWINCH, resize_handler);
	install_handler(SIGCONT, continue_handler);
	install_handler(SIGTSTP, suspend_handler);
	install_handler(SIGHUP, stop_handler);
	install_handler(SIGTERM, stop_handler);
	install_handler(SIGINT, stop_handler);
	install_handler(SIGQUIT, stop_handler);

	/* Blocks them, keeping the mask from before for the waits. */
	(void)sigemptyset(&handled);
	(void)sigaddset(&handled, SIGWINCH);
	(void)sigaddset(&handled, SIGCONT);
	(void)sigaddset(&handled, SIGTSTP);
	(void)sigaddset(&handled, SIGHUP);
	(void)sigaddset(&handled, SIGTERM);
	(void)sigaddset(&handled, SIGINT);
	(void)sigaddset(&handled, SIGQUIT);
	(void)sigprocmask(SIG_BLOCK, &handled, &terminal->wait_mask);
	terminal->wait_mask_set = 1;
}

/*
 * Sets one signal's handler without SA_RESTART, so a signal cuts a read
 * of the terminal short and the main loop sees it.
 */
static void
install_handler(
	int number,
	void (*handler)(int))
{
	struct sigaction action;

	/* No restart, and no other signals held while the handler runs. */
	memset(&action, 0, sizeof(action));
	action.sa_handler = handler;
	(void)sigemptyset(&action.sa_mask);
	action.sa_flags = 0;
	(void)sigaction(number, &action, NULL);
}

/* Notes a new window size. */
static void
resize_handler(
	int number)
{
	UNUSED_PARAMETER(number);

	/* Tells the main loop to measure the window and draw again. */
	vi_resize_requested = 1;
}

/* Notes that the editor runs again after a stop. */
static void
continue_handler(
	int number)
{
	UNUSED_PARAMETER(number);

	/* Tells the main loop to set the terminal modes again. */
	vi_continue_requested = 1;
}

/* Notes a request to stop from outside. */
static void
suspend_handler(
	int number)
{
	UNUSED_PARAMETER(number);

	/* Tells the main loop to give the terminal back and stop. */
	vi_suspend_requested = 1;
}

/* Notes a hangup or a termination. */
static void
stop_handler(
	int number)
{
	UNUSED_PARAMETER(number);

	/* Tells the main loop to end the session and keep unwritten changes. */
	vi_stop_requested = 1;
}
#endif /* !_WIN32 */
