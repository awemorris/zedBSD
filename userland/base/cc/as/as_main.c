/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The as program: reads the inputs (with a line marker at each file
 * boundary), assembles them as one text and writes the object.  No output
 * is written after an error.  Exit status: 0, 1 for an assembly or I/O
 * error, 2 for a usage error.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lib/zc.h"
#include "lib/zc_args.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "as/as.h"

/*
 * The output file a run writes when no -o is given, as the traditional
 * Unix assembler does.
 */
#define AS_DEFAULT_OUTPUT "a.out"

/*
 * The parsed command line of the as program.
 *
 * The strings belong to argv; only the vector of input names is owned and
 * is freed by the one function that parsed the line.
 */
struct as_options {
	const char *output;
	const struct zc_target *target;
	struct zc_vec inputs;		/* const char * */
	struct zc_vec include_dirs;	/* const char * */
	struct as_switches switches;
};

static int as_parse_arguments(int argc, char **argv, struct as_options *options, struct zc_diag *diag);
static int as_read_inputs(const struct as_options *options, struct zc_buf *text, struct zc_diag *diag);
static void as_usage(FILE *stream);
static void as_append_marker(struct zc_buf *text, const char *name);
static int as_write_output(const struct as_options *options, const struct zc_obj *obj, struct zc_diag *diag);

/*
 * Runs the as program: the command line as main receives it, the exit status as main returns it (0, 1 for an assembly or I/O error, 2 for a usage error).
 */
int
as_main(
	int argc,
	char **argv)
{
	struct as_options options;
	struct zc_args expanded;
	struct zc_diag diag;
	struct zc_buf text;
	struct zc_obj obj;
	char expand_error[256];
	const char *source_name;
	int status;
	int exit_status;

	/* Starts the diagnostics, named after the program, on the standard error. */
	zc_diag_init(&diag, "as", NULL);

	/* Expands any @file response files before parsing options and operands. */
	status = zc_args_expand(&expanded, argc, argv, expand_error, sizeof(expand_error));
	if (status != 0) {
		zc_error(&diag, NULL, "%s", expand_error);
		return 2;
	}

	/* Reads the command line; a bad one is reported with the usage text. */
	status = as_parse_arguments(expanded.count, expanded.values, &options, &diag);
	if (status != 0) {
		as_usage(stderr);
		zc_vec_free(&options.include_dirs);
		zc_vec_free(&options.inputs);
		zc_args_free(&expanded);
		return 2;
	}

	/* --version prints and stops: no input is read and no object is written. */
	if (options.switches.identity != 0) {
		zc_print_identity(stdout, zc_path_basename(expanded.values[0]), options.target);
		zc_vec_free(&options.include_dirs);
		zc_vec_free(&options.inputs);
		zc_args_free(&expanded);
		return 0;
	}

	/* The version line comes before any message about the text. */
	if (options.switches.verbose != 0)
		zc_print_version_line(stderr, zc_path_basename(expanded.values[0]), options.target);

	/* Reads every input into one text; an unreadable input ends the run before anything is assembled. */
	zc_buf_init(&text);
	status = as_read_inputs(&options, &text, &diag);
	if (status != 0) {
		zc_buf_free(&text);
		zc_vec_free(&options.include_dirs);
		zc_vec_free(&options.inputs);
		zc_args_free(&expanded);
		return 1;
	}

	/* Names the source by its first input; the line markers inside the text name each input in messages. */
	source_name = *(const char *const *)zc_vec_at(&options.inputs, 0);

	/* Assembles the text into an object for the target. */
	zc_obj_init(&obj, options.target);
	status = as_assemble_with_paths(source_name,
					(const char *)text.data,
					text.length,
					options.target,
					(const char *const *)options.include_dirs.items,
					options.include_dirs.count,
					&obj,
					&diag);

	/* Writes the object unless an error was diagnosed; a failed run leaves no output behind. */
	exit_status = 0;
	if (status != 0 || diag.error_count != 0)
		exit_status = 1;
	if (exit_status == 0) {
		status = as_write_output(&options, &obj, &diag);
		if (status != 0)
			exit_status = 1;
	}

	/* Releases what the run held. */
	zc_obj_free(&obj);
	zc_buf_free(&text);
	zc_vec_free(&options.include_dirs);
	zc_vec_free(&options.inputs);
	zc_args_free(&expanded);

	/* Reports 0 for a written object, 1 for an assembly or I/O error. */
	return exit_status;
}

/*
 * Runs the as program.
 */
int
main(
	int argc,
	char **argv)
{
	int status;

	/* Assembles as the command line says. */
	status = as_main(argc, argv);

	/* Reports the program's exit status. */
	return status;
}

/*
 * Reads the as program's options and operands; 0, or 2 for a usage error.
 *
 * The input vector is always initialized and holds at least one name on
 * success ("-", the standard input, when no operand was given), so the
 * caller frees it in every case.
 */
static int
as_parse_arguments(
	int argc,
	char **argv,
	struct as_options *options,
	struct zc_diag *diag)
{
	const char *word;
	const char **input;
	int index;
	int failed;
	int known;
	int status;
	int comparison;

	/* Starts from the defaults: a.out, the host's target, no operands. */
	options->output = AS_DEFAULT_OUTPUT;
	options->target = zc_target_default();
	zc_vec_init(&options->inputs, sizeof(const char *));
	zc_vec_init(&options->include_dirs, sizeof(const char *));
	memset(&options->switches, 0, sizeof(options->switches));
	failed = 0;

	/* Reads the words of the command line one at a time, stopping at the first usage error. */
	for (index = 1; index < argc && failed == 0; index++) {
		word = argv[index];

		/* A word that is not an option, and "-" alone, are inputs. */
		if (word[0] != '-' || word[1] == '\0') {
			input = zc_vec_push(&options->inputs);
			*input = word;
			continue;
		}

		/* The output file is the rest of the word, or else the next word. */
		if (word[1] == 'o') {
			if (word[2] != '\0') {
				options->output = word + 2;
			} else if (index + 1 < argc) {
				index++;
				options->output = argv[index];
			} else {
				zc_error(diag, NULL, "option -o needs an argument");
				failed = 1;
			}
			continue;
		}

		/* An include directory follows -I in the same word or in the next word. */
		if (word[1] == 'I') {
			if (word[2] != '\0') {
				input = zc_vec_push(&options->include_dirs);
				*input = word + 2;
			} else if (index + 1 < argc) {
				index++;
				input = zc_vec_push(&options->include_dirs);
				*input = argv[index];
			} else {
				zc_error(diag, NULL, "option -I needs an argument");
				failed = 1;
			}
			continue;
		}

		/* The target is named after "--target=", or in the next word after "-target" or "--target", as a CPU name or triple. */
		comparison = strncmp(word, "--target=", 9);
		if (comparison == 0) {
			options->target = zc_target_find_triple(word + 9);
			if (options->target == NULL) {
				zc_error(diag, NULL, "unknown target '%s'", word + 9);
				failed = 1;
			}
			continue;
		}
		comparison = strcmp(word, "-target");
		if (comparison != 0)
			comparison = strcmp(word, "--target");
		if (comparison == 0) {
			if (index + 1 >= argc) {
				zc_error(diag, NULL, "option %s needs an argument", word);
				failed = 1;
				continue;
			}
			index++;
			options->target = zc_target_find_triple(argv[index]);
			if (options->target == NULL) {
				zc_error(diag, NULL, "unknown target '%s'", argv[index]);
				failed = 1;
			}
			continue;
		}

		/* The switches, which the compiler driver reads too. */
		known = as_read_switch(&options->switches, word);
		if (known != 0)
			continue;

		/* Any other option is unknown. */
		zc_error(diag, NULL, "unknown option %s", word);
		failed = 1;
	}

	/* The target must be known, except for --version: the host's may not have an assembler. */
	if (failed == 0 && options->target == NULL && options->switches.identity == 0) {
		zc_error(diag, NULL, "no default target; name one with --target=");
		failed = 1;
	}

	/* The target must be one that can have the switches. */
	if (failed == 0) {
		status = as_check_switches(&options->switches, options->target, diag);
		if (status != 0)
			failed = 1;
	}

	/* Reads the standard input when no input is named. */
	if (failed == 0 && options->inputs.count == 0) {
		input = zc_vec_push(&options->inputs);
		*input = "-";
	}

	/* Applies the warning switches to the diagnostics. */
	diag->warnings_suppressed = options->switches.warnings_suppressed;
	diag->warnings_are_errors = options->switches.fatal_warnings;

	/* Reports the usage error already described. */
	if (failed != 0)
		return 2;

	/* Succeeded: the options and inputs are read. */
	return 0;
}

/*
 * Reads the inputs into one text, each after a line marker that names it, so
 * that a message names the input and the line within it.
 *
 * Every input is tried, so every unreadable one is reported.  Returns 0, or
 * -1 when some input could not be read.
 */
static int
as_read_inputs(
	const struct as_options *options,
	struct zc_buf *text,
	struct zc_diag *diag)
{
	struct zc_buf contents;
	const char *path;
	const char *name;
	size_t index;
	int error;
	int failed;

	/* Reads each input in order and joins them. */
	failed = 0;
	for (index = 0; index < options->inputs.count; index++) {
		path = *(const char *const *)zc_vec_at(&options->inputs, index);

		/* Reads the whole file; "-" is the standard input. */
		zc_buf_init(&contents);
		error = zc_file_read(path, &contents);
		if (error != 0) {
			zc_error(diag, NULL, "%s: %s", path, strerror(error));
			zc_buf_free(&contents);
			failed = 1;
			continue;
		}

		/* Names the standard input in the marker as a person would. */
		name = path;
		if (path[0] == '-' && path[1] == '\0')
			name = "<stdin>";

		/* Starts the input at its line 1, under its own name. */
		as_append_marker(text, name);

		/* Appends the contents, and the newline that ends the last line when the file has none. */
		zc_buf_append(text, contents.data, contents.length);
		if (contents.length > 0 && contents.data[contents.length - 1] != '\n')
			zc_buf_putc(text, '\n');

		zc_buf_free(&contents);
	}

	/* Reports an input that could not be read. */
	if (failed != 0)
		return -1;

	/* Succeeded: text holds every input. */
	return 0;
}

/*
 * Appends the line marker that says the lines after it are the lines of the file called name, from line 1.
 */
static void
as_append_marker(
	struct zc_buf *text,
	const char *name)
{
	const char *cursor;

	/* Writes the marker's first part and the name, escaping the characters that would end or alter it. */
	zc_buf_puts(text, "# 1 \"");
	for (cursor = name; *cursor != '\0'; cursor++) {
		if (*cursor == '"' || *cursor == '\\')
			zc_buf_putc(text, '\\');
		zc_buf_putc(text, *cursor);
	}

	/* Closes the marker's line. */
	zc_buf_puts(text, "\"\n");
}

/*
 * Writes the object as an ELF relocatable file to the output; 0, or -1 after a diagnostic.
 */
static int
as_write_output(
	const struct as_options *options,
	const struct zc_obj *obj,
	struct zc_diag *diag)
{
	struct zc_buf image;
	int status;
	int error;

	/* Builds the ELF image of the object. */
	zc_buf_init(&image);
	status = zc_elf_write_rel(obj, &image, diag);
	if (status != 0) {
		zc_buf_free(&image);
		return -1;
	}

	/* Writes the image as a regular file with mode 0644. */
	error = zc_file_write(options->output, image.data, image.length, 0644);
	zc_buf_free(&image);
	if (error != 0) {
		zc_error(diag, NULL, "%s: %s", options->output, strerror(error));
		return -1;
	}

	/* Succeeded: the object file is written. */
	return 0;
}

/*
 * Prints the as program's usage to stream.
 */
static void
as_usage(
	FILE *stream)
{
	/* Writes the synopsis. */
	fputs("usage: as [-o output] [-I dir]... [--target=name] [-W | --no-warn] [--warn] [--fatal-warnings]\n", stream);
	fputs("          [--noexecstack] [-g] [--32 | --64] [-v] [--version] [file ...]\n", stream);
}
