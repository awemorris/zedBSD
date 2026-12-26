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
 * Whether -fopenmp takes effect, in cc and in the cpp program alike: 0 until
 * the code generation of every construct is written, and the option is then
 * accepted with no effect (no _OPENMP, the omp lines kept like other pragma
 * lines).  One switch for both, so that cpp and cc -E write the same text.
 */
#define PP_OPENMP_ENABLED 0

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
	PP_TOKEN_OTHER,			/* any other single non-white-space character; in the text output also a literal left open to the end of its line */
	PP_TOKEN_HEADER_NAME,		/* <x> or "x", only inside #include; never returned by pp_next */
	PP_TOKEN_PRAGMA_BEGIN,		/* the start of a pragma line passed to the front end; spelling: the interned name space ("omp", "ivdep", "vector", "novector", "simd", "GCC") */
	PP_TOKEN_PRAGMA_END,		/* the end of that pragma line; spelling: the interned empty string */
	PP_TOKEN_COMMENT,		/* a comment of a text line, kept for the text output (keep_comments); never reaches the front end */
	PP_TOKEN_TEXT			/* traditional: one whole output line, its macros already replaced and its white space as written; for pp_write_text only */
};

/*
 * A pragma line the front end receives (an OpenMP directive with openmp, a
 * loop pragma with loop_pragmas, an options pragma always) comes from
 * pp_next as PP_TOKEN_PRAGMA_BEGIN, the tokens of the line after the name,
 * and PP_TOKEN_PRAGMA_END.  The tokens between BEGIN and END are ordinary
 * tokens; a BEGIN never comes between another BEGIN and its END.  Every
 * other pragma line is dropped as before.  The flag PP_TOKEN_PRAGMA below is
 * a different thing: the whole line kept for -E output.
 */

/* Token flags. */
#define PP_TOKEN_LEADING_SPACE	0x01U	/* white space (or a comment) came before it on its line */
#define PP_TOKEN_LINE_START	0x02U	/* first token of a logical source line */
#define PP_TOKEN_NO_EXPAND	0x04U	/* a macro name that may never be replaced again (6.8.3.4) */
#define PP_TOKEN_PLACEMARKER	0x08U	/* internal: stands for an empty argument next to ## */
#define PP_TOKEN_PRAGMA		0x10U	/* internal: a whole #pragma line kept for -E output */
#define PP_TOKEN_PASTE_OP	0x20U	/* internal: a ## that came from a replacement list (an operator) */
#define PP_TOKEN_SYSTEM_HEADER	0x40U	/* spelled in a system header (found through -isystem or the standard directory, or after a line marker with the flag 3), directly or through a macro defined there, or made by any macro its text uses */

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
 *
 * The values are in the order of the editions, so a rule that holds from one
 * edition on is written as standard >= PP_STD_Cnn (C11 and every later one
 * for PP_STD_C11).  C11 follows the rules of C17, which only corrected it;
 * the two differ in the value of __STDC_VERSION__.
 *
 * Values referenced: [C23] Annex M.4 and [C17] Annex M.3 (the editions and
 * their __STDC_VERSION__ values 199901L, 201112L, 201710L and 202311L).
 */
enum pp_standard {
	PP_STD_C89,			/* ISO C90 (the default) */
	PP_STD_C99,			/* ISO C99: //, __VA_ARGS__, _Pragma, UCNs, digraphs */
	PP_STD_C11,			/* ISO C11: as C17, with __STDC_VERSION__ 201112L */
	PP_STD_C17,			/* ISO C17: as C99, plus u8/u/U prefixes and __STDC_UTF_16__/32__ */
	PP_STD_C23			/* ISO C23: as C17, plus #elifdef, #embed, __VA_OPT__, __has_include, digit separators */
};

/*
 * A header the translation unit read, for -M dependency output.
 */
struct pp_dependency {
	const char *path;		/* interned path as opened */
	int system;			/* found through -isystem or the standard directory */
};

/*
 * The #define and #undef lines that pp_write_text writes besides the text
 * (-dD, -dN, -dU); -dM is pp_write_macros.
 */
enum pp_dump {
	PP_DUMP_NONE,
	PP_DUMP_DEFINES,	/* -dD: every #define and #undef where it stands, the predefined macros first */
	PP_DUMP_NAMES,		/* -dN: as -dD with the names only */
	PP_DUMP_USED		/* -dU: a macro's #define after the line that first expands or tests it, an #undef for a name tested while undefined */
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
	struct zc_vec quote_dirs;	/* const char *, -iquote in order: searched for "..." only, before include_dirs */
	struct zc_vec after_dirs;	/* const char *, -idirafter in order: searched after standard_dir */
	struct zc_vec forced_includes;	/* const char *, -include files in order, read before the main file */
	struct zc_vec macro_includes;	/* const char *, -imacros files in order, read before the -include files; only their macros are kept */
	const char *standard_dir;	/* searched last unless no_standard_includes: "/usr/include" */
	int no_standard_includes;	/* -nostdinc */
	int no_library_includes;	/* -nostdlibinc: standard_dir is searched only for a freestanding header and from a file found there */
	struct zc_vec predefines;	/* struct pp_define, filled by pp_options_init from the target */
	struct zc_vec defines;		/* struct pp_define, -D and -U from the command line */
	int assembler;			/* preprocessing a .S file: unknown '#' lines are dropped, unterminated quotes are allowed */
	int preprocessed;		/* input is already preprocessed (.i): only line markers and #pragma are read, no macro is expanded */
	int pedantic;			/* -pedantic: warn on extensions (LL in #if in C90, empty arguments) */
	int pedantic_errors;		/* -pedantic-errors: those warnings are errors */
	int strict_iso;			/* ISO C named by -std= or -ansi (-std=c17 and the like): a macro whose only parameter is variable, called with no argument, keeps the comma of ", ## a", and // is no comment in C90; 0 by default */
	int has_source_epoch;		/* SOURCE_DATE_EPOCH given */
	long source_epoch;		/* seconds since 1970-01-01 UTC */
	int openmp;			/* -fopenmp: #pragma omp lines go to the front end as PRAGMA_BEGIN ... PRAGMA_END with their macros expanded, and _OPENMP is predefined as 200505 ([OMP52] 3.1, 3.2); 0 by default */
	int loop_pragmas;		/* #pragma ivdep, vector, novector, simd and GCC ivdep, unroll, novector go to the front end unexpanded; 0 by default (the Fortran and loop optimization work turns it on) */
	int freestanding;		/* -ffreestanding: __STDC_HOSTED__ is 0 in place of 1 (C17 4p6, 6.10.8.1p1); 0 by default */
	int no_system_predefines;	/* -undef: of the predefined macros only __STDC__, the standard's own and __ASSEMBLER__ are defined */
	int traditional;		/* -traditional: text lines are read as text (pp_trad_read_line); for pp_write_text only, never for the front end */
	int no_trigraphs;		/* phase 1 leaves the nine trigraphs of C17 5.2.1.1 as they are: C23 has none, and the GNU dialects of gcc and clang do not replace them; 0 by default (they are replaced) */
	int keep_comments;		/* -C (1): the comments of text lines come out of pp_next as PP_TOKEN_COMMENT; -CC (2): also those of #define lines, kept in the replacement list; for pp_write_text only */
	enum pp_dump dump_directives;	/* -dD, -dN, -dU: the #define and #undef lines pp_write_text writes besides the text; for pp_write_text only */
	int dump_includes;		/* -dI: pp_write_text writes each #include line before the text of the file; for pp_write_text only */
	int warn_newline_eof;		/* about a file of the user's whose last line has no new-line: 2 is an error (-Werror=newline-eof), 1 warns (-Wnewline-eof), -1 does neither (-Wno-newline-eof), 0 (the default) warns when pedantic is set */
	int warn_unknown_pragmas;	/* -Wunknown-pragmas: warn once per pragma line that is neither passed on nor known (once, the options pragmas); 0 by default; never for a line in a system header */
	int no_warn_pragmas;		/* -Wno-pragmas: no warning for a #pragma pack line, whose packing is not carried out; 0 by default, when it is warned about in every file, system headers included */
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
 * Frees the vectors of options (not the strings, which belong to the
 * caller or to static tables).
 */
void pp_options_free(struct pp_options *options);

/*
 * Writes to stream the directories an #include searches, in the order of the
 * search and in the form other compilers' -v has, which build tools read: the
 * -iquote directories, then those of <...> up to "End of search list.".  A
 * directory that does not exist is named before the list and left out of it.
 */
void pp_write_search_list(const struct pp_options *options, FILE *stream);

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
 * Appends name to out as make reads a file name in a rule: a space and a '#'
 * are escaped with a backslash and a '$' is doubled.
 */
void pp_append_make_name(struct zc_buf *out, const char *name);

/*
 * Appends to out the make rule of the run's dependencies (-M and its kin).
 *
 * targets is the rule's left side as make text, written as it is (the
 * caller has escaped what needs it); source is the main file, escaped,
 * or NULL to list none (the standard input).
 * With user_only the headers found as system headers are left out.  With
 * phony an empty rule follows for every header listed.  Call it after
 * pp_write_text and before pp_close.
 */
void pp_write_dependencies(const struct pp_state *pp, const char *targets, const char *source, int user_only, int phony, struct zc_buf *out);

/*
 * Appends to out a #define line for every macro defined at the end of the
 * run (-dM), in the order the names were first defined; the built-in
 * __FILE__, __LINE__, __DATE__ and __TIME__ are left out.  Call it after
 * pp_write_text and before pp_close.
 */
void pp_write_macros(const struct pp_state *pp, struct zc_buf *out);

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

/* The "angled" argument of an include search for a -include file: searched as a "..." name from the current directory. */
#define PP_SEARCH_FORCED	2

/* The deepest nesting of argument pre-expansion; one more stops preprocessing. */
#define PP_EXPANSION_DEPTH_MAX	256

/* The deepest nesting of _Pragma operators; one more stops preprocessing. */
#define PP_PRAGMA_DEPTH_MAX	256

/*
 * The largest #embed resource, in bytes, that one directive expands: 4 MiB.
 * A larger resource is the error "#embed resource is too large", unless a
 * limit parameter cuts it to this size or less.
 *
 * This is an implementation limit.  The preprocessor makes the tokens of a
 * resource one at a time, but the front end keeps one initializer item for
 * every byte of an array initialized from it, which costs some hundreds of
 * bytes of memory per byte of the resource; the limit keeps that within the
 * memory of an ordinary build host.
 *
 * Values referenced: [C23] 6.10.4.1 (a resource the implementation can
 * process, constraint p3; the implementation resource width is
 * implementation-defined, p1).
 */
#define PP_EMBED_MAX_BYTES	4194304UL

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
	int lacks_newline;		/* the file is not empty and did not end in a new-line, which length then counts all the same */
	size_t position;		/* next unread character */
	struct zc_vec line_map;		/* struct pp_line_entry, increasing offset */
	struct zc_vec conditions;	/* struct pp_condition, innermost last */
	struct zc_vec marker_includers;	/* const char *, interned: for each file that a line marker entered (flag 1) and none has left (flag 2), the name the text had before it; innermost last */
	unsigned depth;
	int at_line_start;		/* nothing but white space read on this line yet */
	int line_led_by_comment;	/* keep_comments: a comment token began this line, which is still at its start */
	int guard_state;		/* include-guard detection: none, candidate after #ifndef X / #define X, closed at a matching last #endif */
	int system;			/* opened through -isystem or the standard directory, or made one by a line marker's flag 3: its tokens get PP_TOKEN_SYSTEM_HEADER */
	int standard;			/* opened from the standard directory, or next to a file opened from it */
	const char *guard_name;		/* interned macro name of a candidate guard */
	int drop_text;			/* an -imacros file or a header it includes: its text is read for its directives and dropped */
	size_t next_search;		/* where #include_next and __has_include_next go on: one past the search position the file was found at, 0 when it was not found along the search path */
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
	int variadic;			/* C99 6.10.3: the last parameter takes the variable arguments, and the last argument collects the rest of the arguments with their commas; params[param_count - 1] is the interned "__VA_ARGS__" for "...", and "a" for the named form "a..." */
	struct zc_loc loc;		/* where it was defined; command line has file NULL */
	const char *text;		/* traditional: the replacement list as written (comments kept, outer white space trimmed), arena, NUL-terminated; NULL otherwise and for the built-in macros */
	size_t text_length;
	int dumped;			/* -dU: the #define line of this definition was written */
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
	size_t changes_after;		/* how many of file_changes were recorded after its tokens were first read */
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
 * Which token an #embed expansion makes next (C23 6.10.4.1p7, 6.10.4.3,
 * 6.10.4.4): the prefix tokens, then the numbers of the bytes separated by
 * commas, then the suffix tokens.
 */
enum pp_embed_step {
	PP_EMBED_PREFIX,		/* the next token is prefix[token_position] */
	PP_EMBED_NUMBER,		/* the next token is the number of bytes[position] */
	PP_EMBED_COMMA,			/* the next token is the comma after a number that is not the last */
	PP_EMBED_SUFFIX,		/* the next token is suffix[token_position] */
	PP_EMBED_DONE			/* every token was made: the reader frees the source */
};

/*
 * One #embed resource whose expansion is being read (C23 6.10.4).
 *
 * The directive reads the resource and its parameters and pushes one of
 * these instead of the whole token sequence: pp_read_raw makes the tokens
 * from it one at a time after the pushed contexts and before the text of
 * the file, so a large resource costs its bytes, not a token per byte.
 * Each number is the decimal spelling of one byte ("0" to "255", interned);
 * the first token made carries PP_TOKEN_LINE_START and every number after a
 * comma carries PP_TOKEN_LEADING_SPACE.  An empty resource (size 0) makes
 * no prefix, number or suffix token; its if_empty tokens, if any, are
 * pushed as an ordinary context instead.  Allocated with zc_xmalloc by the
 * directive and freed, with bytes and the two vectors, by the reader when
 * step reaches PP_EMBED_DONE (or by pp_close).
 */
struct pp_embed_source {
	struct pp_embed_source *next;	/* the source below it (pushed earlier), NULL for none */
	unsigned char *bytes;		/* the resource's bytes (zc_xmalloc); NULL when size is 0 */
	size_t size;			/* bytes to expand: the smaller of the resource's size and the limit, at most PP_EMBED_MAX_BYTES */
	size_t position;		/* index in bytes of the next number, from 0 to size */
	struct zc_vec prefix;		/* struct pp_token: the prefix parameter's tokens, made before the first number */
	struct zc_vec suffix;		/* struct pp_token: the suffix parameter's tokens, made after the last number */
	size_t token_position;		/* index in prefix or suffix of the next token of those steps */
	enum pp_embed_step step;	/* which token comes next */
	struct zc_loc loc;		/* the #embed directive: the place of every number and comma */
	unsigned depth;			/* include depth of the file that holds the directive */
	unsigned flags;			/* PP_TOKEN_SYSTEM_HEADER when that file is a system header, else 0 */
	int first;			/* no token has been made yet: the next one gets PP_TOKEN_LINE_START */
};

/*
 * A change of the file being read, recorded for pp_write_text: entered is 1
 * for an entry into an included file and 0 for the return to its includer,
 * unless plain says that a line marker neither entered nor left a file;
 * line is the line of file that the next output line stands for.
 */
struct pp_file_change {
	const char *file;
	unsigned long line;
	unsigned depth;
	int entered;
	int plain;			/* a line marker without the flag 1 or 2: no entry and no return */
	int system;			/* the file the change goes to is a system header: its markers get the flag 3 */
	const char *from_file;		/* an entry: the name the including file had then, which a #line may have given it with no text after it; NULL for the other changes */
	unsigned long from_line;	/* an entry: the line of from_file that entered the file */
	const char *text;		/* not NULL: no change of file but a directive line to write (-dD, -dN, -dU, -dI), at line of file when the output has not passed it */
	size_t length;			/* the length of text */
	int after_use;			/* a -dU line: written after the output line of the use, not before it */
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
	unsigned pragma_depth;		/* nesting of _Pragma operators being read, bounded by PP_PRAGMA_DEPTH_MAX */
	int stopped;			/* a fatal error happened: pp_next returns 0 from now on */
	struct zc_vec file_changes;	/* struct pp_file_change: changes of file not yet written by pp_write_text */
	size_t file_changes_before;	/* how many of file_changes came before the token pp_next last returned; the rest a lookahead past it met */
	size_t raw_changes_after;	/* changes_after of the context pp_read_raw last read a token from; 0 for a token of a file */
	int keep_file_changes;		/* pp_write_text is reading with line markers: open_include, pop_source and directive_line record file_changes */
	int keep_echoes;		/* pp_write_text is reading with dump_directives or dump_includes: the directives record their lines in file_changes */
	struct zc_hash tested_undefined;	/* -dU: name -> name, the names whose #undef was written */
	int reading_definition;		/* pp_define_macro is reading a #define line: a kept // comment is spelled as a block comment */
	int keep_pragmas;		/* pp_write_text is reading: #pragma lines are returned as PP_TOKEN_PRAGMA tokens */
	int line_comment_reported;	/* 1 once a // was diagnosed under C90, so that a unit hears of it only once */
	int text_output;		/* pp_write_text is reading: a quote left open on a text line is a warning, the line is written as it stands */
	int collecting_arguments;	/* a function-like macro's arguments are being read: a directive line there is an error */
	unsigned long lookahead_breaks;	/* directive lines carried out and included files left: a macro's name and its '(' have none between them */
	unsigned marker_warnings;	/* count of mismatched line-marker warnings emitted so far */
	int ended;			/* END was returned */
	int forced_done;		/* the first pp_next opened the first -include file */
	size_t forced_next;		/* index of the next -include file to open */
	size_t macro_next;		/* index of the next -imacros file to open */
	int opening_macro_include;	/* open_include is opening an -imacros file: its source drops its text */
	const char *name_defined;	/* interned "defined" */
	const char *name_pragma_once;	/* interned "once" */
	const char *name_pack;		/* interned "pack": #pragma pack, warned about */
	const char *name_va_args;	/* interned "__VA_ARGS__" (C99 6.10.3): allowed only in the replacement list of a variadic macro */
	const char *name_pragma_operator;	/* interned "_Pragma" (C99 6.10.9): an operator in C99 and C17, an ordinary identifier in C89 */
	const char *name_va_opt;	/* interned "__VA_OPT__" (C23 6.10.5.1): allowed only in the replacement list of a variadic macro in C23 */
	const char *name_has_include;	/* interned "__has_include" (C23 6.10.2): an operator of #if and #elif in every standard, and a defined name for #ifdef */
	const char *name_has_embed;	/* interned "__has_embed" (C23 6.10.2): as name_has_include */
	const char *name_has_include_next;	/* interned "__has_include_next": as name_has_include; searches as #include_next does */
	const char *name_has_c_attribute;	/* interned "__has_c_attribute" (C23 6.10.2): as name_has_include; 0 for every attribute before C23 */
	const char *name_has_builtin;	/* interned "__has_builtin": as name_has_include; 1 for a name the compiler knows as a builtin */
	const char *name_has_attribute;	/* interned "__has_attribute": as name_has_include; 1 for an attribute that __attribute__ takes */
	const char *name_has_feature;	/* interned "__has_feature": as name_has_include; 1 for a feature of the language the edition has */
	const char *name_has_extension;	/* interned "__has_extension": as name_has_include; 1 for a feature the compiler takes in the edition */
	struct pp_embed_source *embeds;	/* the #embed expansions being read, innermost first; NULL for none */
	int in_pragma_line;		/* 1 from the PRAGMA_BEGIN pp_next returned until its PRAGMA_END: a _Pragma operator met then is an error */
	const char *name_omp;		/* interned "omp": the name space of OpenMP directives ([OMP52] 3.1) */
	const char *name_gcc;		/* interned "GCC": loop pragmas "GCC ivdep", "GCC unroll", "GCC novector" */
	const char *name_ivdep;		/* interned "ivdep" */
	const char *name_vector;	/* interned "vector" */
	const char *name_novector;	/* interned "novector" */
	const char *name_simd;		/* interned "simd" */
	const char *name_unroll;	/* interned "unroll" */
	const char *name_target;	/* interned "target": options pragmas "GCC target", "GCC push_options", "GCC pop_options", "GCC reset_options", "GCC visibility" */
	const char *name_push_options;	/* interned "push_options" */
	const char *name_pop_options;	/* interned "pop_options" */
	const char *name_reset_options;	/* interned "reset_options" */
	const char *name_visibility;	/* interned "visibility" */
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
 * As pp_lex_token for a token of a text line: with keep_comments a comment
 * is a PP_TOKEN_COMMENT token of its own.
 */
int pp_lex_text_token(struct pp_state *pp, struct pp_source *source, struct pp_token *token);

/*
 * Traditional mode: reads the logical line at source->position, which is
 * at the start of a line and not a directive, as text.  Returns 1 with a
 * PP_TOKEN_TEXT token, 0 when the line gave only white space, -1 at the
 * end of the text.
 */
int pp_trad_read_line(struct pp_state *pp, struct pp_source *source, struct pp_token *token);

/*
 * Appends the text of a built-in macro (PP_BUILTIN_*) used at loc.
 */
void pp_builtin_text(struct pp_state *pp, int builtin, const struct zc_loc *loc, struct zc_buf *out);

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
 * Tells whether a token is a literal left open to the end of its line; 1 or 0, nothing diagnosed.
 */
int pp_lex_open_literal(struct pp_state *pp, const struct pp_token *token);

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
 * Pushes tokens read before the last changes_after of file_changes, to be read again first.
 */
void pp_unread_after(struct pp_state *pp, const struct pp_token *tokens, size_t count, size_t changes_after);

/*
 * NULL when not defined.
 */
struct pp_macro *pp_macro_find(struct pp_state *pp, const char *name);

/*
 * #define: reads the rest of the line.
 */
void pp_define_macro(struct pp_state *pp, const struct zc_loc *loc);

/*
 * Appends "#define name", the parameters and the replacement list of a
 * macro, or with names_only the name alone; no new-line.
 */
void pp_append_definition(struct zc_buf *out, const struct pp_macro *macro, int names_only);

/*
 * Records a directive line for pp_write_text to write at loc (-dD, -dN,
 * -dU, -dI); nothing when it is not asked for or the file's text is dropped.
 */
void pp_echo_line(struct pp_state *pp, const struct zc_loc *loc, const struct zc_buf *line);

/*
 * -dD, -dN: records the #define line of macro, or the #undef line of name
 * when macro is NULL.
 */
void pp_echo_definition(struct pp_state *pp, const struct zc_loc *loc, const char *name, const struct pp_macro *macro);

/*
 * -dU: records the #define line of a macro the first time it is expanded
 * or tested, and the #undef line of a name tested while undefined (macro
 * NULL) the first time.
 */
void pp_echo_use(struct pp_state *pp, const struct zc_loc *loc, const char *name, struct pp_macro *macro);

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
 * Replaces a __has_c_attribute, __has_builtin, __has_attribute,
 * __has_feature or __has_extension operator met outside #if and #elif by
 * its value, as gcc and clang do: 1 if name is one of them, 0 if not.
 *
 * The operand is read up to the matching parenthesis and the number is put
 * back to be read next.  A malformed use is consumed and diagnosed, and
 * nothing is put back.  __has_include and __has_embed name a header, which
 * only a directive line holds, so they are not replaced.
 */
int pp_expand_has_operator(struct pp_state *pp, const struct pp_token *name);

/*
 * Evaluates the constant expression of an embed parameter limit ( ... ).
 *
 * tokens and count are the tokens between the parentheses, the parentheses
 * excluded.  They are macro-expanded as normal text and evaluated by the
 * rules of #if (6.10.2: the arithmetic of intmax_t and uintmax_t, an
 * identifier left after expansion is 0), except that defined is an error.
 * loc is the parameter, for the diagnostics.  pp, loc and value must not be
 * NULL; the tokens are untrusted and only read within count, and the
 * evaluation is bounded as for #if.
 *
 * Returns 0 with *value the expression's value, which is 0 or more; -1
 * after a diagnostic, with *value 0: no tokens ("limit needs an
 * expression"), defined in the expression, a malformed expression (as for
 * #if), or a negative value ("limit is negative").
 *
 * Procedure referenced: [C23] 6.10.4.2 (the limit parameter: constraints
 * p1 and p2, evaluation p3).
 */
int pp_eval_limit(struct pp_state *pp, const struct pp_token *tokens, size_t count, const struct zc_loc *loc, uint64_t *value);

/*
 * Tells whether the header named in a __has_include operand can be found.
 *
 * tokens and count are the tokens between the parentheses of
 * __has_include ( ... ), the parentheses excluded; count may be 0 (an
 * error).  The first form is one header-name token (PP_TOKEN_HEADER_NAME,
 * <...> or "...", which pp_eval_if lexes as a header name right after the
 * opening parenthesis); otherwise the tokens are macro-expanded and must
 * form a header name as for #include ([C23] 6.10.2p5).  The header is searched
 * for as #include searches it (the "..." form from the directory of the
 * current file first), and it is neither opened for reading nor recorded as
 * a dependency.  pp, tokens and found must not be NULL; tokens may hold
 * any tokens of a source line (untrusted input: they are only read within
 * count).
 *
 * Returns 0 with *found 1 when the header exists and 0 when it does not;
 * -1 after the error "malformed __has_include" (no tokens, or tokens that
 * do not form a header name), with *found 0.
 *
 * Procedure referenced: [C23] 6.10.2p1, p5 and p6 (the __has_include expression),
 * 6.10.3 (the places a header is searched for).
 */
int pp_has_include(struct pp_state *pp, const struct pp_token *tokens, size_t count, int next, int *found);

/*
 * Tells whether the resource named in a __has_embed operand can be found and
 * whether it is empty.
 *
 * tokens and count are the tokens between the parentheses of
 * __has_embed ( ... ): a resource name (a header-name token, or tokens that
 * macro-expand to one) followed by an embed parameter sequence.  The
 * resource is searched for as #embed searches it.  pp, tokens and value
 * must not be NULL; the tokens are untrusted and only read within count.
 *
 * Returns 0 with *value __STDC_EMBED_NOT_FOUND__ (0) when the resource is
 * not found or a parameter is not supported (an unknown parameter, with a
 * vendor prefix or without, is not an error here), __STDC_EMBED_FOUND__
 * (1) when it is found and not empty, and __STDC_EMBED_EMPTY__ (2) when it
 * is found and empty (including limit(0)); -1 after the error "malformed
 * __has_embed" (no resource name, unbalanced parentheses in a parameter,
 * a limit that is not a valid #if expression), with *value 0.
 *
 * Procedure referenced: [C23] 6.10.2p1, p5, p7 and p8 (the __has_embed expression),
 * 6.10.4 (the resource and its parameters), 6.10.10.2 (the three values).
 */
int pp_has_embed(struct pp_state *pp, const struct pp_token *tokens, size_t count, long *value);

/*
 * Returns the value of __has_c_attribute for one attribute token.
 *
 * prefix is the attribute prefix of a "prefix :: name" token, or NULL for
 * a standard attribute; name is the attribute's identifier, either as the
 * standard spells it or with two underscores before and after it
 * (__nodiscard__ is nodiscard).  Both are NUL-terminated and may be any
 * text (untrusted input from a source line); neither is kept.  standard is
 * the language standard of the run.
 *
 * Returns 202311L for deprecated, fallthrough, maybe_unused, nodiscard,
 * noreturn, _Noreturn, unsequenced and reproducible when standard is
 * PP_STD_C23 or later and prefix is NULL; 0 for every other name, for any
 * name with a prefix (no vendor attribute is supported), and for every name
 * before C23 (where [[ ]] is not read).  There is no error.
 *
 * Values referenced: [C23] 6.7.13.3p2, 6.7.13.4p3, 6.7.13.5p4, 6.7.13.6p2,
 * 6.7.13.7p5, 6.7.13.8.2p2 and 6.7.13.8.3p2 (each standard attribute's
 * value 202311L), 6.7.13.1p4 (the __name__ spelling), 6.10.2p9
 * (__has_c_attribute).
 */
long pp_c_attribute_value(const char *prefix, const char *name, enum pp_standard standard);

/*
 * The value __has_builtin gives for a name: 1 for a name the compiler knows
 * as a builtin function, or as a builtin keyword that is used like a
 * function (__builtin_va_start, __builtin_va_arg, __builtin_va_end,
 * __builtin_va_copy and __builtin_offsetof); 0 for every other name,
 * including the type __builtin_va_list.  There is no error.
 */
int pp_builtin_value(const char *name);

/*
 * The value __has_attribute gives for a name: 1 for an attribute that the
 * compiler takes in __attribute__ without an error, written as name or as
 * __name__; 0 for every other name.  There is no error.
 */
int pp_gnu_attribute_value(const char *name);

/*
 * The value __has_feature, or __has_extension when extension is not 0,
 * gives for a name in an edition: 1 for a feature the compiler has there,
 * written as name or as __name__; 0 for every other name.  There is no error.
 */
int pp_feature_value(const char *name, int extension, enum pp_standard standard);


/*
 * The value stored in the macro table for a name that was #undef'd or -U'd:
 * a tombstone, since the table never removes keys.  pp_macro_find treats it
 * as "not defined".
 */
extern struct pp_macro pp_undefined_marker;

#endif
