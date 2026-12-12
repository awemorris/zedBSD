/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Preprocessing directives (C90 6.8.1 to 6.8.7), include search, the
 * run's lifetime, and the reader that pp_next expands.
 *
 * pp_read_raw returns tokens from pushed contexts first, then from the
 * innermost file, carrying out every directive line on the way; pp_next adds
 * macro expansion.  Include files are searched in the including file's
 * directory (for "..." names), then -I, -isystem and the standard
 * directory; a file with #pragma once or a closed include guard is not read
 * twice.  The predefined macros of each target are a static table here,
 * because the cpp program does not link the driver.
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"

/* The kinds of #if line directive_if handles. */
#define PP_DIR_IF	0
#define PP_DIR_IFDEF	1
#define PP_DIR_IFNDEF	2

/*
 * The tombstone of an undefined macro name (see pp.h).  Only its address
 * matters; its fields stay zero for the life of the program.
 */
struct pp_macro pp_undefined_marker;

/*
 * The predefined macros of each target, "name=value" strings in the order
 * they are installed, ending in NULL.  pp_options_init puts the row of the
 * options' target into the predefines.  The values are those of the
 * driver's predefined macro table: the C type sizes, limits and floating
 * parameters of each target's psABI.  Marked ZC_STUB_STATIC until the
 * table is filled.
 */
ZC_STUB_STATIC static const char *const pp_x86_64_predefines[] = {
	NULL
};

/* The arm64 row of the predefined macros (see pp_x86_64_predefines). */
ZC_STUB_STATIC static const char *const pp_arm64_predefines[] = {
	NULL
};

/* The riscv64 row of the predefined macros (see pp_x86_64_predefines). */
ZC_STUB_STATIC static const char *const pp_riscv64_predefines[] = {
	NULL
};

ZC_STUB_STATIC static int read_directive(struct pp_state *pp, const struct pp_token *hash);
ZC_STUB_STATIC static void directive_undef(struct pp_state *pp, const struct zc_loc *loc);
ZC_STUB_STATIC static void directive_include(struct pp_state *pp, const struct zc_loc *loc);
ZC_STUB_STATIC static void directive_if(struct pp_state *pp, const struct zc_loc *loc, int kind);
ZC_STUB_STATIC static void directive_elif(struct pp_state *pp, const struct zc_loc *loc);
ZC_STUB_STATIC static void directive_else(struct pp_state *pp, const struct zc_loc *loc);
ZC_STUB_STATIC static void directive_endif(struct pp_state *pp, const struct zc_loc *loc);
ZC_STUB_STATIC static void directive_line(struct pp_state *pp, const struct zc_loc *loc, int from_marker);
ZC_STUB_STATIC static void directive_error(struct pp_state *pp, const struct zc_loc *loc);
ZC_STUB_STATIC static void directive_pragma(struct pp_state *pp, const struct zc_loc *loc);
ZC_STUB_STATIC static int collect_line(struct pp_state *pp, struct zc_vec *tokens);
ZC_STUB_STATIC static int skipping(const struct pp_state *pp);
ZC_STUB_STATIC static int open_include(struct pp_state *pp, const char *name, int angled, const struct zc_loc *loc);
ZC_STUB_STATIC static char *search_include(struct pp_state *pp, const char *name, int angled);
ZC_STUB_STATIC static void set_date_time(struct pp_state *pp);
ZC_STUB_STATIC static void pop_source(struct pp_state *pp);
ZC_STUB_STATIC static void install_standard_predefines(struct pp_state *pp);
ZC_STUB_STATIC static void install_c99_predefines(struct pp_state *pp);
ZC_STUB_STATIC static int apply_pragma_operator(struct pp_state *pp, const struct pp_token *name);
static void install_predefines(struct pp_state *pp);
static void install_builtins(struct pp_state *pp);

/*
 * Initializes options for target with the target's predefined macros.
 */
void
pp_options_init(
	struct pp_options *options,
	const struct zc_target *target)
{
	ZC_UNUSED_PARAMETER(options);
	ZC_UNUSED_PARAMETER(target);

	ZC_STUB();
}

/*
 * Frees the four vectors of options (not the strings, which belong to the caller or to static tables).
 */
void
pp_options_free(
	struct pp_options *options)
{
	ZC_UNUSED_PARAMETER(options);

	ZC_STUB();
}

/*
 * Opens the file at path ("-" is the standard input) for preprocessing.
 */
struct pp_state *
pp_open(
	const struct pp_options *options,
	const char *path,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(options);
	ZC_UNUSED_PARAMETER(path);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return NULL;
}

/*
 * Opens length bytes of text, copied, as a file named name.
 *
 * This first body handles no directive and no include: it reads the text
 * as one file and installs the macros, which is what macro expansion needs
 * to be tested.  The complete reader replaces it.
 */
struct pp_state *
pp_open_memory(
	const struct pp_options *options,
	const char *name,
	const char *text,
	size_t length,
	struct zc_diag *diag)
{
	struct pp_state *pp;
	struct pp_hide_set *empty;
	int loaded;

	/* Creates the run's state with its tables empty. */
	pp = zc_xcalloc(1, sizeof(*pp));
	pp->options = options;
	pp->diag = diag;
	zc_intern_init(&pp->intern);
	zc_arena_init(&pp->arena, 0);
	zc_hash_init(&pp->macros);
	zc_hash_init(&pp->name_ids);
	zc_hash_init(&pp->hide_set_index);
	zc_hash_init(&pp->once_paths);
	zc_hash_init(&pp->guard_macros);
	zc_hash_init(&pp->dependency_paths);
	zc_vec_init(&pp->hide_sets, sizeof(struct pp_hide_set));
	zc_vec_init(&pp->dependencies, sizeof(struct pp_dependency));
	pp->next_name_id = 1;

	/* Makes hide set 0 the empty set, which every token read from a file starts with. */
	empty = zc_vec_push(&pp->hide_sets);
	empty->count = 0;
	empty->ids = NULL;

	/* Interns the names the directives compare against. */
	pp->name_defined = pp_intern(pp, "defined", 7);
	pp->name_pragma_once = pp_intern(pp, "once", 4);

	/* Runs phases 1 and 2 over the text as the main file. */
	loaded = pp_source_load(pp, name, text, length, 0, &pp->source);
	if (loaded != 0) {
		pp_close(pp);
		return NULL;
	}

	/* Installs the built-in macros, then the predefined and command-line ones. */
	install_builtins(pp);
	install_predefines(pp);

	/* Succeeded: the run reads the text from its first token. */
	return pp;
}

/*
 * Reads the next fully macro-expanded preprocessing token.
 *
 * This first body expands macros over pp_read_raw; the complete reader
 * adds the end-of-file checks of the open conditionals.
 */
int
pp_next(
	struct pp_state *pp,
	struct pp_token *token)
{
	struct pp_macro *macro;
	int found;
	int hidden;
	int expanded;

	/* Keeps answering the end after an error that stopped the run. */
	if (pp->stopped) {
		memset(token, 0, sizeof(*token));
		token->kind = PP_TOKEN_END;
		return 0;
	}

	/* Reads raw tokens until one is not replaced by a macro expansion. */
	for (;;) {
		found = pp_read_raw(pp, token);
		if (found == 0)
			break;

		/* Passes on everything that is not a macro name still open to replacement. */
		if (token->kind != PP_TOKEN_IDENTIFIER)
			return 1;
		if ((token->flags & PP_TOKEN_NO_EXPAND) != 0)
			return 1;
		macro = pp_macro_find(pp, token->spelling);
		if (macro == NULL)
			return 1;

		/* Marks a name its own expansion produced, so that it is never replaced again. */
		hidden = pp_hide_set_contains(pp, token->hide_set, macro->name_id);
		if (hidden) {
			token->flags |= PP_TOKEN_NO_EXPAND;
			return 1;
		}

		/* Replaces the invocation; the result is read again from a context. */
		expanded = pp_expand(pp, token, macro);
		if (expanded == 0)
			return 1;
	}

	/* Reports the end of the translation unit. */
	return 0;
}

/*
 * Returns the intern table of the run, where the front end interns its keywords so that names compare with ==.
 */
struct zc_intern *
pp_intern_table(
	struct pp_state *pp)
{
	ZC_UNUSED_PARAMETER(pp);

	ZC_STUB();
	return NULL;
}

/*
 * Frees everything of a run; the spellings of its tokens become invalid.
 *
 * This first body frees what the first pp_open_memory makes; the complete
 * reader keeps the same order.
 */
void
pp_close(
	struct pp_state *pp)
{
	struct pp_source *source;
	struct pp_context *context;

	/* Frees the open files, innermost first. */
	while (pp->source != NULL) {
		source = pp->source;
		pp->source = source->parent;
		pp_source_free(source);
	}

	/* Frees the tokens still waiting to be read again. */
	while (pp->contexts != NULL) {
		context = pp->contexts;
		pp->contexts = context->next;
		zc_vec_free(&context->tokens);
		free(context);
	}

	/* Frees the tables; the arena and the intern table take every name and macro with them. */
	zc_hash_free(&pp->macros);
	zc_hash_free(&pp->name_ids);
	zc_hash_free(&pp->hide_set_index);
	zc_hash_free(&pp->once_paths);
	zc_hash_free(&pp->guard_macros);
	zc_hash_free(&pp->dependency_paths);
	zc_vec_free(&pp->hide_sets);
	zc_vec_free(&pp->dependencies);
	zc_arena_free(&pp->arena);
	zc_intern_free(&pp->intern);
	free(pp);
}

/*
 * Returns the presumed name (after #line) of the file being read.
 */
const char *
pp_presumed_file(
	const struct pp_state *pp)
{
	ZC_UNUSED_PARAMETER(pp);

	ZC_STUB();
	return NULL;
}

/*
 * Returns the headers opened so far (struct pp_dependency): not the main file, in first-open order, each path once.
 */
const struct zc_vec *
pp_dependencies(
	const struct pp_state *pp)
{
	ZC_UNUSED_PARAMETER(pp);

	ZC_STUB();
	return NULL;
}

/*
 * Reads the next token from the pushed contexts or the file, unexpanded.
 *
 * This first body reads the main file only and handles no directive: a
 * '#' line comes through as tokens.  The complete reader carries out the
 * directives and follows includes.
 */
int
pp_read_raw(
	struct pp_state *pp,
	struct pp_token *token)
{
	struct pp_context *context;
	struct pp_token *pushed;
	int lexed;

	/* Reads pushed tokens first, dropping each context once it is used up. */
	while (pp->contexts != NULL) {
		context = pp->contexts;
		if (context->position < context->tokens.count) {
			pushed = zc_vec_at(&context->tokens, context->position);
			*token = *pushed;
			context->position++;
			return 1;
		}

		pp->contexts = context->next;
		zc_vec_free(&context->tokens);
		free(context);
	}

	/* Reads the file line after line until a token or the end of the file. */
	for (;;) {
		lexed = pp_lex_token(pp, pp->source, 0, token);
		if (lexed > 0)
			return 1;
		if (lexed < 0)
			break;
	}

	/* Reports the end of the translation unit. */
	memset(token, 0, sizeof(*token));
	token->kind = PP_TOKEN_END;
	pp->ended = 1;
	return 0;
}

/*
 * Pushes tokens to be read again before anything else.
 */
void
pp_unread(
	struct pp_state *pp,
	const struct pp_token *tokens,
	size_t count)
{
	struct pp_context *context;
	struct pp_token *copy;
	size_t index;

	/* Builds a context holding copies of the tokens, in order. */
	context = zc_xmalloc(sizeof(*context));
	zc_vec_init(&context->tokens, sizeof(struct pp_token));
	context->position = 0;
	for (index = 0; index < count; index++) {
		copy = zc_vec_push(&context->tokens);
		*copy = tokens[index];
	}

	/* Puts it on top, so that its tokens come first. */
	context->next = pp->contexts;
	pp->contexts = context;
}

/*
 * Returns the definition of a macro name, or NULL when it is not defined.
 */
struct pp_macro *
pp_macro_find(
	struct pp_state *pp,
	const char *name)
{
	struct pp_macro *macro;

	/* Looks the name up; the tombstone of an #undef counts as not defined. */
	macro = zc_hash_get(&pp->macros, name, strlen(name));
	if (macro == &pp_undefined_marker)
		return NULL;

	/* Reports the definition, or NULL for a name never defined. */
	return macro;
}

/* Dispatches one directive line. */
ZC_STUB_STATIC static int
read_directive(
	struct pp_state *pp,
	const struct pp_token *hash)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(hash);

	ZC_STUB();
	return 0;
}

/* Carries out #undef. */
ZC_STUB_STATIC static void
directive_undef(
	struct pp_state *pp,
	const struct zc_loc *loc)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(loc);

	ZC_STUB();
}

/* Carries out #include, with the macro-expanded form. */
ZC_STUB_STATIC static void
directive_include(
	struct pp_state *pp,
	const struct zc_loc *loc)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(loc);

	ZC_STUB();
}

/* PP_DIR_IF / IFDEF / IFNDEF. */
ZC_STUB_STATIC static void
directive_if(
	struct pp_state *pp,
	const struct zc_loc *loc,
	int kind)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(loc);
	ZC_UNUSED_PARAMETER(kind);

	ZC_STUB();
}

/* Carries out #elif. */
ZC_STUB_STATIC static void
directive_elif(
	struct pp_state *pp,
	const struct zc_loc *loc)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(loc);

	ZC_STUB();
}

/* Carries out #else. */
ZC_STUB_STATIC static void
directive_else(
	struct pp_state *pp,
	const struct zc_loc *loc)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(loc);

	ZC_STUB();
}

/* Carries out #endif. */
ZC_STUB_STATIC static void
directive_endif(
	struct pp_state *pp,
	const struct zc_loc *loc)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(loc);

	ZC_STUB();
}

/* Carries out #line, or a line marker of preprocessed input. */
ZC_STUB_STATIC static void
directive_line(
	struct pp_state *pp,
	const struct zc_loc *loc,
	int from_marker)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(loc);
	ZC_UNUSED_PARAMETER(from_marker);

	ZC_STUB();
}

/* Carries out #error: an error with the line's text. */
ZC_STUB_STATIC static void
directive_error(
	struct pp_state *pp,
	const struct zc_loc *loc)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(loc);

	ZC_STUB();
}

/* Carries out #pragma: once is understood, others are dropped or kept for -E. */
ZC_STUB_STATIC static void
directive_pragma(
	struct pp_state *pp,
	const struct zc_loc *loc)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(loc);

	ZC_STUB();
}

/* Rest of the directive line, unexpanded; returns count. */
ZC_STUB_STATIC static int
collect_line(
	struct pp_state *pp,
	struct zc_vec *tokens)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(tokens);

	ZC_STUB();
	return 0;
}

/* Tells whether the innermost group is being skipped. */
ZC_STUB_STATIC static int
skipping(
	const struct pp_state *pp)
{
	ZC_UNUSED_PARAMETER(pp);

	ZC_STUB();
	return 0;
}

/* Opens an include file found by name and pushes it as the innermost source. */
ZC_STUB_STATIC static int
open_include(
	struct pp_state *pp,
	const char *name,
	int angled,
	const struct zc_loc *loc)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(angled);
	ZC_UNUSED_PARAMETER(loc);

	ZC_STUB();
	return 0;
}

/* Malloc'd full path, or NULL. */
ZC_STUB_STATIC static char *
search_include(
	struct pp_state *pp,
	const char *name,
	int angled)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(angled);

	ZC_STUB();
	return NULL;
}

/* Sets the __DATE__ and __TIME__ texts from SOURCE_DATE_EPOCH or the clock. */
ZC_STUB_STATIC static void
set_date_time(
	struct pp_state *pp)
{
	ZC_UNUSED_PARAMETER(pp);

	ZC_STUB();
}

/* At end of an included file; checks its conditions. */
ZC_STUB_STATIC static void
pop_source(
	struct pp_state *pp)
{
	ZC_UNUSED_PARAMETER(pp);

	ZC_STUB();
}

/* Installs the macros that depend on the standard: nothing for C89, install_c99_predefines otherwise. */
ZC_STUB_STATIC static void
install_standard_predefines(
	struct pp_state *pp)
{
	ZC_UNUSED_PARAMETER(pp);

	ZC_STUB();
}

/* Installs __STDC_VERSION__, __STDC_HOSTED__ and, for C17, __STDC_UTF_16__ and __STDC_UTF_32__. */
ZC_STUB_STATIC static void
install_c99_predefines(
	struct pp_state *pp)
{
	ZC_UNUSED_PARAMETER(pp);

	ZC_STUB();
}

/* Destringizes _Pragma ( string ) and handles it as a #pragma line (C99 6.10.9) */
ZC_STUB_STATIC static int
apply_pragma_operator(
	struct pp_state *pp,
	const struct pp_token *name)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(name);

	ZC_STUB();
	return 0;
}

/* Installs the target's predefined macros, then the -D and -U options in order. */
static void
install_predefines(
	struct pp_state *pp)
{
	const struct pp_define *define;
	size_t index;

	/* Defines the target's macros. */
	for (index = 0; index < pp->options->predefines.count; index++) {
		define = zc_vec_at(&pp->options->predefines, index);
		pp_define_option(pp, define->text, define->undefine);
	}

	/* Applies the command line's -D and -U options in their order. */
	for (index = 0; index < pp->options->defines.count; index++) {
		define = zc_vec_at(&pp->options->defines, index);
		pp_define_option(pp, define->text, define->undefine);
	}
}

/* Defines __FILE__, __LINE__, __DATE__ and __TIME__ as built-in macros. */
static void
install_builtins(
	struct pp_state *pp)
{
	static const char *const names[4] = {
		"__FILE__",
		"__LINE__",
		"__DATE__",
		"__TIME__"
	};
	struct pp_macro *macro;
	size_t index;

	/*
	 * Defines each as an object-like macro without a replacement list; the
	 * names are in the order of the PP_BUILTIN_* values, which start at 1.
	 */
	for (index = 0; index < 4; index++) {
		macro = zc_arena_alloc(&pp->arena, sizeof(*macro), 8);
		macro->name = pp_intern(pp, names[index], strlen(names[index]));
		macro->name_id = pp_name_id(pp, macro->name);
		macro->builtin = PP_BUILTIN_FILE + (int)index;
		zc_hash_put(&pp->macros, macro->name, strlen(macro->name), macro);
	}
}
