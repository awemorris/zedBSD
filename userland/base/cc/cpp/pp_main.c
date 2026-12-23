/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The cpp program: preprocesses one input (a file or the standard input)
 * to one output, with the options of the traditional cpp command.
 *
 * Exit status: 0, 1 when a diagnostic was an error (the output is still
 * written), 2 for a usage error.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"

/*
 * Which language an input is taken to be: by its name's suffix, or as
 * the -x option says.
 */
enum input_language {
	LANGUAGE_BY_SUFFIX,
	LANGUAGE_C,
	LANGUAGE_ASSEMBLER
};

/*
 * The options of the command line, as the table below names them.
 */
enum option_kind {
	OPTION_DEFINE,
	OPTION_UNDEFINE,
	OPTION_INCLUDE,
	OPTION_SYSTEM,
	OPTION_QUOTE,
	OPTION_AFTER,
	OPTION_NO_STANDARD_INCLUDES,
	OPTION_NO_MARKERS,
	OPTION_PEDANTIC,
	OPTION_PEDANTIC_ERRORS,
	OPTION_NO_WARNINGS,
	OPTION_TARGET,
	OPTION_STANDARD,
	OPTION_LANGUAGE
};

/*
 * One option the program knows: its spelling, whether the word may go on
 * with the option's argument (so the spelling is only a prefix of it), and
 * what the option means.
 */
struct option_entry {
	const char *text;
	int takes_joined_argument;
	enum option_kind kind;
};

/*
 * One value of -std= and whether the preprocessor can follow it yet.
 */
struct standard_entry {
	const char *name;
	enum pp_standard standard;
	int supported;
};

/*
 * One value of -x.
 */
struct language_entry {
	const char *name;
	enum input_language language;
};

/*
 * What the command line has said so far: the collected -D, -U, -I,
 * -isystem, -iquote and -idirafter in order (their strings stay in argv),
 * the switches, and the operands.  Only parse_arguments creates one, and it lives for that call.
 */
struct command_line {
	struct zc_vec defines;		/* struct pp_define */
	struct zc_vec include_dirs;	/* const char * */
	struct zc_vec system_dirs;	/* const char * */
	struct zc_vec quote_dirs;	/* const char * */
	struct zc_vec after_dirs;	/* const char * */
	const struct zc_target *target;
	enum pp_standard standard;
	enum input_language language;
	int no_standard_includes;
	int pedantic;
	int pedantic_errors;
	int line_markers;
	const char *operands[2];
	size_t operand_count;
};

/*
 * The options of the program.  A word is matched against the exact
 * spellings and, for those that take a joined argument, against the
 * prefix.  The longest-looking names (-pedantic-errors) are exact, so the
 * order of the rows does not matter.  Constant for the life of the program.
 */
static const struct option_entry option_table[] = {
	{ "-D", 1, OPTION_DEFINE },
	{ "-U", 1, OPTION_UNDEFINE },
	{ "-I", 1, OPTION_INCLUDE },
	{ "-isystem", 0, OPTION_SYSTEM },
	{ "-iquote", 0, OPTION_QUOTE },
	{ "-idirafter", 0, OPTION_AFTER },
	{ "-nostdinc", 0, OPTION_NO_STANDARD_INCLUDES },
	{ "-P", 0, OPTION_NO_MARKERS },
	{ "-pedantic", 0, OPTION_PEDANTIC },
	{ "-pedantic-errors", 0, OPTION_PEDANTIC_ERRORS },
	{ "-w", 0, OPTION_NO_WARNINGS },
	{ "-target", 0, OPTION_TARGET },
	{ "--target", 0, OPTION_TARGET },
	{ "--target=", 1, OPTION_TARGET },
	{ "-std=", 1, OPTION_STANDARD },
	{ "-x", 0, OPTION_LANGUAGE }
};

/*
 * The values of -std=.  The preprocessor follows C90 only; the later
 * standards are named so that asking for them is reported as unsupported
 * and not as unknown.  Constant for the life of the program.
 */
static const struct standard_entry standard_table[] = {
	{ "c89", PP_STD_C89, 1 },
	{ "c90", PP_STD_C89, 1 },
	{ "iso9899:1990", PP_STD_C89, 1 },
	{ "ansi", PP_STD_C89, 1 },
	{ "c99", PP_STD_C99, 0 },
	{ "iso9899:1999", PP_STD_C99, 0 },
	{ "c11", PP_STD_C11, 0 },
	{ "c1x", PP_STD_C11, 0 },
	{ "iso9899:2011", PP_STD_C11, 0 },
	{ "c17", PP_STD_C17, 0 },
	{ "c18", PP_STD_C17, 0 },
	{ "iso9899:2017", PP_STD_C17, 0 },
	{ "iso9899:2018", PP_STD_C17, 0 },
	{ "c23", PP_STD_C23, 0 },
	{ "c2x", PP_STD_C23, 0 },
	{ "iso9899:2024", PP_STD_C23, 0 }
};

/*
 * The values of -x.  Constant for the life of the program.
 */
static const struct language_entry language_table[] = {
	{ "c", LANGUAGE_C },
	{ "assembler-with-cpp", LANGUAGE_ASSEMBLER },
	{ "none", LANGUAGE_BY_SUFFIX }
};

static int parse_arguments(int argc, char **argv, struct pp_options *options, const char **input, const char **output, int *line_markers, struct zc_diag *diag);
static void usage(void);
static int read_source_epoch(struct pp_options *options, struct zc_diag *diag);
static int read_option(int argc, char **argv, int *index, struct command_line *command, struct zc_diag *diag);
static const struct option_entry *find_option(const char *word);
static const char *option_argument(int argc, char **argv, int *index, size_t prefix_length);
static int read_standard(const char *name, struct command_line *command, struct zc_diag *diag);
static int read_language(const char *name, struct command_line *command, struct zc_diag *diag);
static void apply_command_line(struct command_line *command, struct pp_options *options);
static int ends_with_capital_s(const char *path);

/*
 * Preprocesses the input named on the command line.
 *
 * The text goes to the output (the standard output unless a second operand
 * names a file).  It is written even when the input had errors; the exit
 * status says whether it did.
 */
int
main(
	int argc,
	char **argv)
{
	struct pp_options options;
	struct zc_diag diag;
	struct zc_buf text;
	struct pp_state *pp;
	const char *input;
	const char *output;
	int line_markers;
	int status;
	int write_error;
	int exit_status;

	/* Starts the diagnostics, named after the program, on the standard error. */
	zc_diag_init(&diag, "cpp", NULL);

	/* Reads the command line; a bad one is reported with the usage text. */
	status = parse_arguments(argc, argv, &options, &input, &output, &line_markers, &diag);
	if (status != 0) {
		usage();
		pp_options_free(&options);
		return 2;
	}

	/* Takes the translation date from the environment when it is given; a bad value only warns. */
	read_source_epoch(&options, &diag);

	/* Opens the input; a file that cannot be read was already reported. */
	pp = pp_open(&options, input, &diag);
	if (pp == NULL) {
		pp_options_free(&options);
		return 1;
	}

	/* Preprocesses the whole input into one text. */
	zc_buf_init(&text);
	status = pp_write_text(pp, line_markers, &text);
	pp_close(pp);

	/* Writes the text even if there were errors. */
	write_error = zc_file_write(output, text.data, text.length, 0644);
	if (write_error != 0)
		zc_error(&diag, NULL, "%s: %s", output, strerror(write_error));

	zc_buf_free(&text);
	pp_options_free(&options);

	/* Counts a run that stopped, and any error diagnosed on the way, as a failure. */
	exit_status = 0;
	if (status < 0)
		exit_status = 1;
	if (diag.error_count != 0)
		exit_status = 1;

	/* Reports 0 for a clean run and 1 for a run with errors. */
	return exit_status;
}

/*
 * Reads the cpp program's options and operands; 0, or 2 for a usage error.
 *
 * The options are always initialized, for the target the command line names
 * or else the host's, so that the caller frees them in every case.
 */
static int
parse_arguments(
	int argc,
	char **argv,
	struct pp_options *options,
	const char **input,
	const char **output,
	int *line_markers,
	struct zc_diag *diag)
{
	struct command_line command;
	const char *word;
	int index;
	int only_operands;
	int failed;
	int status;
	int comparison;

	/* Starts from the defaults: the host's target, C90, markers on, nothing collected. */
	memset(&command, 0, sizeof(command));
	zc_vec_init(&command.defines, sizeof(struct pp_define));
	zc_vec_init(&command.include_dirs, sizeof(const char *));
	zc_vec_init(&command.system_dirs, sizeof(const char *));
	zc_vec_init(&command.quote_dirs, sizeof(const char *));
	zc_vec_init(&command.after_dirs, sizeof(const char *));
	command.target = zc_target_default();
	command.standard = PP_STD_C89;
	command.language = LANGUAGE_BY_SUFFIX;
	command.line_markers = 1;
	only_operands = 0;
	failed = 0;

	/* Reads the words of the command line one at a time, stopping at the first usage error. */
	for (index = 1; index < argc && failed == 0; index++) {
		word = argv[index];

		/* A word that does not start an option, or that follows "--", is an operand. */
		if (only_operands != 0 || word[0] != '-' || word[1] == '\0') {
			/* At most an input and an output are accepted. */
			if (command.operand_count >= 2) {
				zc_error(diag, NULL, "too many operands");
				failed = 1;
			} else {
				command.operands[command.operand_count] = word;
				command.operand_count++;
			}
			continue;
		}

		/* "--" ends the options. */
		comparison = strcmp(word, "--");
		if (comparison == 0) {
			only_operands = 1;
			continue;
		}

		/* Carries out one option, which may take the next word as well. */
		status = read_option(argc, argv, &index, &command, diag);
		if (status != 0)
			failed = 1;
	}

	/* Initializes the options for the target, then adds what was collected. */
	apply_command_line(&command, options);

	/* Names the input and the output; "-" is the standard input and output. */
	*input = "-";
	*output = "-";
	if (command.operand_count >= 1)
		*input = command.operands[0];
	if (command.operand_count >= 2)
		*output = command.operands[1];
	*line_markers = command.line_markers;

	/* Treats the input as assembler text when asked, or by its .S suffix unless C was asked for. */
	if (command.language == LANGUAGE_ASSEMBLER)
		options->assembler = 1;
	else if (command.language == LANGUAGE_BY_SUFFIX && ends_with_capital_s(*input) != 0)
		options->assembler = 1;

	/* Frees what the loop collected; the options hold their own copies of the pointers. */
	zc_vec_free(&command.defines);
	zc_vec_free(&command.include_dirs);
	zc_vec_free(&command.system_dirs);
	zc_vec_free(&command.quote_dirs);
	zc_vec_free(&command.after_dirs);

	/* Reports the usage error already described. */
	if (failed != 0)
		return 2;

	/* Succeeded: the options and operands are read. */
	return 0;
}

/*
 * Carries out the option at argv[*index]; 0, or -1 after a usage error was reported.
 *
 * An option's argument is the rest of its word or the next word; *index
 * is moved past a word that was taken.
 */
static int
read_option(
	int argc,
	char **argv,
	int *index,
	struct command_line *command,
	struct zc_diag *diag)
{
	const struct option_entry *entry;
	struct pp_define *define;
	const char **directory;
	const char *word;
	const char *argument;
	size_t prefix_length;
	int status;

	word = argv[*index];

	/* Finds the option by its spelling. */
	entry = find_option(word);
	if (entry == NULL) {
		zc_error(diag, NULL, "unknown option %s", word);
		return -1;
	}

	/* An option that takes an argument gets the rest of its word, or else the next word. */
	argument = NULL;
	prefix_length = strlen(entry->text);
	if (entry->kind == OPTION_DEFINE || entry->kind == OPTION_UNDEFINE ||
	    entry->kind == OPTION_INCLUDE || entry->kind == OPTION_SYSTEM ||
	    entry->kind == OPTION_QUOTE || entry->kind == OPTION_AFTER ||
	    entry->kind == OPTION_TARGET || entry->kind == OPTION_LANGUAGE) {
		argument = option_argument(argc, argv, index, prefix_length);
		if (argument == NULL) {
			zc_error(diag, NULL, "option %s needs an argument", word);
			return -1;
		}
	} else if (entry->kind == OPTION_STANDARD) {
		argument = word + prefix_length;
	}

	/* Records what the option says. */
	switch (entry->kind) {
	case OPTION_DEFINE:
	case OPTION_UNDEFINE:
		/* -D and -U keep their order; the preprocessor applies the -U names last. */
		define = zc_vec_push(&command->defines);
		define->undefine = 0;
		if (entry->kind == OPTION_UNDEFINE)
			define->undefine = 1;
		define->text = argument;
		break;

	case OPTION_INCLUDE:
		directory = zc_vec_push(&command->include_dirs);
		*directory = argument;
		break;

	case OPTION_SYSTEM:
		directory = zc_vec_push(&command->system_dirs);
		*directory = argument;
		break;

	case OPTION_QUOTE:
		directory = zc_vec_push(&command->quote_dirs);
		*directory = argument;
		break;

	case OPTION_AFTER:
		directory = zc_vec_push(&command->after_dirs);
		*directory = argument;
		break;

	case OPTION_NO_STANDARD_INCLUDES:
		command->no_standard_includes = 1;
		break;

	case OPTION_NO_MARKERS:
		command->line_markers = 0;
		break;

	case OPTION_PEDANTIC:
		command->pedantic = 1;
		break;

	case OPTION_PEDANTIC_ERRORS:
		command->pedantic = 1;
		command->pedantic_errors = 1;
		break;

	case OPTION_NO_WARNINGS:
		diag->warnings_suppressed = 1;
		break;

	case OPTION_TARGET:
		command->target = zc_target_find(argument);
		if (command->target == NULL) {
			zc_error(diag, NULL, "unknown target '%s'", argument);
			return -1;
		}
		break;

	case OPTION_STANDARD:
		status = read_standard(argument, command, diag);
		if (status != 0)
			return -1;
		break;

	case OPTION_LANGUAGE:
		status = read_language(argument, command, diag);
		if (status != 0)
			return -1;
		break;
	}

	/* Succeeded: the option is recorded. */
	return 0;
}

/*
 * Finds the option a word spells; NULL when it is none of them.
 */
static const struct option_entry *
find_option(
	const char *word)
{
	const struct option_entry *entry;
	size_t index;
	size_t length;
	int comparison;

	/* Looks for an exact spelling, or a prefix for the options whose argument may follow in the word. */
	for (index = 0; index < ZC_COUNTOF(option_table); index++) {
		entry = &option_table[index];
		length = strlen(entry->text);

		/* An option with a joined argument matches as a prefix of the word, the others only as the whole word. */
		if (entry->takes_joined_argument != 0)
			comparison = strncmp(word, entry->text, length);
		else
			comparison = strcmp(word, entry->text);

		/* Answers the first row that matches. */
		if (comparison == 0)
			return entry;
	}

	/* The word is not an option of this program. */
	return NULL;
}

/*
 * Returns the argument of the option at argv[*index]: the rest of the word
 * after prefix_length characters, or else the next word (which is then
 * consumed).  NULL when there is neither.
 */
static const char *
option_argument(
	int argc,
	char **argv,
	int *index,
	size_t prefix_length)
{
	const char *word;

	word = argv[*index];

	/* The argument written in the same word as the option. */
	if (word[prefix_length] != '\0')
		return word + prefix_length;

	/* The argument is the next word, if there is one. */
	if (*index + 1 >= argc)
		return NULL;

	*index = *index + 1;

	/* Succeeded: the next word is the argument. */
	return argv[*index];
}

/*
 * Reads the value of -std=; 0, or -1 when it is unknown or not supported yet.
 */
static int
read_standard(
	const char *name,
	struct command_line *command,
	struct zc_diag *diag)
{
	const struct standard_entry *entry;
	size_t index;
	int comparison;

	/* Looks the value up in the table. */
	for (index = 0; index < ZC_COUNTOF(standard_table); index++) {
		entry = &standard_table[index];
		comparison = strcmp(name, entry->name);

		/* Goes on to the next row when the name differs. */
		if (comparison != 0)
			continue;

		/* A standard the preprocessor cannot follow yet is refused with its own message. */
		if (entry->supported == 0) {
			zc_error(diag, NULL, "the standard '%s' is not supported yet", name);
			return -1;
		}

		command->standard = entry->standard;
		return 0;
	}

	/* The name is in no row. */
	zc_error(diag, NULL, "unknown standard '%s'", name);
	return -1;
}

/*
 * Reads the value of -x; 0, or -1 when it is unknown.
 */
static int
read_language(
	const char *name,
	struct command_line *command,
	struct zc_diag *diag)
{
	size_t index;
	int comparison;

	/* Looks the value up in the table. */
	for (index = 0; index < ZC_COUNTOF(language_table); index++) {
		comparison = strcmp(name, language_table[index].name);

		/* Goes on to the next row when the name differs. */
		if (comparison != 0)
			continue;

		command->language = language_table[index].language;
		return 0;
	}

	/* The name is in no row. */
	zc_error(diag, NULL, "unknown language '%s'", name);
	return -1;
}

/*
 * Initializes the preprocessor options from what the command line said.
 *
 * The collected -D, -U, -I, -isystem, -iquote and -idirafter are pushed one
 * by one into the options' own vectors, which pp_options_free later frees.
 */
static void
apply_command_line(
	struct command_line *command,
	struct pp_options *options)
{
	struct pp_define *define;
	const char **directory;
	size_t index;

	/* Starts the options for the target, which also fills in the target's predefined macros. */
	pp_options_init(options, command->target);
	options->standard = command->standard;
	options->no_standard_includes = command->no_standard_includes;
	options->pedantic = command->pedantic;
	options->pedantic_errors = command->pedantic_errors;

	/* Copies the -D and -U options, in the order they were given. */
	for (index = 0; index < command->defines.count; index++) {
		define = zc_vec_push(&options->defines);
		*define = *(const struct pp_define *)zc_vec_at(&command->defines, index);
	}

	/* Copies the -I directories, in order. */
	for (index = 0; index < command->include_dirs.count; index++) {
		directory = zc_vec_push(&options->include_dirs);
		*directory = *(const char *const *)zc_vec_at(&command->include_dirs, index);
	}

	/* Copies the -isystem directories, in order. */
	for (index = 0; index < command->system_dirs.count; index++) {
		directory = zc_vec_push(&options->system_dirs);
		*directory = *(const char *const *)zc_vec_at(&command->system_dirs, index);
	}

	/* Copies the -iquote directories, in order. */
	for (index = 0; index < command->quote_dirs.count; index++) {
		directory = zc_vec_push(&options->quote_dirs);
		*directory = *(const char *const *)zc_vec_at(&command->quote_dirs, index);
	}

	/* Copies the -idirafter directories, in order. */
	for (index = 0; index < command->after_dirs.count; index++) {
		directory = zc_vec_push(&options->after_dirs);
		*directory = *(const char *const *)zc_vec_at(&command->after_dirs, index);
	}
}

/*
 * Tells whether a path ends in ".S", the suffix of assembler text that goes through the preprocessor.
 */
static int
ends_with_capital_s(
	const char *path)
{
	size_t length;

	/* A path of fewer than three characters cannot be a name with the suffix. */
	length = strlen(path);
	if (length < 3)
		return 0;

	/* The last two characters are a dot and a capital S. */
	if (path[length - 2] == '.' && path[length - 1] == 'S')
		return 1;

	/* Any other ending, a lower-case ".s" included, is not. */
	return 0;
}

/*
 * Prints the cpp program's usage to stderr.
 */
static void
usage(void)
{
	/* Writes the synopsis, the words the manual page uses. */
	fputs("usage: cpp [-D name[=value]] [-U name] [-I dir] [-isystem dir] [-iquote dir]\n"
	      "           [-idirafter dir] [-nostdinc] [-P] [-target cpu]\n"
	      "           [-std=c89|c90|iso9899:1990|ansi] [-pedantic]\n"
	      "           [-pedantic-errors] [-w] [-x assembler-with-cpp] [input [output]]\n", stderr);
}

/*
 * Reads SOURCE_DATE_EPOCH into the options when it is a valid count of seconds.
 *
 * Returns 1 when the value was taken; 0 when the variable is absent or was
 * ignored with a warning because it is not a decimal number of seconds that
 * fits.
 */
static int
read_source_epoch(
	struct pp_options *options,
	struct zc_diag *diag)
{
	const char *text;
	const char *cursor;
	long value;
	int digit;
	int valid;

	/* Without the variable the translation time is the clock's. */
	text = getenv("SOURCE_DATE_EPOCH");
	if (text == NULL)
		return 0;

	/* Reads the decimal digits, refusing an empty text, any other character, and a value too large. */
	valid = 1;
	value = 0;
	if (text[0] == '\0')
		valid = 0;

	for (cursor = text; *cursor != '\0' && valid != 0; cursor++) {
		/* Takes a digit into the value, unless the character is no digit or the value would overflow. */
		if (*cursor < '0' || *cursor > '9') {
			valid = 0;
		} else {
			digit = *cursor - '0';
			if (value > (LONG_MAX - digit) / 10)
				valid = 0;
			else
				value = value * 10 + digit;
		}
	}

	/* Ignores a bad value, after saying so. */
	if (valid == 0) {
		zc_warning(diag, NULL, "SOURCE_DATE_EPOCH is not a count of seconds; ignored");
		return 0;
	}

	/* Succeeded: __DATE__ and __TIME__ follow this time, in UTC. */
	options->has_source_epoch = 1;
	options->source_epoch = value;
	return 1;
}
