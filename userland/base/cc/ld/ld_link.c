/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The linker's options and the order of the link's stages.
 *
 * The stages run in a fixed order; the errors of one stage are all
 * collected before the link stops, and no output file is made after an
 * error.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "ld/ld.h"

static int lk_stage_failed(const struct lk_ctx *ctx);
static int parse_z_word(struct lk_options *options, const char *word, struct zc_diag *diag);
static int parse_value_word(char **words, size_t count, size_t *index, const char *long_name, const char *short_name, const char **value, struct zc_diag *diag);
static int is_option_name(const char *word, const char *name);
static int is_segment_address_word(const char *word);
static int is_unused_switch(const char *word);
static int parse_gc_word(struct lk_options *options, const char *word);
static int parse_state_word(struct zc_vec *inputs, const char *word);
static int parse_level_word(char **words, size_t count, size_t *index, struct zc_diag *diag);
static int is_number(const char *text);
static char *join_runpath(const char *old_path, const char *new_path);
static int parse_stack_size(const char *text, uint64_t *size);
static int parse_page_size(const char *text, uint64_t *size);

/* The largest stack the kernel's loader accepts for a program: 1 MiB. */
#define LK_STACK_SIZE_MAX	0x100000U

/*
 * Sets every option to its default for target (not NULL).
 */
void
lk_options_init(
	struct lk_options *options,
	const struct zc_target *target)
{
	/* Starts with every switch off and every string absent. */
	memset(options, 0, sizeof(*options));

	/* A position-independent executable that names the target's run-time loader, entered at _start. */
	options->target = target;
	options->kind = LK_OUTPUT_PIE;
	options->output = "a.out";
	options->interpreter = target->dynamic_linker;
	options->entry = "_start";

	/* The stack the program gets when the file does not ask for another: 1 MiB. */
	options->stack_size = 0x100000U;

	/* The files of names to export are read by the link. */
	zc_vec_init(&options->export_dynamic_lists, sizeof(const char *));

	/* The names the command line references as undefined. */
	zc_vec_init(&options->undefined_names, sizeof(const char *));

	/* The symbol names whose undefined references are redirected by --wrap. */
	zc_vec_init(&options->wrap_names, sizeof(const char *));
}

/*
 * Frees what lk_options_parse_word allocated for the options (the lists of --export-dynamic-symbol-list files, of -u names and of --wrap names, and the joined -rpath directories).
 */
void
lk_options_free(
	struct lk_options *options)
{
	/* The file names, the -u names and the --wrap names themselves belong to the command line. */
	zc_vec_free(&options->export_dynamic_lists);
	zc_vec_free(&options->undefined_names);
	zc_vec_free(&options->wrap_names);

	/* The joined directories are the options' own, so the pointer to them ends too. */
	if (options->joined_runpath != NULL) {
		free(options->joined_runpath);
		options->joined_runpath = NULL;
		options->runpath = NULL;
	}
}

/*
 * Reads one linker option at words[*index], with its argument word, and advances *index past what it read.
 */
int
lk_options_parse_word(
	struct lk_options *options,
	struct zc_vec *inputs,
	char **words,
	size_t count,
	size_t *index,
	struct zc_diag *diag)
{
	struct lk_input *marker;
	const char **list_slot;
	const char *word;
	const char *value;
	char *joined;
	size_t position;
	int matched;
	int status;
	int differs;
	int whole_start;
	int whole_end;
	int group_start;
	int group_end;
	int address_word;

	/* The word under examination. */
	position = *index;
	word = words[position];

	/* -z keyword, in two words or one. */
	if (strcmp(word, "-z") == 0) {
		if (position + 1 >= count) {
			zc_error(diag, NULL, "option -z needs a keyword");
			return -1;
		}
		status = parse_z_word(options, words[position + 1], diag);
		if (status != 0)
			return -1;
		*index = position + 2;
		return 0;
	}
	if (strncmp(word, "-z", 2) == 0 && word[2] != '\0') {
		status = parse_z_word(options, word + 2, diag);
		if (status != 0)
			return -1;
		*index = position + 1;
		return 0;
	}

	/* The run-time loader's path. */
	matched = parse_value_word(words, count, &position, "-dynamic-linker", NULL, &value, diag);
	if (matched < 0)
		return -1;
	if (matched > 0) {
		options->interpreter = value;
		*index = position;
		return 0;
	}

	/* The name a shared object is known by. */
	matched = parse_value_word(words, count, &position, "-soname", "-h", &value, diag);
	if (matched < 0)
		return -1;
	if (matched > 0) {
		options->soname = value;
		*index = position;
		return 0;
	}

	/* The directories searched for shared objects at run time; further ones join the first with a colon. */
	matched = parse_value_word(words, count, &position, "-rpath", "-R", &value, diag);
	if (matched < 0)
		return -1;
	if (matched == 0 && word[0] == '-' && word[1] == 'R') {
		/* The short name may have its directory right behind it. */
		value = word + 2;
		position++;
		matched = 1;
	}

	/* Keeps the directory. */
	if (matched > 0) {
		if (options->runpath == NULL) {
			options->runpath = value;
		} else {
			/* The new string is made of the old one, which goes when it was made here too. */
			joined = join_runpath(options->runpath, value);
			free(options->joined_runpath);
			options->joined_runpath = joined;
			options->runpath = joined;
		}
		*index = position;
		return 0;
	}

	/* A directory for finding the shared objects the inputs name: not needed, the run-time loader finds them. */
	matched = parse_value_word(words, count, &position, "-rpath-link", NULL, &value, diag);
	if (matched < 0)
		return -1;
	if (matched > 0) {
		*index = position;
		return 0;
	}

	/* Only the one kind of hash table is made, so a choice of the style is accepted and ignored once it names one. */
	matched = parse_value_word(words, count, &position, "-hash-style", NULL, &value, diag);
	if (matched < 0)
		return -1;
	if (matched > 0) {
		differs = strcmp(value, "sysv");
		if (differs != 0)
			differs = strcmp(value, "gnu");
		if (differs != 0)
			differs = strcmp(value, "both");
		if (differs != 0) {
			zc_error(diag, NULL, "--hash-style: `%s' is not sysv, gnu or both", value);
			return -1;
		}
		*index = position;
		return 0;
	}

	/* Whether the sections nothing reaches are left out, and reported. */
	matched = parse_gc_word(options, word);
	if (matched != 0) {
		*index = position + 1;
		return 0;
	}

	/* Switches that change nothing in the output. */
	matched = is_unused_switch(word);
	if (matched != 0) {
		*index = position + 1;
		return 0;
	}

	/* The level of the output's optimization: the output has one form, so every level is accepted and changes nothing. */
	matched = parse_level_word(words, count, &position, diag);
	if (matched < 0)
		return -1;
	if (matched > 0) {
		*index = position;
		return 0;
	}

	/* Whether the shared objects that follow are allowed and recorded only when they are used, and the keeping of these choices and of the one for archives. */
	matched = parse_state_word(inputs, word);
	if (matched > 0) {
		*index = position + 1;
		return 0;
	}

	/* A shared object, too, has to have a definition for every name it uses. */
	matched = is_option_name(word, "no-undefined");
	if (matched != 0) {
		options->no_undefined = 1;
		*index = position + 1;
		return 0;
	}

	/* Whether an explicit global name in a version script must be defined; the last of the two wins. */
	matched = is_option_name(word, "no-undefined-version");
	if (matched != 0) {
		options->no_undefined_version = 1;
		*index = position + 1;
		return 0;
	}
	matched = is_option_name(word, "undefined-version");
	if (matched != 0) {
		options->no_undefined_version = 0;
		*index = position + 1;
		return 0;
	}

	/* The warnings of the link stop it, or do not. */
	matched = is_option_name(word, "fatal-warnings");
	if (matched != 0) {
		options->fatal_warnings = 1;
		*index = position + 1;
		return 0;
	}
	matched = is_option_name(word, "no-fatal-warnings");
	if (matched != 0) {
		options->fatal_warnings = 0;
		*index = position + 1;
		return 0;
	}

	/* The file of the names a shared object exports; only one is allowed. */
	matched = parse_value_word(words, count, &position, "-version-script", NULL, &value, diag);
	if (matched < 0)
		return -1;
	if (matched > 0) {
		if (options->version_script != NULL) {
			zc_error(diag, NULL, "--version-script given twice");
			return -1;
		}
		options->version_script = value;
		*index = position;
		return 0;
	}

	/* The version line, which the caller writes. */
	if (strcmp(word, "-v") == 0) {
		options->verbose = 1;
		*index = position + 1;
		return 0;
	}

	/* Identical functions are never merged, so every mode of the choice is accepted and ignored. */
	if (strcmp(word, "--icf=none") == 0 || strcmp(word, "--icf=safe") == 0 || strcmp(word, "--icf=all") == 0) {
		*index = position + 1;
		return 0;
	}

	/* The output is one relocatable object made of the inputs. */
	if (strcmp(word, "-r") == 0 || strcmp(word, "--relocatable") == 0) {
		options->kind = LK_OUTPUT_RELOCATABLE;
		*index = position + 1;
		return 0;
	}

	/* The archives after the marker are read whole, or as needed again: the markers keep their place among the inputs. */
	whole_start = is_option_name(word, "whole-archive");
	whole_end = is_option_name(word, "no-whole-archive");
	if (whole_start != 0 || whole_end != 0) {
		marker = zc_vec_push(inputs);
		marker->whole_archive_start = whole_start;
		marker->whole_archive_end = whole_end;
		*index = position + 1;
		return 0;
	}

	/* A file of names (globs) an executable also exports; any number of files. */
	matched = parse_value_word(words, count, &position, "-export-dynamic-symbol-list", NULL, &value, diag);
	if (matched < 0)
		return -1;
	if (matched > 0) {
		list_slot = zc_vec_push(&options->export_dynamic_lists);
		*list_slot = value;
		*index = position;
		return 0;
	}

	/* The file the map of the output is written to. */
	matched = parse_value_word(words, count, &position, "-Map", NULL, &value, diag);
	if (matched < 0)
		return -1;
	if (matched > 0) {
		options->map_file = value;
		*index = position;
		return 0;
	}

	/* Keeps every load from the GOT as it is. */
	matched = is_option_name(word, "no-relax");
	if (matched != 0) {
		options->no_relax = 1;
		*index = position + 1;
		return 0;
	}

	/* Exports the executable's own symbols. */
	matched = is_option_name(word, "export-dynamic");
	if (matched == 0) {
		/* The short name of the same. */
		differs = strcmp(word, "-E");
		if (differs == 0)
			matched = 1;
	}

	/* Either name exports them. */
	if (matched != 0) {
		options->export_dynamic = 1;
		*index = position + 1;
		return 0;
	}

	/* A shared object's symbols bind to themselves. */
	matched = is_option_name(word, "Bsymbolic-functions");
	if (matched != 0) {
		options->symbolic_functions = 1;
		*index = position + 1;
		return 0;
	}
	matched = is_option_name(word, "Bsymbolic");
	if (matched != 0) {
		options->symbolic = 1;
		*index = position + 1;
		return 0;
	}

	/* Takes back an earlier --export-dynamic; the last of the two words decides. */
	matched = is_option_name(word, "no-export-dynamic");
	if (matched != 0) {
		options->export_dynamic = 0;
		*index = position + 1;
		return 0;
	}

	/* The markers of a group of archives, by name or as -( and -), are accepted and make an input without a file. */
	group_start = is_option_name(word, "start-group");
	if (group_start == 0) {
		/* The short name, which has one hyphen only. */
		differs = strcmp(word, "-(");
		if (differs == 0)
			group_start = 1;
	}

	/* The marker of the end, in the same two forms. */
	group_end = is_option_name(word, "end-group");
	if (group_end == 0) {
		/* The short name, which has one hyphen only. */
		differs = strcmp(word, "-)");
		if (differs == 0)
			group_end = 1;
	}

	/* Either marker takes a place among the inputs. */
	if (group_start != 0 || group_end != 0) {
		marker = zc_vec_push(inputs);
		marker->group_start = group_start;
		marker->group_end = group_end;
		*index = position + 1;
		return 0;
	}

	/* A -l or a -L, or the long name of one, that comes here has no value: the program and the driver take it with its value before this. */
	differs = strcmp(word, "-l");
	if (differs != 0)
		differs = strcmp(word, "-L");
	if (differs != 0)
		differs = strcmp(word, "--library");
	if (differs != 0)
		differs = strcmp(word, "--library-path");
	if (differs == 0) {
		zc_error(diag, NULL, "option `%s' needs a value", word);
		return -1;
	}

	/* The entry symbol, which an archive member may define. */
	matched = parse_value_word(words, count, &position, "-entry", "-e", &value, diag);
	if (matched < 0)
		return -1;
	if (matched > 0) {
		options->entry = value;
		options->entry_given = 1;
		*index = position;
		return 0;
	}

	/* A name referenced as if an input left it undefined. */
	matched = parse_value_word(words, count, &position, "-undefined", "-u", &value, diag);
	if (matched < 0)
		return -1;
	if (matched == 0 && word[0] == '-' && word[1] == 'u' && word[2] != '\0') {
		/* The short name may have its symbol right behind it, unless the word is another long option. */
		differs = strncmp(word, "-unique", 7);
		if (differs != 0)
			differs = strncmp(word, "-undefined-version", 18);
		if (differs != 0)
			differs = strncmp(word, "-unresolved-symbols", 19);
		if (differs != 0 && strchr(word, '=') == NULL) {
			value = word + 2;
			position++;
			matched = 1;
		}
	}

	/* Keeps the name; the link references it. */
	if (matched > 0) {
		list_slot = zc_vec_push(&options->undefined_names);
		*list_slot = value;
		*index = position;
		return 0;
	}

	/* Redirects undefined references to a symbol through __wrap_name and __real_name. */
	matched = parse_value_word(words, count, &position, "-wrap", NULL, &value, diag);
	if (matched < 0)
		return -1;
	if (matched > 0) {
		if (value[0] == '\0') {
			zc_error(diag, NULL, "option `--wrap' needs a symbol name");
			return -1;
		}
		list_slot = zc_vec_push(&options->wrap_names);
		*list_slot = value;
		*index = position;
		return 0;
	}

	/* The default library directory is not searched. */
	matched = is_option_name(word, "nostdlib");
	if (matched != 0) {
		options->no_standard_directories = 1;
		*index = position + 1;
		return 0;
	}

	/* The linker script, which lays a static executable out. */
	matched = parse_value_word(words, count, &position, "-script", "-T", &value, diag);
	if (matched < 0)
		return -1;
	if (matched == 0 && word[0] == '-' && word[1] == 'T' && word[2] != '\0') {
		/* The words that set the address of one section are not made use of; any other names a script right behind -T. */
		address_word = is_segment_address_word(word);
		if (address_word != 0) {
			zc_error(diag, NULL, "the linker option `%s' is not supported; set the address in a linker script", word);
			return -1;
		}
		value = word + 2;
		position++;
		matched = 1;
	}

	/* One script lays the whole output out. */
	if (matched > 0) {
		if (options->script_file != NULL) {
			zc_error(diag, NULL, "more than one linker script");
			return -1;
		}
		options->script_file = value;
		*index = position;
		return 0;
	}

	/* Anything else is not an option the linker has. */
	zc_error(diag, NULL, "unknown linker option `%s'", word);
	return -1;
}

/*
 * Links the inputs and writes options->output with mode 0755.
 */
int
lk_link(
	const struct lk_options *options,
	const struct lk_input *inputs,
	size_t count,
	struct zc_diag *diag)
{
	struct lk_ctx ctx;
	struct lk_version_script script;
	unsigned long errors_before;
	int warnings_were_errors;
	int script_loaded;
	int stage_failed;
	int status;

	/* A stack larger than the kernel's loader accepts would make a program that cannot start. */
	errors_before = diag->error_count;
	if (options->stack_size > LK_STACK_SIZE_MAX) {
		zc_error(diag, NULL, "the stack size 0x%lx is above the limit 0x%lx", (unsigned long)options->stack_size, (unsigned long)LK_STACK_SIZE_MAX);
		return -1;
	}

	/* A relocatable output has no addresses to map; the option is refused rather than ignored. */
	if (options->kind == LK_OUTPUT_RELOCATABLE && options->map_file != NULL) {
		zc_error(diag, NULL, "the option -Map cannot be used with -r");
		return -1;
	}

	/* Under --fatal-warnings a warning counts as an error until the link ends; the caller's own choice for the sink comes back then. */
	warnings_were_errors = diag->warnings_are_errors;
	if (options->fatal_warnings != 0)
		diag->warnings_are_errors = 1;

	/* Starts the link. */
	script_loaded = 0;
	status = lk_ctx_init(&ctx, options, diag);
	if (status != 0)
		goto finish;

	/* Reads the inputs and resolves the names; an error stops the link after the stage that found it, so that all its errors are shown. */
	status = lk_load_inputs(&ctx, inputs, count);
	stage_failed = lk_stage_failed(&ctx);
	if (status != 0 || stage_failed != 0)
		goto finish;
	status = lk_resolve_archives(&ctx);
	stage_failed = lk_stage_failed(&ctx);
	if (status != 0 || stage_failed != 0)
		goto finish;

	/* A riscv64 output has the floating ABI of its inputs, which must all have the same one. */
	if (ctx.target->arch == ZC_ARCH_RISCV64) {
		status = lk_riscv_settle_float_abi(&ctx);
		if (status != 0)
			goto finish;
	}

	/* A relocatable output joins the inputs and stops: nothing is laid out, and names no input defines stay undefined. */
	if (options->kind == LK_OUTPUT_RELOCATABLE) {
		status = lk_write_relocatable(&ctx);
		goto finish;
	}

	/* Allocates the common symbols and defines what the inputs refer to and no input defines. */
	status = lk_symbols_finish(&ctx);
	stage_failed = lk_stage_failed(&ctx);
	if (status != 0 || stage_failed != 0)
		goto finish;

	/* Drops the shared objects named under --as-needed that no object uses; the scan below asks how the names they define are bound. */
	lk_symbols_settle_needed(&ctx);

	/* Reads the files of names to export and the version script, and for a shared object decides which names it keeps out of the dynamic symbol table; this comes before the scan, which asks whether a symbol can be replaced at run time. */
	status = lk_export_lists_load(&ctx);
	if (status != 0)
		goto finish;
	if (options->version_script != NULL) {
		script_loaded = 1;
		status = lk_version_load(options->version_script, &script, diag);
		if (status != 0)
			goto finish;
		if (options->kind == LK_OUTPUT_SHARED) {
			status = lk_version_apply(&ctx, &script);
			if (status != 0)
				goto finish;
		}
	}

	/* Puts the sections in order, and finds what the relocations need. */
	status = lk_assign_sections(&ctx);
	stage_failed = lk_stage_failed(&ctx);
	if (status != 0 || stage_failed != 0)
		goto finish;
	status = lk_scan_relocations(&ctx);
	stage_failed = lk_stage_failed(&ctx);
	if (status != 0 || stage_failed != 0)
		goto finish;
	status = lk_symbols_check_undefined(&ctx);
	stage_failed = lk_stage_failed(&ctx);
	if (status != 0 || stage_failed != 0)
		goto finish;

	/* Sizes the tables the output builds itself. */
	lk_got_prepare(&ctx);
	stage_failed = lk_stage_failed(&ctx);
	if (stage_failed != 0)
		goto finish;
	if (options->kind != LK_OUTPUT_EXEC) {
		status = lk_dynamic_prepare(&ctx);
		stage_failed = lk_stage_failed(&ctx);
		if (status != 0 || stage_failed != 0)
			goto finish;
	}

	/* Lays the output out and makes its image. */
	status = lk_layout(&ctx);
	stage_failed = lk_stage_failed(&ctx);
	if (status != 0 || stage_failed != 0)
		goto finish;
	status = lk_image_prepare(&ctx);
	stage_failed = lk_stage_failed(&ctx);
	if (status != 0 || stage_failed != 0)
		goto finish;

	/* Applies the relocations, then fills the GOT (and, for a dynamic output, the dynamic sections). */
	status = lk_apply_relocations(&ctx);
	stage_failed = lk_stage_failed(&ctx);
	if (status != 0 || stage_failed != 0)
		goto finish;
	if (options->kind == LK_OUTPUT_EXEC) {
		lk_got_fill_static(&ctx);
	} else {
		status = lk_dynamic_finish(&ctx);
		stage_failed = lk_stage_failed(&ctx);
		if (status != 0 || stage_failed != 0)
			goto finish;
	}

	/* Writes the file, and the map of it when one was asked for. */
	status = lk_write_output(&ctx);
	if (status == 0 && options->map_file != NULL)
		status = lk_write_map(&ctx);

finish:
	/* Frees the link, whether it worked or not. */
	if (script_loaded != 0)
		lk_version_free(&script);
	lk_ctx_free(&ctx);
	diag->warnings_are_errors = warnings_were_errors;

	/* The link failed when it reported an error. */
	if (status != 0 || diag->error_count != errors_before)
		return -1;

	/* Succeeded: the output file is written. */
	return 0;
}

/* Tells whether the link has reported an error since it began: 1 or 0. */
static int
lk_stage_failed(
	const struct lk_ctx *ctx)
{
	/* Errors counted when the link began are not this link's. */
	if (ctx->diag->error_count > ctx->errors_at_start)
		return 1;

	/* No new error. */
	return 0;
}

/* One -z keyword. */
static int
parse_z_word(
	struct lk_options *options,
	const char *word,
	struct zc_diag *diag)
{
	static const char *const kept[] = {
		"now", "relro", "separate-code", "noexecstack", "combreloc", "text", "common-page-size=4096"
	};
	uint64_t size;
	size_t index;
	int differs;
	int status;

	/*
	 * Keywords that name what the linker does anyway: immediate binding,
	 * protection of relocated data, code on pages of its own, a stack that
	 * cannot execute, the dynamic relocations in one table, no relocation
	 * of a read-only segment and pages of 4096 bytes.
	 */
	for (index = 0; index < sizeof(kept) / sizeof(kept[0]); index++) {
		differs = strcmp(word, kept[index]);
		if (differs == 0)
			return 0;
	}

	/* Whether a shared object may leave a name to the run-time loader that no input defines; the last of the two words decides. */
	if (strcmp(word, "defs") == 0) {
		options->no_undefined = 1;
		return 0;
	}
	if (strcmp(word, "undefs") == 0) {
		options->no_undefined = 0;
		return 0;
	}

	/* The stack size. */
	if (strncmp(word, "stack-size=", 11) == 0) {
		status = parse_stack_size(word + 11, &size);
		if (status != 0) {
			zc_error(diag, NULL, "-z stack-size: `%s' is not a number from 1 to %lu", word + 11, (unsigned long)LK_STACK_SIZE_MAX);
			return -1;
		}
		options->stack_size = size;
		return 0;
	}

	/* The size of a page of the output is the target's; another size cannot be made. */
	if (strncmp(word, "max-page-size=", 14) == 0) {
		status = parse_page_size(word + 14, &size);
		if (status != 0) {
			zc_error(diag, NULL, "-z max-page-size: `%s' is not a number", word + 14);
			return -1;
		}
		if (size != options->target->page_size) {
			zc_error(diag, NULL, "-z max-page-size must be %lu on this target", (unsigned long)options->target->page_size);
			return -1;
		}
		return 0;
	}

	/* A keyword the linker does not have. */
	zc_error(diag, NULL, "unknown -z keyword `%s'", word);
	return -1;
}

/* Matches "-long=v", "-long v", the same with two hyphens, and "-x v": returns 1 and the value (advancing *index) when the word is this option, 0 when it is not, -1 when its value is missing. */
static int
parse_value_word(
	char **words,
	size_t count,
	size_t *index,
	const char *long_name,
	const char *short_name,
	const char **value,
	struct zc_diag *diag)
{
	const char *word;
	const char *name;
	size_t length;
	int round;

	/* Tries the long name, which one hyphen or two may begin, then the short name. */
	word = words[*index];
	if (word[0] == '-' && word[1] == '-')
		word++;
	for (round = 0; round < 2; round++) {
		name = long_name;
		if (round == 1) {
			word = words[*index];
			name = short_name;
		}
		if (name == NULL)
			continue;
		length = strlen(name);
		if (strncmp(word, name, length) != 0)
			continue;

		/* The value of a long name may follow an equals sign in the same word; after a short name the sign is part of the value. */
		if (round == 0 && word[length] == '=') {
			*value = word + length + 1;
			*index += 1;
			return 1;
		}

		/* The value is the next word. */
		if (word[length] == '\0') {
			if (*index + 1 >= count) {
				zc_error(diag, NULL, "option `%s' needs a value", words[*index]);
				return -1;
			}
			*value = words[*index + 1];
			*index += 2;
			return 1;
		}
	}

	/* The word is another option. */
	return 0;
}

/* Tells whether a word is an option by its long name, after one dash or two: 1 or 0. */
static int
is_option_name(
	const char *word,
	const char *name)
{
	/* One dash is needed. */
	if (word[0] != '-')
		return 0;

	/* The name follows it, or follows a second one. */
	if (strcmp(word + 1, name) == 0)
		return 1;
	if (word[1] == '-' && strcmp(word + 2, name) == 0)
		return 1;

	/* The word is another option. */
	return 0;
}

/* Tells whether a word sets the address of one section: 1 or 0. */
static int
is_segment_address_word(
	const char *word)
{
	static const char *const prefixes[] = { "-Ttext", "-Tdata", "-Tbss", "-Trodata-segment", "-Tldata-segment" };
	size_t index;
	size_t length;
	int differs;

	/* Each of them may have its address in the same word. */
	for (index = 0; index < ZC_COUNTOF(prefixes); index++) {
		length = strlen(prefixes[index]);
		differs = strncmp(word, prefixes[index], length);
		if (differs == 0)
			return 1;
	}

	/* Another word. */
	return 0;
}

/* Tells whether a word is a switch, after one dash or two, that asks for nothing the output would be different without: 1 or 0. */
static int
is_unused_switch(
	const char *word)
{
	static const char *const names[] = {
		"build-id=none", "allow-shlib-undefined",
		"enable-new-dtags", "sort-common", "eh-frame-hdr", "no-copy-dt-needed-entries",
		"demangle", "no-keep-memory", "compress-debug-sections=none", "warn-common"
	};
	size_t index;
	int matched;

	/* Each name the linker takes without acting on it. */
	for (index = 0; index < sizeof(names) / sizeof(names[0]); index++) {
		matched = is_option_name(word, names[index]);
		if (matched != 0)
			return 1;
	}

	/* The word is another option. */
	return 0;
}

/* Reads --gc-sections, --no-gc-sections and --print-gc-sections, the last of the first two deciding: 1, or 0 when the word is another option. */
static int
parse_gc_word(
	struct lk_options *options,
	const char *word)
{
	int collect;
	int keep;
	int print;

	/* The three words, after one dash or two. */
	collect = is_option_name(word, "gc-sections");
	keep = is_option_name(word, "no-gc-sections");
	print = is_option_name(word, "print-gc-sections");
	if (collect != 0)
		options->gc_sections = 1;
	else if (keep != 0)
		options->gc_sections = 0;
	else if (print != 0)
		options->print_gc_sections = 1;
	else
		return 0;

	/* Succeeded: the word is taken. */
	return 1;
}

/* Reads --as-needed, --no-as-needed, -Bstatic, -Bdynamic, --push-state and --pop-state, each of which leaves a marker at its place among the inputs: 1, or 0 when the word is another option. */
static int
parse_state_word(
	struct zc_vec *inputs,
	const char *word)
{
	struct lk_input *marker;
	int as_needed_start;
	int as_needed_end;
	int archives_only_start;
	int archives_only_end;
	int state_push;
	int state_pop;

	/* The words that stand alone. */
	as_needed_start = is_option_name(word, "as-needed");
	as_needed_end = is_option_name(word, "no-as-needed");
	state_push = is_option_name(word, "push-state");
	state_pop = is_option_name(word, "pop-state");

	/* The choice between static and shared libraries has three names on each side. */
	archives_only_start = is_option_name(word, "Bstatic");
	if (archives_only_start == 0)
		archives_only_start = is_option_name(word, "dn");
	if (archives_only_start == 0)
		archives_only_start = is_option_name(word, "non_shared");
	archives_only_end = is_option_name(word, "Bdynamic");
	if (archives_only_end == 0)
		archives_only_end = is_option_name(word, "dy");
	if (archives_only_end == 0)
		archives_only_end = is_option_name(word, "call_shared");

	/* None of them. */
	if (as_needed_start == 0 && as_needed_end == 0 && archives_only_start == 0 && archives_only_end == 0 &&
	    state_push == 0 && state_pop == 0)
		return 0;

	/* The marker, an input without a file. */
	marker = zc_vec_push(inputs);
	marker->as_needed_start = as_needed_start;
	marker->as_needed_end = as_needed_end;
	marker->archives_only_start = archives_only_start;
	marker->archives_only_end = archives_only_end;
	marker->state_push = state_push;
	marker->state_pop = state_pop;

	/* The word was one of them. */
	return 1;
}

/* Matches "-O1" and "-O 1": returns 1 (advancing *index) when the word is this option, 0 when it is not, -1 after a diagnostic when the level is not a number. */
static int
parse_level_word(
	char **words,
	size_t count,
	size_t *index,
	struct zc_diag *diag)
{
	const char *level;
	size_t used;
	int number;

	/* The word starts with -O. */
	if (strncmp(words[*index], "-O", 2) != 0)
		return 0;

	/* The level is attached, or is the next word. */
	level = words[*index] + 2;
	used = 1;
	if (*level == '\0' && *index + 1 < count) {
		level = words[*index + 1];
		used = 2;
	}

	/* A word such as -Os asks for something the linker does not know. */
	number = is_number(level);
	if (number == 0) {
		zc_error(diag, NULL, "option -O needs a number, not `%s'", level);
		return -1;
	}

	/* Succeeded: the level is read, and has no effect. */
	*index += used;
	return 1;
}

/* Tells whether a text is one or more decimal digits: 1 or 0. */
static int
is_number(
	const char *text)
{
	const char *cursor;

	/* No digit is no number. */
	if (*text == '\0')
		return 0;

	/* Every character is a digit. */
	for (cursor = text; *cursor != '\0'; cursor++) {
		if (*cursor < '0' || *cursor > '9')
			return 0;
	}

	/* The text is a number. */
	return 1;
}

/* "a" + "b" -> "a:b". */
static char *
join_runpath(
	const char *old_path,
	const char *new_path)
{
	char *joined;
	size_t old_length;
	size_t new_length;

	/* Makes room for both, a colon and the end. */
	old_length = strlen(old_path);
	new_length = strlen(new_path);
	joined = zc_xmalloc(old_length + 1U + new_length + 1U);

	/* The two lists, in the order given. */
	memcpy(joined, old_path, old_length);
	joined[old_length] = ':';
	memcpy(joined + old_length + 1U, new_path, new_length);
	joined[old_length + 1U + new_length] = '\0';

	/* Succeeded: the new string, which the options keep. */
	return joined;
}

/* Decimal or 0x hex, > 0 and at most 1 MiB, the kernel's EXEC_STACK_HARD_MAX. */
static int
parse_stack_size(
	const char *text,
	uint64_t *size)
{
	const char *cursor;
	uint64_t value;
	unsigned base;
	unsigned digit;

	/* A leading 0x selects hexadecimal. */
	cursor = text;
	base = 10;
	if (cursor[0] == '0' && (cursor[1] == 'x' || cursor[1] == 'X')) {
		base = 16;
		cursor += 2;
	}

	/* At least one digit is needed. */
	if (*cursor == '\0')
		return -1;

	/* Reads the digits; a value above the limit stops the read, so no digit string overflows. */
	value = 0;
	for (; *cursor != '\0'; cursor++) {
		if (*cursor >= '0' && *cursor <= '9')
			digit = (unsigned)(*cursor - '0');
		else if (base == 16 && *cursor >= 'a' && *cursor <= 'f')
			digit = (unsigned)(*cursor - 'a') + 10U;
		else if (base == 16 && *cursor >= 'A' && *cursor <= 'F')
			digit = (unsigned)(*cursor - 'A') + 10U;
		else
			return -1;
		value = value * base + digit;
		if (value > LK_STACK_SIZE_MAX)
			return -1;
	}

	/* A stack of no bytes is no stack request. */
	if (value == 0)
		return -1;

	/* Succeeded: the size. */
	*size = value;
	return 0;
}

/* Decimal or 0x hex, at least 1; the value must fit 64 bits. */
static int
parse_page_size(
	const char *text,
	uint64_t *size)
{
	const char *cursor;
	uint64_t value;
	unsigned base;
	unsigned digit;

	/* A leading 0x selects hexadecimal. */
	cursor = text;
	base = 10;
	if (cursor[0] == '0' && (cursor[1] == 'x' || cursor[1] == 'X')) {
		base = 16;
		cursor += 2;
	}

	/* At least one digit is needed. */
	if (*cursor == '\0')
		return -1;

	/* Reads the digits; a value that would not fit 64 bits stops the read. */
	value = 0;
	for (; *cursor != '\0'; cursor++) {
		if (*cursor >= '0' && *cursor <= '9')
			digit = (unsigned)(*cursor - '0');
		else if (base == 16 && *cursor >= 'a' && *cursor <= 'f')
			digit = (unsigned)(*cursor - 'a') + 10U;
		else if (base == 16 && *cursor >= 'A' && *cursor <= 'F')
			digit = (unsigned)(*cursor - 'A') + 10U;
		else
			return -1;
		if (value > (UINT64_MAX - digit) / base)
			return -1;
		value = value * base + digit;
	}

	/* Succeeded: the number. */
	*size = value;
	return 0;
}
