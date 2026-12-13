/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The command line of cc and c89: the POSIX options, the traditional cc
 * options the tree's makefiles use, and operands in their order.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <limits.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "driver/ccd.h"

/*
 * What one option that stands alone does.
 */
enum flag_action {
	FLAG_COMPILE_ONLY,
	FLAG_ASSEMBLY_ONLY,
	FLAG_PREPROCESS_ONLY,
	FLAG_DEBUG,
	FLAG_STRIP,
	FLAG_STATIC,
	FLAG_SHARED,
	FLAG_PIE,
	FLAG_NO_PIE,
	FLAG_NO_STANDARD_INCLUDES,
	FLAG_NO_STANDARD_LIBRARIES,
	FLAG_NO_START_FILES,
	FLAG_NO_DEFAULT_LIBRARIES,
	FLAG_ANSI,
	FLAG_PEDANTIC,
	FLAG_PEDANTIC_ERRORS,
	FLAG_NO_WARNINGS,
	FLAG_WARN_ALL,
	FLAG_WARNINGS_ARE_ERRORS,
	FLAG_VERBOSE,
	FLAG_DEPENDENCIES_ALL,
	FLAG_DEPENDENCIES_USER,
	FLAG_DEPENDENCIES_PHONY,
	FLAG_EXPORT_DYNAMIC
};

/*
 * One spelling of an option that takes no argument.
 */
struct flag_entry {
	const char *text;
	enum flag_action action;
};

/*
 * What one option that takes an argument does with it.
 */
enum value_action {
	VALUE_DEFINE,
	VALUE_UNDEFINE,
	VALUE_INCLUDE_DIR,
	VALUE_SYSTEM_DIR,
	VALUE_LIBRARY_DIR,
	VALUE_LIBRARY,
	VALUE_OUTPUT,
	VALUE_RUNPATH,
	VALUE_LANGUAGE,
	VALUE_DEPENDENCY_FILE,
	VALUE_DEPENDENCY_TARGET,
	VALUE_LINKER_WORD,
	VALUE_LINKER_LIST,
	VALUE_SYSROOT,
	VALUE_TARGET,
	VALUE_STANDARD
};

/*
 * How an option's argument is written.
 */
enum value_form {
	FORM_EITHER,		/* the rest of the word, or the next word (-Idir, -I dir) */
	FORM_ATTACHED,		/* only the rest of the word, after a prefix such as "--sysroot=" */
	FORM_NEXT		/* only the next word, after an exact spelling such as "-Xlinker" */
};

/*
 * One spelling of an option that takes an argument.
 */
struct value_entry {
	const char *text;
	enum value_form form;
	enum value_action action;
};

/*
 * What the parser carries from one word to the next: the language -x
 * chose, whether "--" ended the options, the words that are only judged
 * once the whole command line is known (-no-pie needs -static, -mabi= needs
 * the target).
 */
struct parse_state {
	enum ccd_language language;
	int only_operands;
	int no_pie;
	struct zc_vec abis;		/* const char *, the values of -mabi= */
};

/*
 * The options that take no argument, with the exact spellings.  Constant
 * for the life of the program.
 */
static const struct flag_entry flag_table[] = {
	{ "-c", FLAG_COMPILE_ONLY },
	{ "-S", FLAG_ASSEMBLY_ONLY },
	{ "-E", FLAG_PREPROCESS_ONLY },
	{ "-g", FLAG_DEBUG },
	{ "-s", FLAG_STRIP },
	{ "-static", FLAG_STATIC },
	{ "-shared", FLAG_SHARED },
	{ "-G", FLAG_SHARED },
	{ "-pie", FLAG_PIE },
	{ "-no-pie", FLAG_NO_PIE },
	{ "-nostdinc", FLAG_NO_STANDARD_INCLUDES },
	{ "-nostdlib", FLAG_NO_STANDARD_LIBRARIES },
	{ "-nostartfiles", FLAG_NO_START_FILES },
	{ "-nodefaultlibs", FLAG_NO_DEFAULT_LIBRARIES },
	{ "-ansi", FLAG_ANSI },
	{ "-pedantic", FLAG_PEDANTIC },
	{ "-pedantic-errors", FLAG_PEDANTIC_ERRORS },
	{ "-w", FLAG_NO_WARNINGS },
	{ "-Wall", FLAG_WARN_ALL },
	{ "-Werror", FLAG_WARNINGS_ARE_ERRORS },
	{ "-v", FLAG_VERBOSE },
	{ "-MD", FLAG_DEPENDENCIES_ALL },
	{ "-MMD", FLAG_DEPENDENCIES_USER },
	{ "-MP", FLAG_DEPENDENCIES_PHONY },
	{ "-rdynamic", FLAG_EXPORT_DYNAMIC }
};

/*
 * The options that take an argument.  The prefix spellings cannot be
 * confused with one another or with the flags above (every flag is
 * compared first, and no spelling here is the start of another).  Constant
 * for the life of the program.
 */
static const struct value_entry value_table[] = {
	{ "-D", FORM_EITHER, VALUE_DEFINE },
	{ "-U", FORM_EITHER, VALUE_UNDEFINE },
	{ "-I", FORM_EITHER, VALUE_INCLUDE_DIR },
	{ "-isystem", FORM_EITHER, VALUE_SYSTEM_DIR },
	{ "-L", FORM_EITHER, VALUE_LIBRARY_DIR },
	{ "-l", FORM_EITHER, VALUE_LIBRARY },
	{ "-o", FORM_EITHER, VALUE_OUTPUT },
	{ "-R", FORM_EITHER, VALUE_RUNPATH },
	{ "-x", FORM_EITHER, VALUE_LANGUAGE },
	{ "-MF", FORM_EITHER, VALUE_DEPENDENCY_FILE },
	{ "-MT", FORM_EITHER, VALUE_DEPENDENCY_TARGET },
	{ "-Xlinker", FORM_NEXT, VALUE_LINKER_WORD },
	{ "-Wl,", FORM_ATTACHED, VALUE_LINKER_LIST },
	{ "--sysroot=", FORM_ATTACHED, VALUE_SYSROOT },
	{ "--sysroot", FORM_NEXT, VALUE_SYSROOT },
	{ "--target=", FORM_ATTACHED, VALUE_TARGET },
	{ "--target", FORM_NEXT, VALUE_TARGET },
	{ "-target", FORM_NEXT, VALUE_TARGET },
	{ "-std=", FORM_ATTACHED, VALUE_STANDARD }
};

static int parse_word(struct ccd_options *options, struct parse_state *state, int argc, char **argv, int *index, struct zc_diag *diag);
static int apply_flag(struct ccd_options *options, struct parse_state *state, enum flag_action action, struct zc_diag *diag);
static int apply_value(struct ccd_options *options, struct parse_state *state, enum value_action action, const char *value, struct zc_diag *diag);
static int set_mode(struct ccd_options *options, enum ccd_mode mode, struct zc_diag *diag);
static int parse_target(struct ccd_options *options, const char *value, struct zc_diag *diag);
static int parse_optimize_word(struct ccd_options *options, int argc, char **argv, int *index, struct zc_diag *diag);
static int parse_link_kind_word(struct ccd_options *options, int argc, char **argv, int *index, struct zc_diag *diag);
static int parse_machine_word(struct parse_state *state, const char *word, struct zc_diag *diag);
static void check_abis(const struct ccd_options *options, const struct parse_state *state, struct zc_diag *diag);
static int read_source_epoch(struct ccd_options *options);
static int has_prefix(const char *word, const char *prefix);

static int option_argument(int argc, char **argv, int *index, const char *option, const char **value, struct zc_diag *diag);
static int parse_standard(struct ccd_options *options, const char *value, struct zc_diag *diag);
static int parse_optimize(struct ccd_options *options, const char *value, struct zc_diag *diag);
static int parse_language(struct ccd_options *options, const char *value, enum ccd_language *language, struct zc_diag *diag);
static int split_linker_words(struct ccd_options *options, const char *list);
static int accepted_and_ignored(const char *word);
static void add_operand(struct ccd_options *options, enum ccd_operand_kind kind, const char *text, enum ccd_language language);

/*
 * Initializes options for utility with the defaults: link, dynamic, -O1, C89, no sysroot given; c89 is pedantic by default.
 */
void
ccd_options_init(
	struct ccd_options *options,
	enum ccd_utility utility,
	const char *program)
{
	/* Starts with every switch off and every string absent. */
	memset(options, 0, sizeof(*options));

	/* The defaults every utility shares: link a dynamic program, optimized, in C89. */
	options->utility = utility;
	options->program = program;
	options->mode = CCD_MODE_LINK;
	options->link_kind = CCD_LINK_DYNAMIC;
	options->standard = PP_STD_C89;
	options->optimize = 1;
	options->allow_bool = 1;

	/* The utilities of the later standards start in their own language. */
	if (utility == CCD_UTILITY_C99)
		options->standard = PP_STD_C99;
	if (utility == CCD_UTILITY_C17)
		options->standard = PP_STD_C17;

	/* c89 warns about every extension of its own code by default. */
	if (utility == CCD_UTILITY_C89)
		options->pedantic = 1;

	/* The collections the command line fills. */
	zc_vec_init(&options->operands, sizeof(struct ccd_operand));
	zc_vec_init(&options->include_dirs, sizeof(const char *));
	zc_vec_init(&options->system_dirs, sizeof(const char *));
	zc_vec_init(&options->library_dirs, sizeof(const char *));
	zc_vec_init(&options->runpath_dirs, sizeof(const char *));
	zc_vec_init(&options->defines, sizeof(struct pp_define));
	zc_arena_init(&options->arena, 0);
}

/*
 * Frees the vectors and the arena of options.
 */
void
ccd_options_free(
	struct ccd_options *options)
{
	/* Releases every collection; the strings they point at belong to argv or to the arena. */
	zc_vec_free(&options->operands);
	zc_vec_free(&options->include_dirs);
	zc_vec_free(&options->system_dirs);
	zc_vec_free(&options->library_dirs);
	zc_vec_free(&options->runpath_dirs);
	zc_vec_free(&options->defines);
	zc_arena_free(&options->arena);
}

/*
 * Reads argv[1..] into options.
 *
 * The argv strings must live as long as options.  Every usage error is
 * diagnosed, and parsing goes on to report them all.  Returns 0, or -1
 * after usage errors.
 *
 * Values referenced: the option and operand syntax of the C compiler
 * utility in POSIX.1-2024 (c17: -c -D -E -g -I -L -l -O -o -s -U -B -G -R),
 * and the traditional cc options the tree's makefiles use.
 */
int
ccd_parse_options(
	struct ccd_options *options,
	int argc,
	char **argv,
	struct zc_diag *diag)
{
	struct parse_state state;
	unsigned long errors_before;
	int index;

	/* Starts the parser: no -x yet, options still allowed. */
	errors_before = diag->error_count;
	memset(&state, 0, sizeof(state));
	state.language = CCD_LANG_BY_SUFFIX;
	zc_vec_init(&state.abis, sizeof(const char *));

	/* Reads the words in order; a bad word is reported (parse_word counts it in diag) and the next one is read. */
	for (index = 1; index < argc; index++)
		parse_word(options, &state, argc, argv, &index, diag);

	/* -no-pie is only meaningful for a static link, which can come later on the line. */
	if (state.no_pie != 0 && options->link_kind != CCD_LINK_STATIC)
		zc_error(diag, NULL, "-no-pie is not supported: a dynamic program is always position independent (use -static for a fixed address)");

	/* -mabi= names the ABI of the target, known once the whole line is read. */
	check_abis(options, &state, diag);
	zc_vec_free(&state.abis);

	/* The command line had a usage error. */
	if (diag->error_count != errors_before)
		return -1;

	/* Succeeded: every option and operand is read. */
	return 0;
}

/*
 * Applies the defaults that depend on other options and checks their combinations: 0, or -1 after a usage error.
 */
int
ccd_finish_options(
	struct ccd_options *options,
	struct zc_diag *diag)
{
	const struct ccd_operand *operand;
	unsigned long errors_before;
	size_t file_count;
	size_t index;
	int status;

	/* Counts the errors of this call, so that earlier ones do not decide it. */
	errors_before = diag->error_count;

	/* The CPU: the one the command line named, or the one this tool runs on. */
	if (options->target == NULL)
		options->target = zc_target_default();
	if (options->target == NULL)
		zc_error(diag, NULL, "no code can be made for this CPU: give --target");

	/* A program built for zedBSD finds the headers in the running system; a cross compiler must be told where the target's files are. */
	if (options->sysroot == NULL) {
#if defined(__ZEDBSD__)
		options->sysroot = "";
#else
		zc_error(diag, NULL, "--sysroot is required: the headers and libraries of this system are not the target's");
#endif
	}

	/* Counts the file operands, and warns about what a stop before the link makes useless. */
	file_count = 0;
	for (index = 0; index < options->operands.count; index++) {
		operand = zc_vec_at(&options->operands, index);
		if (operand->kind == CCD_OPERAND_FILE) {
			file_count++;
			continue;
		}
		if (options->mode == CCD_MODE_LINK)
			continue;
		if (operand->kind == CCD_OPERAND_LIBRARY)
			zc_warning(diag, NULL, "-l%s is unused because the link is not done", operand->text);
		else
			zc_warning(diag, NULL, "the linker option %s is unused because the link is not done", operand->text);
	}

	/* A command with nothing to process is a usage error; -v alone only prints the version. */
	if (file_count == 0) {
		if (options->verbose == 0 || options->operands.count != 0)
			zc_error(diag, NULL, "no input files");
	}

	/* One output name cannot stand for several outputs, and the old file would be overwritten. */
	if (options->mode != CCD_MODE_LINK && options->output != NULL && file_count > 1)
		zc_error(diag, NULL, "-o cannot be used with -c, -S or -E and more than one input file");

	/* A shared object has no default name. */
	if (options->mode == CCD_MODE_LINK && options->link_kind == CCD_LINK_SHARED && options->output == NULL)
		zc_error(diag, NULL, "a shared object needs a name: give -o");

	/* The later standards are not supported yet. */
	if (options->standard != PP_STD_C89)
		zc_error(diag, NULL, "this standard is not supported yet: only C89 (-std=c89) is");

	/* The translation date the build asks for. */
	status = read_source_epoch(options);
	if (status != 0)
		zc_warning(diag, NULL, "SOURCE_DATE_EPOCH is not a number of seconds: ignored");

	/* The usage errors of this call. */
	if (diag->error_count != errors_before)
		return -1;

	/* Succeeded: the options are consistent. */
	return 0;
}

/* Reads the argument of an option: attached (-Idir) or the next word (-I dir). */
static int
option_argument(
	int argc,
	char **argv,
	int *index,
	const char *option,
	const char **value,
	struct zc_diag *diag)
{
	const char *word;
	size_t length;

	/* The rest of the word after the option's spelling is the argument. */
	word = argv[*index];
	length = strlen(option);
	if (word[length] != '\0') {
		*value = word + length;
		return 0;
	}

	/* The option stands alone: its argument is the next word. */
	if (*index + 1 >= argc) {
		zc_error(diag, NULL, "option %s needs an argument", option);
		return -1;
	}
	*index = *index + 1;
	*value = argv[*index];

	/* Succeeded: *value is the argument. */
	return 0;
}

/* Reads the value of -std=. */
static int
parse_standard(
	struct ccd_options *options,
	const char *value,
	struct zc_diag *diag)
{
	static const struct {
		const char *name;
		enum pp_standard standard;
	} names[] = {
		{ "c89", PP_STD_C89 },
		{ "c90", PP_STD_C89 },
		{ "iso9899:1990", PP_STD_C89 },
		{ "c99", PP_STD_C99 },
		{ "iso9899:1999", PP_STD_C99 },
		{ "c17", PP_STD_C17 },
		{ "c18", PP_STD_C17 },
		{ "iso9899:2017", PP_STD_C17 }
	};
	size_t index;
	int comparison;

	/* Looks the name up in the table. */
	for (index = 0; index < ZC_COUNTOF(names); index++) {
		comparison = strcmp(value, names[index].name);
		if (comparison != 0)
			continue;

		/* c89 is C90 and nothing else. */
		if (options->utility == CCD_UTILITY_C89 && names[index].standard != PP_STD_C89) {
			zc_error(diag, NULL, "-std=%s is not accepted by c89: only c89, c90 and iso9899:1990 are", value);
			return -1;
		}
		options->standard = names[index].standard;
		return 0;
	}

	/* The dialects of other compilers (gnu89, c11, ...) are not made. */
	zc_error(diag, NULL, "unknown language standard `%s'", value);
	return -1;
}

/* Reads the level of -O; every level above 0 is -O1. */
static int
parse_optimize(
	struct ccd_options *options,
	const char *value,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(diag);

	/* Only a bare 0 turns the optimizer off; the empty level, 1, 2, 3, s, z and any other are the one level there is. */
	if (strcmp(value, "0") == 0)
		options->optimize = 0;
	else
		options->optimize = 1;

	/* Succeeded: every level is understood. */
	return 0;
}

/* Reads the value of -x. */
static int
parse_language(
	struct ccd_options *options,
	const char *value,
	enum ccd_language *language,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(options);

	/* The languages the driver knows how to treat. */
	if (strcmp(value, "c") == 0) {
		*language = CCD_LANG_C;
		return 0;
	}
	if (strcmp(value, "assembler") == 0) {
		*language = CCD_LANG_ASM;
		return 0;
	}
	if (strcmp(value, "assembler-with-cpp") == 0) {
		*language = CCD_LANG_ASM_CPP;
		return 0;
	}
	if (strcmp(value, "c-cpp-output") == 0) {
		*language = CCD_LANG_PREPROCESSED;
		return 0;
	}
	if (strcmp(value, "none") == 0) {
		*language = CCD_LANG_BY_SUFFIX;
		return 0;
	}

	/* Any other language (c++, objective-c, ...) is not made. */
	zc_error(diag, NULL, "unknown language `%s' for -x", value);
	return -1;
}

/* Cuts the list of -Wl,a,b,c at its commas into linker words; returns how many words it made. */
static int
split_linker_words(
	struct ccd_options *options,
	const char *list)
{
	const char *start;
	const char *end;
	char *word;
	int count;

	/* Cuts the list at every comma; an empty word between two commas is dropped. */
	count = 0;
	start = list;
	for (;;) {
		end = strchr(start, ',');
		if (end == NULL)
			end = start + strlen(start);
		if (end != start) {
			word = zc_arena_strndup(&options->arena, start, (size_t)(end - start));
			add_operand(options, CCD_OPERAND_LINKER_ARGUMENT, word, CCD_LANG_BY_SUFFIX);
			count++;
		}
		if (*end == '\0')
			break;
		start = end + 1;
	}

	/* The number of words the list made. */
	return count;
}

/* Tells whether word is a -f, -m or -W option that the driver takes and does nothing for: 1 or 0. */
static int
accepted_and_ignored(
	const char *word)
{
	static const char *const exact_words[] = {
		"-m64", "-mno-red-zone", "-mno-outline-atomics", "-mno-relax"
	};
	static const char *const prefixes[] = {
		"-f", "-W", "-march=", "-mtune=", "-mcpu="
	};
	size_t index;
	int comparison;
	int matched;

	/* The exact spellings of the machine options that change nothing here. */
	for (index = 0; index < ZC_COUNTOF(exact_words); index++) {
		comparison = strcmp(word, exact_words[index]);
		if (comparison == 0)
			return 1;
	}

	/* The families: every -f and -W option, and the CPU selection options. */
	for (index = 0; index < ZC_COUNTOF(prefixes); index++) {
		matched = has_prefix(word, prefixes[index]);
		if (matched != 0)
			return 1;
	}

	/* Any other word is not one that is accepted silently. */
	return 0;
}

/* Appends one operand in command-line order. */
static void
add_operand(
	struct ccd_options *options,
	enum ccd_operand_kind kind,
	const char *text,
	enum ccd_language language)
{
	struct ccd_operand *operand;

	/* The operands keep the order of the command line, which decides where a library is searched. */
	operand = zc_vec_push(&options->operands);
	operand->kind = kind;
	operand->text = text;
	operand->language = language;
}

/* Reads the word at argv[*index] (and the next one if it is the option's argument); 0, or -1 after a usage error. */
static int
parse_word(
	struct ccd_options *options,
	struct parse_state *state,
	int argc,
	char **argv,
	int *index,
	struct zc_diag *diag)
{
	const char *word;
	const char *value;
	size_t entry_index;
	size_t length;
	int status;
	int comparison;
	int matched;

	word = argv[*index];

	/* A word that does not start an option, or that follows "--", is a file operand. */
	if (state->only_operands != 0 || word[0] != '-') {
		add_operand(options, CCD_OPERAND_FILE, word, state->language);
		return 0;
	}

	/* "--" ends the options (the utility syntax rule of POSIX). */
	if (strcmp(word, "--") == 0) {
		state->only_operands = 1;
		return 0;
	}

	/* A lone "-" would be the standard input, which the C compiler utility does not take. */
	if (word[1] == '\0') {
		zc_error(diag, NULL, "the standard input is not accepted as an input file");
		return -1;
	}

	/* The options that stand alone are matched by their whole spelling. */
	for (entry_index = 0; entry_index < ZC_COUNTOF(flag_table); entry_index++) {
		comparison = strcmp(word, flag_table[entry_index].text);
		if (comparison == 0) {
			status = apply_flag(options, state, flag_table[entry_index].action, diag);
			return status;
		}
	}

	/* -O: the level is the rest of the word, or the next word when it is one level letter. */
	if (word[1] == 'O') {
		status = parse_optimize_word(options, argc, argv, index, diag);
		return status;
	}

	/* -B names the kind of link; -Bsymbolic-functions and the like belong to the linker. */
	if (word[1] == 'B') {
		status = parse_link_kind_word(options, argc, argv, index, diag);
		return status;
	}

	/* The options with an argument. */
	for (entry_index = 0; entry_index < ZC_COUNTOF(value_table); entry_index++) {
		length = strlen(value_table[entry_index].text);

		/* The argument is the next word of an exact spelling. */
		if (value_table[entry_index].form == FORM_NEXT) {
			comparison = strcmp(word, value_table[entry_index].text);
			if (comparison != 0)
				continue;
			status = option_argument(argc, argv, index, value_table[entry_index].text, &value, diag);
			if (status != 0)
				return -1;
			status = apply_value(options, state, value_table[entry_index].action, value, diag);
			return status;
		}

		/* The others are prefixes. */
		matched = has_prefix(word, value_table[entry_index].text);
		if (matched == 0)
			continue;

		/* The argument is the rest of the word (after "=" or ","), possibly empty. */
		if (value_table[entry_index].form == FORM_ATTACHED) {
			status = apply_value(options, state, value_table[entry_index].action, word + length, diag);
			return status;
		}

		/* The argument is the rest of the word, or the next word. */
		status = option_argument(argc, argv, index, value_table[entry_index].text, &value, diag);
		if (status != 0)
			return -1;
		status = apply_value(options, state, value_table[entry_index].action, value, diag);
		return status;
	}

	/* The -m options: the ABI is checked at the end, the unsupported ones are refused, the others change nothing. */
	if (word[1] == 'm') {
		status = parse_machine_word(state, word, diag);
		return status;
	}

	/* The options that are accepted and do nothing: -f..., -W... and the CPU selection. */
	matched = accepted_and_ignored(word);
	if (matched != 0)
		return 0;

	/* Anything else is not an option of this utility. */
	zc_error(diag, NULL, "unknown option `%s'", word);
	return -1;
}

/* Carries out an option that stands alone; 0, or -1 after a usage error. */
static int
apply_flag(
	struct ccd_options *options,
	struct parse_state *state,
	enum flag_action action,
	struct zc_diag *diag)
{
	int status;

	/* Each option sets the field the design gives it. */
	switch (action) {
	case FLAG_COMPILE_ONLY:
		status = set_mode(options, CCD_MODE_COMPILE, diag);
		return status;
	case FLAG_ASSEMBLY_ONLY:
		status = set_mode(options, CCD_MODE_ASSEMBLY, diag);
		return status;
	case FLAG_PREPROCESS_ONLY:
		status = set_mode(options, CCD_MODE_PREPROCESS, diag);
		return status;
	case FLAG_DEBUG:
		options->debug = 1;
		break;
	case FLAG_STRIP:
		options->strip = 1;
		break;
	case FLAG_STATIC:
		options->link_kind = CCD_LINK_STATIC;
		break;
	case FLAG_SHARED:
		options->link_kind = CCD_LINK_SHARED;
		break;
	case FLAG_PIE:
		options->link_kind = CCD_LINK_DYNAMIC;
		break;
	case FLAG_NO_PIE:
		state->no_pie = 1;
		break;
	case FLAG_NO_STANDARD_INCLUDES:
		options->no_standard_includes = 1;
		break;
	case FLAG_NO_STANDARD_LIBRARIES:
		options->no_start_files = 1;
		options->no_default_libraries = 1;
		break;
	case FLAG_NO_START_FILES:
		options->no_start_files = 1;
		break;
	case FLAG_NO_DEFAULT_LIBRARIES:
		options->no_default_libraries = 1;
		break;
	case FLAG_ANSI:
		options->standard = PP_STD_C89;
		break;
	case FLAG_PEDANTIC:
		options->pedantic = 1;
		break;
	case FLAG_PEDANTIC_ERRORS:
		options->pedantic = 1;
		options->pedantic_errors = 1;
		break;
	case FLAG_NO_WARNINGS:
		options->no_warnings = 1;
		break;
	case FLAG_WARN_ALL:
		options->warn_all = 1;
		break;
	case FLAG_WARNINGS_ARE_ERRORS:
		options->warnings_are_errors = 1;
		break;
	case FLAG_VERBOSE:
		options->verbose = 1;
		break;
	case FLAG_DEPENDENCIES_ALL:
		options->dependencies = CCD_DEPS_ALL;
		break;
	case FLAG_DEPENDENCIES_USER:
		options->dependencies = CCD_DEPS_USER;
		break;
	case FLAG_DEPENDENCIES_PHONY:
		options->dependency_phony = 1;
		break;
	case FLAG_EXPORT_DYNAMIC:
		add_operand(options, CCD_OPERAND_LINKER_ARGUMENT, "--export-dynamic", CCD_LANG_BY_SUFFIX);
		break;
	}

	/* Succeeded: the option is applied. */
	return 0;
}

/* Carries out an option with its argument; 0, or -1 after a usage error. */
static int
apply_value(
	struct ccd_options *options,
	struct parse_state *state,
	enum value_action action,
	const char *value,
	struct zc_diag *diag)
{
	struct pp_define *define;
	const char **directory;
	const char *colon;
	const char *dollar;
	int status;

	/* Each option puts its argument where the design says. */
	switch (action) {
	case VALUE_DEFINE:
		define = zc_vec_push(&options->defines);
		define->undefine = 0;
		define->text = value;
		break;
	case VALUE_UNDEFINE:
		define = zc_vec_push(&options->defines);
		define->undefine = 1;
		define->text = value;
		break;
	case VALUE_INCLUDE_DIR:
		directory = zc_vec_push(&options->include_dirs);
		*directory = value;
		break;
	case VALUE_SYSTEM_DIR:
		directory = zc_vec_push(&options->system_dirs);
		*directory = value;
		break;
	case VALUE_LIBRARY_DIR:
		directory = zc_vec_push(&options->library_dirs);
		*directory = value;
		break;
	case VALUE_LIBRARY:
		if (value[0] == '\0') {
			zc_error(diag, NULL, "option -l needs a library name");
			return -1;
		}
		add_operand(options, CCD_OPERAND_LIBRARY, value, CCD_LANG_BY_SUFFIX);
		break;
	case VALUE_OUTPUT:
		options->output = value;
		break;
	case VALUE_RUNPATH:
		colon = strchr(value, ':');
		dollar = strchr(value, '$');
		if (colon != NULL || dollar != NULL) {
			zc_error(diag, NULL, "the directory `%s' of -R must not contain ':' or '$'", value);
			return -1;
		}
		directory = zc_vec_push(&options->runpath_dirs);
		*directory = value;
		break;
	case VALUE_LANGUAGE:
		status = parse_language(options, value, &state->language, diag);
		return status;
	case VALUE_DEPENDENCY_FILE:
		options->dependency_file = value;
		break;
	case VALUE_DEPENDENCY_TARGET:
		options->dependency_target = value;
		break;
	case VALUE_LINKER_WORD:
		add_operand(options, CCD_OPERAND_LINKER_ARGUMENT, value, CCD_LANG_BY_SUFFIX);
		break;
	case VALUE_LINKER_LIST:
		split_linker_words(options, value);
		break;
	case VALUE_SYSROOT:
		options->sysroot = value;
		break;
	case VALUE_TARGET:
		status = parse_target(options, value, diag);
		return status;
	case VALUE_STANDARD:
		status = parse_standard(options, value, diag);
		return status;
	}

	/* Succeeded: the argument is applied. */
	return 0;
}

/* Sets -c, -S or -E; two different ones contradict each other. */
static int
set_mode(
	struct ccd_options *options,
	enum ccd_mode mode,
	struct zc_diag *diag)
{
	/* A mode already chosen can only be chosen again. */
	if (options->mode != CCD_MODE_LINK && options->mode != mode) {
		zc_error(diag, NULL, "-c, -S and -E cannot be used together");
		return -1;
	}
	options->mode = mode;

	/* Succeeded: the mode is set. */
	return 0;
}

/* Reads the value of --target: a CPU name, or a triple whose first part is the CPU. */
static int
parse_target(
	struct ccd_options *options,
	const char *value,
	struct zc_diag *diag)
{
	char name[32];
	const struct zc_target *target;
	const char *dash;
	size_t length;

	/* The CPU is what comes before the first '-' of a triple such as x86_64-unknown-zedbsd. */
	dash = strchr(value, '-');
	length = strlen(value);
	if (dash != NULL)
		length = (size_t)(dash - value);
	if (length >= sizeof(name)) {
		zc_error(diag, NULL, "unknown target `%s'", value);
		return -1;
	}
	memcpy(name, value, length);
	name[length] = '\0';

	/* Looks the CPU up. */
	target = zc_target_find(name);
	if (target == NULL) {
		zc_error(diag, NULL, "unknown target `%s'", value);
		return -1;
	}
	options->target = target;

	/* Succeeded: the target is chosen. */
	return 0;
}

/* Reads a word that starts with -O: the level follows in the word, or in the next word when that is one level letter; a lone -O is -O1. */
static int
parse_optimize_word(
	struct ccd_options *options,
	int argc,
	char **argv,
	int *index,
	struct zc_diag *diag)
{
	const char *word;
	const char *next;
	const char *known;
	size_t next_length;
	int status;

	/* The level written after the letter, as in -O2. */
	word = argv[*index];
	if (word[2] != '\0') {
		status = parse_optimize(options, word + 2, diag);
		return status;
	}

	/* A lone -O may be followed by its level as a separate word, but only a one-letter level: any other word is an operand. */
	if (*index + 1 < argc) {
		next = argv[*index + 1];
		next_length = strlen(next);
		if (next_length == 1) {
			known = strchr("0123sz", next[0]);
			if (known != NULL) {
				*index = *index + 1;
				status = parse_optimize(options, next, diag);
				return status;
			}
		}
	}

	/* A lone -O asks for the one level there is. */
	options->optimize = 1;

	/* Succeeded: the level is set. */
	return 0;
}

/* Reads a word that starts with -B: -B dynamic and -B static choose the link, the others (-Bsymbolic) belong to the linker. */
static int
parse_link_kind_word(
	struct ccd_options *options,
	int argc,
	char **argv,
	int *index,
	struct zc_diag *diag)
{
	const char *word;
	const char *value;
	int separate;
	int is_dynamic;
	int is_static;

	/* The words -Bdynamic, -Bstatic and the separate form -B dynamic. */
	word = argv[*index];
	value = word + 2;
	separate = 0;
	if (value[0] == '\0') {
		if (*index + 1 >= argc) {
			zc_error(diag, NULL, "option -B needs an argument");
			return -1;
		}
		*index = *index + 1;
		value = argv[*index];
		separate = 1;
	}
	is_dynamic = strcmp(value, "dynamic");
	is_static = strcmp(value, "static");
	if (separate != 0 && is_dynamic != 0 && is_static != 0) {
		zc_error(diag, NULL, "-B takes dynamic or static, not `%s'", value);
		return -1;
	}
	if (is_dynamic == 0) {
		options->link_kind = CCD_LINK_DYNAMIC;
		return 0;
	}
	if (is_static == 0) {
		options->link_kind = CCD_LINK_STATIC;
		return 0;
	}

	/* Any other -B word is one of the linker's own (-Bsymbolic-functions). */
	add_operand(options, CCD_OPERAND_LINKER_ARGUMENT, word, CCD_LANG_BY_SUFFIX);

	/* Succeeded: passed on to the linker. */
	return 0;
}

/* Reads a word that starts with -m: -mabi= is kept for the check at the end, -m32 and -msoft-float are refused, the others are accepted. */
static int
parse_machine_word(
	struct parse_state *state,
	const char *word,
	struct zc_diag *diag)
{
	const char **abi;
	int matched;
	int is_m32;
	int is_soft_float;

	/* The ABI is compared with the target's once the target is known. */
	matched = has_prefix(word, "-mabi=");
	if (matched != 0) {
		abi = zc_vec_push(&state->abis);
		*abi = word + 6;
		return 0;
	}

	/* The targets of the tools are all 64-bit with hardware floating point. */
	is_m32 = strcmp(word, "-m32");
	is_soft_float = strcmp(word, "-msoft-float");
	if (is_m32 == 0 || is_soft_float == 0) {
		zc_error(diag, NULL, "`%s' is not supported: the target is 64 bit with hardware floating point", word);
		return -1;
	}

	/* The machine options that change nothing. */
	matched = accepted_and_ignored(word);
	if (matched != 0)
		return 0;

	/* Any other -m option is unknown. */
	zc_error(diag, NULL, "unknown option `%s'", word);
	return -1;
}

/* Checks the -mabi= values against the target's ABI: lp64d on riscv64, lp64 on arm64, none on x86_64. */
static void
check_abis(
	const struct ccd_options *options,
	const struct parse_state *state,
	struct zc_diag *diag)
{
	const struct zc_target *target;
	const char *abi;
	const char *expected;
	size_t index;

	/* The target of the command line, or the one this tool runs on. */
	target = options->target;
	if (target == NULL)
		target = zc_target_default();

	/* The ABI the target has, if the option exists for it. */
	expected = NULL;
	if (target != NULL && target->arch == ZC_ARCH_ARM64)
		expected = "lp64";
	if (target != NULL && target->arch == ZC_ARCH_RISCV64)
		expected = "lp64d";

	/* Each -mabi= must name that ABI. */
	for (index = 0; index < state->abis.count; index++) {
		abi = *(const char *const *)zc_vec_at(&state->abis, index);
		if (expected != NULL && strcmp(abi, expected) == 0)
			continue;
		zc_error(diag, NULL, "-mabi=%s is not the ABI of the target", abi);
	}
}

/* Reads SOURCE_DATE_EPOCH into the options; 0 when it is unset or good, -1 when it is not a number of seconds. */
static int
read_source_epoch(
	struct ccd_options *options)
{
	const char *text;
	long value;
	long digit;
	size_t index;

	/* An unset variable asks for nothing; an empty one is not a number. */
	text = getenv("SOURCE_DATE_EPOCH");
	if (text == NULL)
		return 0;
	if (text[0] == '\0')
		return -1;

	/* Only decimal digits, and a value that fits a long. */
	value = 0;
	for (index = 0; text[index] != '\0'; index++) {
		if (text[index] < '0' || text[index] > '9')
			return -1;
		digit = text[index] - '0';
		if (value > (LONG_MAX - digit) / 10)
			return -1;
		value = value * 10 + digit;
	}
	options->has_source_epoch = 1;
	options->source_epoch = value;

	/* Succeeded: the epoch is taken. */
	return 0;
}

/* Tells whether word starts with prefix: 1 or 0. */
static int
has_prefix(
	const char *word,
	const char *prefix)
{
	size_t length;
	int comparison;

	/* Compares the first length bytes. */
	length = strlen(prefix);
	comparison = strncmp(word, prefix, length);
	if (comparison == 0)
		return 1;

	/* A different start. */
	return 0;
}
