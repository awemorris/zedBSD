/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The ccrun tool: preprocesses and translates one C file, verifies the IR,
 * optionally optimizes it, and prints it (--emit-ir), checks only the
 * syntax (-fsyntax-only) or runs main in the interpreter.
 *
 * Usage: ccrun [-O0|-O1|-O2|-Os] [-fzcc-pass=NAME]... [-fno-zcc-pass=NAME]... [-std=STD] [-pedantic] [-pedantic-errors] [-nostdinc]
 *              [-I DIR]... [-isystem DIR]... [-D NAME[=VALUE]]... [-U NAME]...
 *              [--target x86_64|arm64|riscv64] [--tune sukuna] [--emit-ir] [--lower] [-fsyntax-only]
 *              [-fopenmp] [-fno-inline] [--omp-team=N] FILE.c [ARG...]
 *
 * -std= takes the names the driver takes for ISO C: c89, c90 and iso9899:1990
 * (the default), c99 and iso9899:1999, c17, c18 and iso9899:2017.  Every one
 * of them defines __STRICT_ANSI__ as the driver does, so the C library's
 * headers show the same names as under cc; without -std= the language is C90
 * and __STRICT_ANSI__ is not defined.
 *
 * -fopenmp reads the OpenMP directives and moves every parallel region into
 * a function of its own before the program runs.  --omp-team=N (0 to 1024)
 * sets the size of the team a __zomp_fork runs as one thread after another
 * in the interpreter; 0 and 1 mean a team of 1.  It is accepted without
 * -fopenmp, so a program that calls __zomp_fork itself can be run.
 *
 * --lower rewrites the operations the target cannot do in instructions into
 * calls of runtime functions (after -O1) before the module is printed or
 * run.
 *
 * -O2 and -Os run the -O1 passes and give the module the passes of that
 * level; -fzcc-pass=NAME and -fno-zcc-pass=NAME add and take out one pass,
 * as under cc.  --tune NAME gives the module the CPU that -mtune=NAME gives
 * it under cc; only sukuna is taken.
 *
 * The words after the file are the program's arguments; the program sees the
 * file name as argv[0].  What the program wrote comes first, with a newline
 * added if it did not end in one, so the last line is the status line:
 * "ccrun: exit N", "ccrun: abort", "ccrun: trap MESSAGE" or "ccrun: limit
 * MESSAGE".  The exit status is 0 for a normal exit of the program (whatever
 * its value, which the status line carries), 1 for an abort, a trap, a limit or
 * a translation with errors ("ccrun: compile error" is then the last line),
 * and 2 for a usage error.  -fsyntax-only reads and checks the whole file,
 * including the types and the constant expressions and the data of the
 * static objects, but makes no code: it ends with "ccrun: syntax ok".
 */

#include <stdio.h>
#include <string.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"
#include "omp/om.h"

/* The largest team --omp-team accepts: the runtime's default thread limit. */
#define OMP_TEAM_MAX 1024UL

/*
 * What the command line asked for.
 *
 * The strings stay in argv, which lives as long as the program.
 */
struct command_line {
	const struct zc_target *target;
	int optimize;			/* -O1, -O2 or -Os */
	int optimize_level;		/* 0, 1 or 2, of the last -O */
	int optimize_size;		/* -Os */
	uint32_t passes_added;		/* -fzcc-pass= */
	uint32_t passes_removed;	/* -fno-zcc-pass= */
	enum zc_tune tune;		/* --tune; ZC_TUNE_NONE when not given */
	int emit_ir;			/* --emit-ir */
	int lower;			/* --lower */
	int syntax_only;		/* -fsyntax-only */
	int openmp;			/* -fopenmp */
	int no_inline;			/* -fno-inline */
	unsigned omp_team;		/* --omp-team=N */
	int pedantic;
	int pedantic_errors;
	int no_standard_includes;
	enum pp_standard standard;	/* -std= */
	int strict_ansi;		/* -std= was given: every name ccrun takes is ISO C, so __STRICT_ANSI__ is defined as under cc */
	struct zc_vec defines;		/* struct pp_define */
	struct zc_vec include_dirs;	/* const char * */
	struct zc_vec system_dirs;	/* const char * */
	int file_index;			/* index in argv of FILE.c, or 0 */
};

static void usage(void);
static int parse_arguments(int argc, char **argv, struct command_line *command);
static int find_standard(const char *name, enum pp_standard *standard);
static int read_word_argument(int argc, char **argv, int *index, size_t prefix_length, const char **argument);
static void apply_command_line(const struct command_line *command, struct pp_options *options);
static const char *message_text(const char *message);
static int run_program(struct ir_module *module, int argc, char **argv, int first, unsigned omp_team);
static int module_needs_outlining(const struct ir_module *module);
static int read_team(const char *text, unsigned *team);
static void set_optimize(struct command_line *command, int level, int size);
static int read_pass(const char *name, uint32_t *wanted, uint32_t *unwanted);

/*
 * Translates and runs one C file in the interpreter.
 */
int
main(
	int argc,
	char **argv)
{
	struct command_line command;
	struct pp_options options;
	struct fe_options fe_options;
	struct zc_diag diag;
	struct ir_module module;
	struct pp_state *pp;
	struct zc_buf text;
	unsigned long errors;
	int status;
	int exit_status;

	zc_diag_init(&diag, "ccrun", stderr);

	/* Reads the command line; a bad one is reported with the usage text. */
	status = parse_arguments(argc, argv, &command);
	if (status != 0) {
		usage();
		zc_vec_free(&command.defines);
		zc_vec_free(&command.include_dirs);
		zc_vec_free(&command.system_dirs);
		return 2;
	}

	/* The options of the preprocessor and of the front end. */
	apply_command_line(&command, &options);
	fe_options_init(&fe_options);
	fe_options.pedantic = command.pedantic;
	fe_options.pedantic_errors = command.pedantic_errors;
	fe_options.standard = FE_STD_C89;
	if (command.standard == PP_STD_C99)
		fe_options.standard = FE_STD_C99;
	if (command.standard == PP_STD_C11)
		fe_options.standard = FE_STD_C11;
	if (command.standard == PP_STD_C17)
		fe_options.standard = FE_STD_C17;
	if (command.standard == PP_STD_C23)
		fe_options.standard = FE_STD_C23;
	if (command.syntax_only != 0)
		fe_options.no_codegen = 1;
	fe_options.openmp = command.openmp;

	/* Opens the file; a file that cannot be read was reported. */
	pp = pp_open(&options, argv[command.file_index], &diag);
	if (pp == NULL) {
		printf("ccrun: compile error\n");
		pp_options_free(&options);
		zc_vec_free(&command.defines);
		zc_vec_free(&command.include_dirs);
		zc_vec_free(&command.system_dirs);
		return 1;
	}

	/* Translates the file into a module. */
	ir_module_init(&module, command.target, &diag);
	module.openmp = command.openmp;
	module.tune = command.tune;
	status = fe_translate(&fe_options, pp, &module, &diag);
	errors = diag.error_count;

	/* A translation with errors stops here. */
	exit_status = 1;
	if (status != 0 || errors != 0) {
		printf("ccrun: compile error\n");
	} else if (command.syntax_only != 0) {
		/* Only the check was asked for. */
		printf("ccrun: syntax ok\n");
		exit_status = 0;
	} else {
		/* Moves the parallel regions into functions of their own, and checks the module again. */
		if (module.openmp != 0 && module_needs_outlining(&module)) {
			status = om_outline_run(&module, NULL);
			if (status != 0)
				zc_internal_error(__FILE__, __LINE__, "the outlining failed");

			status = ir_verify(&module, &diag);
			if (status != 0)
				zc_internal_error(__FILE__, __LINE__, "the outlining made IR that does not verify");
		}

		/* Optimizes when asked, and checks the module again. */
		if (command.optimize != 0) {
			module.no_inline = command.no_inline;
			module.passes = ir_passes_for(command.optimize_level, command.optimize_size);
			module.passes |= command.passes_added;
			module.passes &= ~command.passes_removed;
			ir_opt_run(&module, 1);
			status = ir_verify(&module, &diag);
			if (status != 0)
				zc_internal_error(__FILE__, __LINE__, "the optimizer made IR that does not verify");
		}

		/* Lowers the operations the target cannot do, when asked, and checks the module again. */
		if (command.lower != 0) {
			status = ir_lower_run(&module);
			if (status != 0)
				zc_internal_error(__FILE__, __LINE__, "the lowering failed");

			status = ir_verify(&module, &diag);
			if (status != 0)
				zc_internal_error(__FILE__, __LINE__, "the lowering made IR that does not verify");
		}

		if (command.emit_ir != 0) {
			/* Prints the module as text. */
			zc_buf_init(&text);
			ir_print(&module, &text);
			fwrite(text.data, 1, text.length, stdout);
			zc_buf_free(&text);
			exit_status = 0;
		} else {
			/* Runs main with the file name and the arguments as its argv. */
			exit_status = run_program(&module, argc, argv, command.file_index, command.omp_team);
		}
	}

	/* Frees what was allocated; the module's locations point into the preprocessor, which closes after it. */
	fflush(stdout);
	ir_module_free(&module);
	pp_close(pp);
	pp_options_free(&options);
	zc_vec_free(&command.defines);
	zc_vec_free(&command.include_dirs);
	zc_vec_free(&command.system_dirs);

	/* Reports the status chosen above. */
	return exit_status;
}

/* Prints the usage of ccrun to the standard error. */
static void
usage(void)
{
	fprintf(stderr, "usage: ccrun [-O0|-O1|-O2|-Os] [-fzcc-pass=NAME]... [-fno-zcc-pass=NAME]... [-std=STD] [-pedantic] [-pedantic-errors] [-nostdinc] [-I DIR]... [-isystem DIR]...\n");
	fprintf(stderr, "             [-D NAME[=VALUE]]... [-U NAME]... [--target x86_64|arm64|riscv64] [--tune sukuna] [--emit-ir] [-fsyntax-only]\n");
	fprintf(stderr, "             [-fopenmp] [-fno-inline] [--omp-team=N] FILE.c [ARG...]\n");
}

/*
 * Reads the options and the file name; 0, or -1 after a usage error was reported.
 *
 * The first word that is not an option is the file; everything after it
 * belongs to the program that is run.
 */
static int
parse_arguments(
	int argc,
	char **argv,
	struct command_line *command)
{
	const char *word;
	const char *argument;
	struct pp_define *define;
	const char **directory;
	int index;
	int status;
	int same;

	/* Starts from the defaults: x86_64, C90, nothing collected. */
	memset(command, 0, sizeof(*command));
	zc_vec_init(&command->defines, sizeof(struct pp_define));
	zc_vec_init(&command->include_dirs, sizeof(const char *));
	zc_vec_init(&command->system_dirs, sizeof(const char *));
	command->target = &zc_target_x86_64;
	command->standard = PP_STD_C89;

	/* Reads the words of the command line until the file. */
	for (index = 1;
	     index < argc;
	     index++) {
		word = argv[index];

		/* The first word that does not start an option is the file. */
		if (word[0] != '-' || word[1] == '\0') {
			command->file_index = index;
			return 0;
		}

		/* The switches with no argument. */
		same = strcmp(word, "-O0");
		if (same == 0) {
			set_optimize(command, 0, 0);
			continue;
		}

		same = strcmp(word, "-O1");
		if (same == 0) {
			set_optimize(command, 1, 0);
			continue;
		}

		same = strcmp(word, "-O2");
		if (same == 0) {
			set_optimize(command, 2, 0);
			continue;
		}

		same = strcmp(word, "-Os");
		if (same == 0) {
			set_optimize(command, 2, 1);
			continue;
		}

		/* One pass added to the level's set, or taken out of it. */
		same = strncmp(word, "-fzcc-pass=", 11);
		if (same == 0) {
			status = read_pass(word + 11, &command->passes_added, &command->passes_removed);
			if (status != 0)
				return -1;

			continue;
		}

		same = strncmp(word, "-fno-zcc-pass=", 14);
		if (same == 0) {
			status = read_pass(word + 14, &command->passes_removed, &command->passes_added);
			if (status != 0)
				return -1;

			continue;
		}

		same = strcmp(word, "--emit-ir");
		if (same == 0) {
			command->emit_ir = 1;
			continue;
		}

		same = strcmp(word, "--lower");
		if (same == 0) {
			command->lower = 1;
			continue;
		}

		same = strcmp(word, "-fsyntax-only");
		if (same == 0) {
			command->syntax_only = 1;
			continue;
		}

		same = strcmp(word, "-fopenmp");
		if (same == 0) {
			command->openmp = 1;
			continue;
		}

		same = strcmp(word, "-fno-inline");
		if (same == 0) {
			command->no_inline = 1;
			continue;
		}

		same = strncmp(word, "--omp-team=", 11);
		if (same == 0) {
			status = read_team(word + 11, &command->omp_team);
			if (status != 0) {
				fprintf(stderr, "ccrun: bad team size %s\n", word + 11);
				return -1;
			}

			continue;
		}

		same = strcmp(word, "-pedantic");
		if (same == 0) {
			command->pedantic = 1;
			continue;
		}

		same = strcmp(word, "-pedantic-errors");
		if (same == 0) {
			command->pedantic_errors = 1;
			continue;
		}

		same = strcmp(word, "-nostdinc");
		if (same == 0) {
			command->no_standard_includes = 1;
			continue;
		}

		/* The language, by the driver's names. */
		same = strncmp(word, "-std=", 5);
		if (same == 0) {
			status = find_standard(word + 5, &command->standard);
			if (status != 0) {
				fprintf(stderr, "ccrun: unsupported standard %s\n", word + 5);
				return -1;
			}

			command->strict_ansi = 1;
			continue;
		}

		/* The CPU to tune for is the next word. */
		same = strcmp(word, "--tune");
		if (same == 0) {
			if (index + 1 >= argc) {
				fprintf(stderr, "ccrun: --tune needs an argument\n");
				return -1;
			}

			index++;
			same = strcmp(argv[index], "sukuna");
			if (same != 0) {
				fprintf(stderr, "ccrun: unknown CPU %s\n", argv[index]);
				return -1;
			}

			command->tune = ZC_TUNE_SUKUNA;
			continue;
		}

		/* The target is joined after "--target=". */
		same = strncmp(word, "--target=", 9);
		if (same == 0) {
			command->target = zc_target_find(word + 9);
			if (command->target == NULL) {
				fprintf(stderr, "ccrun: unknown target %s\n", word + 9);
				return -1;
			}

			continue;
		}

		/* The target is the next word. */
		same = strcmp(word, "--target");
		if (same == 0) {
			if (index + 1 >= argc) {
				fprintf(stderr, "ccrun: --target needs an argument\n");
				return -1;
			}

			index++;
			command->target = zc_target_find(argv[index]);
			if (command->target == NULL) {
				fprintf(stderr, "ccrun: unknown target %s\n", argv[index]);
				return -1;
			}

			continue;
		}

		/* The options with an argument: -I DIR, -isystem DIR, -D NAME, -U NAME. */
		if (word[1] == 'I') {
			status = read_word_argument(argc, argv, &index, 2, &argument);
			if (status != 0)
				return -1;

			directory = zc_vec_push(&command->include_dirs);
			*directory = argument;
			continue;
		}

		same = strcmp(word, "-isystem");
		if (same == 0) {
			status = read_word_argument(argc, argv, &index, 8, &argument);
			if (status != 0)
				return -1;

			directory = zc_vec_push(&command->system_dirs);
			*directory = argument;
			continue;
		}

		if (word[1] == 'D' || word[1] == 'U') {
			status = read_word_argument(argc, argv, &index, 2, &argument);
			if (status != 0)
				return -1;

			define = zc_vec_push(&command->defines);
			define->undefine = 0;
			if (word[1] == 'U')
				define->undefine = 1;

			define->text = argument;
			continue;
		}

		/* Anything else is not an option of this tool. */
		fprintf(stderr, "ccrun: unknown option %s\n", word);
		return -1;
	}

	/* A command line without a file. */
	fprintf(stderr, "ccrun: no input file\n");
	return -1;
}

/*
 * Takes the argument of an option: the rest of its word, or the next word; 0, or -1 when there is none.
 */
static int
read_word_argument(
	int argc,
	char **argv,
	int *index,
	size_t prefix_length,
	const char **argument)
{
	const char *word;

	/* The argument may be joined to the option. */
	word = argv[*index];
	if (strlen(word) > prefix_length) {
		*argument = word + prefix_length;
		return 0;
	}

	/* Otherwise it is the next word. */
	if (*index + 1 >= argc) {
		fprintf(stderr, "ccrun: %s needs an argument\n", word);
		return -1;
	}

	*index += 1;
	*argument = argv[*index];

	/* Succeeded: the argument. */
	return 0;
}

/* Records the level of the last -O and whether it asked for size. */
static void
set_optimize(
	struct command_line *command,
	int level,
	int size)
{
	/* Every level above 0 runs the -O1 passes. */
	command->optimize = 0;
	if (level > 0)
		command->optimize = 1;

	command->optimize_level = level;
	command->optimize_size = size;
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
		fprintf(stderr, "ccrun: unknown pass %s\n", name);
		return -1;
	}

	*wanted |= pass;
	*unwanted &= ~pass;

	/* Succeeded: the pass is recorded. */
	return 0;
}

/*
 * Reads the N of --omp-team=N: decimal digits only, 0 to OMP_TEAM_MAX.
 *
 * Returns 0 and sets *team, or -1 for an empty text, a text that is not a number and a number out of range.
 */
static int
read_team(
	const char *text,
	unsigned *team)
{
	unsigned long value;
	size_t index;

	/* An empty text is no number. */
	if (text[0] == '\0')
		return -1;

	/* Reads the digits, stopping as soon as the value is past the largest team. */
	value = 0;
	for (index = 0;
	     text[index] != '\0';
	     index++) {
		if (text[index] < '0' || text[index] > '9')
			return -1;

		value = value * 10 + (unsigned long)(text[index] - '0');
		if (value > OMP_TEAM_MAX)
			return -1;
	}

	/* Succeeded: a team size in range. */
	*team = (unsigned)value;
	return 0;
}

/*
 * Tells whether the module has a function with an OpenMP region, or a call of the OpenMP runtime: 1 or 0.
 */
static int
module_needs_outlining(
	const struct ir_module *module)
{
	const struct ir_symbol *symbol;
	uint32_t count;
	uint32_t index;

	/* A function with a region needs the outlining pass. */
	count = ir_symbol_count(module);
	for (index = 0;
	     index < count;
	     index++) {
		symbol = ir_symbol_at(module, index);
		if (symbol->func != NULL && symbol->func->omp_regions.count != 0)
			return 1;
	}

	/* Without a region, a call of the runtime still needs the pass. */
	return module->omp_runtime_used;
}

/*
 * Finds the standard named by -std=NAME.
 *
 * Returns 0 and sets *standard for a known name, -1 for any other.
 */
static int
find_standard(
	const char *name,
	enum pp_standard *standard)
{
	static const struct {
		const char *name;
		enum pp_standard standard;
	} names[] = {
		{ "c89", PP_STD_C89 },
		{ "c90", PP_STD_C89 },
		{ "ansi", PP_STD_C89 },
		{ "iso9899:1990", PP_STD_C89 },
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
		{ "iso9899:2024", PP_STD_C23 }
	};
	size_t index;
	int comparison;

	/* Looks the name up in the table. */
	for (index = 0; index < ZC_COUNTOF(names); index++) {
		comparison = strcmp(name, names[index].name);
		if (comparison == 0) {
			*standard = names[index].standard;
			return 0;
		}
	}

	/* Not a name the driver takes. */
	return -1;
}

/* Makes the preprocessor's options from what the command line said. */
static void
apply_command_line(
	const struct command_line *command,
	struct pp_options *options)
{
	struct pp_define *define;
	const char **directory;
	size_t index;

	/* Starts the options for the target, which also fills in the target's predefined macros. */
	pp_options_init(options, command->target);
	options->standard = command->standard;
	options->openmp = command->openmp;

	/* -std= names ISO C, the strict mode, as under the driver. */
	if (command->strict_ansi != 0) {
		define = zc_vec_push(&options->predefines);
		define->undefine = 0;
		define->text = "__STRICT_ANSI__=1";
	}
	options->no_standard_includes = command->no_standard_includes;
	options->pedantic = command->pedantic;
	options->pedantic_errors = command->pedantic_errors;

	/* Copies the -D and -U options in the order they were given. */
	for (index = 0;
	     index < command->defines.count;
	     index++) {
		define = zc_vec_push(&options->defines);
		*define = *(const struct pp_define *)zc_vec_at(&command->defines, index);
	}

	/* Copies the -I directories, then the -isystem directories, in order. */
	for (index = 0;
	     index < command->include_dirs.count;
	     index++) {
		directory = zc_vec_push(&options->include_dirs);
		*directory = *(const char *const *)zc_vec_at(&command->include_dirs, index);
	}

	for (index = 0;
	     index < command->system_dirs.count;
	     index++) {
		directory = zc_vec_push(&options->system_dirs);
		*directory = *(const char *const *)zc_vec_at(&command->system_dirs, index);
	}
}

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
 * Runs main of the module with the file name and the arguments from argv[first] as its argv and prints what it wrote and the status line.
 *
 * Returns 0 for a normal exit of the program and 1 for any other end.
 */
static int
run_program(
	struct ir_module *module,
	int argc,
	char **argv,
	int first,
	unsigned omp_team)
{
	struct ir_interp_options options;
	struct ir_interp_result result;
	int ran;
	int status;

	/* Runs the program. */
	ir_interp_options_init(&options);
	options.omp_team = omp_team;
	options.argc = argc - first;
	options.argv = (const char *const *)&argv[first];
	ran = ir_interp_run(module, &options, &result);
	if (ran != 0) {
		ir_interp_result_free(&result);
		return 1;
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
		printf("ccrun: exit %d\n", result.exit_code);
		status = 0;
		break;

	case IR_INTERP_ABORT:
		printf("ccrun: abort\n");
		break;

	case IR_INTERP_TRAP:
		printf("ccrun: trap %s\n", message_text(result.message));
		break;

	default:
		printf("ccrun: limit %s\n", message_text(result.message));
		break;
	}

	ir_interp_result_free(&result);

	/* Reports 0 only for a normal exit. */
	return status;
}
