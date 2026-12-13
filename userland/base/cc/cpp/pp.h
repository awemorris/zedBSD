/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The C preprocessor: translation phases 1 to 4 (C90 5.1.1.2) as a library.
 *
 * The front end pulls one fully macro-expanded preprocessing token at a
 * time with pp_next; the cpp program and cc -E write the same tokens as
 * text with pp_write_text.  Macro expansion follows the hide-set rule of
 * C90 6.8.3.4.  The first part of this header is the interface; the part
 * after "Internal to the preprocessor" is shared by the pp_*.c files only.
 */

#ifndef ZCC_CPP_PP_H
#define ZCC_CPP_PP_H

#include <stddef.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"

/*
 * The kinds of preprocessing tokens (C90 6.1).
 */
enum pp_token_kind {
	PP_TOKEN_END,			/* end of the translation unit */
	PP_TOKEN_IDENTIFIER,
	PP_TOKEN_PP_NUMBER,
	PP_TOKEN_CHAR_CONSTANT,		/* 'x' or L'x', raw spelling with quotes */
	PP_TOKEN_STRING_LITERAL,	/* "x" or L"x", raw spelling with quotes */
	PP_TOKEN_PUNCTUATOR,		/* operators and punctuators of 6.1.5 and 6.1.6 */
	PP_TOKEN_OTHER,			/* any other single non-white-space character */
	PP_TOKEN_HEADER_NAME		/* <x> or "x", only inside #include; never returned by pp_next */
};

/* Token flags. */
#define PP_TOKEN_LEADING_SPACE	0x01U	/* white space (or a comment) came before it on its line */
#define PP_TOKEN_LINE_START	0x02U	/* first token of a logical source line */
#define PP_TOKEN_NO_EXPAND	0x04U	/* a macro name that may never be replaced again (6.8.3.4) */
#define PP_TOKEN_PLACEMARKER	0x08U	/* internal: stands for an empty argument next to ## */
#define PP_TOKEN_PRAGMA		0x10U	/* internal: a whole #pragma line kept for -E output */
#define PP_TOKEN_PASTE_OP	0x20U	/* internal: a ## that came from a replacement list (an operator) */
#define PP_TOKEN_SYSTEM_HEADER	0x40U	/* spelled in a system header (found through -isystem or the standard directory), directly or through a macro defined there */

/*
 * One preprocessing token. Its spelling stays valid until pp_close.
 */
struct pp_token {
	enum pp_token_kind kind;
	const char *spelling;		/* interned in the pp's table, NUL-terminated */
	size_t length;			/* spelling length */
	struct zc_loc loc;		/* presumed file and line (after #line); for tokens produced by a macro, the invocation's place */
	unsigned flags;			/* PP_TOKEN_* */
	uint32_t hide_set;		/* internal: index of the macro-name set that may not expand it; 0 = empty */
	unsigned depth;			/* include depth of the file it came from (0 = main file); -E line markers */
};

/*
 * A -D or -U option, in command-line order.
 */
struct pp_define {
	int undefine;			/* 1 for -U name */
	const char *text;		/* "name" or "name=value" (-D), "name" (-U); caller-owned */
};

/*
 * The language standard the preprocessor follows.
 */
enum pp_standard {
	PP_STD_C89,			/* ISO C90 (the default) */
	PP_STD_C99,			/* ISO C99: //, __VA_ARGS__, _Pragma, UCNs, digraphs */
	PP_STD_C17			/* ISO C17: as C99, plus u8/u/U prefixes and __STDC_UTF_16__/32__ */
};

/*
 * A header the translation unit read, for -M dependency output.
 */
struct pp_dependency {
	const char *path;		/* interned path as opened */
	int system;			/* found through -isystem or the standard directory */
};

/*
 * What a preprocessor run is told: standard, target, search directories,
 * predefined and command-line macros and modes. The vectors belong to this
 * structure: callers push into them and never copy another structure's vector
 * in.
 */
struct pp_options {
	enum pp_standard standard;	/* PP_STD_C89 unless the driver says otherwise */
	const struct zc_target *target;	/* NULL is allowed only for -E of the cpp program with no target macros */
	struct zc_vec include_dirs;	/* const char *, -I in order (caller-owned strings) */
	struct zc_vec system_dirs;	/* const char *, -isystem in order */
	const char *standard_dir;	/* searched last unless no_standard_includes: "/usr/include" */
	int no_standard_includes;	/* -nostdinc */
	struct zc_vec predefines;	/* struct pp_define, filled by pp_options_init from the target */
	struct zc_vec defines;		/* struct pp_define, -D and -U from the command line */
	int assembler;			/* preprocessing a .S file: unknown '#' lines are dropped, unterminated quotes are allowed */
	int preprocessed;		/* input is already preprocessed (.i): only line markers are read */
	int pedantic;			/* -pedantic: warn on extensions (LL in #if, empty arguments) */
	int pedantic_errors;		/* -pedantic-errors: those warnings are errors */
	int has_source_epoch;		/* SOURCE_DATE_EPOCH given */
	long source_epoch;		/* seconds since 1970-01-01 UTC */
};

struct pp_state;


/*
 * Initializes options for target with the target's predefined macros.
 *
 * Every vector is initialized, the flags are 0 and standard_dir is
 * "/usr/include".  With a target, the predefined macros of that target are
 * put into predefines as "name=value" (strings of a static table).
 * SOURCE_DATE_EPOCH is not read here: the driver and the cpp program read
 * it.
 */
void pp_options_init(struct pp_options *options, const struct zc_target *target);

/*
 * Frees the four vectors of options (not the strings, which belong to the
 * caller or to static tables).
 */
void pp_options_free(struct pp_options *options);

/*
 * Opens the file at path ("-" is the standard input) for preprocessing.
 *
 * Phases 1 and 2 are done at once and the predefined, -D and -U macros
 * installed.  options and diag must live until pp_close; nothing in them is
 * copied.  Returns NULL after a diagnostic when the file cannot be read.
 */
struct pp_state *pp_open(const struct pp_options *options, const char *path, struct zc_diag *diag);

/*
 * Opens length bytes of text, copied, as a file named name (used for
 * __FILE__ and messages); otherwise as pp_open.
 */
struct pp_state *pp_open_memory(const struct pp_options *options, const char *name, const char *text, size_t length, struct zc_diag *diag);

/*
 * Reads the next fully macro-expanded preprocessing token.
 *
 * Returns 1 with a token; 0 with a PP_TOKEN_END token at the end of the
 * translation unit (again on every later call); -1 after a diagnostic for
 * an error that stops preprocessing (include depth, expansion depth), and
 * 0 from then on.  Ordinary errors are diagnosed and reading goes on.
 * Tokens spelled in a system header, or produced by a macro defined in
 * one, carry PP_TOKEN_SYSTEM_HEADER.
 */
int pp_next(struct pp_state *pp, struct pp_token *token);

/*
 * Returns the intern table of the run, where the front end interns its
 * keywords so that names compare with ==.
 */
struct zc_intern *pp_intern_table(struct pp_state *pp);

/*
 * Frees everything of a run; the spellings of its tokens become invalid.
 */
void pp_close(struct pp_state *pp);

/*
 * Writes the run's tokens as text to out (-E and .S), until the end.
 *
 * line_markers 0 omits the "# line "file"" markers (cpp -P).  #pragma lines
 * are kept.  Returns 0, or -1 when pp_next stopped with an error.
 */
int pp_write_text(struct pp_state *pp, int line_markers, struct zc_buf *out);

/*
 * Returns the presumed name (after #line) of the file being read.
 */
const char *pp_presumed_file(const struct pp_state *pp);

/*
 * Returns the headers opened so far (struct pp_dependency): not the main
 * file, in first-open order, each path once.  Valid until pp_close.
 */
const struct zc_vec *pp_dependencies(const struct pp_state *pp);

/*
 * Internal to the preprocessor.
 */

/* The built-in macros (struct pp_macro builtin); 0 is an ordinary macro. */
#define PP_BUILTIN_FILE	1
#define PP_BUILTIN_LINE	2
#define PP_BUILTIN_DATE	3
#define PP_BUILTIN_TIME	4

/* The deepest include nesting; one more is an error that stops preprocessing. */
#define PP_INCLUDE_DEPTH_MAX	200

/* The deepest nesting of argument pre-expansion; one more stops preprocessing. */
#define PP_EXPANSION_DEPTH_MAX	256

/*
 * Where one piece of clean text (after translation phases 1 and 2) came from:
 * the physical line and column of the character at an offset.
 */
struct pp_line_entry {
	size_t offset;			/* offset in the clean text */
	unsigned long line;		/* physical line of the character at offset */
	unsigned long column;		/* physical column (1-based) of that character */
};

/*
 * The state of one #if group nesting level.
 */
enum pp_cond_state {
	PP_COND_TAKING,			/* this group is being processed */
	PP_COND_LOOKING,		/* skipping; no group of this #if has been taken yet */
	PP_COND_DONE,			/* skipping; a group was taken already */
	PP_COND_PARENT_SKIPPING		/* skipping because the enclosing group is skipped */
};

/*
 * One open #if of a source file.
 */
struct pp_condition {
	enum pp_cond_state state;
	int seen_else;			/* #else met: a later #elif or #else is an error */
	struct zc_loc loc;		/* the #if, for "unterminated" */
};

/*
 * One file being read: its clean text, the map back to physical positions, the
 * open conditionals, and the include-guard detection state. Freed when the
 * file ends.
 */
struct pp_source {
	struct pp_source *parent;	/* the file that included it */
	const char *path;		/* interned path as opened */
	const char *presumed;		/* interned presumed name (#line) */
	long line_offset;		/* presumed line - physical line */
	char *text;			/* clean text, NUL-terminated (zc_xmalloc) */
	size_t length;
	size_t position;		/* next unread character */
	struct zc_vec line_map;		/* struct pp_line_entry, increasing offset */
	struct zc_vec conditions;	/* struct pp_condition, innermost last */
	unsigned depth;
	int at_line_start;		/* nothing but white space read on this line yet */
	int guard_state;		/* include-guard detection: none, candidate after #ifndef X / #define X, closed at a matching last #endif */
	int system;			/* opened through -isystem or the standard directory: its tokens get PP_TOKEN_SYSTEM_HEADER */
	const char *guard_name;		/* interned macro name of a candidate guard */
};

/*
 * One macro definition (arena), found by name in the preprocessor's table.
 */
struct pp_macro {
	const char *name;		/* interned */
	uint32_t name_id;		/* small number of the name, for hide sets */
	int function_like;
	unsigned param_count;
	const char **params;		/* interned parameter names (arena) */
	struct pp_token *body;		/* replacement list (arena); flags keep LEADING_SPACE */
	unsigned body_count;
	int builtin;			/* PP_BUILTIN_* for __FILE__, __LINE__, __DATE__, __TIME__; 0 for ordinary macros */
	int system;			/* defined in a system header: its replacement tokens get PP_TOKEN_SYSTEM_HEADER */
	int variadic;			/* C99 6.10.3: the parameter list ends in "..."; params[param_count - 1] is the interned "__VA_ARGS__" and the last argument collects the rest of the arguments with their commas */
	struct zc_loc loc;		/* where it was defined; command line has file NULL */
};

/*
 * Tokens already produced and waiting to be read again: an expansion result or
 * look-ahead. A context is malloc'd; the reader frees it, with its tokens,
 * when it is used up.
 */
struct pp_context {
	struct pp_context *next;	/* older context below it */
	struct zc_vec tokens;		/* struct pp_token */
	size_t position;
};

/*
 * A set of macro-name ids, sorted ascending; shared and never changed once
 * made (C90 6.8.3.4: the names that may not be replaced again).
 */
struct pp_hide_set {
	unsigned count;
	const uint32_t *ids;		/* arena */
};

/*
 * The state of one preprocessor run: options, diagnostics, the intern table
 * and arena, the macro table, hide sets, the stack of open files and pushed
 * tokens, and the include bookkeeping. Created by pp_open and freed by
 * pp_close.
 */
struct pp_state {
	const struct pp_options *options;
	struct zc_diag *diag;
	struct zc_intern intern;
	struct zc_arena arena;		/* macros, hide sets, token copies */
	struct zc_hash macros;		/* name -> struct pp_macro *; an undefined name is removed by storing the static tombstone pp_undefined_marker */
	struct zc_hash name_ids;	/* name -> (id), ids from 1 */
	uint32_t next_name_id;
	struct zc_vec hide_sets;	/* struct pp_hide_set; index 0 is the empty set */
	struct zc_hash hide_set_index;	/* byte key of the id list -> index + 1 */
	struct pp_source *source;	/* innermost file */
	struct pp_context *contexts;	/* pushed tokens, read before the source */
	struct zc_hash once_paths;	/* paths with #pragma once, or a closed include guard */
	struct zc_hash guard_macros;	/* path -> guard macro name (const char *) */
	struct zc_vec dependencies;	/* struct pp_dependency */
	struct zc_hash dependency_paths;	/* path -> 1, to list each once */
	char date_text[16];		/* "\"Mmm dd yyyy\"" */
	char time_text[12];		/* "\"hh:mm:ss\"" */
	unsigned expansion_depth;	/* nesting of argument pre-expansion, bounded */
	int stopped;			/* a fatal error happened: pp_next returns 0 from now on */
	int keep_pragmas;		/* pp_write_text is reading: #pragma lines are returned as PP_TOKEN_PRAGMA tokens */
	int collecting_arguments;	/* a function-like macro's arguments are being read: a directive line there is an error */
	int ended;			/* END was returned */
	const char *name_defined;	/* interned "defined" */
	const char *name_pragma_once;	/* interned "once" */
	const char *name_va_args;	/* interned "__VA_ARGS__" (C99 6.10.3): allowed only in the replacement list of a variadic macro */
	const char *name_pragma_operator;	/* interned "_Pragma" (C99 6.10.9): an operator in C99 and C17, an ordinary identifier in C89 */
};

/*
 * Phases 1-2 into a new source; 0 or -1.
 */
int pp_source_load(struct pp_state *pp, const char *path, const char *text, size_t length, unsigned depth, struct pp_source **source);

/*
 * Frees a source, its clean text, line map and condition stack.
 */
void pp_source_free(struct pp_source *source);

/*
 * Phase 3: next token of the line; 1 token, 0 at end of line (newline consumed), -1 at end of file.
 */
int pp_lex_token(struct pp_state *pp, struct pp_source *source, int header_name_allowed, struct pp_token *token);

/*
 * Consumes the rest of the line, lexing loosely (skipped groups).
 */
void pp_lex_skip_line(struct pp_state *pp, struct pp_source *source);

/*
 * Presumed file/line/column of a clean offset.
 */
struct zc_loc pp_source_loc(const struct pp_source *source, size_t offset);

/*
 * Lexes a standalone string (## result, -D value); quiet: no diagnostics, a lexical error only returns -1; 0 or -1.
 */
int pp_lex_spelling(struct pp_state *pp, const char *text, size_t length, int quiet, struct pp_token *tokens, unsigned max_tokens, unsigned *count);

/*
 * Interns length bytes of text in the preprocessor's table.
 */
const char *pp_intern(struct pp_state *pp, const char *text, size_t length);

/*
 * Next token from contexts or files, with directives processed; no macro expansion; 1, or 0 at END.
 */
int pp_read_raw(struct pp_state *pp, struct pp_token *token);

/*
 * Pushes tokens to be read again first.
 */
void pp_unread(struct pp_state *pp, const struct pp_token *tokens, size_t count);

/*
 * NULL when not defined.
 */
struct pp_macro *pp_macro_find(struct pp_state *pp, const char *name);

/*
 * #define: reads the rest of the line.
 */
void pp_define_macro(struct pp_state *pp, const struct zc_loc *loc);

/*
 * -D name[=value] / -U name; 0 or -1.
 */
int pp_define_option(struct pp_state *pp, const char *text, int undefine);

/*
 * 1 if replaced (result pushed as a context), 0 if not an invocation.
 */
int pp_expand(struct pp_state *pp, const struct pp_token *name, struct pp_macro *macro);

/*
 * Fully expands a token list in isolation (#include, #line, #if); 0 or -1.
 */
int pp_expand_line(struct pp_state *pp, const struct pp_token *tokens, size_t count, struct zc_vec *result);

/*
 * Returns the hide set set plus name_id (sets are shared and never changed).
 */
uint32_t pp_hide_set_add(struct pp_state *pp, uint32_t set, uint32_t name_id);

/*
 * Returns the union of two hide sets.
 */
uint32_t pp_hide_set_union(struct pp_state *pp, uint32_t left, uint32_t right);

/*
 * Returns the intersection of two hide sets.
 */
uint32_t pp_hide_set_intersect(struct pp_state *pp, uint32_t left, uint32_t right);

/*
 * Tells whether a hide set holds name_id: 1 or 0.
 */
int pp_hide_set_contains(const struct pp_state *pp, uint32_t set, uint32_t name_id);

/*
 * Returns the small number of an interned macro name, giving a new one (from 1) at first use.
 */
uint32_t pp_name_id(struct pp_state *pp, const char *name);

/*
 * Reads the rest of the line; 0 ok (value is 0 or 1), -1 after a diagnostic (value 0).
 */
int pp_eval_if(struct pp_state *pp, const struct zc_loc *loc, int *value);


/*
 * The value stored in the macro table for a name that was #undef'd or -U'd:
 * a tombstone, since the table never removes keys.  pp_macro_find treats it
 * as "not defined".
 */
extern struct pp_macro pp_undefined_marker;

#endif
