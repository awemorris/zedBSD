/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The stages of each operand, called in this process: preprocess (.c, .S),
 * compile (.c, .i) to assembly text, assemble to an object, then link the
 * objects (kept in memory unless -c) with the target's start files and
 * libraries.  -E, -S, -c and -fsyntax-only stop early; -MD and -MMD write make
 * dependencies.  No temporary file is made.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include <sys/stat.h>
#include <unistd.h>

#include "lib/zc.h"
#include "lib/zc_args.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "driver/ccd.h"
#include "lib/zc_obj.h"
#include "fe/fe.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ld/ld.h"
#include "omp/om.h"

/*
 * Whether -fopenmp reaches the preprocessor, the front end, the module and
 * the link: PP_OPENMP_ENABLED, which the cpp program follows too.  While it
 * is 0, -fopenmp is accepted and the program is compiled as sequential code,
 * as before.  A test that includes this file may define it as 1 first.
 */
#ifndef CCD_OPENMP_ENABLED
#define CCD_OPENMP_ENABLED PP_OPENMP_ENABLED
#endif

/*
 * The size of the message of a response file that cannot be used.
 */
#define ARGUMENT_MESSAGE_SIZE	1024U

/*
 * One object compiled or assembled for the link, kept in memory; the name is
 * the operand it came from (argv storage).
 */
struct memory_object {
	struct zc_obj *object;
	const char *name;
};

/*
 * One link: what the linker is called with, and the same as a command line of
 * the ld program.
 *
 * Every function that sets an option or adds an input adds its words to the
 * command line too, so that the line -v shows is the link that is done.  It
 * lives for one call of link_all.
 */
struct link_command {
	struct lk_options options;
	struct zc_vec inputs;		/* struct lk_input, in the order of the command */
	struct zc_vec words;		/* const char *, the words after "ld" */
	struct zc_vec owned_paths;	/* char *, the malloc'd paths of the libraries the link found; inputs and words point at them */
	struct zc_arena arena;		/* the strings that were made for options and words */
};

static int only_headers(const struct ccd_options *options);
static int warn_no_lto(const struct ccd_options *options, struct zc_diag *diag);
static int report_unused_operand(const struct ccd_operand *operand, const char *reason, struct zc_diag *diag);
static int process_operand(const struct ccd_options *options, const struct ccd_target_paths *paths, const struct ccd_operand *operand, int single_file, struct zc_vec *link_objects, struct zc_diag *diag);
static struct pp_state *open_preprocessor(const struct ccd_options *options, const struct ccd_target_paths *paths, const char *path, enum ccd_language language, struct pp_options *pp_options, struct zc_diag *diag);
static int compile_to_assembly(const struct ccd_options *options, struct pp_state *pp, const char *path, struct zc_buf *assembly, unsigned *text_flags, struct zc_diag *diag);
static void front_end_options(const struct ccd_options *options, struct fe_options *fe);
static void set_module_options(const struct ccd_options *options, struct ir_module *module);
static int openmp_in_effect(const struct ccd_options *options);
static int module_has_omp(const struct ir_module *module);
static int module_runs_pass(const struct ir_module *module, uint32_t pass);
static int add_openmp_library(const struct ccd_options *options, struct link_command *link, struct zc_diag *diag);
static int assemble_text(const struct ccd_options *options, const char *name, const struct zc_buf *assembly, unsigned compile_text_flags, struct zc_obj *obj, struct zc_diag *diag);
static int write_object(const struct zc_obj *obj, const char *path, struct zc_diag *diag);
static void make_dependencies(const struct ccd_options *options, struct pp_state *pp, const char *source, const char *object_path, struct zc_buf *text);
static int write_dependencies(const struct ccd_options *options, struct pp_state *pp, const char *source, const char *object_path, struct zc_diag *diag);
static char *output_name(const struct ccd_options *options, const char *source, const char *suffix, int single_file);
static int link_all(const struct ccd_options *options, const struct ccd_target_paths *paths, struct zc_vec *link_objects, struct zc_diag *diag);
static void verbose_line(const struct ccd_options *options, const char *format, ...);
static int finish(struct ccd_options *options, struct zc_diag *diag, int status);
static int print_information(const struct ccd_options *options, struct zc_diag *diag);
static int asks_linker_identity(const struct ccd_options *options);
static int makes_objects(const struct ccd_options *options);
static int read_assembler_words(struct ccd_options *options, struct zc_diag *diag);
static int write_text(const char *path, const struct zc_buf *text, struct zc_diag *diag);
static int preprocess_to_text(const struct ccd_options *options, const struct ccd_target_paths *paths, const char *path, enum ccd_language language, const char *object_path, struct zc_buf *text, struct zc_diag *diag);
static int run_utility(int argc, char **argv, enum ccd_utility utility, const char *program);
static void remove_stale_output(const struct ccd_options *options, const struct ccd_operand *operand, int single_file);
static int preprocess_operand(const struct ccd_options *options, const struct ccd_target_paths *paths, const struct ccd_operand *operand, enum ccd_language language, int single_file, struct zc_diag *diag);
static int process_header_operand(const struct ccd_options *options, const struct ccd_target_paths *paths, const struct ccd_operand *operand, int single_file, struct zc_diag *diag);
static int process_c_operand(const struct ccd_options *options, const struct ccd_target_paths *paths, const struct ccd_operand *operand, enum ccd_language language, int single_file, struct zc_vec *link_objects, struct zc_diag *diag);
static int process_assembly_operand(const struct ccd_options *options, const struct ccd_target_paths *paths, const struct ccd_operand *operand, enum ccd_language language, int single_file, struct zc_vec *link_objects, struct zc_diag *diag);
static int take_object(const struct ccd_options *options, const struct ccd_operand *operand, struct zc_obj *obj, int single_file, struct zc_vec *link_objects, struct zc_diag *diag);
static char *dependency_file_name(const struct ccd_options *options, const char *object_path);
static void add_link_options(const struct ccd_options *options, const struct ccd_target_paths *paths, struct link_command *link);
static int takes_shared_libraries(const struct ccd_options *options);
static int add_link_operands(const struct ccd_options *options, struct link_command *link, struct zc_vec *link_objects, struct zc_diag *diag);
static int add_linker_words(const struct ccd_options *options, struct link_command *link, size_t *index, struct zc_diag *diag);
static void add_path_input(struct link_command *link, const char *path);
static void add_memory_input(struct link_command *link, const struct memory_object *memory);
static void add_group_marker(struct link_command *link, int start);
static void add_shared_marker(struct link_command *link);
static void add_link_word(struct link_command *link, const char *word);
static void add_made_link_word(struct link_command *link, const char *format, ...);
static void print_link_line(const struct ccd_options *options, const struct link_command *link);

/*
 * Processes every operand and links unless -c, -S or -E: 0 without errors, or 1.
 *
 * A usage error was already diagnosed by the options; this reports what
 * the inputs do.  An operand that fails does not stop the others, and
 * nothing is linked after a failure.
 */
int
ccd_run(
	const struct ccd_options *options,
	struct zc_diag *diag)
{
	struct ccd_target_paths paths;
	struct zc_vec link_objects;
	const struct ccd_operand *operand;
	struct memory_object *memory;
	unsigned long errors_before;
	size_t file_count;
	size_t source_count;
	size_t index;
	int single_file;
	int status;

	/* Remembers how many errors were there, so that only this run's decide the result. */
	errors_before = diag->error_count;
	ccd_target_paths(options, &paths);

	/* The version line comes first under -v. */
	if (options->verbose != 0)
		zc_print_version_line(stderr, options->program, options->target);

	/* Counts the file operands, and the sources among them: only a command with exactly one source may name its output, or the dependencies of a link, with -o. */
	file_count = 0;
	source_count = 0;
	for (index = 0; index < options->operands.count; index++) {
		operand = zc_vec_at(&options->operands, index);
		if (operand->kind != CCD_OPERAND_FILE)
			continue;
		file_count++;
		if (ccd_operand_language(operand) != CCD_LANG_LINKER_INPUT)
			source_count++;
	}
	single_file = 0;
	if (source_count == 1)
		single_file = 1;

	/* -v alone has nothing else to do. */
	if (file_count == 0)
		return 0;

	/* -flto asks for what no stage does; under -Werror the command stops there. */
	status = warn_no_lto(options, diag);
	if (status != 0)
		return 1;

	/* Processes the operands in order, whatever happens to one of them. */
	zc_vec_init(&link_objects, sizeof(struct memory_object));
	for (index = 0; index < options->operands.count; index++) {
		operand = zc_vec_at(&options->operands, index);
		if (operand->kind != CCD_OPERAND_FILE)
			continue;
		process_operand(options, &paths, operand, single_file, &link_objects, diag);
	}

	/* Links the objects when every operand went well; one failure means no output file.  Headers alone make nothing to link. */
	if (options->mode == CCD_MODE_LINK && diag->error_count == errors_before && only_headers(options) == 0) {
		status = link_all(options, &paths, &link_objects, diag);
		if (status != 0 && diag->error_count == errors_before)
			zc_error(diag, NULL, "the link failed");
	}

	/* Frees the objects kept for the link. */
	for (index = 0; index < link_objects.count; index++) {
		memory = zc_vec_at(&link_objects, index);
		zc_obj_free(memory->object);
		free(memory->object);
	}
	zc_vec_free(&link_objects);

	/* Any error of this run is a failed command. */
	if (diag->error_count != errors_before)
		return 1;

	/* Succeeded: every operand and the link went well. */
	return 0;
}

/*
 * Runs the driver as utility: the exit status (0, 1 for errors, 2 for usage errors).
 */
int
ccd_main(
	int argc,
	char **argv,
	enum ccd_utility utility)
{
	struct zc_args args;
	struct zc_diag diag;
	const char *program;
	char message[ARGUMENT_MESSAGE_SIZE];
	int status;

	/* The name messages carry: how the command was called, or the utility's own name. */
	program = "cc";
	if (utility == CCD_UTILITY_C89)
		program = "c89";
	if (utility == CCD_UTILITY_C99)
		program = "c99";
	if (utility == CCD_UTILITY_C11)
		program = "c11";
	if (utility == CCD_UTILITY_C17)
		program = "c17";
	if (utility == CCD_UTILITY_C23)
		program = "c23";
	if (argc > 0 && argv[0] != NULL && argv[0][0] != '\0')
		program = zc_path_basename(argv[0]);

	/* The @file arguments are read before anything is made of the words. */
	status = zc_args_expand(&args, argc, argv, message, sizeof(message));
	if (status != 0) {
		zc_diag_init(&diag, program, NULL);
		zc_error(&diag, NULL, "%s", message);
		return 2;
	}

	/* Runs the command; its options point into the arguments, so these are freed behind it. */
	status = run_utility(args.count, args.values, utility, program);
	zc_args_free(&args);

	/* Reports the status of the command. */
	return status;
}

/* Runs the driver on the arguments with their files read: the exit status. */
static int
run_utility(
	int argc,
	char **argv,
	enum ccd_utility utility,
	const char *program)
{
	struct ccd_options options;
	struct zc_diag diag;
	const struct zc_target *target;
	int assembles;
	int status;

	/* Diagnostics go to the standard error. */
	zc_diag_init(&diag, program, NULL);
	ccd_options_init(&options, utility, program);

	/* Reads the command line; a usage error ends the command with status 2. */
	status = ccd_parse_options(&options, argc, argv, &diag);
	diag.warnings_are_errors = options.warnings_are_errors;
	diag.warnings_suppressed = options.no_warnings;
	if (status != 0) {
		status = finish(&options, &diag, 2);
		return status;
	}

	/* -dumpmachine, -dumpversion and --version print what they ask for, whatever else the line holds. */
	if (options.print != CCD_PRINT_NONE) {
		status = print_information(&options, &diag);
		status = finish(&options, &diag, status);
		return status;
	}

	/* The linker's own --version in a command that links: the linker prints it and links nothing, so the operands and the sysroot are not needed. */
	if (asks_linker_identity(&options) != 0) {
		target = options.target;
		if (target == NULL)
			target = zc_target_default();
		zc_print_identity(stdout, "ld", target);
		status = finish(&options, &diag, 0);
		return status;
	}
	status = ccd_finish_options(&options, &diag);
	if (status != 0) {
		status = finish(&options, &diag, 2);
		return status;
	}

	/* The words for the assembler are judged before the work, by a command that assembles; another command has no use for them.  Only they make errors of its warnings: -Werror is about the compiler's. */
	options.assembler.warnings_suppressed = options.no_warnings;
	assembles = makes_objects(&options);
	if (assembles != 0) {
		status = read_assembler_words(&options, &diag);
		if (status != 0) {
			status = finish(&options, &diag, 1);
			return status;
		}
	}

	/* The assembler's own --version: the assembler prints it and assembles nothing. */
	if (options.assembler.identity != 0) {
		zc_print_identity(stdout, "as", options.target);
		status = finish(&options, &diag, 0);
		return status;
	}

	/* Does the work. */
	status = ccd_run(&options, &diag);

	/* Reports the status after the clean-up. */
	status = finish(&options, &diag, status);
	return status;
}

/* Tells whether every file operand is a header, so that there is nothing to link: 1 or 0. */
static int
only_headers(
	const struct ccd_options *options)
{
	const struct ccd_operand *operand;
	size_t index;

	/* One file of another kind is enough for a link. */
	for (index = 0; index < options->operands.count; index++) {
		operand = zc_vec_at(&options->operands, index);
		if (operand->kind == CCD_OPERAND_FILE && ccd_operand_language(operand) != CCD_LANG_HEADER)
			return 0;
	}

	/* Headers alone. */
	return 1;
}

/*
 * Warns about -flto in a command that makes code; 0, or -1 when -Werror makes
 * an error of it.
 *
 * The objects are ordinary ones, so a build that asks for link-time
 * optimization still gets its program.  The words "option" and "not
 * supported" are what CMake looks for in the output of a compiler to tell
 * that it does not know the option it was tried with.
 */
static int
warn_no_lto(
	const struct ccd_options *options,
	struct zc_diag *diag)
{
	unsigned long errors_before;

	/* Nothing asks for it, or a later -fno-lto took it back. */
	if (options->lto_word == NULL)
		return 0;

	/* A command that makes no code loses nothing. */
	if (options->mode == CCD_MODE_PREPROCESS || options->mode == CCD_MODE_SYNTAX)
		return 0;

	/* Says what is made in its place. */
	errors_before = diag->error_count;
	zc_warning(diag, NULL, "option `%s' is not supported: the objects are ordinary ones, without link-time optimization", options->lto_word);
	if (diag->error_count != errors_before)
		return -1;

	/* Succeeded: the work goes on. */
	return 0;
}

/*
 * Reports an operand that the command has no use for: 0 after a warning, or
 * -1 after an error when there is no such file.
 *
 * A name that stands for nothing is a mistake of the command line, most often
 * a response file that was not made, and a command that did nothing must not
 * pass for one that worked.  A file that is there is no fault of a source, so
 * -Werror makes no error of the warning.
 */
static int
report_unused_operand(
	const struct ccd_operand *operand,
	const char *reason,
	struct zc_diag *diag)
{
	int warnings_are_errors;
	int missing;

	/* Nothing will open the file, so its name is looked up here. */
	missing = access(operand->text, F_OK);
	if (missing != 0) {
		zc_error(diag, NULL, "%s: %s", operand->text, strerror(errno));
		return -1;
	}

	/* The warning stays one whatever -Werror says of the others. */
	warnings_are_errors = diag->warnings_are_errors;
	diag->warnings_are_errors = 0;
	zc_warning(diag, NULL, "%s: %s", operand->text, reason);
	diag->warnings_are_errors = warnings_are_errors;

	/* Succeeded: the file is there, and the command goes on without it. */
	return 0;
}

/* Takes one file operand through the stages the mode asks for; 0 or -1. */
static int
process_operand(
	const struct ccd_options *options,
	const struct ccd_target_paths *paths,
	const struct ccd_operand *operand,
	int single_file,
	struct zc_vec *link_objects,
	struct zc_diag *diag)
{
	enum ccd_language language;
	int status;

	/* The operand's language decides the stages. */
	language = ccd_operand_language(operand);

	/* A file for the linker has no stage before the link; it is unused when there is no link. */
	if (language == CCD_LANG_LINKER_INPUT) {
		if (options->mode == CCD_MODE_LINK)
			return 0;
		status = report_unused_operand(operand, "the file is unused because the link is not done", diag);
		return status;
	}

	/* A header is checked and makes no object. */
	if (language == CCD_LANG_HEADER) {
		status = process_header_operand(options, paths, operand, single_file, diag);
		return status;
	}

	/* C source and preprocessed C source, or assembly source with or without the preprocessor. */
	if (language == CCD_LANG_C || language == CCD_LANG_PREPROCESSED)
		status = process_c_operand(options, paths, operand, language, single_file, link_objects, diag);
	else
		status = process_assembly_operand(options, paths, operand, language, single_file, link_objects, diag);

	/* What an earlier run wrote is not the output of a source that failed. */
	if (status != 0)
		remove_stale_output(options, operand, single_file);

	/* The result of the last stage. */
	return status;
}

/*
 * Removes the output that an earlier run left under the name this operand
 * writes, so that make and the user do not take it for the result of a source
 * that has just failed.
 *
 * Only a regular file is removed, and never the source itself, which a wrong
 * command line may name as the output too.
 */
static void
remove_stale_output(
	const struct ccd_options *options,
	const struct ccd_operand *operand,
	int single_file)
{
	struct stat source;
	struct stat stale;
	char *output;
	int status;

	/* Each mode names its output in its own way; -E writes a file only where -o says so, and the others make no file of their own. */
	output = NULL;
	if (options->mode == CCD_MODE_PREPROCESS && single_file != 0 && options->output != NULL)
		output = zc_xstrdup(options->output);
	else if (options->mode == CCD_MODE_ASSEMBLY)
		output = output_name(options, operand->text, ".s", single_file);
	else if (options->mode == CCD_MODE_COMPILE)
		output = output_name(options, operand->text, ".o", single_file);
	if (output == NULL)
		return;

	/* A source that is not there was a slip of the command line, and says nothing about the output. */
	status = stat(operand->text, &source);
	if (status != 0) {
		free(output);
		return;
	}

	/* Removes the old file; a device, a pipe and the source are kept. */
	status = stat(output, &stale);
	if (status == 0 &&
	    S_ISREG(stale.st_mode) &&
	    (stale.st_dev != source.st_dev || stale.st_ino != source.st_ino))
		remove(output);

	free(output);
}

/* Opens the preprocessor over a source with the driver's paths, macros and mode. */
static struct pp_state *
open_preprocessor(
	const struct ccd_options *options,
	const struct ccd_target_paths *paths,
	const char *path,
	enum ccd_language language,
	struct pp_options *pp_options,
	struct zc_diag *diag)
{
	struct pp_state *pp;
	struct pp_define *define;
	const char **directory;
	size_t index;

	/* The traditional mode gives whole lines of text, which the front end cannot read as tokens: only -E and the assembler take them. */
	if (options->traditional != 0 &&
	    options->mode != CCD_MODE_PREPROCESS &&
	    language != CCD_LANG_ASM_CPP &&
	    language != CCD_LANG_PREPROCESSED) {
		zc_error(diag, NULL, "%s: -traditional is only for -E and for assembler sources", path);
		return NULL;
	}

	/* Starts the options for the target, which also fills in the target's predefined macros. */
	pp_options_init(pp_options, zc_target_for_features(options->target, options->features));
	ccd_add_feature_macros(pp_options, options->target, options->features);
	pp_options->standard = options->standard;

	/* -fopenmp (when the driver passes it on) turns the OpenMP pragmas on; only -Wunknown-pragmas asks for the warning, and -Wall does not. */
	pp_options->openmp = openmp_in_effect(options);
	pp_options->warn_unknown_pragmas = (options->warn_unknown_pragmas == 1);

	/* #pragma pack is warned about unless -Wno-pragmas stops it. */
	pp_options->no_warn_pragmas = options->no_warn_pragmas;

	/* -ffreestanding tells the program that it runs without the C library. */
	pp_options->freestanding = options->freestanding;

	/* Trigraphs are replaced in ISO C as named before C23 (C23 removed them) and not in the GNU dialects, as gcc and clang do; -trigraphs, -ftrigraphs and -fno-trigraphs decide over that. */
	if (options->trigraphs >= 0)
		pp_options->no_trigraphs = (options->trigraphs == 0);
	else
		pp_options->no_trigraphs = (options->strict_ansi == 0 || options->standard >= PP_STD_C23);

	/* ISO C as named (-std= with an ISO name, -ansi, or a utility other than cc) is the strict mode: the C library shows only the names of the revision asked for.  cc without -std= and -std=gnuNN are not strict, as the cc of other compilers.  A -U of the command line still cancels it. */
	if (options->strict_ansi != 0) {
		define = zc_vec_push(&pp_options->predefines);
		define->undefine = 0;
		define->text = "__STRICT_ANSI__=1";
	}

	/* Without a sysroot there is no standard directory: the headers of the system that runs cc are not the target's. */
	pp_options->standard_dir = paths->include_dir;
	if (options->sysroot == NULL)
		pp_options->standard_dir = NULL;

	/* What the options leave out of it, and the kind of the source. */
	pp_options->no_standard_includes = options->no_standard_includes;
	pp_options->no_library_includes = options->no_library_includes;
	pp_options->assembler = 0;
	if (language == CCD_LANG_ASM_CPP)
		pp_options->assembler = 1;
	pp_options->preprocessed = 0;
	if (language == CCD_LANG_PREPROCESSED)
		pp_options->preprocessed = 1;
	pp_options->pedantic = options->pedantic;
	pp_options->pedantic_errors = options->pedantic_errors;
	pp_options->strict_iso = options->strict_ansi;
	pp_options->warn_newline_eof = options->warn_newline_eof;
	pp_options->has_source_epoch = options->has_source_epoch;
	pp_options->source_epoch = options->source_epoch;

	/* The traditional mode has no trigraphs, whatever -trigraphs says; a text already preprocessed is read as it is. */
	if (options->traditional != 0 && language != CCD_LANG_PREPROCESSED) {
		pp_options->traditional = 1;
		pp_options->no_trigraphs = 1;
	}

	/* -undef leaves out the target's and the compiler's macros; -C, -CC, -dD, -dN, -dU and -dI change only the text -E writes, which no later stage reads. */
	pp_options->no_system_predefines = options->no_system_predefines;
	if (options->mode == CCD_MODE_PREPROCESS) {
		pp_options->keep_comments = options->keep_comments;
		pp_options->dump_directives = options->dump_directives;
		pp_options->dump_includes = options->dump_includes;
	}

	/* Copies the -D and -U options in their order (the vectors are the preprocessor options' own). */
	for (index = 0; index < options->defines.count; index++) {
		define = zc_vec_push(&pp_options->defines);
		*define = *(const struct pp_define *)zc_vec_at(&options->defines, index);
	}

	/* Copies the -I directories, then the -isystem directories. */
	for (index = 0; index < options->include_dirs.count; index++) {
		directory = zc_vec_push(&pp_options->include_dirs);
		*directory = *(const char *const *)zc_vec_at(&options->include_dirs, index);
	}
	for (index = 0; index < options->system_dirs.count; index++) {
		directory = zc_vec_push(&pp_options->system_dirs);
		*directory = *(const char *const *)zc_vec_at(&options->system_dirs, index);
	}

	/* Copies the -iquote and -idirafter directories, the -imacros files and the -include files. */
	for (index = 0; index < options->quote_dirs.count; index++) {
		directory = zc_vec_push(&pp_options->quote_dirs);
		*directory = *(const char *const *)zc_vec_at(&options->quote_dirs, index);
	}
	for (index = 0; index < options->after_dirs.count; index++) {
		directory = zc_vec_push(&pp_options->after_dirs);
		*directory = *(const char *const *)zc_vec_at(&options->after_dirs, index);
	}
	for (index = 0; index < options->macro_includes.count; index++) {
		directory = zc_vec_push(&pp_options->macro_includes);
		*directory = *(const char *const *)zc_vec_at(&options->macro_includes, index);
	}
	for (index = 0; index < options->forced_includes.count; index++) {
		directory = zc_vec_push(&pp_options->forced_includes);
		*directory = *(const char *const *)zc_vec_at(&options->forced_includes, index);
	}

	/* Opens the file, after the trace and the include directories -v asks for; a file that cannot be read was reported. */
	verbose_line(options, "cpp %s", path);
	if ((options->verbose != 0 || options->show_include_dirs != 0) && language != CCD_LANG_PREPROCESSED)
		pp_write_search_list(pp_options, stderr);
	pp = pp_open(pp_options, path, diag);
	if (pp == NULL) {
		pp_options_free(pp_options);
		return NULL;
	}

	/* Succeeded: the caller closes pp and then frees pp_options. */
	return pp;
}

/* Gives a module the CPU features and the position independence the options chose. */
static void
set_module_options(
	const struct ccd_options *options,
	struct ir_module *module)
{
	/* The features start as the target's defaults; the options' are those with the -m words applied. */
	module->features = options->features;
	module->pic = options->pic;
	module->fixed_address = options->fixed_address;

	module->openmp = openmp_in_effect(options);
	module->no_inline = options->no_inline;
	module->function_sections = options->function_sections;
	module->data_sections = options->data_sections;
	module->has_frame_limit = options->has_frame_limit;
	module->frame_limit = options->frame_limit;
	module->frame_limit_is_error = options->frame_limit_is_error;

	/* The passes of the level and of -fzcc-pass, the CPU they order for, and the functions they are limited to. */
	module->passes = options->passes;
	module->tune = options->tune;
	module->opt_first = options->opt_first;
	module->opt_last = options->opt_last;
	module->opt_list = options->opt_list;

	/* Code for a shared object (asked for by an option or by the kind of link) cannot assume it is in the executable. */
	module->may_be_shared = options->shared_code;
	if (options->link_kind == CCD_LINK_SHARED)
		module->may_be_shared = 1;
}

/* Tells whether -fopenmp is passed on: 1 when the driver's OpenMP switch is on and the option was given, 0 otherwise. */
static int
openmp_in_effect(
	const struct ccd_options *options)
{
	/* The switch is off until every construct can be translated. */
	if (CCD_OPENMP_ENABLED == 0)
		return 0;

	/* The last of -fopenmp and -fno-openmp decided the option. */
	return options->openmp != 0;
}

/* Tells whether module has an OpenMP region left to outline or a reference to the OpenMP runtime: 1 or 0. */
static int
module_has_omp(
	const struct ir_module *module)
{
	const struct ir_symbol *symbol;
	uint32_t index;
	uint32_t count;

	/* A function with a region needs the outlining pass. */
	count = ir_symbol_count(module);
	for (index = 0; index < count; index++) {
		symbol = ir_symbol_at(module, index);
		if (symbol->func != NULL && symbol->func->omp_regions.count != 0)
			return 1;
	}

	/* Without a region, a call of the runtime still needs the pass (it keeps a reference to the runtime's version mark). */
	return module->omp_runtime_used;
}

/* Sets the front end's options from the driver's: the language and the diagnostics. */
static void
front_end_options(
	const struct ccd_options *options,
	struct fe_options *fe)
{
	/* The language revision. */
	fe_options_init(fe);
	fe->standard = FE_STD_C89;
	if (options->standard == PP_STD_C99)
		fe->standard = FE_STD_C99;
	if (options->standard == PP_STD_C11)
		fe->standard = FE_STD_C11;
	if (options->standard == PP_STD_C17)
		fe->standard = FE_STD_C17;
	if (options->standard == PP_STD_C23)
		fe->standard = FE_STD_C23;

	/* The extension diagnostics and the environment. */
	fe->pedantic = options->pedantic;
	fe->pedantic_errors = options->pedantic_errors;
	fe->allow_bool = options->allow_bool;
	fe->warn_all = options->warn_all;
	fe->gnu_dialect = (options->strict_ansi == 0);
	fe->openmp = openmp_in_effect(options);
	fe->freestanding = options->freestanding;
	fe->default_visibility = options->default_visibility;
	fe->no_warn_pragmas = options->no_warn_pragmas;
}

/*
 * Fe + opt + lower + cg.  *text_flags receives the AS_TEXT_* flags the
 * compiled assembly asks for (AS_TEXT_NEAR_BRANCHES on x86_64 or
 * AS_TEXT_COMPRESS on riscv64).
 */
static int
compile_to_assembly(
	const struct ccd_options *options,
	struct pp_state *pp,
	const char *path,
	struct zc_buf *assembly,
	unsigned *text_flags,
	struct zc_diag *diag)
{
	struct fe_options fe;
	struct ir_module module;
	unsigned long errors_before;
	int shortens;
	int compresses;
	int status;

	/* The front end follows the options' language and extension diagnostics. */
	*text_flags = 0U;
	verbose_line(options, "cc1 %s", path);
	errors_before = diag->error_count;
	front_end_options(options, &fe);

	/* Translates the source into IR; the unit stops here when it had an error. */
	ir_module_init(&module, zc_target_for_features(options->target, options->features), diag);
	set_module_options(options, &module);
	status = fe_translate(&fe, pp, &module, diag);
	if (status != 0 || diag->error_count != errors_before) {
		ir_module_free(&module);
		return -1;
	}

	/* -fsyntax-only wants the diagnostics of the front end and no code. */
	if (options->mode == CCD_MODE_SYNTAX) {
		ir_module_free(&module);
		return 0;
	}

	/* Moves every parallel region into a function of its own, when the unit has a region or a call of the OpenMP runtime, and checks the module again. */
	if (module.openmp != 0 && module_has_omp(&module) != 0) {
		status = om_outline_run(&module, NULL);
		if (status != 0) {
			ir_module_free(&module);
			return -1;
		}
		status = ir_verify(&module, diag);
		if (status != 0)
			zc_internal_error(__FILE__, __LINE__, "the OpenMP outlining made IR that does not verify");
	}

	/* Optimizes at the level asked for. */
	ir_opt_run(&module, options->optimize);

	/* Turns the operations the target cannot do with instructions into runtime calls, and checks the module again. */
	status = ir_lower_run(&module);
	if (status != 0) {
		ir_module_free(&module);
		return -1;
	}
	status = ir_verify(&module, diag);
	if (status != 0)
		zc_internal_error(__FILE__, __LINE__, "the lowering made IR that does not verify");

	/* Pads and rounds over-aligned local slots for targets whose frames align slots to 16 bytes or less. */
	errors_before = diag->error_count;
	ir_align_slots(&module);
	if (diag->error_count != errors_before) {
		ir_module_free(&module);
		return -1;
	}
	status = ir_verify(&module, diag);
	if (status != 0)
		zc_internal_error(__FILE__, __LINE__, "the slot alignment made IR that does not verify");

	/* Writes the assembly text of the target. */
	status = cg_compile(&module, options->optimize, assembly, diag);
	if (status != 0) {
		ir_module_free(&module);
		return -1;
	}

	/* The x86_64 assembler shortens the branches of this text only when the short-branch pass is on for it. */
	shortens = module_runs_pass(&module, IR_PASS_SHORT_BRANCH);
	if (options->target->arch == ZC_ARCH_X86_64 && shortens == 0)
		*text_flags |= AS_TEXT_NEAR_BRANCHES;

	/* The riscv64 assembler compresses eligible instructions only when the compress pass is on and C is allowed. */
	compresses = module_runs_pass(&module, IR_PASS_COMPRESS);
	if (options->target->arch == ZC_ARCH_RISCV64 &&
	    compresses != 0 &&
	    (options->features & ZC_FEAT_RISCV_NO_C) == 0)
		*text_flags |= AS_TEXT_COMPRESS;

	/* The module's locations point into the preprocessor, which the caller closes after this. */
	ir_module_free(&module);

	/* Succeeded: assembly holds the text. */
	return 0;
}

/*
 * Tells whether pass is on for the module: for some function with a body, or,
 * in a module without one, in the set of the module.  A range of
 * -fzcc-opt-range that holds no function thus leaves the text as -O1 does.
 */
static int
module_runs_pass(
	const struct ir_module *module,
	uint32_t pass)
{
	const struct ir_symbol *symbol;
	uint32_t symbol_count;
	uint32_t symbol_number;
	int has_body;

	/* Looks for a function whose set has the pass. */
	has_body = 0;
	symbol_count = ir_symbol_count(module);
	for (symbol_number = 0;
	     symbol_number < symbol_count;
	     symbol_number++) {
		symbol = ir_symbol_at(module, symbol_number);
		if (symbol->func == NULL)
			continue;

		has_body = 1;
		if ((symbol->func->passes & pass) != 0)
			return 1;
	}

	/* A module with functions none of which has the pass leaves it off. */
	if (has_body != 0)
		return 0;

	/* Without a function, only the module's set speaks. */
	if ((module->passes & pass) != 0)
		return 1;

	/* Succeeded: the pass is off. */
	return 0;
}

/* Assembles assembly text into an object in memory. */
static int
assemble_text(
	const struct ccd_options *options,
	const char *name,
	const struct zc_buf *assembly,
	unsigned compile_text_flags,
	struct zc_obj *obj,
	struct zc_diag *diag)
{
	const struct zc_target *target;
	const char *text;
	struct zc_vec all_include_dirs;
	const char *const *include_dirs;
	size_t include_dir_count;
	size_t index;
	const char **slot;
	int warnings_suppressed;
	int warnings_are_errors;
	unsigned text_flags;
	int status;

	/* An empty text has no bytes to point at. */
	text = (const char *)assembly->data;
	if (text == NULL)
		text = "";

	/* The version line of the assembler's own -v (-Wa,-v). */
	if (options->assembler.verbose != 0)
		zc_print_version_line(stderr, "as", options->target);

	/* The assembler's warnings are what the words for it say. */
	warnings_suppressed = diag->warnings_suppressed;
	warnings_are_errors = diag->warnings_are_errors;
	diag->warnings_suppressed = options->assembler.warnings_suppressed;
	diag->warnings_are_errors = options->assembler.fatal_warnings;

	/* The e_flags of the object name the floating-point ABI the features ask for. */
	target = zc_target_for_features(options->target, options->features);

	/* What the compiler asks of its text: near branches, compression, and no compressed instruction when the architecture has none. */
	text_flags = compile_text_flags;
	if ((options->features & ZC_FEAT_RISCV_NO_C) != 0) {
		text_flags &= ~AS_TEXT_COMPRESS;
		text_flags |= AS_TEXT_NO_COMPRESSED;
	}

	/* Assembles it for the target, with .include and .incbin searching -I and then -Wa,-I directories; the object is freed again when the assembler reported errors. */
	zc_obj_init(obj, target);
	if (options->assembler_include_dirs.count == 0) {
		include_dirs = (const char *const *)options->include_dirs.items;
		include_dir_count = options->include_dirs.count;
	} else {
		zc_vec_init(&all_include_dirs, sizeof(const char *));
		for (index = 0; index < options->include_dirs.count; index++) {
			slot = zc_vec_push(&all_include_dirs);
			*slot = *(const char *const *)zc_vec_at(&options->include_dirs, index);
		}
		for (index = 0; index < options->assembler_include_dirs.count; index++) {
			slot = zc_vec_push(&all_include_dirs);
			*slot = *(const char *const *)zc_vec_at(&options->assembler_include_dirs, index);
		}
		include_dirs = (const char *const *)all_include_dirs.items;
		include_dir_count = all_include_dirs.count;
	}
	status = as_assemble_compiled(name, text, assembly->length, target, include_dirs, include_dir_count, text_flags, obj, diag);
	if (options->assembler_include_dirs.count != 0)
		zc_vec_free(&all_include_dirs);

	/* The compiler's own warnings of the next operand are not the assembler's. */
	diag->warnings_suppressed = warnings_suppressed;
	diag->warnings_are_errors = warnings_are_errors;
	if (status != 0) {
		zc_obj_free(obj);
		return -1;
	}

	/* Succeeded: obj holds the assembled object. */
	return 0;
}

/* Writes an object file atomically. */
static int
write_object(
	const struct zc_obj *obj,
	const char *path,
	struct zc_diag *diag)
{
	struct zc_buf image;
	int error;
	int status;

	/* Makes the ELF image of the object. */
	zc_buf_init(&image);
	status = zc_elf_write_rel(obj, &image, diag);
	if (status != 0) {
		zc_buf_free(&image);
		return -1;
	}

	/* Writes the file (a temporary file renamed over the name, so a failure leaves nothing half written). */
	error = zc_file_write(path, image.data, image.length, 0644);
	zc_buf_free(&image);
	if (error != 0) {
		zc_error(diag, NULL, "%s: %s", path, strerror(error));
		return -1;
	}

	/* Succeeded: the object file is written. */
	return 0;
}

/* Appends the make rule of one source to text (-MD, -MMD, -M, -MM). */
static void
make_dependencies(
	const struct ccd_options *options,
	struct pp_state *pp,
	const char *source,
	const char *object_path,
	struct zc_buf *text)
{
	struct zc_buf target;

	/* The rule's targets are those -MT and -MQ gave, already written for make, or the object file's name. */
	zc_buf_init(&target);
	if (options->dependency_target != NULL)
		zc_buf_puts(&target, options->dependency_target);
	else
		pp_append_make_name(&target, object_path);
	zc_buf_putc(&target, '\0');

	/* The rule: the source (not the standard input, which make cannot check) and its headers (-MMD leaves out the system ones), and an empty rule for each with -MP. */
	if (strcmp(source, "-") == 0)
		source = NULL;
	pp_write_dependencies(pp, (const char *)target.data, source, options->dependencies == CCD_DEPS_USER, options->dependency_phony, text);
	zc_buf_free(&target);
}

/* Writes the make dependencies of one source that is compiled (-MD, -MMD). */
static int
write_dependencies(
	const struct ccd_options *options,
	struct pp_state *pp,
	const char *source,
	const char *object_path,
	struct zc_diag *diag)
{
	struct zc_buf text;
	char *file_name;
	int error;

	/* The rule. */
	zc_buf_init(&text);
	make_dependencies(options, pp, source, object_path, &text);

	/* Writes the rule where -MF says, or next to the object file. */
	file_name = dependency_file_name(options, object_path);
	error = zc_file_write(file_name, text.data, text.length, 0644);
	if (error != 0)
		zc_error(diag, NULL, "%s: %s", file_name, strerror(error));
	free(file_name);
	zc_buf_free(&text);
	if (error != 0)
		return -1;

	/* Succeeded: the dependency file is written. */
	return 0;
}

/* Malloc'd. */
static char *
output_name(
	const struct ccd_options *options,
	const char *source,
	const char *suffix,
	int single_file)
{
	char *name;

	/* -o names the output when one operand makes one output. */
	if (single_file != 0 && options->output != NULL) {
		name = zc_xstrdup(options->output);
		return name;
	}

	/* Otherwise the output is the source's name with the suffix changed, in the current directory. */
	name = zc_path_with_suffix(source, suffix);
	return name;
}

/* Adds the OpenMP runtime library to the link: 0, or -1 after diagnosing that it cannot be found. */
static int
add_openmp_library(
	const struct ccd_options *options,
	struct link_command *link,
	struct zc_diag *diag)
{
	char **slot;
	char *found;
	int allow_shared;
	int status;

	/* -nodefaultlibs and -nostdlib leave the runtime to the command line. */
	if (options->no_default_libraries != 0)
		return 0;

	/* A static link takes libzomp.a; the others prefer libzomp.so, which the program then needs at run time. */
	allow_shared = 1;
	if (options->link_kind == CCD_LINK_STATIC)
		allow_shared = 0;
	found = NULL;
	status = ccd_find_library(options, "zomp", allow_shared, &found);
	if (status != 0 || found == NULL) {
		zc_error(diag, NULL, "cannot find -lzomp");
		return -1;
	}

	/* Keeps the path until the link is over and puts it on the line. */
	slot = zc_vec_push(&link->owned_paths);
	*slot = found;
	add_path_input(link, found);
	return 0;
}

/* Links the objects and operands with the target's start files and libraries. */
static int
link_all(
	const struct ccd_options *options,
	const struct ccd_target_paths *paths,
	struct zc_vec *link_objects,
	struct zc_diag *diag)
{
	struct link_command link;
	size_t index;
	int warnings_are_errors;
	int archives_only;
	int status;
	int result;

	/* Starts an empty command. */
	result = 0;
	zc_vec_init(&link.inputs, sizeof(struct lk_input));
	zc_vec_init(&link.words, sizeof(const char *));
	zc_vec_init(&link.owned_paths, sizeof(char *));
	zc_arena_init(&link.arena, 0);

	/* The linker's options come from the command line and the target's layout. */
	add_link_options(options, paths, &link);

	/* The start file comes first. */
	if (options->no_start_files == 0 && options->link_kind == CCD_LINK_STATIC)
		add_path_input(&link, paths->crt_static);
	if (options->no_start_files == 0 && options->link_kind == CCD_LINK_DYNAMIC)
		add_path_input(&link, paths->crt_dynamic);

	/* The operands in command order, with the linker's own words and the libraries found for -l. */
	status = add_link_operands(options, &link, link_objects, diag);
	if (status != 0)
		result = -1;

	/* A -Bstatic still in force is about the command's own libraries: the ones the driver adds may be shared objects. */
	if (options->no_default_libraries == 0) {
		archives_only = lk_inputs_archives_only(&link.inputs);
		if (archives_only != 0)
			add_shared_marker(&link);
	}

	/* The OpenMP runtime comes after the operands, before the C library that it refers to. */
	if (openmp_in_effect(options) != 0) {
		status = add_openmp_library(options, &link, diag);
		if (status != 0)
			result = -1;
	}

	/* The default libraries come last: the static archives as one group, or the shared C library. */
	if (options->no_default_libraries == 0) {
		if (options->link_kind == CCD_LINK_STATIC) {
			add_group_marker(&link, 1);
			for (index = 0; index < ZC_COUNTOF(paths->static_libraries); index++)
				add_path_input(&link, paths->static_libraries[index]);
			add_group_marker(&link, 0);
		} else {
			add_path_input(&link, paths->shared_libc);

			/* The compiler's helper functions are in an archive that the shared C library does not hold. */
			add_path_input(&link, paths->static_libraries[3]);
		}
	}

	/* A shared object is known by the name of its file unless -Wl,-soname said otherwise. */
	if (options->link_kind == CCD_LINK_SHARED && link.options.soname == NULL) {
		link.options.soname = zc_path_basename(link.options.output);
		add_link_word(&link, "-soname");
		add_link_word(&link, link.options.soname);
	}

	/* Links, after the version line of the linker's own -v (-Wl,-v) and the command -v asks for. */
	if (result == 0) {
		if (link.options.verbose != 0)
			zc_print_version_line(stdout, "ld", link.options.target);
		print_link_line(options, &link);

		/* -Werror is about the compiler's warnings, not the linker's. */
		warnings_are_errors = diag->warnings_are_errors;
		diag->warnings_are_errors = 0;
		status = lk_link(&link.options, link.inputs.items, link.inputs.count, diag);
		diag->warnings_are_errors = warnings_are_errors;
		if (status != 0)
			result = -1;
	}

	/* Frees the command and the library paths it named. */
	for (index = 0; index < link.owned_paths.count; index++)
		free(*(char **)zc_vec_at(&link.owned_paths, index));
	zc_vec_free(&link.owned_paths);
	zc_vec_free(&link.words);
	zc_vec_free(&link.inputs);
	lk_options_free(&link.options);
	zc_arena_free(&link.arena);

	/* The link's result. */
	if (result != 0)
		return -1;

	/* Succeeded: the output is written. */
	return 0;
}

/* Writes one line of the -v trace to stderr. */
static void
verbose_line(
	const struct ccd_options *options,
	const char *format,
	...)
{
	va_list arguments;

	/* Only -v shows the trace. */
	if (options->verbose == 0)
		return;

	/* The line goes to the standard error. */
	va_start(arguments, format);
	vfprintf(stderr, format, arguments);
	va_end(arguments);
	fputc('\n', stderr);
}

/*
 * Prints the target triple, the version or the identity the command line asks
 * for: the exit status, 0, or 2 when a triple is asked for and no target is
 * known.
 *
 * The triple is the CPU in the spelling of the toolchains, then
 * "unknown-zedbsd", the operating system every target makes code for; --target
 * takes it back.  The identity is the name the command was called by and the
 * version, then the triple when a target is known.
 */
static int
print_information(
	const struct ccd_options *options,
	struct zc_diag *diag)
{
	const struct zc_target *target;
	const char *cpu;

	/* The version is the one the -v line shows. */
	if (options->print == CCD_PRINT_VERSION) {
		printf("%s\n", ZC_VERSION);
		return 0;
	}

	/* The CPU: the one the command line named, or the one this tool runs on. */
	target = options->target;
	if (target == NULL)
		target = zc_target_default();

	/* --version names the tool and its version even when no target is known. */
	if (options->print == CCD_PRINT_IDENTITY) {
		zc_print_identity(stdout, options->program, target);
		return 0;
	}

	/* -dumpmachine has nothing to print without a target. */
	if (target == NULL) {
		zc_error(diag, NULL, "no code can be made for this CPU: give --target");
		return 2;
	}
	cpu = zc_target_triple_cpu(target);
	printf("%s-unknown-zedbsd\n", cpu);

	/* Succeeded: the line is written. */
	return 0;
}

/* Tells whether the command links and gives the linker the word --version (-Wl,--version): 1 or 0. */
static int
asks_linker_identity(
	const struct ccd_options *options)
{
	const struct ccd_operand *operand;
	size_t index;

	/* Without a link the linker's words are not used. */
	if (options->mode != CCD_MODE_LINK)
		return 0;

	/* Looks for the word among the ones for the linker. */
	for (index = 0; index < options->operands.count; index++) {
		operand = zc_vec_at(&options->operands, index);
		if (operand->kind == CCD_OPERAND_LINKER_ARGUMENT && strcmp(operand->text, "--version") == 0)
			return 1;
	}

	/* The linker is not asked for it. */
	return 0;
}

/* Tells whether the command assembles anything: a link or -c of at least one source; 1 or 0. */
static int
makes_objects(
	const struct ccd_options *options)
{
	const struct ccd_operand *operand;
	enum ccd_language language;
	size_t index;

	/* The other modes stop before the assembler. */
	if (options->mode != CCD_MODE_LINK && options->mode != CCD_MODE_COMPILE)
		return 0;

	/* A header makes no object, and a file for the linker is one already. */
	for (index = 0; index < options->operands.count; index++) {
		operand = zc_vec_at(&options->operands, index);
		if (operand->kind != CCD_OPERAND_FILE)
			continue;
		language = ccd_operand_language(operand);
		if (language != CCD_LANG_HEADER && language != CCD_LANG_LINKER_INPUT)
			return 1;
	}

	/* No source. */
	return 0;
}

/* Reads the words of -Wa, and -Xassembler into options->assembler; 0, or -1 after a diagnostic. */
static int
read_assembler_words(
	struct ccd_options *options,
	struct zc_diag *diag)
{
	const char *word;
	const char **dir;
	size_t index;
	int known;
	int status;

	/* The assembler knows its switches and -I directories; --version ends the reading, as in the assembler's own command line. */
	for (index = 0; index < options->assembler_words.count && options->assembler.identity == 0; index++) {
		word = *(const char *const *)zc_vec_at(&options->assembler_words, index);
		if (word[0] == '-' && word[1] == 'I') {
			if (word[2] != '\0') {
				dir = zc_vec_push(&options->assembler_include_dirs);
				*dir = word + 2;
			} else if (index + 1 < options->assembler_words.count) {
				index++;
				dir = zc_vec_push(&options->assembler_include_dirs);
				*dir = *(const char *const *)zc_vec_at(&options->assembler_words, index);
			} else {
				zc_error(diag, NULL, "option -I needs an argument");
				return -1;
			}
			continue;
		}
		known = as_read_switch(&options->assembler, word);
		if (known == 0) {
			zc_error(diag, NULL, "unknown assembler option `%s'", word);
			return -1;
		}
	}

	/* The target must be one that can have the switches. */
	status = as_check_switches(&options->assembler, options->target, diag);
	if (status != 0)
		return -1;

	/* Succeeded: the switches are in options. */
	return 0;
}

/* Frees what the driver holds and passes the exit status on. */
static int
finish(
	struct ccd_options *options,
	struct zc_diag *diag,
	int status)
{
	ZC_UNUSED_PARAMETER(diag);

	/* The target's path strings and the options' collections. */
	ccd_target_paths_release();
	ccd_options_free(options);

	/* The status of the command: 0, 1 or 2. */
	return status;
}

/* Writes text to a file (the standard output for "-"); 0, or -1 after an error message. */
static int
write_text(
	const char *path,
	const struct zc_buf *text,
	struct zc_diag *diag)
{
	int error;

	/* Writes the file atomically. */
	error = zc_file_write(path, text->data, text->length, 0644);
	if (error != 0) {
		zc_error(diag, NULL, "%s: %s", path, strerror(error));
		return -1;
	}

	/* Succeeded: the text is written. */
	return 0;
}

/* Preprocesses a file into text with the line markers, and writes its make dependencies for the object at object_path unless that is NULL; 0, or -1 after a diagnostic. */
static int
preprocess_to_text(
	const struct ccd_options *options,
	const struct ccd_target_paths *paths,
	const char *path,
	enum ccd_language language,
	const char *object_path,
	struct zc_buf *text,
	struct zc_diag *diag)
{
	struct pp_options pp_options;
	struct pp_state *pp;
	unsigned long errors_before;
	int status;

	/* Opens the source; a failure was reported. */
	errors_before = diag->error_count;
	pp = open_preprocessor(options, paths, path, language, &pp_options, diag);
	if (pp == NULL)
		return -1;

	/* Reads the whole translation unit as text, and writes the dependencies while the preprocessor still knows its headers. */
	status = pp_write_text(pp, 1, text);
	if (status != 0 || diag->error_count != errors_before)
		status = -1;
	if (status == 0 && object_path != NULL)
		status = write_dependencies(options, pp, path, object_path, diag);
	pp_close(pp);
	pp_options_free(&pp_options);
	if (status != 0)
		return -1;

	/* Succeeded: text holds the preprocessed source. */
	return 0;
}

/* Writes the preprocessed text of an operand (-E, or -S for a .S) to the output file or the standard output; 0 or -1. */
static int
preprocess_operand(
	const struct ccd_options *options,
	const struct ccd_target_paths *paths,
	const struct ccd_operand *operand,
	enum ccd_language language,
	int single_file,
	struct zc_diag *diag)
{
	struct pp_options pp_options;
	struct pp_state *pp;
	struct zc_buf text;
	struct zc_buf rule;
	unsigned long errors_before;
	const char *output;
	char *object_path;
	char *file_name;
	int status;
	int write_status;
	int with_rule;
	int keep_output;

	/* -o names the output when one operand makes one; otherwise the text goes to the standard output. */
	output = "-";
	if (single_file != 0 && options->output != NULL)
		output = options->output;

	/* A preprocessed source (.i) has no headers to list, so -MD, -MMD, -M and -MM make no rule for it, as other compilers do. */
	with_rule = (options->dependencies != CCD_DEPS_NONE && language != CCD_LANG_PREPROCESSED);

	/* Opens the source; a failure was reported. */
	errors_before = diag->error_count;
	pp = open_preprocessor(options, paths, operand->text, language, &pp_options, diag);
	if (pp == NULL)
		return -1;

	/* Reads the whole translation unit as text, with the line markers unless -P, and makes the rule while the preprocessor still knows its headers. */
	zc_buf_init(&text);
	zc_buf_init(&rule);
	status = pp_write_text(pp, options->no_line_markers == 0, &text);
	if (status != 0 || diag->error_count != errors_before)
		status = -1;

	/* After an error -E still writes what it read (or the macros of -dM) when the output is the standard output, as other compilers do; a file named by -o is not made, nor the rule. */
	keep_output = 0;
	if (status == 0 || (options->mode == CCD_MODE_PREPROCESS && strcmp(output, "-") == 0))
		keep_output = 1;

	/* The rule's target: the object named by the source, or under -S the output file named by -o. */
	if (options->mode == CCD_MODE_ASSEMBLY && strcmp(output, "-") != 0)
		object_path = zc_xstrdup(output);
	else
		object_path = zc_path_with_suffix(operand->text, ".o");
	if (status == 0 && with_rule != 0)
		make_dependencies(options, pp, operand->text, object_path, &rule);

	/* -dM writes the macros defined at the end in place of the text. */
	if (keep_output != 0 && options->dump_macros != 0) {
		text.length = 0;
		pp_write_macros(pp, &text);
	}
	pp_close(pp);
	pp_options_free(&pp_options);

	/* Writes the text, except for -M and -MM, whose rule takes its place; a failed write fails the operand, and an earlier error still does. */
	write_status = 0;
	if (keep_output != 0 && options->dependency_only == 0)
		write_status = write_text(output, &text, diag);

	/* Writes the rule after the text: where -MF says, else to the output for -M and -MM, else next to the output or, without one, in the current directory. */
	if (status == 0 && write_status == 0 && with_rule != 0) {
		if (options->dependency_only != 0 && options->dependency_file == NULL)
			file_name = zc_xstrdup(output);
		else if (strcmp(output, "-") != 0)
			file_name = dependency_file_name(options, output);
		else
			file_name = dependency_file_name(options, object_path);
		write_status = write_text(file_name, &rule, diag);
		free(file_name);
	}
	if (write_status != 0)
		status = -1;
	free(object_path);
	zc_buf_free(&rule);
	zc_buf_free(&text);

	/* The result of the last stage. */
	return status;
}

/* Checks a C header (-x c-header, .h) as C and writes the file other compilers would make their precompiled header in: empty, as this compiler has no precompiled headers; 0 or -1. */
static int
process_header_operand(
	const struct ccd_options *options,
	const struct ccd_target_paths *paths,
	const struct ccd_operand *operand,
	int single_file,
	struct zc_diag *diag)
{
	struct pp_options pp_options;
	struct pp_state *pp;
	struct fe_options fe;
	struct ir_module module;
	struct zc_buf empty;
	unsigned long errors_before;
	char *object_path;
	char *output;
	size_t length;
	int status;

	/* -E writes the preprocessed text as for a C source. */
	if (options->mode == CCD_MODE_PREPROCESS) {
		status = preprocess_operand(options, paths, operand, CCD_LANG_HEADER, single_file, diag);
		return status;
	}

	/* Opens the header; a failure was reported. */
	errors_before = diag->error_count;
	pp = open_preprocessor(options, paths, operand->text, CCD_LANG_HEADER, &pp_options, diag);
	if (pp == NULL)
		return -1;

	/* Reads and checks it as a C unit, without code. */
	verbose_line(options, "cc1 %s", operand->text);
	front_end_options(options, &fe);
	fe.no_codegen = 1;
	fe.header = 1;
	ir_module_init(&module, zc_target_for_features(options->target, options->features), diag);
	set_module_options(options, &module);
	status = fe_translate(&fe, pp, &module, diag);
	ir_module_free(&module);
	if (status != 0 || diag->error_count != errors_before)
		status = -1;

	/* The dependencies, for the file -o names or the object a C source would make, as other compilers do. */
	if (status == 0 && options->dependencies != CCD_DEPS_NONE) {
		object_path = output_name(options, operand->text, ".o", single_file);
		status = write_dependencies(options, pp, operand->text, object_path, diag);
		free(object_path);
	}
	pp_close(pp);
	pp_options_free(&pp_options);
	if (status != 0)
		return -1;

	/* The output: -o when it names this file's output alone (one source, and no link that -o names), else the header's own name with ".gch" after it. */
	if (single_file != 0 && options->output != NULL && (options->mode != CCD_MODE_LINK || only_headers(options) != 0)) {
		output = zc_xstrdup(options->output);
	} else {
		length = strlen(operand->text);
		output = zc_xmalloc(length + sizeof(".gch"));
		memcpy(output, operand->text, length);
		memcpy(output + length, ".gch", sizeof(".gch"));
	}
	zc_buf_init(&empty);
	status = write_text(output, &empty, diag);
	zc_buf_free(&empty);
	free(output);
	return status;
}

/* Takes a C source (or one already preprocessed) through the stages of the mode; 0 or -1. */
static int
process_c_operand(
	const struct ccd_options *options,
	const struct ccd_target_paths *paths,
	const struct ccd_operand *operand,
	enum ccd_language language,
	int single_file,
	struct zc_vec *link_objects,
	struct zc_diag *diag)
{
	struct pp_options pp_options;
	struct pp_state *pp;
	struct zc_buf assembly;
	struct zc_obj *obj;
	char *object_path;
	char *output;
	unsigned long errors_before;
	unsigned text_flags;
	int status;
	int dependencies_status;

	/* -E only writes the preprocessed text, to the output file or the standard output. */
	if (options->mode == CCD_MODE_PREPROCESS) {
		status = preprocess_operand(options, paths, operand, language, single_file, diag);
		return status;
	}

	/* Opens the source; a failure was reported. */
	errors_before = diag->error_count;
	pp = open_preprocessor(options, paths, operand->text, language, &pp_options, diag);
	if (pp == NULL)
		return -1;

	/* Compiles it to assembly text.  An error the preprocessor reported while it opened the source fails it as well, though the text could be read to its end. */
	zc_buf_init(&assembly);
	status = compile_to_assembly(options, pp, operand->text, &assembly, &text_flags, diag);
	if (diag->error_count != errors_before)
		status = -1;

	/* Writes the dependencies while the preprocessor still knows its headers; the rule is for the file -o names (the object, the assembly text, or the linked program) when there is one source, as other compilers do.  A preprocessed source (.i) has no headers to list and gets no rule, also as they do. */
	if (status == 0 && options->dependencies != CCD_DEPS_NONE && language != CCD_LANG_PREPROCESSED) {
		object_path = output_name(options, operand->text, ".o", single_file);
		dependencies_status = write_dependencies(options, pp, operand->text, object_path, diag);
		free(object_path);
		if (dependencies_status != 0)
			status = -1;
	}
	pp_close(pp);
	pp_options_free(&pp_options);
	if (status != 0) {
		zc_buf_free(&assembly);
		return -1;
	}

	/* -fsyntax-only made no text and writes nothing. */
	if (options->mode == CCD_MODE_SYNTAX) {
		zc_buf_free(&assembly);
		return 0;
	}

	/* -S stops at the assembly text. */
	if (options->mode == CCD_MODE_ASSEMBLY) {
		output = output_name(options, operand->text, ".s", single_file);
		status = write_text(output, &assembly, diag);
		free(output);
		zc_buf_free(&assembly);
		return status;
	}

	/* Assembles the text into an object. */
	obj = zc_xmalloc(sizeof(*obj));
	status = assemble_text(options, operand->text, &assembly, text_flags, obj, diag);
	zc_buf_free(&assembly);
	if (status != 0) {
		free(obj);
		return -1;
	}

	/* Writes the object, or keeps it for the link. */
	status = take_object(options, operand, obj, single_file, link_objects, diag);

	/* The result of the last stage. */
	return status;
}

/* Takes an assembly source (.s, or .S through the preprocessor) through the stages of the mode; 0 or -1. */
static int
process_assembly_operand(
	const struct ccd_options *options,
	const struct ccd_target_paths *paths,
	const struct ccd_operand *operand,
	enum ccd_language language,
	int single_file,
	struct zc_vec *link_objects,
	struct zc_diag *diag)
{
	struct zc_buf text;
	struct zc_obj *obj;
	char *object_path;
	int error;
	int status;

	/* -S has nothing to do for a plain .s, which is already assembly. */
	if (options->mode == CCD_MODE_ASSEMBLY && language == CCD_LANG_ASM) {
		status = report_unused_operand(operand, "the file is already assembly: -S does nothing", diag);
		return status;
	}

	/* -fsyntax-only has nothing to check in a plain .s. */
	if (options->mode == CCD_MODE_SYNTAX && language == CCD_LANG_ASM) {
		status = report_unused_operand(operand, "the file is assembly: -fsyntax-only does nothing", diag);
		return status;
	}

	/* -E has nothing to do for a plain .s. */
	if (options->mode == CCD_MODE_PREPROCESS && language == CCD_LANG_ASM) {
		status = report_unused_operand(operand, "the file is not preprocessed: -E does nothing", diag);
		return status;
	}

	/* -E and -S write a .S preprocessed, which is its assembly text, as other compilers do. */
	if (options->mode == CCD_MODE_PREPROCESS || options->mode == CCD_MODE_ASSEMBLY) {
		status = preprocess_operand(options, paths, operand, language, single_file, diag);
		return status;
	}

	/* The text to assemble: the file as it is (.s), or preprocessed first (.S) with the dependencies (-MD, -MMD) of the file -o names (the object or the linked program) when there is one source, or else of the object it makes. */
	zc_buf_init(&text);
	if (language == CCD_LANG_ASM_CPP) {
		object_path = NULL;
		if (options->dependencies != CCD_DEPS_NONE)
			object_path = output_name(options, operand->text, ".o", single_file);
		status = preprocess_to_text(options, paths, operand->text, language, object_path, &text, diag);
		free(object_path);
		if (status != 0) {
			zc_buf_free(&text);
			return -1;
		}

		/* -fsyntax-only checks the directives of a .S and assembles nothing. */
		if (options->mode == CCD_MODE_SYNTAX) {
			zc_buf_free(&text);
			return 0;
		}
	} else {
		error = zc_file_read(operand->text, &text);
		if (error != 0) {
			zc_error(diag, NULL, "%s: %s", operand->text, strerror(error));
			zc_buf_free(&text);
			return -1;
		}
	}

	/* Assembles it. */
	obj = zc_xmalloc(sizeof(*obj));
	status = assemble_text(options, operand->text, &text, 0U, obj, diag);
	zc_buf_free(&text);
	if (status != 0) {
		free(obj);
		return -1;
	}

	/* Writes the object, or keeps it for the link. */
	status = take_object(options, operand, obj, single_file, link_objects, diag);

	/* The result of the last stage. */
	return status;
}

/* Writes an assembled object (-c) or keeps it for the link; the object and its allocation are consumed. */
static int
take_object(
	const struct ccd_options *options,
	const struct ccd_operand *operand,
	struct zc_obj *obj,
	int single_file,
	struct zc_vec *link_objects,
	struct zc_diag *diag)
{
	struct memory_object *memory;
	char *output;
	int status;

	/* For the link the object stays in memory, in the order of the operands. */
	if (options->mode == CCD_MODE_LINK) {
		verbose_line(options, "as %s (memory)", operand->text);
		memory = zc_vec_push(link_objects);
		memory->object = obj;
		memory->name = operand->text;
		return 0;
	}

	/* For -c the object becomes a file named by -o or by the source. */
	output = output_name(options, operand->text, ".o", single_file);
	verbose_line(options, "as %s -o %s", operand->text, output);
	status = write_object(obj, output, diag);
	free(output);
	zc_obj_free(obj);
	free(obj);
	if (status != 0)
		return -1;

	/* Succeeded: the object file is written. */
	return 0;
}

/* Returns the dependency file's name: -MF, or the object file's name with its suffix changed to .d (malloc'd). */
static char *
dependency_file_name(
	const struct ccd_options *options,
	const char *object_path)
{
	const char *suffix;
	size_t keep;
	char *name;

	/* -MF names the file. */
	if (options->dependency_file != NULL) {
		name = zc_xstrdup(options->dependency_file);
		return name;
	}

	/* Next to the object file: the same name with the suffix replaced, directory included. */
	suffix = zc_path_suffix(object_path);
	keep = strlen(object_path) - strlen(suffix);
	name = zc_xmalloc(keep + 3U);
	memcpy(name, object_path, keep);
	memcpy(name + keep, ".d", 3U);

	/* The malloc'd name. */
	return name;
}

/* Fills the linker's options from the command line and the target's paths, with their words. */
static void
add_link_options(
	const struct ccd_options *options,
	const struct ccd_target_paths *paths,
	struct link_command *link)
{
	struct lk_options *link_options;
	struct zc_buf joined;
	const char *directory;
	size_t index;

	/* The defaults of the target, then what the command line changes. */
	link_options = &link->options;
	lk_options_init(link_options, options->target);
	link_options->interpreter = paths->interpreter;

	/* The kind of output, and the run-time loader of the one that has it. */
	if (options->relocatable != 0) {
		link_options->kind = LK_OUTPUT_RELOCATABLE;
		add_link_word(link, "-r");
	} else if (options->link_kind == CCD_LINK_STATIC) {
		link_options->kind = LK_OUTPUT_EXEC;
		add_link_word(link, "-static");
	} else if (options->link_kind == CCD_LINK_SHARED) {
		link_options->kind = LK_OUTPUT_SHARED;
		add_link_word(link, "-shared");
	} else {
		link_options->kind = LK_OUTPUT_PIE;
		add_link_word(link, "-pie");
		add_link_word(link, "--dynamic-linker");
		add_link_word(link, link_options->interpreter);
	}

	/* The -R directories make one DT_RUNPATH, joined with colons. */
	if (options->runpath_dirs.count != 0) {
		zc_buf_init(&joined);
		for (index = 0; index < options->runpath_dirs.count; index++) {
			if (index != 0)
				zc_buf_putc(&joined, ':');
			zc_buf_puts(&joined, *(const char *const *)zc_vec_at(&options->runpath_dirs, index));
		}
		link_options->runpath = zc_arena_strndup(&link->arena, (const char *)joined.data, joined.length);
		zc_buf_free(&joined);
		add_link_word(link, "-rpath");
		add_link_word(link, link_options->runpath);
	}

	/* The stack the program asks for. */
	link_options->stack_size = paths->stack_size;
	add_link_word(link, "-z");
	add_made_link_word(link, "stack-size=0x%lx", (unsigned long)link_options->stack_size);

	/* -s leaves out the symbol table. */
	link_options->strip = options->strip;
	if (link_options->strip != 0)
		add_link_word(link, "-s");

	/* The output: -o, or the linker's default name. */
	if (options->output != NULL)
		link_options->output = options->output;
	add_link_word(link, "-o");
	add_link_word(link, link_options->output);

	/*
	 * The directories where a -l name is looked for, in the order of the
	 * search: the command's, then the target's.  The libraries stand by their
	 * paths, so the linker needs none of them; they are there for the tools
	 * that learn from the line where the compiler finds its libraries.
	 */
	for (index = 0; index < options->library_dirs.count; index++) {
		directory = *(const char *const *)zc_vec_at(&options->library_dirs, index);
		add_made_link_word(link, "-L%s", directory);
	}
	for (index = 0; index < ZC_COUNTOF(paths->library_dirs); index++)
		add_made_link_word(link, "-L%s", paths->library_dirs[index]);
}

/* Tells whether the output of the link can use a shared object, so that -l looks for one: 1 or 0. */
static int
takes_shared_libraries(
	const struct ccd_options *options)
{
	const struct ccd_operand *operand;
	size_t index;

	/* A static program is made of archives and objects. */
	if (options->link_kind == CCD_LINK_STATIC)
		return 0;

	/* So is a relocatable object, which is an input of a later link. */
	if (options->relocatable != 0)
		return 0;

	/* The linker's own word for a relocatable object says the same, wherever it stands. */
	for (index = 0; index < options->operands.count; index++) {
		operand = zc_vec_at(&options->operands, index);
		if (operand->kind != CCD_OPERAND_LINKER_ARGUMENT)
			continue;
		if (strcmp(operand->text, "-r") == 0 || strcmp(operand->text, "--relocatable") == 0)
			return 0;
	}

	/* A dynamic program, or a shared object. */
	return 1;
}

/* Adds the operands to the link in command order; 0, or -1 after a diagnostic (the others are still added). */
static int
add_link_operands(
	const struct ccd_options *options,
	struct link_command *link,
	struct zc_vec *link_objects,
	struct zc_diag *diag)
{
	const struct ccd_operand *operand;
	const struct memory_object *memory;
	char **slot;
	char *found;
	size_t index;
	size_t cursor;
	int allow_shared;
	int allow_shared_here;
	int archives_only;
	int failed;
	int status;
	enum ccd_language language;

	/* Whether -l looks for a shared object before the archive. */
	allow_shared = takes_shared_libraries(options);

	/* Takes each operand in turn; the objects compiled in memory come out in the order they were made. */
	failed = 0;
	cursor = 0;
	index = 0;
	while (index < options->operands.count) {
		operand = zc_vec_at(&options->operands, index);

		/* A file operand: compiled in memory, or a file for the linker. */
		if (operand->kind == CCD_OPERAND_FILE) {
			language = ccd_operand_language(operand);
			if (language == CCD_LANG_LINKER_INPUT) {
				add_path_input(link, operand->text);
			} else if (language != CCD_LANG_HEADER) {
				/* A header made no object; every other source made one. */
				memory = zc_vec_at(link_objects, cursor);
				add_memory_input(link, memory);
				cursor++;
			}
			index++;
			continue;
		}

		/* A library: -l name searches the directories, -l:file names a file. */
		if (operand->kind == CCD_OPERAND_LIBRARY) {
			/* A -Bstatic among the linker's words before this place leaves only the archive. */
			allow_shared_here = allow_shared;
			archives_only = lk_inputs_archives_only(&link->inputs);
			if (archives_only != 0)
				allow_shared_here = 0;

			found = NULL;
			status = ccd_find_library(options, operand->text, allow_shared_here, &found);
			if (status != 0) {
				zc_error(diag, NULL, "cannot find -l%s", operand->text);
				failed = 1;
			} else if (found != NULL) {
				slot = zc_vec_push(&link->owned_paths);
				*slot = found;
				add_path_input(link, found);
			}
			index++;
			continue;
		}

		/* The linker's own words, all that stand together. */
		status = add_linker_words(options, link, &index, diag);
		if (status != 0)
			failed = 1;
	}

	/* Failures were diagnosed one by one. */
	if (failed != 0)
		return -1;

	/* Succeeded: the operands are in the link. */
	return 0;
}

/*
 * Adds the run of linker words that starts at operand *index, and moves
 * *index past it; 0, or -1 after a diagnostic.
 *
 * The run is read as the linker would, since an option may take the next
 * word, which can come from another -Wl or -Xlinker.
 */
static int
add_linker_words(
	const struct ccd_options *options,
	struct link_command *link,
	size_t *index,
	struct zc_diag *diag)
{
	const struct ccd_operand *operand;
	char **words;
	size_t run;
	size_t word_index;
	int status;

	/* Counts the words that stand together. */
	run = 0;
	while (*index + run < options->operands.count) {
		operand = zc_vec_at(&options->operands, *index + run);
		if (operand->kind != CCD_OPERAND_LINKER_ARGUMENT)
			break;
		run++;
	}

	/* Puts them in the command as they were written. */
	words = zc_xmalloc(run * sizeof(*words));
	for (word_index = 0; word_index < run; word_index++) {
		operand = zc_vec_at(&options->operands, *index + word_index);
		words[word_index] = (char *)operand->text;
		add_link_word(link, operand->text);
	}
	*index += run;

	/* Reads them into the options and the inputs, up to the first bad one. */
	status = 0;
	word_index = 0;
	while (word_index < run && status == 0)
		status = lk_options_parse_word(&link->options, &link->inputs, words, run, &word_index, diag);
	free(words);

	/* A bad word was diagnosed. */
	if (status != 0)
		return -1;

	/* Succeeded: the words are in the link. */
	return 0;
}

/* Appends a file input. */
static void
add_path_input(
	struct link_command *link,
	const char *path)
{
	struct lk_input *input;

	/* An input that names a file for the linker to read. */
	input = zc_vec_push(&link->inputs);
	input->path = path;
	add_link_word(link, path);
}

/* Appends an object kept in memory; it has no file, so its word is in a form no file has. */
static void
add_memory_input(
	struct link_command *link,
	const struct memory_object *memory)
{
	struct lk_input *input;

	/* An input whose object the linker reads where it is. */
	input = zc_vec_push(&link->inputs);
	input->object = memory->object;
	input->name = memory->name;
	add_made_link_word(link, "<memory:%s>", memory->name);
}

/* Appends the marker that starts or ends a group of archives. */
static void
add_group_marker(
	struct link_command *link,
	int start)
{
	struct lk_input *input;

	/* A marker is an input without a file. */
	input = zc_vec_push(&link->inputs);
	if (start != 0) {
		input->group_start = 1;
		add_link_word(link, "--start-group");
	} else {
		input->group_end = 1;
		add_link_word(link, "--end-group");
	}
}

/* Appends the marker after which shared objects may stand again. */
static void
add_shared_marker(
	struct link_command *link)
{
	struct lk_input *input;

	/* A marker is an input without a file. */
	input = zc_vec_push(&link->inputs);
	input->archives_only_end = 1;
	add_link_word(link, "-Bdynamic");
}

/* Appends a word, which must live as long as the link, to the command line. */
static void
add_link_word(
	struct link_command *link,
	const char *word)
{
	const char **slot;

	/* The words keep their order. */
	slot = zc_vec_push(&link->words);
	*slot = word;
}

/* Appends a word made from format to the command line. */
static void
add_made_link_word(
	struct link_command *link,
	const char *format,
	...)
{
	va_list arguments;
	char *word;
	int length;

	/* Measures the word. */
	va_start(arguments, format);
	length = vsnprintf(NULL, 0, format, arguments);
	va_end(arguments);
	if (length < 0)
		zc_internal_error(__FILE__, __LINE__, "a word of the link cannot be made");

	/* Makes it in the arena of the link. */
	word = zc_arena_alloc(&link->arena, (size_t)length + 1U, 1U);
	va_start(arguments, format);
	vsnprintf(word, (size_t)length + 1U, format, arguments);
	va_end(arguments);
	add_link_word(link, word);
}

/* Writes the linker command -v asks for, in the form the ld program reads. */
static void
print_link_line(
	const struct ccd_options *options,
	const struct link_command *link)
{
	const char *word;
	size_t index;

	/* Only -v shows it. */
	if (options->verbose == 0)
		return;

	/* The program and its words in order. */
	fputs("ld", stderr);
	for (index = 0; index < link->words.count; index++) {
		word = *(const char *const *)zc_vec_at(&link->words, index);
		fprintf(stderr, " %s", word);
	}
	fputc('\n', stderr);
}
