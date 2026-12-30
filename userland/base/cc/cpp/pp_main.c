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
#include "lib/zc_args.h"
#include "lib/zc_elf.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"

/*
 * The size of the message of a response file that cannot be used.
 */
#define ARGUMENT_MESSAGE_SIZE	1024U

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
	OPTION_NO_LIBRARY_INCLUDES,
	OPTION_NO_MARKERS,
	OPTION_PEDANTIC,
	OPTION_PEDANTIC_ERRORS,
	OPTION_NO_PEDANTIC,
	OPTION_NO_WARNINGS,
	OPTION_WARN_NEWLINE_EOF,
	OPTION_NO_WARN_NEWLINE_EOF,
	OPTION_NEWLINE_EOF_IS_ERROR,
	OPTION_NEWLINE_EOF_IS_NO_ERROR,
	OPTION_TARGET,
	OPTION_STANDARD,
	OPTION_LANGUAGE,
	OPTION_FORCED_INCLUDE,
	OPTION_RULE_ALL,
	OPTION_RULE_USER,
	OPTION_DEPENDENCIES_ALL,
	OPTION_DEPENDENCIES_USER,
	OPTION_DEPENDENCY_PHONY,
	OPTION_DEPENDENCY_FILE,
	OPTION_DEPENDENCY_TARGET,
	OPTION_DEPENDENCY_QUOTED_TARGET,
	OPTION_PREPROCESSOR_LIST,
	OPTION_OUTPUT,
	OPTION_MACRO_INCLUDE,
	OPTION_NO_PREDEFINES,
	OPTION_KEEP_COMMENTS,
	OPTION_KEEP_ALL_COMMENTS,
	OPTION_DUMP,
	OPTION_FREESTANDING,
	OPTION_HOSTED,
	OPTION_OPENMP,
	OPTION_NO_OPENMP,
	OPTION_TRIGRAPHS,
	OPTION_NO_TRIGRAPHS,
	OPTION_ANSI,
	OPTION_WARNINGS_ARE_ERRORS,
	OPTION_WARNINGS_ARE_NOT_ERRORS,
	OPTION_TRADITIONAL,
	OPTION_VERBOSE,
	OPTION_IDENTITY,
	OPTION_WIDTH_64,
	OPTION_WIDTH_32,
	OPTION_IGNORED
};

/*
 * Which headers the make rule of -M, -MM, -MD and -MMD lists.
 */
enum dependency_kind {
	DEPENDENCIES_NONE,
	DEPENDENCIES_ALL,		/* -M, -MD: every header */
	DEPENDENCIES_USER		/* -MM, -MMD: the headers that are not system headers */
};

/*
 * The make rule the command line asks for, if any.  targets is owned by
 * the structure (zc_buf_free); file points into argv.
 */
struct dependency_request {
	enum dependency_kind kind;
	int only;			/* -M, -MM: the rule is written in place of the text */
	int phony;			/* -MP */
	const char *file;		/* -MF, or NULL */
	struct zc_buf targets;		/* -MT as written and -MQ escaped, separated by spaces; empty for the default */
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
 * One value of -std=.
 */
struct standard_entry {
	const char *name;
	enum pp_standard standard;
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
	struct zc_vec forced_includes;	/* const char * */
	struct zc_vec macro_includes;	/* const char * */
	struct dependency_request dependencies;
	const char *output;		/* -o, or NULL */
	int no_system_predefines;
	int keep_comments;		/* 1 for -C, 2 for -CC */
	int dump_macros;		/* -dM */
	enum pp_dump dump;		/* -dD, -dN, -dU */
	int dump_includes;		/* -dI */
	int freestanding;		/* -ffreestanding, until a later -fhosted */
	int openmp;			/* -fopenmp, until a later -fno-openmp */
	int traditional;		/* -traditional, -traditional-cpp */
	int gnu_dialect;		/* the last -std= named a GNU dialect */
	int strict_ansi;		/* the last of -std= and -ansi named ISO C (an ISO name of -std=, or -ansi); 0 without either and after a GNU name */
	int trigraphs;			/* 1 after -trigraphs or -ftrigraphs, 0 after -fno-trigraphs, the last of them, -std= and -ansi counting; -1 when none was given after the last -std= or -ansi */
	const struct zc_target *target;
	const char *width_word;		/* the last of -m64 and -m32, or NULL */
	unsigned width_class;		/* the ELF class it stands for */
	enum pp_standard standard;
	enum input_language language;
	int no_standard_includes;
	int no_library_includes;		/* -nostdlibinc */
	int pedantic;
	int pedantic_errors;
	int warn_newline_eof;		/* 2 after -Werror=newline-eof, 1 after -Wnewline-eof, -1 after -Wno-newline-eof, 0 when none was given */
	int line_markers;
	int verbose;			/* -v: write the version line and the include directories, then preprocess */
	int identity;			/* --version: print the name, the version and the target, and stop */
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
	{ "-nostdlibinc", 0, OPTION_NO_LIBRARY_INCLUDES },
	{ "-P", 0, OPTION_NO_MARKERS },
	{ "-pedantic", 0, OPTION_PEDANTIC },
	{ "-pedantic-errors", 0, OPTION_PEDANTIC_ERRORS },
	{ "-Wpedantic", 0, OPTION_PEDANTIC },
	{ "-Wno-pedantic", 0, OPTION_NO_PEDANTIC },
	{ "-w", 0, OPTION_NO_WARNINGS },
	{ "-target", 0, OPTION_TARGET },
	{ "--target", 0, OPTION_TARGET },
	{ "--target=", 1, OPTION_TARGET },
	{ "-std=", 1, OPTION_STANDARD },
	{ "-x", 0, OPTION_LANGUAGE },
	{ "-include", 0, OPTION_FORCED_INCLUDE },
	{ "-M", 0, OPTION_RULE_ALL },
	{ "-MM", 0, OPTION_RULE_USER },
	{ "-MD", 0, OPTION_DEPENDENCIES_ALL },
	{ "-MMD", 0, OPTION_DEPENDENCIES_USER },
	{ "-MP", 0, OPTION_DEPENDENCY_PHONY },
	{ "-MF", 1, OPTION_DEPENDENCY_FILE },
	{ "-MT", 1, OPTION_DEPENDENCY_TARGET },
	{ "-MQ", 1, OPTION_DEPENDENCY_QUOTED_TARGET },
	{ "-Wp,", 1, OPTION_PREPROCESSOR_LIST },
	{ "-o", 1, OPTION_OUTPUT },
	{ "-imacros", 0, OPTION_MACRO_INCLUDE },
	{ "-undef", 0, OPTION_NO_PREDEFINES },
	{ "-C", 0, OPTION_KEEP_COMMENTS },
	{ "-CC", 0, OPTION_KEEP_ALL_COMMENTS },
	{ "-d", 1, OPTION_DUMP },
	{ "-ffreestanding", 0, OPTION_FREESTANDING },
	{ "-fhosted", 0, OPTION_HOSTED },
	{ "-fopenmp", 0, OPTION_OPENMP },
	{ "-fno-openmp", 0, OPTION_NO_OPENMP },
	{ "-trigraphs", 0, OPTION_TRIGRAPHS },
	{ "-ftrigraphs", 0, OPTION_TRIGRAPHS },
	{ "-fno-trigraphs", 0, OPTION_NO_TRIGRAPHS },
	{ "-ansi", 0, OPTION_ANSI },
	{ "-Werror", 0, OPTION_WARNINGS_ARE_ERRORS },
	{ "-Wno-error", 0, OPTION_WARNINGS_ARE_NOT_ERRORS },
	{ "-Wnewline-eof", 0, OPTION_WARN_NEWLINE_EOF },
	{ "-Wno-newline-eof", 0, OPTION_NO_WARN_NEWLINE_EOF },
	{ "-Werror=newline-eof", 0, OPTION_NEWLINE_EOF_IS_ERROR },
	{ "-Wno-error=newline-eof", 0, OPTION_NEWLINE_EOF_IS_NO_ERROR },
	{ "-traditional", 0, OPTION_TRADITIONAL },
	{ "-traditional-cpp", 0, OPTION_TRADITIONAL },
	{ "-v", 0, OPTION_VERBOSE },
	{ "--version", 0, OPTION_IDENTITY },
	{ "-m64", 0, OPTION_WIDTH_64 },
	{ "-m32", 0, OPTION_WIDTH_32 },
	{ "-pipe", 0, OPTION_IGNORED },
	{ "-s", 0, OPTION_IGNORED },
	{ "-E", 0, OPTION_IGNORED }
};

/*
 * The values of -std=.  The GNU names select the same editions and differ
 * only in that trigraphs are not replaced, as in gcc and clang.  Constant
 * for the life of the program.
 */
static const struct standard_entry standard_table[] = {
	{ "c89", PP_STD_C89 },
	{ "c90", PP_STD_C89 },
	{ "iso9899:1990", PP_STD_C89 },
	{ "ansi", PP_STD_C89 },
	{ "c99", PP_STD_C99 },
	{ "iso9899:1999", PP_STD_C99 },
	{ "c11", PP_STD_C11 },
	{ "c1x", PP_STD_C11 },
	{ "iso9899:2011", PP_STD_C11 },
	{ "c17", PP_STD_C17 },
	{ "c18", PP_STD_C17 },
	{ "iso9899:2017", PP_STD_C17 },
	{ "iso9899:2018", PP_STD_C17 },
	{ "c23", PP_STD_C23 },
	{ "c2x", PP_STD_C23 },
	{ "iso9899:2024", PP_STD_C23 },
	{ "gnu89", PP_STD_C89 },
	{ "gnu90", PP_STD_C89 },
	{ "gnu99", PP_STD_C99 },
	{ "gnu11", PP_STD_C11 },
	{ "gnu1x", PP_STD_C11 },
	{ "gnu17", PP_STD_C17 },
	{ "gnu18", PP_STD_C17 },
	{ "gnu23", PP_STD_C23 },
	{ "gnu2x", PP_STD_C23 }
};

/*
 * The values of -x.  Constant for the life of the program.
 */
static const struct language_entry language_table[] = {
	{ "c", LANGUAGE_C },
	{ "assembler-with-cpp", LANGUAGE_ASSEMBLER },
	{ "none", LANGUAGE_BY_SUFFIX }
};

static int run_program(int argc, char **argv);
static int parse_arguments(int argc, char **argv, struct pp_options *options, const char **input, const char **output, int *line_markers, int *dump_macros, int *verbose, int *identity, struct dependency_request *dependencies, struct zc_diag *diag);
static void usage(void);
static int read_source_epoch(struct pp_options *options, struct zc_diag *diag);
static int read_option(int argc, char **argv, int *index, struct command_line *command, struct zc_diag *diag);
static const struct option_entry *find_option(const char *word);
static int accepted_and_ignored(const char *word);
static const char *option_argument(int argc, char **argv, int *index, size_t prefix_length);
static int read_standard(const char *name, struct command_line *command, struct zc_diag *diag);
static int read_language(const char *name, struct command_line *command, struct zc_diag *diag);
static int read_preprocessor_list(char *list, struct command_line *command, struct zc_diag *diag);
static int read_dump_letters(const char *letters, struct command_line *command, struct zc_diag *diag);
static int make_rule(const struct dependency_request *dependencies, struct pp_state *pp, const char *input, struct zc_buf *rule);
static char *rule_file_name(const struct dependency_request *dependencies, const char *input, const char *output);
static void apply_command_line(struct command_line *command, struct pp_options *options);
static int is_assembler_name(const char *path);

/*
 * Runs the cpp program on its arguments, with the @file ones read: the exit status.
 */
int
main(
	int argc,
	char **argv)
{
	struct zc_args args;
	struct zc_diag diag;
	char message[ARGUMENT_MESSAGE_SIZE];
	int status;

	/* The @file arguments are read before anything is made of the words. */
	status = zc_args_expand(&args, argc, argv, message, sizeof(message));
	if (status != 0) {
		zc_diag_init(&diag, "cpp", NULL);
		zc_error(&diag, NULL, "%s", message);
		usage();
		return 2;
	}

	/* Preprocesses; the options and the file names point into the arguments, so these are freed behind it. */
	status = run_program(args.count, args.values);
	zc_args_free(&args);

	/* Reports the exit status of the run. */
	return status;
}

/*
 * Preprocesses the input named on the command line: the exit status.
 *
 * The text goes to the output (the standard output unless a second operand
 * names a file).  It is written even when the input had errors; the exit
 * status says whether it did.
 */
static int
run_program(
	int argc,
	char **argv)
{
	struct pp_options options;
	struct zc_diag diag;
	struct zc_buf text;
	struct pp_state *pp;
	struct dependency_request dependencies;
	struct zc_buf rule;
	char *rule_file;
	const char *input;
	const char *output;
	int line_markers;
	int dump_macros;
	int verbose;
	int identity;
	int status;
	int write_error;
	int exit_status;

	/* Starts the diagnostics, named after the program, on the standard error. */
	zc_diag_init(&diag, "cpp", NULL);

	/* Reads the command line; a bad one is reported with the usage text. */
	status = parse_arguments(argc, argv, &options, &input, &output, &line_markers, &dump_macros, &verbose, &identity, &dependencies, &diag);
	if (status != 0) {
		usage();
		pp_options_free(&options);
		zc_buf_free(&dependencies.targets);
		return 2;
	}

	/* --version prints and stops: the input is not read and nothing is written to the output. */
	if (identity != 0) {
		zc_print_identity(stdout, zc_path_basename(argv[0]), options.target);
		pp_options_free(&options);
		zc_buf_free(&dependencies.targets);
		return 0;
	}

	/* The version line and the directories of the headers come before any message about the input. */
	if (verbose != 0) {
		zc_print_version_line(stderr, zc_path_basename(argv[0]), options.target);
		pp_write_search_list(&options, stderr);
	}

	/* Takes the translation date from the environment when it is given; a bad value only warns. */
	read_source_epoch(&options, &diag);

	/* Opens the input; a file that cannot be read was already reported. */
	pp = pp_open(&options, input, &diag);
	if (pp == NULL) {
		pp_options_free(&options);
		zc_buf_free(&dependencies.targets);
		return 1;
	}

	/* Preprocesses the whole input into one text, and makes the make rule while the preprocessor still knows its headers. */
	zc_buf_init(&text);
	zc_buf_init(&rule);
	status = pp_write_text(pp, line_markers, &text);
	make_rule(&dependencies, pp, input, &rule);

	/* -dM writes the macros defined at the end in place of the text. */
	if (dump_macros != 0) {
		text.length = 0;
		pp_write_macros(pp, &text);
	}
	pp_close(pp);

	/* Writes the text even if there were errors, unless the rule takes its place (-M, -MM). */
	if (dependencies.only == 0) {
		write_error = zc_file_write(output, text.data, text.length, 0644);
		if (write_error != 0)
			zc_error(&diag, NULL, "%s: %s", output, strerror(write_error));
	}

	/* Writes the rule, after the text when both go to the standard output. */
	if (dependencies.kind != DEPENDENCIES_NONE) {
		rule_file = rule_file_name(&dependencies, input, output);
		write_error = zc_file_write(rule_file, rule.data, rule.length, 0644);
		if (write_error != 0)
			zc_error(&diag, NULL, "%s: %s", rule_file, strerror(write_error));
		free(rule_file);
	}

	zc_buf_free(&text);
	zc_buf_free(&rule);
	zc_buf_free(&dependencies.targets);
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
	int *dump_macros,
	int *verbose,
	int *identity,
	struct dependency_request *dependencies,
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
	zc_vec_init(&command.forced_includes, sizeof(const char *));
	zc_vec_init(&command.macro_includes, sizeof(const char *));
	zc_buf_init(&command.dependencies.targets);
	command.target = zc_target_default();
	command.standard = PP_STD_C89;
	command.language = LANGUAGE_BY_SUFFIX;
	command.line_markers = 1;
	command.trigraphs = -1;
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

	/* -o and an output operand would name the output twice. */
	if (failed == 0 && command.output != NULL && command.operand_count >= 2) {
		zc_error(diag, NULL, "the output is named by both -o and an operand");
		failed = 1;
	}

	/* The width of another target would need that target's macros, so only the target's own is taken. */
	if (failed == 0 && command.width_word != NULL && command.width_class != command.target->elf_class) {
		zc_error(diag, NULL, "%s is not the width of the target %s (use --target)", command.width_word, command.target->name);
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
	if (command.output != NULL)
		*output = command.output;
	*line_markers = command.line_markers;
	*dump_macros = command.dump_macros;
	*verbose = command.verbose;
	*identity = command.identity;
	*dependencies = command.dependencies;

	/* Treats the input as assembler text when asked, or by its .S suffix unless C was asked for. */
	if (command.language == LANGUAGE_ASSEMBLER)
		options->assembler = 1;
	else if (command.language == LANGUAGE_BY_SUFFIX && is_assembler_name(*input) != 0)
		options->assembler = 1;

	/* Frees what the loop collected; the options hold their own copies of the pointers. */
	zc_vec_free(&command.defines);
	zc_vec_free(&command.include_dirs);
	zc_vec_free(&command.system_dirs);
	zc_vec_free(&command.quote_dirs);
	zc_vec_free(&command.after_dirs);
	zc_vec_free(&command.forced_includes);
	zc_vec_free(&command.macro_includes);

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
		/* The -f, -W, -O and -g words of a compiler's command line are accepted and do nothing. */
		if (accepted_and_ignored(word) != 0)
			return 0;
		zc_error(diag, NULL, "unknown option %s", word);
		return -1;
	}

	/* An option that takes an argument gets the rest of its word, or else the next word. */
	argument = NULL;
	prefix_length = strlen(entry->text);
	if (entry->kind == OPTION_DEFINE || entry->kind == OPTION_UNDEFINE ||
	    entry->kind == OPTION_INCLUDE || entry->kind == OPTION_SYSTEM ||
	    entry->kind == OPTION_QUOTE || entry->kind == OPTION_AFTER ||
	    entry->kind == OPTION_TARGET || entry->kind == OPTION_LANGUAGE ||
	    entry->kind == OPTION_FORCED_INCLUDE || entry->kind == OPTION_DEPENDENCY_FILE ||
	    entry->kind == OPTION_DEPENDENCY_TARGET || entry->kind == OPTION_DEPENDENCY_QUOTED_TARGET ||
	    entry->kind == OPTION_OUTPUT || entry->kind == OPTION_MACRO_INCLUDE) {
		argument = option_argument(argc, argv, index, prefix_length);
		if (argument == NULL) {
			zc_error(diag, NULL, "option %s needs an argument", word);
			return -1;
		}
	} else if (entry->kind == OPTION_STANDARD || entry->kind == OPTION_PREPROCESSOR_LIST || entry->kind == OPTION_DUMP) {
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

	case OPTION_NO_LIBRARY_INCLUDES:
		command->no_library_includes = 1;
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

	case OPTION_NO_PEDANTIC:
		command->pedantic = 0;
		command->pedantic_errors = 0;
		break;

	case OPTION_NO_WARNINGS:
		diag->warnings_suppressed = 1;
		break;

	case OPTION_WARN_NEWLINE_EOF:
		/* The warning that -Werror=newline-eof made an error stays one. */
		if (command->warn_newline_eof != 2)
			command->warn_newline_eof = 1;
		break;

	case OPTION_NO_WARN_NEWLINE_EOF:
		command->warn_newline_eof = -1;
		break;

	case OPTION_NEWLINE_EOF_IS_ERROR:
		command->warn_newline_eof = 2;
		break;

	case OPTION_NEWLINE_EOF_IS_NO_ERROR:
		/* It takes back -Werror=newline-eof and asks for no warning itself. */
		if (command->warn_newline_eof == 2)
			command->warn_newline_eof = 1;
		break;

	case OPTION_TARGET:
		command->target = zc_target_find_triple(argument);
		if (command->target == NULL) {
			zc_error(diag, NULL, "unknown target '%s'", argument);
			return -1;
		}
		break;

	case OPTION_WIDTH_64:
		command->width_word = word;
		command->width_class = ZC_ELFCLASS64;
		break;

	case OPTION_WIDTH_32:
		command->width_word = word;
		command->width_class = ZC_ELFCLASS32;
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

	case OPTION_FORCED_INCLUDE:
		directory = zc_vec_push(&command->forced_includes);
		*directory = argument;
		break;

	case OPTION_RULE_ALL:
		command->dependencies.kind = DEPENDENCIES_ALL;
		command->dependencies.only = 1;
		break;

	case OPTION_RULE_USER:
		command->dependencies.kind = DEPENDENCIES_USER;
		command->dependencies.only = 1;
		break;

	case OPTION_DEPENDENCIES_ALL:
		command->dependencies.kind = DEPENDENCIES_ALL;
		break;

	case OPTION_DEPENDENCIES_USER:
		command->dependencies.kind = DEPENDENCIES_USER;
		break;

	case OPTION_DEPENDENCY_PHONY:
		command->dependencies.phony = 1;
		break;

	case OPTION_DEPENDENCY_FILE:
		command->dependencies.file = argument;
		break;

	case OPTION_DEPENDENCY_TARGET:
	case OPTION_DEPENDENCY_QUOTED_TARGET:
		/* The targets are kept as make text: -MT as it is written, -MQ with make's special characters escaped. */
		if (command->dependencies.targets.length != 0)
			zc_buf_putc(&command->dependencies.targets, ' ');
		if (entry->kind == OPTION_DEPENDENCY_TARGET)
			zc_buf_puts(&command->dependencies.targets, argument);
		else
			pp_append_make_name(&command->dependencies.targets, argument);
		break;

	case OPTION_PREPROCESSOR_LIST:
		status = read_preprocessor_list(argv[*index] + prefix_length, command, diag);
		if (status != 0)
			return -1;
		break;

	case OPTION_OUTPUT:
		command->output = argument;
		break;

	case OPTION_MACRO_INCLUDE:
		directory = zc_vec_push(&command->macro_includes);
		*directory = argument;
		break;

	case OPTION_NO_PREDEFINES:
		command->no_system_predefines = 1;
		break;

	case OPTION_KEEP_COMMENTS:
		if (command->keep_comments == 0)
			command->keep_comments = 1;
		break;

	case OPTION_KEEP_ALL_COMMENTS:
		command->keep_comments = 2;
		break;

	case OPTION_DUMP:
		status = read_dump_letters(argument, command, diag);
		if (status != 0)
			return -1;
		break;

	case OPTION_FREESTANDING:
	case OPTION_HOSTED:
		/* The last of -ffreestanding and -fhosted wins. */
		command->freestanding = (entry->kind == OPTION_FREESTANDING);
		break;

	case OPTION_OPENMP:
	case OPTION_NO_OPENMP:
		/* The last of -fopenmp and -fno-openmp wins. */
		command->openmp = (entry->kind == OPTION_OPENMP);
		break;

	case OPTION_TRIGRAPHS:
	case OPTION_NO_TRIGRAPHS:
		/* The last of -trigraphs, -ftrigraphs and -fno-trigraphs wins over the edition of an earlier -std=. */
		command->trigraphs = (entry->kind == OPTION_TRIGRAPHS);
		break;

	case OPTION_ANSI:
		/* -ansi is -std=c89, and takes back an earlier -trigraphs or -fno-trigraphs as it does. */
		command->standard = PP_STD_C89;
		command->gnu_dialect = 0;
		command->trigraphs = -1;
		command->strict_ansi = 1;
		break;

	case OPTION_WARNINGS_ARE_ERRORS:
		diag->warnings_are_errors = 1;
		break;

	case OPTION_WARNINGS_ARE_NOT_ERRORS:
		/* The last of -Werror and -Wno-error wins; the errors of -pedantic-errors and of -Werror=newline-eof stay. */
		diag->warnings_are_errors = 0;
		break;

	case OPTION_TRADITIONAL:
		command->traditional = 1;
		break;

	case OPTION_VERBOSE:
		command->verbose = 1;
		break;

	case OPTION_IDENTITY:
		command->identity = 1;
		break;

	case OPTION_IGNORED:
		/* -E: the program only preprocesses. */
		break;
	}

	/* Succeeded: the option is recorded. */
	return 0;
}

/*
 * Reads the letters of -d; 0, or -1 after a usage error was reported.
 *
 * M, D, N and U choose what is written of the macros, the last of them
 * counting; I adds the #include lines.  They may be given in one word
 * (-dDI) or in several.
 */
static int
read_dump_letters(
	const char *letters,
	struct command_line *command,
	struct zc_diag *diag)
{
	const char *cursor;

	/* -d alone names nothing to write. */
	if (letters[0] == '\0') {
		zc_error(diag, NULL, "option -d needs letters");
		return -1;
	}

	/* Takes each letter in turn. */
	for (cursor = letters; *cursor != '\0'; cursor++) {
		switch (*cursor) {
		case 'M':
			command->dump_macros = 1;
			command->dump = PP_DUMP_NONE;
			break;
		case 'D':
			command->dump_macros = 0;
			command->dump = PP_DUMP_DEFINES;
			break;
		case 'N':
			command->dump_macros = 0;
			command->dump = PP_DUMP_NAMES;
			break;
		case 'U':
			command->dump_macros = 0;
			command->dump = PP_DUMP_USED;
			break;
		case 'I':
			command->dump_includes = 1;
			break;
		default:
			zc_error(diag, NULL, "unknown option -d%s", letters);
			return -1;
		}
	}

	/* Succeeded: the letters are recorded. */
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
 * Tells whether word is one that the program takes and does nothing for, as
 * a compiler's -f, -W, -O and -g options are when only the text is made: 1 or
 * 0.  The options of the table are seen first.
 */
static int
accepted_and_ignored(
	const char *word)
{
	static const char *const prefixes[] = {
		"-f", "-W", "-O", "-g"
	};
	size_t index;
	int comparison;

	/* The families, by the first two characters of the word. */
	for (index = 0; index < ZC_COUNTOF(prefixes); index++) {
		comparison = strncmp(word, prefixes[index], 2);
		if (comparison == 0)
			return 1;
	}

	/* Any other word is not accepted silently. */
	return 0;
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
 * Reads the value of -std=; 0, or -1 when it is unknown.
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

		command->standard = entry->standard;
		command->gnu_dialect = (strncmp(name, "gnu", 3) == 0);
		command->strict_ansi = (command->gnu_dialect == 0);

		/* As in gcc and clang, a later -std= takes back an earlier -trigraphs or -fno-trigraphs. */
		command->trigraphs = -1;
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
 * Carries out the words of -Wp,a,b,c as options of this program; 0, or -1
 * after a usage error was reported.
 *
 * The list is cut at its commas in place (the pieces stay in argv, which
 * the program may change and which lives as long as it), and an empty
 * piece is dropped.  An option's argument may be the next piece.  As in
 * the compilers' -Wp, a piece that follows -MD or -MMD and is not an
 * option names the dependency file, as -MF does.
 */
static int
read_preprocessor_list(
	char *list,
	struct command_line *command,
	struct zc_diag *diag)
{
	struct zc_vec words;
	char **slot;
	char **pieces;
	char *start;
	char *cursor;
	const char *word;
	int count;
	int index;
	int last;
	int status;
	int result;

	/* Cuts the list into its pieces. */
	zc_vec_init(&words, sizeof(char *));
	start = list;
	for (cursor = list; ; cursor++) {
		if (*cursor != ',' && *cursor != '\0')
			continue;
		last = (*cursor == '\0');
		*cursor = '\0';
		if (cursor != start) {
			slot = zc_vec_push(&words);
			*slot = start;
		}
		if (last != 0)
			break;
		start = cursor + 1;
	}

	/* Reads the pieces in order as options, stopping at the first usage error. */
	pieces = words.items;
	count = (int)words.count;
	result = 0;
	for (index = 0; index < count && result == 0; index++) {
		word = pieces[index];

		/* Every piece is an option: the operands are named outside -Wp,. */
		if (word[0] != '-') {
			zc_error(diag, NULL, "-Wp, word '%s' is not an option", word);
			result = -1;
			break;
		}
		status = read_option(count, pieces, &index, command, diag);
		if (status != 0) {
			result = -1;
			break;
		}

		/* -MD and -MMD take the next piece as the dependency file when it is not an option. */
		if (strcmp(word, "-MD") != 0 && strcmp(word, "-MMD") != 0)
			continue;
		if (index + 1 < count && pieces[index + 1][0] != '-') {
			index++;
			command->dependencies.file = pieces[index];
		}
	}

	zc_vec_free(&words);
	return result;
}

/*
 * Makes the make rule of the run into rule, when the command line asks for one; 0.
 *
 * The targets are -MT and -MQ, or else the input's name in the current
 * directory with the suffix .o ("-" for the standard input).
 */
static int
make_rule(
	const struct dependency_request *dependencies,
	struct pp_state *pp,
	const char *input,
	struct zc_buf *rule)
{
	struct zc_buf targets;
	const char *source;
	char *object;
	int user_only;

	/* Nothing is made unless an option of the -M kind was given. */
	if (dependencies->kind == DEPENDENCIES_NONE)
		return 0;

	/* The targets as make text, NUL-terminated. */
	zc_buf_init(&targets);
	if (dependencies->targets.length != 0) {
		zc_buf_append(&targets, dependencies->targets.data, dependencies->targets.length);
	} else if (strcmp(input, "-") == 0) {
		zc_buf_puts(&targets, "-");
	} else {
		object = zc_path_with_suffix(input, ".o");
		pp_append_make_name(&targets, object);
		free(object);
	}
	zc_buf_putc(&targets, '\0');

	/* The rule, with the system headers left out for -MM and -MMD. */
	user_only = (dependencies->kind == DEPENDENCIES_USER);
	source = input;
	if (strcmp(input, "-") == 0)
		source = NULL;
	pp_write_dependencies(pp, (const char *)targets.data, source, user_only, dependencies->phony, rule);
	zc_buf_free(&targets);

	/* Succeeded: the rule is made. */
	return 0;
}

/*
 * Returns where the make rule goes (malloc'd): -MF; for -M and -MM the
 * output; for -MD and -MMD the output's name with the suffix .d, or, when
 * the output is the standard output, the input's name in the current
 * directory with the suffix .d.
 */
static char *
rule_file_name(
	const struct dependency_request *dependencies,
	const char *input,
	const char *output)
{
	const char *suffix;
	size_t keep;
	char *name;

	/* -MF names the file ("-" is the standard output). */
	if (dependencies->file != NULL)
		return zc_xstrdup(dependencies->file);

	/* The rule of -M and -MM is the output. */
	if (dependencies->only != 0)
		return zc_xstrdup(output);

	/* With the standard output, the input's name, directory dropped, with the suffix changed. */
	if (strcmp(output, "-") == 0)
		return zc_path_with_suffix(input, ".d");

	/* Next to the output: the same name with the suffix replaced, directory kept. */
	suffix = zc_path_suffix(output);
	keep = strlen(output) - strlen(suffix);
	name = zc_xmalloc(keep + 3U);
	memcpy(name, output, keep);
	memcpy(name + keep, ".d", 3U);

	/* The malloc'd name. */
	return name;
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
	options->no_library_includes = command->no_library_includes;
	options->pedantic = command->pedantic;
	options->pedantic_errors = command->pedantic_errors;
	options->strict_iso = command->strict_ansi;
	options->warn_newline_eof = command->warn_newline_eof;
	options->no_system_predefines = command->no_system_predefines;
	options->keep_comments = command->keep_comments;
	options->dump_directives = command->dump;
	options->dump_includes = command->dump_includes;
	options->freestanding = command->freestanding;
	options->traditional = command->traditional;
	/* The traditional mode never replaces trigraphs, whatever -trigraphs says. */
	if (command->traditional != 0)
		options->no_trigraphs = 1;
	else if (command->trigraphs >= 0)
		options->no_trigraphs = (command->trigraphs == 0);
	else
		options->no_trigraphs = (command->gnu_dialect != 0 || command->standard >= PP_STD_C23);

	/* -fopenmp takes effect as it does in cc: not until the compiler translates the OpenMP directives. */
	if (PP_OPENMP_ENABLED != 0)
		options->openmp = command->openmp;

	/* ISO C as named (an ISO name of -std=, or -ansi) is the strict mode, as in cc: the C library shows only the names of the edition asked for.  Without either, and after a GNU name, it is not strict.  -undef leaves the macro out, and a -U of the command line cancels it. */
	if (command->strict_ansi != 0) {
		define = zc_vec_push(&options->predefines);
		define->undefine = 0;
		define->text = "__STRICT_ANSI__=1";
	}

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

	/* Copies the -imacros files, in order. */
	for (index = 0; index < command->macro_includes.count; index++) {
		directory = zc_vec_push(&options->macro_includes);
		*directory = *(const char *const *)zc_vec_at(&command->macro_includes, index);
	}

	/* Copies the -include files, in order. */
	for (index = 0; index < command->forced_includes.count; index++) {
		directory = zc_vec_push(&options->forced_includes);
		*directory = *(const char *const *)zc_vec_at(&command->forced_includes, index);
	}
}

/*
 * Tells whether a path has a suffix of assembler text that goes through the preprocessor: ".S" or ".sx".
 */
static int
is_assembler_name(
	const char *path)
{
	const char *suffix;
	int different;

	/* The suffix starts at the last dot of the file's name. */
	suffix = zc_path_suffix(path);
	different = strcmp(suffix, ".S");
	if (different == 0)
		return 1;
	different = strcmp(suffix, ".sx");
	if (different == 0)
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
	fputs("usage: cpp [-D name[=value]] [-U name] [-undef] [-I dir] [-isystem dir]\n"
	      "           [-iquote dir] [-idirafter dir] [-include file] [-imacros file]\n"
	      "           [-nostdinc] [-nostdlibinc] [-P] [-C | -CC]\n"
	      "           [-dM | -dD | -dN | -dU] [-dI] [-traditional] [-target cpu]\n"
	      "           [-std=standard]\n", stderr);
	fputs("           [-ansi] [-ffreestanding] [-fhosted] [-fopenmp] [-fno-openmp]\n"
	      "           [-trigraphs | -fno-trigraphs] [-pedantic] [-pedantic-errors]\n"
	      "           [-Wpedantic | -Wno-pedantic] [-w] [-Werror | -Wno-error]\n"
	      "           [-Wnewline-eof | -Wno-newline-eof]\n"
	      "           [-Werror=newline-eof | -Wno-error=newline-eof]\n"
	      "           [-v] [--version]\n"
	      "           [-M | -MM | -MD | -MMD] [-MP] [-MF file] [-MT target] [-MQ target]\n"
	      "           [-Wp,option,...] [-x assembler-with-cpp] [-o output] [input [output]]\n", stderr);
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
