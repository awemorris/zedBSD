/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The irrun tool: reads an IR text file, verifies it and runs it in the
 * interpreter.  Usage: irrun [--target NAME] [--lower] [-O0|-O1|-O2|-Os]
 * [-fzcc-pass=NAME]... [-fno-zcc-pass=NAME]... FILE.ir [ARG...].  With
 * -O1, -O2 or -Os the optimizer runs on the module first, with the passes of
 * that level plus and minus those named, as under cc.  With --lower the
 * operations the target cannot do in instructions are then rewritten into
 * calls of runtime functions.  The last line
 * of output is "irrun: exit N", "irrun: abort", "irrun: trap MESSAGE" or
 * "irrun: limit MESSAGE"; the exit status is 0 for EXIT, 1 otherwise, and 2
 * when the file cannot be read, parsed or verified.
 *
 * The program sees FILE.ir as argv[0] and each ARG after it.  What the
 * program wrote comes first, with a newline added if it did not end in one,
 * so that the last line is always the status line.
 */

#include <stdio.h>
#include <string.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"

/*
 * Returns the part of an interpreter message after its "trap: " or "limit: "
 * prefix, so that the status line does not say the status twice.
 */
static const char *
message_text(
	const char *message)
{
	const char *separator;

	/* The interpreter's messages start with the status word and ": ". */
	separator = strstr(message, ": ");
	if (separator == NULL)
		return message;

	/* The reason and the place follow. */
	return separator + 2;
}

/*
 * Moves the bit of the pass named name to the set wanted and out of the set
 * unwanted; 0, or -1 after reporting a name of no pass.
 */
static int
read_pass(
	const char *name,
	uint32_t *wanted,
	uint32_t *unwanted)
{
	uint32_t pass;

	/* Looks the pass up. */
	pass = ir_pass_by_name(name);
	if (pass == 0) {
		fprintf(stderr, "irrun: unknown pass %s\n", name);
		return -1;
	}

	*wanted |= pass;
	*unwanted &= ~pass;

	/* Succeeded: the pass is recorded. */
	return 0;
}

/*
 * Runs one IR file in the interpreter.
 */
int
main(
	int argc,
	char **argv)
{
	struct zc_diag diag;
	struct zc_buf contents;
	struct ir_module module;
	struct ir_interp_options options;
	struct ir_interp_result result;
	const struct zc_target *target;
	const char *text;
	const char *word;
	uint32_t passes_added;
	uint32_t passes_removed;
	int level;
	int size;
	int same;
	int first;
	int lower;
	int error;
	int parsed;
	int verified;
	int ran;
	int status;

	zc_diag_init(&diag, "irrun", stderr);

	/* Takes the optional target, which decides the type sizes and the long double format. */
	target = zc_target_default();
	if (target == NULL)
		target = &zc_target_x86_64;

	first = 1;
	if (argc > first + 1 && strcmp(argv[first], "--target") == 0) {
		target = zc_target_find(argv[first + 1]);
		if (target == NULL) {
			fprintf(stderr, "irrun: unknown target %s\n", argv[first + 1]);
			return 2;
		}

		first += 2;
	}

	/* Takes the optional switches: lowering, the level of optimization and single passes. */
	lower = 0;
	level = 0;
	size = 0;
	passes_added = 0;
	passes_removed = 0;
	while (argc > first) {
		word = argv[first];
		status = 0;
		if (strcmp(word, "--lower") == 0) {
			lower = 1;
		} else if (strcmp(word, "-O0") == 0) {
			level = 0;
			size = 0;
		} else if (strcmp(word, "-O1") == 0) {
			level = 1;
			size = 0;
		} else if (strcmp(word, "-O2") == 0) {
			level = 2;
			size = 0;
		} else if (strcmp(word, "-Os") == 0) {
			level = 2;
			size = 1;
		} else {
			/* The pass words, and the first word that is none of these is the file. */
			same = strncmp(word, "-fzcc-pass=", 11);
			if (same == 0) {
				status = read_pass(word + 11, &passes_added, &passes_removed);
			} else {
				same = strncmp(word, "-fno-zcc-pass=", 14);
				if (same != 0)
					break;

				status = read_pass(word + 14, &passes_removed, &passes_added);
			}
		}

		if (status != 0)
			return 2;

		first += 1;
	}

	/* The file name is required. */
	if (argc <= first) {
		fprintf(stderr, "usage: irrun [--target NAME] [--lower] [-O0|-O1|-O2|-Os] [-fzcc-pass=NAME]... [-fno-zcc-pass=NAME]... FILE.ir [ARG...]\n");
		return 2;
	}

	/* Reads the IR text. */
	zc_buf_init(&contents);
	error = zc_file_read(argv[first], &contents);
	if (error != 0) {
		fprintf(stderr, "irrun: cannot read %s: %s\n", argv[first], strerror(error));
		zc_buf_free(&contents);
		return 2;
	}

	/* Parses it; the reader has written its diagnostics. */
	ir_module_init(&module, target, &diag);
	text = (const char *)contents.data;
	if (text == NULL)
		text = "";

	parsed = ir_parse(text, contents.length, argv[first], &module);
	if (parsed != 0) {
		ir_module_free(&module);
		zc_buf_free(&contents);
		return 2;
	}

	/* Checks the module against the IR rules before running it. */
	verified = ir_verify(&module, &diag);
	if (verified != 0) {
		ir_module_free(&module);
		zc_buf_free(&contents);
		return 2;
	}

	/* Optimizes when a level above 0 was asked for, and checks the module again. */
	if (level > 0) {
		module.passes = ir_passes_for(level, size);
		module.passes |= passes_added;
		module.passes &= ~passes_removed;
		ir_opt_run(&module, 1);
		status = ir_verify(&module, &diag);
		if (status != 0) {
			ir_module_free(&module);
			zc_buf_free(&contents);
			return 2;
		}
	}

	/* Rewrites what the target cannot do in instructions, when asked, and checks the module again. */
	if (lower != 0) {
		status = ir_lower_run(&module);
		if (status == 0)
			status = ir_verify(&module, &diag);

		if (status != 0) {
			ir_module_free(&module);
			zc_buf_free(&contents);
			return 2;
		}
	}

	/* Runs the program with FILE.ir and the arguments as its argv. */
	ir_interp_options_init(&options);
	options.argc = argc - first;
	options.argv = (const char *const *)&argv[first];
	ran = ir_interp_run(&module, &options, &result);
	if (ran != 0) {
		ir_interp_result_free(&result);
		ir_module_free(&module);
		zc_buf_free(&contents);
		return 2;
	}

	/* Writes what the program wrote, ending in a newline. */
	if (result.output.length > 0) {
		fwrite(result.output.data, 1, result.output.length, stdout);
		if (result.output.data[result.output.length - 1] != '\n')
			fputc('\n', stdout);
	}

	/* Writes the status line. */
	status = 1;
	switch (result.status) {
	case IR_INTERP_EXIT:
		printf("irrun: exit %d\n", result.exit_code);
		status = 0;
		break;

	case IR_INTERP_ABORT:
		printf("irrun: abort\n");
		break;

	case IR_INTERP_TRAP:
		printf("irrun: trap %s\n", message_text(result.message));
		break;

	default:
		printf("irrun: limit %s\n", message_text(result.message));
		break;
	}

	/* Frees what was allocated. */
	fflush(stdout);
	ir_interp_result_free(&result);
	ir_module_free(&module);
	zc_buf_free(&contents);

	/* The exit status is 0 only for a normal exit. */
	return status;
}
