/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Translation phases 1 to 3 (C90 5.1.1.2): trigraphs and line splicing into
 * a clean text with a map back to physical positions, then preprocessing
 * tokens with their spacing and line-start flags.
 *
 * Phases 1 and 2 run once over a whole file, so the tokenizer reads plain
 * text; the line map keeps every token's physical line and column for
 * diagnostics.  In assembler mode an unterminated quote is an ordinary
 * character, because assembly comments may hold apostrophes.
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "cpp/pp.h"

ZC_STUB_STATIC static void map_add(struct pp_source *source, size_t offset, unsigned long line, unsigned long column);
ZC_STUB_STATIC static int trigraph_replacement(int third);
ZC_STUB_STATIC static size_t skip_white(struct pp_state *pp, struct pp_source *source, int *saw_space, int loose);
ZC_STUB_STATIC static size_t scan_identifier(const char *text, size_t position);
ZC_STUB_STATIC static size_t scan_pp_number(const char *text, size_t position);
ZC_STUB_STATIC static size_t scan_quoted(struct pp_state *pp, struct pp_source *source, size_t position, int quote, int loose, int *terminated);
ZC_STUB_STATIC static size_t scan_punctuator(const char *text, size_t position);
ZC_STUB_STATIC static int is_identifier_start(int character);
ZC_STUB_STATIC static int is_identifier_char(int character);
ZC_STUB_STATIC static size_t skip_line_comment(const char *text, size_t position);
ZC_STUB_STATIC static size_t scan_digraph(const char *text, size_t position, const char **spelling);
ZC_STUB_STATIC static size_t scan_ucn(struct pp_state *pp, struct pp_source *source, size_t position, int in_identifier);
ZC_STUB_STATIC static size_t scan_encoding_prefix(const char *text, size_t position);

/*
 * Phases 1-2 into a new source; 0 or -1.
 */
int
pp_source_load(
	struct pp_state *pp,
	const char *path,
	const char *text,
	size_t length,
	unsigned depth,
	struct pp_source **source)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(path);
	ZC_UNUSED_PARAMETER(text);
	ZC_UNUSED_PARAMETER(length);
	ZC_UNUSED_PARAMETER(depth);
	ZC_UNUSED_PARAMETER(source);

	ZC_STUB();
	return -1;
}

/*
 * Frees a source, its clean text, line map and condition stack.
 */
void
pp_source_free(
	struct pp_source *source)
{
	ZC_UNUSED_PARAMETER(source);

	ZC_STUB();
}

/*
 * Phase 3: next token of the line; 1 token, 0 at end of line (newline consumed), -1 at end of file.
 */
int
pp_lex_token(
	struct pp_state *pp,
	struct pp_source *source,
	int header_name_allowed,
	struct pp_token *token)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(source);
	ZC_UNUSED_PARAMETER(header_name_allowed);
	ZC_UNUSED_PARAMETER(token);

	ZC_STUB();
	return -1;
}

/*
 * Consumes the rest of the line, lexing loosely (skipped groups).
 */
void
pp_lex_skip_line(
	struct pp_state *pp,
	struct pp_source *source)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(source);

	ZC_STUB();
}

/*
 * Presumed file/line/column of a clean offset.
 */
struct zc_loc
pp_source_loc(
	const struct pp_source *source,
	size_t offset)
{
	struct zc_loc stub_value;

	ZC_UNUSED_PARAMETER(source);
	ZC_UNUSED_PARAMETER(offset);

	memset(&stub_value, 0, sizeof(stub_value));

	ZC_STUB();
	return stub_value;
}

/*
 * Lexes a standalone string (## result, -D value); quiet: no diagnostics, a lexical error only returns -1; 0 or -1.
 */
int
pp_lex_spelling(
	struct pp_state *pp,
	const char *text,
	size_t length,
	int quiet,
	struct pp_token *tokens,
	unsigned max_tokens,
	unsigned *count)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(text);
	ZC_UNUSED_PARAMETER(length);
	ZC_UNUSED_PARAMETER(quiet);
	ZC_UNUSED_PARAMETER(tokens);
	ZC_UNUSED_PARAMETER(max_tokens);
	ZC_UNUSED_PARAMETER(count);

	ZC_STUB();
	return -1;
}

/*
 * Interns length bytes of text in the preprocessor's table.
 */
const char *
pp_intern(
	struct pp_state *pp,
	const char *text,
	size_t length)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(text);
	ZC_UNUSED_PARAMETER(length);

	ZC_STUB();
	return NULL;
}

/* Records the physical line and column of the clean text at offset. */
ZC_STUB_STATIC static void
map_add(
	struct pp_source *source,
	size_t offset,
	unsigned long line,
	unsigned long column)
{
	ZC_UNUSED_PARAMETER(source);
	ZC_UNUSED_PARAMETER(offset);
	ZC_UNUSED_PARAMETER(line);
	ZC_UNUSED_PARAMETER(column);

	ZC_STUB();
}

/* The character ??x stands for, or 0. */
ZC_STUB_STATIC static int
trigraph_replacement(
	int third)
{
	ZC_UNUSED_PARAMETER(third);

	ZC_STUB();
	return 0;
}

/* Returns new position. */
ZC_STUB_STATIC static size_t
skip_white(
	struct pp_state *pp,
	struct pp_source *source,
	int *saw_space,
	int loose)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(source);
	ZC_UNUSED_PARAMETER(saw_space);
	ZC_UNUSED_PARAMETER(loose);

	ZC_STUB();
	return 0;
}

/* Returns the end of the identifier starting at position. */
ZC_STUB_STATIC static size_t
scan_identifier(
	const char *text,
	size_t position)
{
	ZC_UNUSED_PARAMETER(text);
	ZC_UNUSED_PARAMETER(position);

	ZC_STUB();
	return 0;
}

/* Returns the end of the pp-number starting at position (C90 6.1.8) */
ZC_STUB_STATIC static size_t
scan_pp_number(
	const char *text,
	size_t position)
{
	ZC_UNUSED_PARAMETER(text);
	ZC_UNUSED_PARAMETER(position);

	ZC_STUB();
	return 0;
}

/* Returns the end of a character constant or string literal, telling whether its quote was closed. */
ZC_STUB_STATIC static size_t
scan_quoted(
	struct pp_state *pp,
	struct pp_source *source,
	size_t position,
	int quote,
	int loose,
	int *terminated)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(source);
	ZC_UNUSED_PARAMETER(position);
	ZC_UNUSED_PARAMETER(quote);
	ZC_UNUSED_PARAMETER(loose);
	ZC_UNUSED_PARAMETER(terminated);

	ZC_STUB();
	return 0;
}

/* Length of the longest punctuator at position, 0 if none. */
ZC_STUB_STATIC static size_t
scan_punctuator(
	const char *text,
	size_t position)
{
	ZC_UNUSED_PARAMETER(text);
	ZC_UNUSED_PARAMETER(position);

	ZC_STUB();
	return 0;
}

/* Tells whether a character may start an identifier. */
ZC_STUB_STATIC static int
is_identifier_start(
	int character)
{
	ZC_UNUSED_PARAMETER(character);

	ZC_STUB();
	return 0;
}

/* Tells whether a character may continue an identifier. */
ZC_STUB_STATIC static int
is_identifier_char(
	int character)
{
	ZC_UNUSED_PARAMETER(character);

	ZC_STUB();
	return 0;
}

/* Skips a // comment up to the newline (C99 6.4.9) */
ZC_STUB_STATIC static size_t
skip_line_comment(
	const char *text,
	size_t position)
{
	ZC_UNUSED_PARAMETER(text);
	ZC_UNUSED_PARAMETER(position);

	ZC_STUB();
	return 0;
}

/* Reads <: :> <% %> %: %:%: as punctuators, keeping the spelling (C99 6.4.6) */
ZC_STUB_STATIC static size_t
scan_digraph(
	const char *text,
	size_t position,
	const char **spelling)
{
	ZC_UNUSED_PARAMETER(text);
	ZC_UNUSED_PARAMETER(position);
	ZC_UNUSED_PARAMETER(spelling);

	ZC_STUB();
	return 0;
}

/* Reads a \u or \U universal character name and checks its range (C99 6.4.3) */
ZC_STUB_STATIC static size_t
scan_ucn(
	struct pp_state *pp,
	struct pp_source *source,
	size_t position,
	int in_identifier)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(source);
	ZC_UNUSED_PARAMETER(position);
	ZC_UNUSED_PARAMETER(in_identifier);

	ZC_STUB();
	return 0;
}

/* Reads a u8, u or U literal prefix (C17 6.4.4.4, 6.4.5) */
ZC_STUB_STATIC static size_t
scan_encoding_prefix(
	const char *text,
	size_t position)
{
	ZC_UNUSED_PARAMETER(text);
	ZC_UNUSED_PARAMETER(position);

	ZC_STUB();
	return 0;
}
