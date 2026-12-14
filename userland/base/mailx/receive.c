/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Receive Mode of the mailx utility.
 *
 * The mailbox is opened, the header summary of its first page is written, and
 * commands are read and run until quit, exit or the end of the input.  An
 * interrupt in the middle of a command line gives a fresh prompt.
 */

#include "userland/base/mailx/mailx.h"

#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifndef UNUSED_PARAMETER
#define UNUSED_PARAMETER(parameter) ((void)(parameter))
#endif

/*
 * Whether an interrupt came since the last command was read.
 *
 * The handler sets it; the loop that reads commands clears it.  It is kept
 * as an integer because that is what a handler may set.
 */
static volatile sig_atomic_t interrupted;

static void note_interrupt(int number);
static int read_command_line(struct mx_buf *line, char **buffer, size_t *capacity);
static char *choose_path(int argc, char **argv, const char *options, int *system, const char **user);
static int is_blank_line(const char *text);
static int mail_exists(const char *path, int system);
static int option_given(const char *options, char letter);

/*
 * Runs Receive Mode.
 *
 * The options string holds the letters of the options given (e, f, F, H, i,
 * N, n and u).  For u, argv[0] is the user; for f, argv[0] is the file when
 * one was given.  Gives 0, or 1 when the mailbox could not be read or written
 * back; for e it is 0 if there is mail and 1 if not.
 */
int
mx_receive_main(
	int argc,
	char **argv,
	const char *options)
{
	struct sigaction action;
	struct mx_buf line;
	char *buffer;
	size_t capacity;
	size_t index;
	const char *prompt;
	const char *setting;
	char *path;
	const char *user;
	int system;
	int status;
	int result;
	int has_mail;
	int blank;
	int given;
	int quit_pending;

	/* Lets the composing of a message use the mailbox. */
	mx_receive_hooks = &mx_compose_hooks;

	/* Finds the mailbox. */
	system = 0;
	user = NULL;
	path = choose_path(argc, argv, options, &system, &user);
	if (path == NULL)
		return 1;

	/* With e, only says whether there is mail. */
	given = option_given(options, 'e');
	if (given) {
		has_mail = mail_exists(path, system);
		free(path);
		if (has_mail)
			return 0;

		/* Reports that there is no mail. */
		return 1;
	}

	/* Opens the mailbox. */
	status = mx_box_open(path, system);
	free(path);
	if (status != 0)
		return 1;

	/* With H, writes every header summary and stops. */
	given = option_given(options, 'H');
	if (given) {
		for (index = 0;
		     index < mx_box.count;
		     index++)
			mx_summary_line(stdout, index);
		mx_box_close(0);
		return 0;
	}

	/* Says so when there is nothing to read. */
	if (mx_box.count == 0) {
		if (system)
			printf("No mail for %s\n", user);
		else
			fprintf(stderr, "mailx: %s: no messages\n", mx_box.path);

		/* Leaves the mailbox as it was. */
		mx_box_close(0);
		return 0;
	}

	/* Takes the interrupt key: it is ignored with i, and otherwise ends the line being read. */
	memset(&action, 0, sizeof(action));
	sigemptyset(&action.sa_mask);
	given = option_given(options, 'i');
	if (given)
		action.sa_handler = SIG_IGN;
	else
		action.sa_handler = note_interrupt;

	/* Installs the handling of the interrupt key. */
	sigaction(SIGINT, &action, NULL);

	/* Writes the first page of header summaries, unless told not to. */
	setting = mx_var_get("header");
	given = option_given(options, 'N');
	if (setting != NULL && !given)
		mx_cmd_headers("", "headers");

	/* Reads and runs commands until one asks to quit or the input ends. */
	line.data = NULL;
	line.length = 0;
	line.capacity = 0;
	mx_buf_reset(&line);
	buffer = NULL;
	capacity = 0;
	quit_pending = mx_quit_pending();
	while (!quit_pending) {
		/* Writes the prompt, which is not written when it is empty. */
		prompt = mx_var_get("prompt");
		if (prompt != NULL && prompt[0] != '\0') {
			fputs(prompt, stdout);
			fflush(stdout);
		}

		/* Reads a line; the end of the input is quit, and an interrupt only gives a new prompt. */
		interrupted = 0;
		status = read_command_line(&line, &buffer, &capacity);
		if (status == 0) {
			mx_request_quit(1);
			quit_pending = mx_quit_pending();
			continue;
		}

		/* Gives a new prompt after an interrupt. */
		if (status < 0) {
			fputc('\n', stdout);
			continue;
		}

		/* An empty line is the next command. */
		blank = is_blank_line(line.data);
		if (blank)
			mx_command_line("next", 0);
		else
			mx_command_line(line.data, 0);

		/* Starts a new line after a command that an interrupt stopped. */
		if (interrupted) {
			fputc('\n', stdout);
			interrupted = 0;
		}

		/* Sees whether the command asked to quit. */
		quit_pending = mx_quit_pending();
	}

	/* Gives back the buffers. */
	free(buffer);
	mx_buf_free(&line);

	/* Closes the mailbox as quit or exit says. */
	result = 0;
	status = mx_box_close(mx_quit_saves());
	if (status != 0)
		result = 1;

	/* Gives the exit status. */
	return result;
}

/* Notes that the interrupt key was pressed. */
static void
note_interrupt(
	int number)
{
	UNUSED_PARAMETER(number);

	/* Tells the loop that reads commands. */
	interrupted = 1;
}

/*
 * Reads one command line, joining a line that ends with a backslash to the next.
 *
 * Gives 1 when there is a line (without its newline), 0 at the end of the
 * input, and -1 when an interrupt cut the reading short.
 */
static int
read_command_line(
	struct mx_buf *line,
	char **buffer,
	size_t *capacity)
{
	ssize_t got;
	size_t length;
	int continued;

	/* Reads lines until one does not end with a backslash. */
	mx_buf_reset(line);
	continued = 1;
	while (continued) {
		got = getline(buffer, capacity, stdin);
		if (got < 0) {
			/* An interrupt gives a new prompt; the end of the input ends the commands. */
			if (interrupted) {
				clearerr(stdin);
				return -1;
			}

			/* Takes a last line that has no newline as a line. */
			if (line->length > 0)
				break;

			/* The input has ended. */
			return 0;
		}

		/* Takes the newline off. */
		length = (size_t)got;

		/* Takes the newline off. */
		if (length > 0 && (*buffer)[length - 1] == '\n')
			length--;

		/* Takes a carriage return off too. */
		if (length > 0 && (*buffer)[length - 1] == '\r')
			length--;

		/* A backslash at the end joins the next line. */
		continued = 0;
		if (length > 0 && (*buffer)[length - 1] == '\\' && got > 0 && (*buffer)[got - 1] == '\n') {
			length--;
			continued = 1;
		}

		/* Keeps the line. */
		mx_buf_add(line, *buffer, length);
	}

	/* Succeeded: the line is in the buffer. */
	return 1;
}

/*
 * Finds the path of the mailbox the options and operands name.
 *
 * system is set when it is a system mailbox, and user is the user whose
 * mailbox it is.  Gives NULL after a diagnostic.
 */
static char *
choose_path(
	int argc,
	char **argv,
	const char *options,
	int *system,
	const char **user)
{
	const char *mbox;
	char *path;
	char *own;
	int different;
	int given;

	/* A file with f: the one named, or else the mbox. */
	given = option_given(options, 'f');
	if (given) {
		if (argc > 0) {
			path = mx_expand_file(argv[0]);
		} else {
			mbox = mx_var_get("MBOX");
			if (mbox != NULL && mbox[0] != '\0')
				path = mx_expand_file(mbox);
			else
				path = mx_home_path("mbox");

			/* Says that there is no mbox. */
			if (path == NULL)
				fprintf(stderr, "mailx: there is no mbox\n");
		}

		/* Gives up when no path was made. */
		if (path == NULL)
			return NULL;

		/* A path that is the system mailbox of the user is read as one. */
		own = mx_system_mailbox(mx_login());
		if (own != NULL) {
			different = strcmp(own, path);
			if (different == 0) {
				*system = 1;
				*user = mx_login();
			}
		}

		/* Gives back the path of the mailbox of the user. */
		free(own);
		return path;
	}

	/* The mailbox of the user named with u, or of the user running the program. */
	*system = 1;
	*user = mx_login();
	given = option_given(options, 'u');
	if (given && argc > 0)
		*user = argv[0];

	/* Says that the name is no user's. */
	path = mx_system_mailbox(*user);
	if (path == NULL)
		fprintf(stderr, "mailx: %s: no such user name\n", *user);

	/* Succeeded: the caller owns the path. */
	return path;
}

/* Tells whether a line holds nothing but blanks. */
static int
is_blank_line(
	const char *text)
{
	size_t index;

	/* Looks for a character that is not a blank. */
	for (index = 0;
	     text[index] != '\0';
	     index++) {
		if (text[index] != ' ' && text[index] != '\t')
			return 0;
	}

	/* The line is empty or of blanks. */
	return 1;
}

/*
 * Tells whether a mailbox has mail, without writing anything.
 *
 * What the opening of the mailbox would write is sent away.
 */
static int
mail_exists(
	const char *path,
	int system)
{
	int saved_out;
	int saved_err;
	int null;
	int status;
	int found;

	/* Sends the standard output and error to nowhere while the mailbox is opened. */
	fflush(stdout);
	fflush(stderr);
	saved_out = dup(STDOUT_FILENO);
	saved_err = dup(STDERR_FILENO);
	null = open("/dev/null", O_WRONLY);
	if (null >= 0) {
		dup2(null, STDOUT_FILENO);
		dup2(null, STDERR_FILENO);
		close(null);
	}

	/* Opens the mailbox and counts its messages. */
	found = 0;
	status = mx_box_open(path, system);
	if (status == 0 && mx_box.count > 0)
		found = 1;

	/* Gives back the mailbox. */
	mx_box_close(0);

	/* Gives the standard output and error back. */
	fflush(stdout);
	fflush(stderr);
	if (saved_out >= 0) {
		dup2(saved_out, STDOUT_FILENO);
		close(saved_out);
	}

	/* Gives the standard error back. */
	if (saved_err >= 0) {
		dup2(saved_err, STDERR_FILENO);
		close(saved_err);
	}

	/* Reports whether there is mail. */
	return found;
}

/* Tells whether an option letter is among those given. */
static int
option_given(
	const char *options,
	char letter)
{
	const char *found;

	/* Looks for the letter. */
	found = strchr(options, letter);
	if (found != NULL)
		return 1;

	/* The option was not given. */
	return 0;
}
