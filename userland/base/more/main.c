/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the zedBSD more userland command.
 */

#include "userland/base/more/more.h"
#include "userland/base/common/command.h"
#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* How many bytes are copied at a time when the output is not a terminal. */
#define MORE_COPY_CHUNK 16384U

static int more_copy_file(const char *operand, int squeeze);

/*
 * Runs the more command.
 */
int
main(
	int argc,
	char **argv)
{
	static char *default_operands[] = { "-", NULL };
	struct more_options options;
	struct more_state state;
	char message[256];
	int first_operand;
	int status;
	int failed;
	int index;
	int stop;
	int input_is_tty;
	int output_is_tty;

	/* Takes the character encoding from the environment. */
	setlocale(LC_ALL, "");

	/* Reads the options from MORE and the command line. */
	status = more_options_parse(argc, argv, getenv("MORE"), &options, &first_operand, message, sizeof(message));
	if (status != 0) {
		fprintf(stderr, "more: %s\n", message);
		fprintf(stderr, "usage: more [-ceisu] [-n number] [-p command] [-t tagstring] [file...]\n");
		return 1;
	}

	/* A tag needs a tags file, which this system does not make. */
	if (options.tag != NULL) {
		fprintf(stderr, "more: Tags are not supported\n");
		return 1;
	}

	/* Finds out which of the standard input and output are terminals. */
	input_is_tty = isatty(STDIN_FILENO);
	output_is_tty = isatty(STDOUT_FILENO);

	/* Without operands the standard input is read, but not from a terminal. */
	if (first_operand >= argc && input_is_tty) {
		fprintf(stderr, "more: missing file operand\n");
		return 1;
	}

	/* When the output is not a terminal the files are only copied. */
	if (!output_is_tty) {
		failed = 0;
		if (first_operand >= argc) {
			status = more_copy_file("-", options.squeeze);
			if (status != 0) {
				command_error("more", "-");
				failed = 1;
			}
		}

		/* Copies each file named on the command line. */
		for (index = first_operand; index < argc; index++) {
			status = more_copy_file(argv[index], options.squeeze);
			if (status != 0) {
				command_error("more", argv[index]);
				failed = 1;
			}
		}

		/* Succeeded: the files are copied; the status says whether each could be read. */
		return failed;
	}

	/* Starts from a state that has shown nothing. */
	memset(&state, 0, sizeof(state));
	state.options = &options;
	state.screen.input = -1;
	state.file.fd = -1;
	state.file.source = -1;
	if (first_operand >= argc) {
		state.operands = default_operands;
		state.operand_count = 1;
	} else {
		state.operands = argv + first_operand;
		state.operand_count = argc - first_operand;
	}

	/* Takes the terminal the commands come from. */
	status = more_screen_open(&state);
	if (status != 0) {
		fprintf(stderr, "more: cannot read commands\n");
		return 1;
	}

	/* Takes the signals the command reacts to. */
	more_signals_install();

	/* Shows the files. */
	more_run(&state);

	/* Leaves the last row clean and puts the terminal back. */
	more_screen_clear_prompt(&state);
	more_screen_close(&state);

	/* A signal that stopped the command shows in the status. */
	stop = more_stop_signal();
	if (stop != 0)
		return 128 + stop;

	/* Succeeded: the status says whether every file could be read. */
	return state.exit_status;
}

/*
 * Copies a file to the standard output, with runs of empty lines made one
 * when asked.  Gives 0, or the error number.
 */
static int
more_copy_file(
	const char *operand,
	int squeeze)
{
	unsigned char buffer[MORE_COPY_CHUNK];
	unsigned char kept[MORE_COPY_CHUNK];
	struct more_scan scan;
	ssize_t got;
	size_t at;
	size_t length;
	int descriptor;
	int kind;
	int status;
	int error;
	int is_standard_input;

	/* Tells whether the operand names the standard input. */
	is_standard_input = (strcmp(operand, "-") == 0);

	/* The standard input is read as it is, a file is opened. */
	if (is_standard_input) {
		descriptor = STDIN_FILENO;
	} else {
		descriptor = open(operand, O_RDONLY | O_CLOEXEC);
		if (descriptor < 0)
			return errno;
	}

	/* Copies the bytes, leaving out the empty lines that squeezing removes. */
	more_scan_start(&scan);
	error = 0;
	for (;;) {
		got = read(descriptor, buffer, sizeof(buffer));
		if (got < 0 && errno == EINTR)
			continue;

		/* Reports a read error and stops copying. */
		if (got < 0) {
			error = errno;
			break;
		}

		/* The end of the file ends the copy. */
		if (got == 0)
			break;

		/* Picks the bytes to write. */
		length = 0;
		for (at = 0; at < (size_t)got; at++) {
			kind = MORE_SCAN_INSIDE;
			if (squeeze)
				kind = more_scan_step(&scan, 1, buffer[at]);

			/* Leaves out an empty line that squeezing removes. */
			if (kind == MORE_SCAN_DROP)
				continue;

			/* Keeps the byte for writing. */
			kept[length] = buffer[at];
			length++;
		}

		/* Writes them. */
		status = command_write_all(STDOUT_FILENO, kept, length);
		if (status != 0) {
			error = errno;
			break;
		}
	}

	/* Closes the file unless it is the standard input. */
	if (descriptor != STDIN_FILENO)
		close(descriptor);

	/* Succeeded when no error was met. */
	return error;
}
