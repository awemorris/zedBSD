/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The bc command (POSIX XCU bc): each file, then the standard input, read
 * and run one line at a time.
 */

#include "userland/base/bc/lex.h"
#include "userland/base/bc/parse.h"
#include "userland/base/bc/run.h"
#include "userland/base/common/command.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int run_file(struct bc_machine *machine, const char *path, int *quit);
static int run_stream(struct bc_machine *machine, FILE *stream, const char *name, int *quit);

/*
 * Runs the bc command.  The status is 1 when a file could not be read or a
 * line had an error, and 2 for a usage error.
 */
int
main(
	int argc,
	char **argv)
{
	struct bc_machine machine;
	int index;
	int status;
	int quit;
	int failed;
	int standard_read;
	int compare;

	/* The options. */
	for (index = 1; index < argc; index++) {
		if (argv[index][0] != '-' || argv[index][1] == '\0')
			break;
		compare = strcmp(argv[index], "--");
		if (compare == 0) {
			index++;
			break;
		}
		compare = strcmp(argv[index], "-l");
		if (compare == 0) {
			fprintf(stderr, "bc: -l math library is not implemented locally\n");
			return 2;
		}
		fprintf(stderr, "usage: bc [-l] [file ...]\n");
		return 2;
	}

	/* Each file in turn, until one quits or cannot be read. */
	bc_machine_init(&machine);
	status = 0;
	quit = 0;
	standard_read = 0;
	for (; index < argc && !quit && status == 0; index++) {
		compare = strcmp(argv[index], "-");
		if (compare == 0)
			standard_read = 1;
		failed = run_file(&machine, argv[index], &quit);
		if (failed != 0)
			status = 1;
	}

	/* Then the standard input, unless it was one of them. */
	if (!quit && status == 0 && !standard_read) {
		failed = run_file(&machine, "-", &quit);
		if (failed != 0)
			status = 1;
	}

	/* A line with an error makes the status 1. */
	if (machine.failed)
		status = 1;
	bc_machine_free(&machine);
	status = command_finish_output(status);
	return status;
}

/* Runs the lines of one file, - being the standard input. */
static int
run_file(
	struct bc_machine *machine,
	const char *path,
	int *quit)
{
	FILE *stream;
	const char *name;
	int status;
	int compare;
	int closed;

	/* The stream and its name in messages. */
	compare = strcmp(path, "-");
	if (compare == 0) {
		stream = stdin;
		name = "standard input";
	} else {
		stream = fopen(path, "r");
		name = path;
	}
	if (stream == NULL) {
		fprintf(stderr, "bc: %s: %s\n", path, strerror(errno));
		return -1;
	}

	/* Its lines, then the file closed. */
	status = run_stream(machine, stream, name, quit);
	if (stream != stdin) {
		closed = fclose(stream);
		if (closed != 0 && status == 0) {
			fprintf(stderr, "bc: %s: %s\n", name, strerror(errno));
			status = -1;
		}
	}
	if (status != 0)
		return -1;

	/* Succeeded. */
	return 0;
}

/* Parses and runs the lines of a stream; -1 when it cannot be read. */
static int
run_stream(
	struct bc_machine *machine,
	FILE *stream,
	const char *name,
	int *quit)
{
	struct bc_lexer lexer;
	struct bc_node *tree;
	int parsed;
	int ran;
	int failed;

	/* One line at a time. */
	bc_lexer_init(&lexer, stream, name);
	machine->source = name;
	for (;;) {
		parsed = bc_parse_line(&lexer, &tree);
		if (parsed == 1)
			break;
		if (parsed != 0) {
			machine->failed = 1;
			continue;
		}
		ran = bc_run(machine, tree);
		bc_node_free(tree);
		if (ran == 1)
			break;

		/* Output that cannot be written ends bc. */
		failed = ferror(stdout);
		if (failed) {
			*quit = 1;
			break;
		}
	}
	if (lexer.quit)
		*quit = 1;
	bc_lexer_free(&lexer);

	/* A read that failed stops the source. */
	failed = ferror(stream);
	if (failed) {
		fprintf(stderr, "bc: %s: %s\n", name, strerror(errno));
		return -1;
	}

	/* Succeeded. */
	return 0;
}
