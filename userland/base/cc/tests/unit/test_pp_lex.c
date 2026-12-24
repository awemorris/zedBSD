/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of translation phases 1 to 3.
 *
 * Every expectation is written by hand from the rules of C90 (the draft's
 * 2.1.1.2, 2.2.1.1 and 3.1): the nine trigraphs, backslash-newline joining,
 * the longest-match rule for preprocessing tokens, the grammar of
 * pp-numbers and header names, and the draft's own token example of
 * 3.1.7.  The tests call pp_source_load and pp_lex_token directly, so they
 * need no directive reader.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"

/*
 * The most tokens one helper run records.
 */
#define LEXED_MAX	64

/*
 * One token as a test sees it, copied out of the preprocessor so that it
 * outlives the state.
 */
struct lexed_token {
	enum pp_token_kind kind;
	char spelling[96];
	size_t length;
	unsigned flags;
	unsigned depth;
	unsigned long line;
	unsigned long column;
};

/*
 * What lexing one text produced: its tokens, how many new-lines the lexer
 * returned, and how many errors and warnings were written.
 */
struct lexed {
	struct lexed_token tokens[LEXED_MAX];
	unsigned count;
	unsigned lines;
	unsigned long errors;
	unsigned long warnings;
};

static struct pp_state *make_lex_state(const struct pp_options *options, struct zc_diag *diag);
static void free_lex_state(struct pp_state *pp);
static void options_for_test(struct pp_options *options, int assembler);
static void lex_buffer(const char *text, size_t length, int assembler, int header_names, struct lexed *result);
static void lex_string(const char *text, int assembler, int header_names, struct lexed *result);
static void expect_token(const struct lexed *result, unsigned index, enum pp_token_kind kind, const char *spelling);
static void expect_flags(const struct lexed *result, unsigned index, unsigned mask, unsigned expected);
static void expect_place(const struct lexed *result, unsigned index, unsigned long line, unsigned long column);
static void expect_spellings(const char *text, const char *const *spellings, unsigned count);
static uint32_t next_random(uint32_t *seed);

/*
 * Makes a preprocessor state with only its options, diagnostic sink,
 * intern table and arena set, for the tests of phases 1 to 3, which call
 * pp_source_load and pp_lex_token directly.
 */
static struct pp_state *
make_lex_state(
	const struct pp_options *options,
	struct zc_diag *diag)
{
	struct pp_state *pp;

	/* Allocates a zero-filled state and gives it what phases 1 to 3 use. */
	pp = zc_xcalloc(1, sizeof(*pp));
	pp->options = options;
	pp->diag = diag;
	zc_intern_init(&pp->intern);
	zc_arena_init(&pp->arena, 0);

	/* Succeeded: the state can load sources and lex tokens. */
	return pp;
}

/* Frees a state made by make_lex_state. */
static void
free_lex_state(
	struct pp_state *pp)
{
	/* Frees the tables, then the state. */
	zc_arena_free(&pp->arena);
	zc_intern_free(&pp->intern);
	free(pp);
}

/* Fills options with what the lexer reads: standard C90, no target. */
static void
options_for_test(
	struct pp_options *options,
	int assembler)
{
	/* ISO C90 as named, with no directories and no other flag. */
	memset(options, 0, sizeof(*options));
	options->standard = PP_STD_C89;
	options->strict_iso = 1;
	options->assembler = assembler;
}

/*
 * Lexes length bytes of text as a file named t.c and records every token.
 *
 * The diagnostics go to a scratch stream and are only counted.  When
 * header_names is set the lexer is told that header names may appear.
 */
static void
lex_buffer(
	const char *text,
	size_t length,
	int assembler,
	int header_names,
	struct lexed *result)
{
	struct pp_options options;
	struct zc_diag diag;
	struct pp_state *pp;
	struct pp_source *source;
	struct pp_token token;
	struct lexed_token *saved;
	FILE *stream;
	size_t guard;
	int loaded;
	int status;

	/* Starts a state whose messages go to a scratch stream. */
	memset(result, 0, sizeof(*result));
	options_for_test(&options, assembler);
	stream = tmpfile();
	CHECK(stream != NULL);
	zc_diag_init(&diag, "test", stream);
	pp = make_lex_state(&options, &diag);

	/* Runs phases 1 and 2. */
	loaded = pp_source_load(pp, "t.c", text, length, 0, &source);
	CHECK_I64(loaded, 0);

	/* Reads tokens until the end of the text, with a bound against a lexer that does not advance. */
	guard = 2 * length + 16;
	for (;;) {
		status = pp_lex_token(pp, source, header_names, &token);
		if (status < 0)
			break;
		if (guard == 0) {
			CHECK(guard != 0);
			break;
		}
		guard--;
		if (status == 0) {
			result->lines++;
			continue;
		}

		/* Copies the token out, since its spelling dies with the state. */
		if (result->count < LEXED_MAX) {
			saved = &result->tokens[result->count];
			saved->kind = token.kind;
			saved->length = token.length;
			CHECK(token.length < sizeof(saved->spelling));
			if (token.length < sizeof(saved->spelling)) {
				memcpy(saved->spelling, token.spelling, token.length);
				saved->spelling[token.length] = '\0';
			}
			saved->flags = token.flags;
			saved->depth = token.depth;
			saved->line = token.loc.line;
			saved->column = token.loc.column;
		}
		result->count++;
	}

	/* Records the counts and frees everything. */
	result->errors = diag.error_count;
	result->warnings = diag.warning_count;
	pp_source_free(source);
	free_lex_state(pp);
	fclose(stream);
}

/* Lexes a NUL-terminated text. */
static void
lex_string(
	const char *text,
	int assembler,
	int header_names,
	struct lexed *result)
{
	/* Passes the text with its length. */
	lex_buffer(text, strlen(text), assembler, header_names, result);
}

/* Checks the kind and the spelling of one recorded token. */
static void
expect_token(
	const struct lexed *result,
	unsigned index,
	enum pp_token_kind kind,
	const char *spelling)
{
	/* A missing token is one failure, not an invalid read. */
	CHECK(index < result->count);
	if (index >= result->count || index >= LEXED_MAX)
		return;

	/* Compares what was read with what the rules of C90 give. */
	CHECK_I64(result->tokens[index].kind, kind);
	CHECK_STR(result->tokens[index].spelling, spelling);
	CHECK_U64(result->tokens[index].length, strlen(spelling));
}

/* Checks the bits of a recorded token's flags selected by mask. */
static void
expect_flags(
	const struct lexed *result,
	unsigned index,
	unsigned mask,
	unsigned expected)
{
	/* A missing token is one failure, not an invalid read. */
	CHECK(index < result->count);
	if (index >= result->count || index >= LEXED_MAX)
		return;

	/* Compares the selected flag bits. */
	CHECK_U64(result->tokens[index].flags & mask, expected);
}

/* Checks the line and column of a recorded token. */
static void
expect_place(
	const struct lexed *result,
	unsigned index,
	unsigned long line,
	unsigned long column)
{
	/* A missing token is one failure, not an invalid read. */
	CHECK(index < result->count);
	if (index >= result->count || index >= LEXED_MAX)
		return;

	/* Compares the presumed position. */
	CHECK_U64(result->tokens[index].line, line);
	CHECK_U64(result->tokens[index].column, column);
}

/*
 * Lexes text and checks that its tokens spell exactly the given list, with
 * no error or warning.
 */
static void
expect_spellings(
	const char *text,
	const char *const *spellings,
	unsigned count)
{
	struct lexed result;
	unsigned index;

	/* Lexes the text. */
	lex_string(text, 0, 0, &result);
	CHECK_U64(result.count, count);
	CHECK_U64(result.errors, 0);

	/* Compares the spellings in order. */
	for (index = 0;
	     index < count;
	     index++) {
		CHECK(index < result.count);
		if (index < result.count)
			CHECK_STR(result.tokens[index].spelling, spellings[index]);
	}
}

/* A small linear congruential generator, so that the random tests repeat. */
static uint32_t
next_random(
	uint32_t *seed)
{
	/* Advances the 32-bit state by the constants of the classic generator. */
	*seed = *seed * 1664525U + 1013904223U;

	/* Succeeded: the high bits, which are the better ones. */
	return *seed >> 8;
}

/* Checks trigraphs. */
static void
test_trigraphs(void)
{
	static const char *const nine[] = {
		"#", "[", "\\", "]", "^", "{", "|", "}", "~"
	};
	struct lexed result;
	unsigned index;

	/* A trigraph # starts a directive line, and ??/ before a new-line joins the lines. */
	lex_string("\?\?=define X \?\?/\n1\n", 0, 0, &result);
	CHECK_U64(result.count, 4);
	CHECK_U64(result.lines, 1);
	CHECK_U64(result.errors, 0);
	CHECK_U64(result.warnings, 0);
	expect_token(&result, 0, PP_TOKEN_PUNCTUATOR, "#");
	expect_token(&result, 1, PP_TOKEN_IDENTIFIER, "define");
	expect_token(&result, 2, PP_TOKEN_IDENTIFIER, "X");
	expect_token(&result, 3, PP_TOKEN_PP_NUMBER, "1");
	expect_flags(&result, 0, PP_TOKEN_LINE_START, PP_TOKEN_LINE_START);
	expect_flags(&result, 1, PP_TOKEN_LEADING_SPACE | PP_TOKEN_LINE_START, 0);
	expect_flags(&result, 3, PP_TOKEN_LEADING_SPACE | PP_TOKEN_LINE_START, PP_TOKEN_LEADING_SPACE);
	expect_place(&result, 3, 2, 1);

	/* All nine trigraphs, each followed by a space; the folded backslash is an ordinary character. */
	lex_string("\?\?= \?\?( \?\?/ \?\?) \?\?' \?\?< \?\?! \?\?> \?\?-\n", 0, 0, &result);
	CHECK_U64(result.count, 9);
	CHECK_U64(result.errors, 0);
	for (index = 0;
	     index < 9;
	     index++) {
		if (index == 2)
			expect_token(&result, index, PP_TOKEN_OTHER, nine[index]);
		else
			expect_token(&result, index, PP_TOKEN_PUNCTUATOR, nine[index]);
	}

	/* A question mark in front of a trigraph stays a question mark. */
	lex_string("\?\?\?=\n", 0, 0, &result);
	CHECK_U64(result.count, 2);
	expect_token(&result, 0, PP_TOKEN_PUNCTUATOR, "?");
	expect_token(&result, 1, PP_TOKEN_PUNCTUATOR, "#");
	expect_flags(&result, 1, PP_TOKEN_LEADING_SPACE, 0);

	/* Two question marks followed by anything else are not replaced. */
	lex_string("\?\?x \?\? \?\n", 0, 0, &result);
	CHECK_U64(result.count, 6);
	expect_token(&result, 0, PP_TOKEN_PUNCTUATOR, "?");
	expect_token(&result, 1, PP_TOKEN_PUNCTUATOR, "?");
	expect_token(&result, 2, PP_TOKEN_IDENTIFIER, "x");
	expect_token(&result, 5, PP_TOKEN_PUNCTUATOR, "?");

	/* Two question marks at the very end of the text have no third character to fold. */
	lex_buffer("\?\?", 2, 0, 0, &result);
	CHECK_U64(result.count, 2);
	CHECK_U64(result.warnings, 0);

	/* A trigraph backslash escapes a quote inside a string literal. */
	lex_string("\"a\?\?/\"b\"\n", 0, 0, &result);
	CHECK_U64(result.count, 1);
	CHECK_U64(result.errors, 0);
	expect_token(&result, 0, PP_TOKEN_STRING_LITERAL, "\"a\\\"b\"");
}

/* Checks splice and loc. */
static void
test_splice_and_loc(void)
{
	struct pp_options options;
	struct zc_diag diag;
	struct pp_state *pp;
	struct pp_source *source;
	struct zc_loc loc;
	struct lexed result;
	FILE *stream;
	int loaded;

	/* A backslash-newline inside an identifier joins the halves; the next token keeps its physical place. */
	lex_string("ab\\\ncd ef\n", 0, 0, &result);
	CHECK_U64(result.count, 2);
	expect_token(&result, 0, PP_TOKEN_IDENTIFIER, "abcd");
	expect_token(&result, 1, PP_TOKEN_IDENTIFIER, "ef");
	expect_place(&result, 0, 1, 1);
	expect_place(&result, 1, 2, 4);
	expect_flags(&result, 1, PP_TOKEN_LEADING_SPACE | PP_TOKEN_LINE_START, PP_TOKEN_LEADING_SPACE);

	/* The join also works inside a pp-number and with a CR LF in the middle. */
	lex_string("12\\\n34 x\\\r\ny\n", 0, 0, &result);
	CHECK_U64(result.count, 2);
	expect_token(&result, 0, PP_TOKEN_PP_NUMBER, "1234");
	expect_token(&result, 1, PP_TOKEN_IDENTIFIER, "xy");

	/* A trigraph is three physical columns: b of a??=b is at column 5. */
	lex_string("a\?\?=b\n", 0, 0, &result);
	CHECK_U64(result.count, 3);
	expect_place(&result, 0, 1, 1);
	expect_place(&result, 1, 1, 2);
	expect_place(&result, 2, 1, 5);

	/* Two joins in a row. */
	lex_string("a\\\n\\\nb\n", 0, 0, &result);
	CHECK_U64(result.count, 1);
	CHECK_U64(result.lines, 1);
	expect_token(&result, 0, PP_TOKEN_IDENTIFIER, "ab");
	expect_place(&result, 0, 1, 1);

	/* A backslash that is not at the end of its line is an ordinary character. */
	lex_string("a\\ b\n", 0, 0, &result);
	CHECK_U64(result.count, 3);
	expect_token(&result, 1, PP_TOKEN_OTHER, "\\");

	/* Each new-line gives the next token a new line number and the line-start flag. */
	lex_string("a\nb\nc\n", 0, 0, &result);
	CHECK_U64(result.count, 3);
	CHECK_U64(result.lines, 3);
	expect_place(&result, 1, 2, 1);
	expect_place(&result, 2, 3, 1);
	expect_flags(&result, 2, PP_TOKEN_LINE_START, PP_TOKEN_LINE_START);

	/* Reads the map directly: the clean text is the joined text, and an offset maps back to its physical place. */
	options_for_test(&options, 0);
	stream = tmpfile();
	CHECK(stream != NULL);
	zc_diag_init(&diag, "test", stream);
	pp = make_lex_state(&options, &diag);
	loaded = pp_source_load(pp, "t.c", "ab\\\ncd\n", 7, 0, &source);
	CHECK_I64(loaded, 0);
	CHECK_STR(source->text, "abcd\n");
	CHECK_U64(source->length, 5);
	CHECK_STR(source->path, "t.c");
	loc = pp_source_loc(source, 0);
	CHECK_U64(loc.line, 1);
	CHECK_U64(loc.column, 1);
	CHECK(loc.file == source->presumed);
	loc = pp_source_loc(source, 1);
	CHECK_U64(loc.column, 2);
	loc = pp_source_loc(source, 2);
	CHECK_U64(loc.line, 2);
	CHECK_U64(loc.column, 1);
	loc = pp_source_loc(source, 3);
	CHECK_U64(loc.line, 2);
	CHECK_U64(loc.column, 2);

	/* A line directive shifts the presumed line and may rename the file. */
	source->line_offset = 99;
	source->presumed = pp_intern(pp, "x.c", 3);
	loc = pp_source_loc(source, 3);
	CHECK_U64(loc.line, 101);
	CHECK_STR(loc.file, "x.c");

	/* Releases the source and the state. */
	pp_source_free(source);
	pp_source_free(NULL);
	free_lex_state(pp);
	fclose(stream);
}

/* Checks crlf. */
static void
test_crlf(void)
{
	struct pp_options options;
	struct zc_diag diag;
	struct pp_state *pp;
	struct pp_source *source;
	struct lexed result;
	FILE *stream;
	int loaded;

	/* CR LF ends a line like LF does. */
	lex_string("a\r\nb\r\n", 0, 0, &result);
	CHECK_U64(result.count, 2);
	CHECK_U64(result.lines, 2);
	CHECK_U64(result.warnings, 0);
	expect_token(&result, 0, PP_TOKEN_IDENTIFIER, "a");
	expect_token(&result, 1, PP_TOKEN_IDENTIFIER, "b");
	expect_place(&result, 1, 2, 1);

	/* A carriage return that is not in front of a line feed is an ordinary character. */
	lex_string("a\rb\n", 0, 0, &result);
	CHECK_U64(result.count, 3);
	expect_token(&result, 1, PP_TOKEN_OTHER, "\r");

	/* An empty line holds no token. */
	lex_string("\r\n", 0, 0, &result);
	CHECK_U64(result.count, 0);
	CHECK_U64(result.lines, 1);

	/* The clean text has plain line feeds only. */
	options_for_test(&options, 0);
	stream = tmpfile();
	CHECK(stream != NULL);
	zc_diag_init(&diag, "test", stream);
	pp = make_lex_state(&options, &diag);
	loaded = pp_source_load(pp, "t.c", "a\r\nb\r\n", 6, 0, &source);
	CHECK_I64(loaded, 0);
	CHECK_STR(source->text, "a\nb\n");
	pp_source_free(source);
	free_lex_state(pp);
	fclose(stream);
}

/* Checks missing newline. */
static void
test_missing_newline(void)
{
	struct pp_options options;
	struct zc_diag diag;
	struct pp_state *pp;
	struct pp_source *source;
	struct lexed result;
	FILE *stream;
	int loaded;

	/* A text without a final new-line is read as if it had one, and the loader says nothing of it. */
	lex_buffer("abc", 3, 0, 0, &result);
	CHECK_U64(result.warnings, 0);
	CHECK_U64(result.errors, 0);
	CHECK_U64(result.count, 1);
	CHECK_U64(result.lines, 1);
	expect_token(&result, 0, PP_TOKEN_IDENTIFIER, "abc");

	/* A text that ends in a new-line is not warned about, and an empty text is no text at all. */
	lex_buffer("abc\n", 4, 0, 0, &result);
	CHECK_U64(result.warnings, 0);
	lex_buffer("", 0, 0, 0, &result);
	CHECK_U64(result.warnings, 0);
	CHECK_U64(result.count, 0);
	CHECK_U64(result.lines, 0);

	/* A backslash-newline at the very end is one warning, not two. */
	lex_buffer("abc\\\n", 5, 0, 0, &result);
	CHECK_U64(result.warnings, 1);
	CHECK_U64(result.count, 1);
	lex_buffer("\\\n", 2, 0, 0, &result);
	CHECK_U64(result.warnings, 1);
	CHECK_U64(result.count, 0);

	/* A NUL byte is a space and is warned about once however many there are. */
	lex_buffer("a\0b\0c\n", 6, 0, 0, &result);
	CHECK_U64(result.warnings, 1);
	CHECK_U64(result.count, 3);
	expect_token(&result, 1, PP_TOKEN_IDENTIFIER, "b");
	expect_flags(&result, 1, PP_TOKEN_LEADING_SPACE, PP_TOKEN_LEADING_SPACE);

	/* The clean text gets the new-line it lacked. */
	options_for_test(&options, 0);
	stream = tmpfile();
	CHECK(stream != NULL);
	zc_diag_init(&diag, "test", stream);
	pp = make_lex_state(&options, &diag);
	loaded = pp_source_load(pp, "t.c", "abc", 3, 0, &source);
	CHECK_I64(loaded, 0);
	CHECK_STR(source->text, "abc\n");
	CHECK_U64(source->length, 4);
	CHECK_I64(source->lacks_newline, 1);
	pp_source_free(source);
	free_lex_state(pp);
	fclose(stream);
}

/* Checks comments. */
static void
test_comments(void)
{
	struct lexed result;

	/* A comment is white space: it separates tokens and gives the next one a leading space. */
	lex_string("a/**/b\n", 0, 0, &result);
	CHECK_U64(result.count, 2);
	expect_token(&result, 0, PP_TOKEN_IDENTIFIER, "a");
	expect_token(&result, 1, PP_TOKEN_IDENTIFIER, "b");
	expect_flags(&result, 1, PP_TOKEN_LEADING_SPACE, PP_TOKEN_LEADING_SPACE);

	/* A comment over two lines moves the line number but not the logical line. */
	lex_string("a/*\n*/b\n", 0, 0, &result);
	CHECK_U64(result.count, 2);
	CHECK_U64(result.lines, 1);
	expect_place(&result, 1, 2, 3);
	expect_flags(&result, 1, PP_TOKEN_LINE_START, 0);

	/* A comment in front of the first token leaves that token at the start of its line. */
	lex_string("/* c */ x\n", 0, 0, &result);
	CHECK_U64(result.count, 1);
	expect_flags(&result, 0, PP_TOKEN_LINE_START | PP_TOKEN_LEADING_SPACE, PP_TOKEN_LINE_START | PP_TOKEN_LEADING_SPACE);
	expect_place(&result, 0, 1, 9);

	/* The slash after the opening of a comment does not close it. */
	lex_string("/*/ x */y\n", 0, 0, &result);
	CHECK_U64(result.count, 1);
	CHECK_U64(result.errors, 0);
	expect_token(&result, 0, PP_TOKEN_IDENTIFIER, "y");

	/* A comment that never closes is one error and ends the text. */
	lex_string("a/* x\n", 0, 0, &result);
	CHECK_U64(result.count, 1);
	CHECK_U64(result.errors, 1);
	lex_string("a\n/* x\ny\n", 0, 0, &result);
	CHECK_U64(result.count, 1);
	CHECK_U64(result.errors, 1);

	/* Two slashes are two tokens in C90. */
	lex_string("a//b\n", 0, 0, &result);
	CHECK_U64(result.count, 4);
	expect_token(&result, 1, PP_TOKEN_PUNCTUATOR, "/");
	expect_token(&result, 2, PP_TOKEN_PUNCTUATOR, "/");
	expect_token(&result, 3, PP_TOKEN_IDENTIFIER, "b");

	/* Quotes inside a comment mean nothing, and a comment mark inside a literal is not a comment. */
	lex_string("/* ' \" */ x\n", 0, 0, &result);
	CHECK_U64(result.count, 1);
	CHECK_U64(result.errors, 0);
	lex_string("\"/* not */\" '/*'\n", 0, 0, &result);
	CHECK_U64(result.count, 2);
	CHECK_U64(result.errors, 0);
	expect_token(&result, 0, PP_TOKEN_STRING_LITERAL, "\"/* not */\"");
	expect_token(&result, 1, PP_TOKEN_CHAR_CONSTANT, "'/*'");
}

/* Checks pp numbers. */
static void
test_pp_numbers(void)
{
	static const char *const hello[] = {
		"1.2e+3x", ".5", "0x1p", "1..2", "12E-"
	};
	static const char *const example[] = {
		"0x3", "<", "1", "/", "a", ".", "h", ">", "1e2"
	};
	static const char *const sum[] = {
		"1", "+", "2"
	};
	static const char *const spaced[] = {
		"1e", "+", "5"
	};
	static const char *const member[] = {
		"x", ".5"
	};
	struct lexed result;
	unsigned index;

	/* Digits, letters, periods and signs after e or E stay in one number (C90 3.1.8). */
	expect_spellings("1.2e+3x .5 0x1p 1..2 12E-\n", hello, 5);
	lex_string("1.2e+3x .5 0x1p 1..2 12E-\n", 0, 0, &result);
	for (index = 0;
	     index < 5;
	     index++)
		expect_token(&result, index, PP_TOKEN_PP_NUMBER, hello[index]);

	/* The example of C90 3.1.7: the number 0x3 stops at the less-than, and 1e2 follows the greater-than. */
	expect_spellings("0x3<1/a.h>1e2\n", example, 9);

	/* A sign needs an e or E in front of it. */
	expect_spellings("1+2\n", sum, 3);
	expect_spellings("1e +5\n", spaced, 3);
	expect_spellings("x.5\n", member, 2);

	/* A sign after e is part of the number, and so is an underscore. */
	lex_string("1e+5 1_a 0xEe-1\n", 0, 0, &result);
	CHECK_U64(result.count, 3);
	expect_token(&result, 0, PP_TOKEN_PP_NUMBER, "1e+5");
	expect_token(&result, 1, PP_TOKEN_PP_NUMBER, "1_a");
	expect_token(&result, 2, PP_TOKEN_PP_NUMBER, "0xEe-1");

	/* A period not followed by a digit is a punctuator, and a lone digit is a number. */
	lex_string(". 7\n", 0, 0, &result);
	CHECK_U64(result.count, 2);
	expect_token(&result, 0, PP_TOKEN_PUNCTUATOR, ".");
	expect_token(&result, 1, PP_TOKEN_PP_NUMBER, "7");
}

/* Checks punctuators. */
static void
test_punctuators(void)
{
	static const char *const all[] = {
		"[", "]", "(", ")", "{", "}", ".", "->",
		"++", "--", "&", "*", "+", "-", "~", "!",
		"/", "%", "<<", ">>", "<", ">", "<=", ">=", "==", "!=", "^", "|", "&&", "||",
		"?", ":", ";", "...", "=", "*=", "/=", "%=", "+=", "-=", "<<=", ">>=", "&=", "^=", "|=",
		",", "#", "##"
	};
	static const char *const plus[] = {
		"a", "++", "++", "+", "b"
	};
	static const char *const joined[] = {
		"<<=", ">>=", "...", "->", "##"
	};
	static const char *const dots[] = {
		".", "."
	};
	static const char *const four_dots[] = {
		"...", "."
	};
	static const char *const three_less[] = {
		"<<", "<"
	};
	static const char *const decrement[] = {
		"--", ">"
	};
	static const char *const ampersands[] = {
		"&&", "&"
	};
	static const char *const percent_colon[] = {
		"%", ":"
	};
	static const char *const less_colon[] = {
		"<", ":"
	};
	static const char *const member[] = {
		"a", ".", "b"
	};
	struct lexed result;
	char text[16];
	unsigned index;

	/* Every operator and punctuator of C90 3.1.5 and 3.1.6 is one token by itself. */
	for (index = 0;
	     index < ZC_COUNTOF(all);
	     index++) {
		strcpy(text, all[index]);
		strcat(text, "\n");
		lex_string(text, 0, 0, &result);
		CHECK_U64(result.count, 1);
		CHECK_U64(result.errors, 0);
		expect_token(&result, 0, PP_TOKEN_PUNCTUATOR, all[index]);
	}

	/* The longest sequence that forms a token wins: x+++++y is x ++ ++ + y (C90 3.1). */
	expect_spellings("a+++++b\n", plus, 5);
	expect_spellings("<<=>>=...->##\n", joined, 5);
	expect_spellings("a.b\n", member, 3);
	expect_spellings("..\n", dots, 2);
	expect_spellings("....\n", four_dots, 2);
	expect_spellings("<<<\n", three_less, 2);
	expect_spellings("-->\n", decrement, 2);
	expect_spellings("&&&\n", ampersands, 2);

	/* Digraphs belong to later standards; in C90 they are separate punctuators. */
	expect_spellings("%:\n", percent_colon, 2);
	expect_spellings("<:\n", less_colon, 2);
}

/* Checks chars strings. */
static void
test_chars_strings(void)
{
	struct pp_options options;
	struct zc_diag diag;
	struct pp_state *pp;
	struct pp_source *source;
	struct pp_token token;
	struct lexed result;
	FILE *stream;
	int loaded;
	int status;

	/* Character constants and string literals keep their raw spelling, wide prefix included. */
	lex_string("'a' L'\\'' \"x\\\"y\" L\"\"\n", 0, 0, &result);
	CHECK_U64(result.count, 4);
	CHECK_U64(result.errors, 0);
	expect_token(&result, 0, PP_TOKEN_CHAR_CONSTANT, "'a'");
	expect_token(&result, 1, PP_TOKEN_CHAR_CONSTANT, "L'\\''");
	expect_token(&result, 2, PP_TOKEN_STRING_LITERAL, "\"x\\\"y\"");
	expect_token(&result, 3, PP_TOKEN_STRING_LITERAL, "L\"\"");

	/* An escaped backslash does not escape the quote after it, and the other quote is an ordinary character. */
	lex_string("'\\\\' '\"' \"'\"\n", 0, 0, &result);
	CHECK_U64(result.count, 3);
	CHECK_U64(result.errors, 0);
	expect_token(&result, 0, PP_TOKEN_CHAR_CONSTANT, "'\\\\'");
	expect_token(&result, 1, PP_TOKEN_CHAR_CONSTANT, "'\"'");
	expect_token(&result, 2, PP_TOKEN_STRING_LITERAL, "\"'\"");

	/* An L that no quote follows starts an identifier. */
	lex_string("Lx 'a' L 'b'\n", 0, 0, &result);
	CHECK_U64(result.count, 4);
	expect_token(&result, 0, PP_TOKEN_IDENTIFIER, "Lx");
	expect_token(&result, 1, PP_TOKEN_CHAR_CONSTANT, "'a'");
	expect_token(&result, 2, PP_TOKEN_IDENTIFIER, "L");
	expect_token(&result, 3, PP_TOKEN_CHAR_CONSTANT, "'b'");

	/* An unclosed constant is one error and ends at the new-line, which is not part of it. */
	lex_string("'abc\nx\n", 0, 0, &result);
	CHECK_U64(result.errors, 1);
	CHECK_U64(result.count, 2);
	CHECK_U64(result.lines, 2);
	expect_token(&result, 0, PP_TOKEN_CHAR_CONSTANT, "'abc");
	expect_token(&result, 1, PP_TOKEN_IDENTIFIER, "x");
	expect_place(&result, 1, 2, 1);

	/* The same holds for a string, and a backslash in front of the new-line is a join, not an escape. */
	lex_string("\"abc\n", 0, 0, &result);
	CHECK_U64(result.errors, 1);
	CHECK_U64(result.count, 1);
	expect_token(&result, 0, PP_TOKEN_STRING_LITERAL, "\"abc");
	lex_string("\"ab\\\ncd\"\n", 0, 0, &result);
	CHECK_U64(result.errors, 0);
	expect_token(&result, 0, PP_TOKEN_STRING_LITERAL, "\"abcd\"");

	/* Skipping a line lexes loosely: an unclosed quote and a comment mark in it cause no error. */
	options_for_test(&options, 0);
	stream = tmpfile();
	CHECK(stream != NULL);
	zc_diag_init(&diag, "test", stream);
	pp = make_lex_state(&options, &diag);
	loaded = pp_source_load(pp, "t.c", "x 'abc \"y /* z\nnext\n", 20, 0, &source);
	CHECK_I64(loaded, 0);
	pp_lex_skip_line(pp, source);
	CHECK_U64(diag.error_count, 0);
	status = pp_lex_token(pp, source, 0, &token);
	CHECK_I64(status, 1);
	CHECK_STR(token.spelling, "next");
	CHECK_U64(token.flags & PP_TOKEN_LINE_START, PP_TOKEN_LINE_START);
	CHECK_U64(token.loc.line, 2);
	pp_source_free(source);
	free_lex_state(pp);
	fclose(stream);
}

/* Checks header name. */
static void
test_header_name(void)
{
	static const char *const plain[] = {
		"<", "stdio", ".", "h", ">"
	};
	struct lexed result;

	/* Where a header name is allowed, <...> and "..." are one token each. */
	lex_string("<stdio.h> \"a b.h\"\n", 0, 1, &result);
	CHECK_U64(result.count, 2);
	CHECK_U64(result.errors, 0);
	expect_token(&result, 0, PP_TOKEN_HEADER_NAME, "<stdio.h>");
	expect_token(&result, 1, PP_TOKEN_HEADER_NAME, "\"a b.h\"");

	/* A backslash and a slash mean nothing inside a header name. */
	lex_string("<1/a.h> \"x\\y.h\"\n", 0, 1, &result);
	CHECK_U64(result.count, 2);
	CHECK_U64(result.errors, 0);
	expect_token(&result, 0, PP_TOKEN_HEADER_NAME, "<1/a.h>");
	expect_token(&result, 1, PP_TOKEN_HEADER_NAME, "\"x\\y.h\"");

	/* The directive's own words read as ordinary tokens. */
	lex_string("#include <1/a.h>\n", 0, 1, &result);
	CHECK_U64(result.count, 3);
	expect_token(&result, 0, PP_TOKEN_PUNCTUATOR, "#");
	expect_token(&result, 1, PP_TOKEN_IDENTIFIER, "include");
	expect_token(&result, 2, PP_TOKEN_HEADER_NAME, "<1/a.h>");

	/* Where none is allowed the same characters are separate tokens, and a quoted name is a string. */
	expect_spellings("<stdio.h>\n", plain, 5);
	lex_string("\"a b.h\"\n", 0, 0, &result);
	CHECK_U64(result.count, 1);
	expect_token(&result, 0, PP_TOKEN_STRING_LITERAL, "\"a b.h\"");

	/* An unclosed or empty name is read as ordinary tokens. */
	lex_string("<abc\n", 0, 1, &result);
	CHECK_U64(result.count, 2);
	CHECK_U64(result.errors, 0);
	expect_token(&result, 0, PP_TOKEN_PUNCTUATOR, "<");
	expect_token(&result, 1, PP_TOKEN_IDENTIFIER, "abc");
	lex_string("<>\n", 0, 1, &result);
	CHECK_U64(result.count, 2);
	expect_token(&result, 0, PP_TOKEN_PUNCTUATOR, "<");
	expect_token(&result, 1, PP_TOKEN_PUNCTUATOR, ">");
}

/* Checks other chars. */
static void
test_other_chars(void)
{
	struct lexed result;

	/* Characters that start no other token are tokens of their own, including a backslash at the end of the text. */
	lex_string("$a @ ` \\", 0, 0, &result);
	CHECK_U64(result.count, 5);
	CHECK_U64(result.errors, 0);
	CHECK_U64(result.warnings, 0);
	expect_token(&result, 0, PP_TOKEN_OTHER, "$");
	expect_token(&result, 1, PP_TOKEN_IDENTIFIER, "a");
	expect_token(&result, 2, PP_TOKEN_OTHER, "@");
	expect_token(&result, 3, PP_TOKEN_OTHER, "`");
	expect_token(&result, 4, PP_TOKEN_OTHER, "\\");

	/* The example of C90 3.1.7: the member name ends before the at sign and the dollar sign. */
	lex_string("#define const.member@$\n", 0, 0, &result);
	CHECK_U64(result.count, 7);
	expect_token(&result, 2, PP_TOKEN_IDENTIFIER, "const");
	expect_token(&result, 3, PP_TOKEN_PUNCTUATOR, ".");
	expect_token(&result, 4, PP_TOKEN_IDENTIFIER, "member");
	expect_token(&result, 5, PP_TOKEN_OTHER, "@");
	expect_token(&result, 6, PP_TOKEN_OTHER, "$");

	/* A control character and bytes above 127 are one token each. */
	lex_buffer("\x01\x80\xff\n", 4, 0, 0, &result);
	CHECK_U64(result.count, 3);
	expect_token(&result, 0, PP_TOKEN_OTHER, "\x01");
	expect_token(&result, 1, PP_TOKEN_OTHER, "\x80");
	expect_token(&result, 2, PP_TOKEN_OTHER, "\xff");

	/* A backslash with a space after it is not a join. */
	lex_string("\\ \n", 0, 0, &result);
	CHECK_U64(result.count, 1);
	expect_token(&result, 0, PP_TOKEN_OTHER, "\\");
}

/* Checks assembler quotes. */
static void
test_assembler_quotes(void)
{
	struct lexed result;

	/* An apostrophe in assembler input is an ordinary character, as in a comment. */
	lex_string("it's\n", 1, 0, &result);
	CHECK_U64(result.count, 3);
	CHECK_U64(result.errors, 0);
	expect_token(&result, 0, PP_TOKEN_IDENTIFIER, "it");
	expect_token(&result, 1, PP_TOKEN_OTHER, "'");
	expect_token(&result, 2, PP_TOKEN_IDENTIFIER, "s");

	/* So is an unclosed double quote, and an unclosed wide constant leaves its L an identifier. */
	lex_string("\"abc\n", 1, 0, &result);
	CHECK_U64(result.count, 2);
	CHECK_U64(result.errors, 0);
	expect_token(&result, 0, PP_TOKEN_OTHER, "\"");
	expect_token(&result, 1, PP_TOKEN_IDENTIFIER, "abc");
	lex_string("L'x\n", 1, 0, &result);
	CHECK_U64(result.count, 3);
	CHECK_U64(result.errors, 0);
	expect_token(&result, 0, PP_TOKEN_IDENTIFIER, "L");
	expect_token(&result, 1, PP_TOKEN_OTHER, "'");

	/* A quote that does close is still a literal. */
	lex_string("'a' \"b\" # c's\n", 1, 0, &result);
	CHECK_U64(result.count, 6);
	CHECK_U64(result.errors, 0);
	expect_token(&result, 0, PP_TOKEN_CHAR_CONSTANT, "'a'");
	expect_token(&result, 1, PP_TOKEN_STRING_LITERAL, "\"b\"");
	expect_token(&result, 2, PP_TOKEN_PUNCTUATOR, "#");
	expect_token(&result, 4, PP_TOKEN_OTHER, "'");

	/* The same text in C mode is an error. */
	lex_string("it's\n", 0, 0, &result);
	CHECK_U64(result.errors, 1);
}

/* Checks spelling lexer. */
static void
test_spelling_lexer(void)
{
	struct pp_options options;
	struct zc_diag diag;
	struct pp_state *pp;
	struct pp_token tokens[4];
	unsigned count;
	FILE *stream;
	int status;

	options_for_test(&options, 0);
	stream = tmpfile();
	CHECK(stream != NULL);
	zc_diag_init(&diag, "test", stream);
	pp = make_lex_state(&options, &diag);

	/* Two characters that join into one token read as one, and with a space as two. */
	status = pp_lex_spelling(pp, "+=", 2, 0, tokens, 4, &count);
	CHECK_I64(status, 0);
	CHECK_U64(count, 1);
	CHECK_STR(tokens[0].spelling, "+=");
	CHECK_I64(tokens[0].kind, PP_TOKEN_PUNCTUATOR);
	CHECK_U64(tokens[0].flags & PP_TOKEN_LINE_START, PP_TOKEN_LINE_START);
	status = pp_lex_spelling(pp, "+ =", 3, 0, tokens, 4, &count);
	CHECK_I64(status, 0);
	CHECK_U64(count, 2);
	CHECK_STR(tokens[1].spelling, "=");
	CHECK_U64(tokens[1].flags & PP_TOKEN_LEADING_SPACE, PP_TOKEN_LEADING_SPACE);
	CHECK_U64(tokens[0].loc.line, 1);
	CHECK_U64(tokens[0].loc.column, 1);
	CHECK_U64(tokens[1].loc.column, 3);

	/* Quiet mode tells of an unclosed comment by its return value only. */
	status = pp_lex_spelling(pp, "/*", 2, 1, tokens, 4, &count);
	CHECK_I64(status, -1);
	CHECK_U64(diag.error_count, 0);

	/* Loud mode diagnoses it once. */
	status = pp_lex_spelling(pp, "/*", 2, 0, tokens, 4, &count);
	CHECK_I64(status, -1);
	CHECK_U64(diag.error_count, 1);

	/* An unclosed quote is an error in both modes; the loud one writes it. */
	status = pp_lex_spelling(pp, "'abc", 4, 1, tokens, 4, &count);
	CHECK_I64(status, -1);
	CHECK_U64(diag.error_count, 1);
	status = pp_lex_spelling(pp, "\"abc", 4, 0, tokens, 4, &count);
	CHECK_I64(status, -1);
	CHECK_U64(diag.error_count, 2);

	/* An empty string has no tokens, and a closed literal is one. */
	status = pp_lex_spelling(pp, "", 0, 1, tokens, 4, &count);
	CHECK_I64(status, 0);
	CHECK_U64(count, 0);
	status = pp_lex_spelling(pp, "\"abc\"", 5, 1, tokens, 4, &count);
	CHECK_I64(status, 0);
	CHECK_U64(count, 1);
	CHECK_I64(tokens[0].kind, PP_TOKEN_STRING_LITERAL);

	/* The joins that a ## operator may try: two plus signs, a slash and a star, a number and a letter. */
	status = pp_lex_spelling(pp, "++", 2, 1, tokens, 4, &count);
	CHECK_I64(status, 0);
	CHECK_U64(count, 1);
	status = pp_lex_spelling(pp, "/ *", 3, 1, tokens, 4, &count);
	CHECK_I64(status, 0);
	CHECK_U64(count, 2);
	status = pp_lex_spelling(pp, "/*", 2, 1, tokens, 4, &count);
	CHECK_I64(status, -1);
	status = pp_lex_spelling(pp, "1.2e+", 5, 1, tokens, 4, &count);
	CHECK_I64(status, 0);
	CHECK_U64(count, 1);
	CHECK_I64(tokens[0].kind, PP_TOKEN_PP_NUMBER);
	status = pp_lex_spelling(pp, "a ## b", 6, 1, tokens, 4, &count);
	CHECK_I64(status, 0);
	CHECK_U64(count, 3);
	CHECK_STR(tokens[1].spelling, "##");

	/* No more than max_tokens tokens are returned. */
	status = pp_lex_spelling(pp, "a b c", 5, 1, tokens, 2, &count);
	CHECK_I64(status, 0);
	CHECK_U64(count, 2);
	status = pp_lex_spelling(pp, "a b c", 5, 1, tokens, 0, &count);
	CHECK_I64(status, 0);
	CHECK_U64(count, 0);

	/* The intern function returns one copy per spelling. */
	CHECK(pp_intern(pp, "abc", 3) == pp_intern(pp, "abcd", 3));
	CHECK(pp_intern(pp, "abc", 3) != pp_intern(pp, "abd", 3));

	/* Releases the state. */
	free_lex_state(pp);
	fclose(stream);
}

/* Checks system flag from source. */
static void
test_system_flag_from_source(void)
{
	struct pp_options options;
	struct zc_diag diag;
	struct pp_state *pp;
	struct pp_source *source;
	struct pp_token token;
	FILE *stream;
	int loaded;
	int status;

	options_for_test(&options, 0);
	stream = tmpfile();
	CHECK(stream != NULL);
	zc_diag_init(&diag, "test", stream);
	pp = make_lex_state(&options, &diag);

	/* A source opened as a system header marks the tokens it spells. */
	loaded = pp_source_load(pp, "sys/a.h", "a b\n", 4, 3, &source);
	CHECK_I64(loaded, 0);
	source->system = 1;
	status = pp_lex_token(pp, source, 0, &token);
	CHECK_I64(status, 1);
	CHECK_U64(token.flags & PP_TOKEN_SYSTEM_HEADER, PP_TOKEN_SYSTEM_HEADER);
	CHECK_U64(token.depth, 3);
	status = pp_lex_token(pp, source, 0, &token);
	CHECK_I64(status, 1);
	CHECK_U64(token.flags & PP_TOKEN_SYSTEM_HEADER, PP_TOKEN_SYSTEM_HEADER);
	pp_source_free(source);

	/* An ordinary source does not. */
	loaded = pp_source_load(pp, "a.h", "a b\n", 4, 0, &source);
	CHECK_I64(loaded, 0);
	status = pp_lex_token(pp, source, 0, &token);
	CHECK_I64(status, 1);
	CHECK_U64(token.flags & PP_TOKEN_SYSTEM_HEADER, 0);
	CHECK_U64(token.depth, 0);
	pp_source_free(source);

	/* Releases the state. */
	free_lex_state(pp);
	fclose(stream);
}

/* Checks random bytes. */
static void
test_random_bytes(void)
{
	static const char structured[] = "?\\\n'\"/*<>.eE+-_0aL#\r \t=&|%:";
	struct pp_options options;
	struct zc_diag diag;
	struct pp_state *pp;
	struct pp_source *source;
	struct pp_token token;
	FILE *stream;
	uint32_t seed;
	unsigned char *buffer;
	size_t length;
	size_t index;
	size_t guard;
	size_t previous;
	unsigned long violations;
	unsigned iteration;
	unsigned choice;
	int loaded;
	int status;
	int finished;

	/* Reads many random texts, half from an alphabet of characters that matter and half arbitrary bytes. */
	seed = 20261212U;
	options_for_test(&options, 0);
	stream = tmpfile();
	CHECK(stream != NULL);
	buffer = zc_xmalloc(4097);
	for (iteration = 0;
	     iteration < 10000;
	     iteration++) {
		/* Fills a buffer of random length. */
		length = next_random(&seed) % 4097;
		choice = next_random(&seed) & 1;
		for (index = 0;
		     index < length;
		     index++) {
			if (choice == 0)
				buffer[index] = (unsigned char)structured[next_random(&seed) % (sizeof(structured) - 1)];
			else
				buffer[index] = (unsigned char)(next_random(&seed) & 0xff);
		}

		/* Starts a state that overwrites the scratch stream instead of growing it. */
		rewind(stream);
		zc_diag_init(&diag, "test", stream);
		pp = make_lex_state(&options, &diag);
		loaded = pp_source_load(pp, "r.c", (const char *)buffer, length, 0, &source);
		CHECK_I64(loaded, 0);
		violations = 0;

		/* The clean text has no NUL and ends in a new-line unless it is empty. */
		if (memchr(source->text, 0, source->length) != NULL)
			violations++;
		if (source->length > 0 && source->text[source->length - 1] != '\n')
			violations++;
		if (source->text[source->length] != '\0')
			violations++;
		if (source->length > length + 1)
			violations++;

		/* Every fourth text is partly skipped first. */
		if ((iteration & 3) == 3)
			pp_lex_skip_line(pp, source);

		/* Reads to the end; each call must move forward or finish, and every token must be well formed. */
		guard = 2 * source->length + 16;
		finished = 0;
		previous = source->position;
		while (guard > 0) {
			guard--;
			status = pp_lex_token(pp, source, (int)(iteration & 1), &token);
			if (status < 0) {
				finished = 1;
				break;
			}
			if (source->position < previous || source->position > source->length)
				violations++;
			if (status == 0 && source->position == previous)
				violations++;
			if (status == 1) {
				if (token.length == 0 || strlen(token.spelling) != token.length)
					violations++;
				if (token.loc.line == 0)
					violations++;
				if (token.kind == PP_TOKEN_END)
					violations++;
				if (source->position - previous > source->length)
					violations++;
			}
			previous = source->position;
		}
		if (!finished)
			violations++;
		CHECK_U64(violations, 0);

		/* Releases the source and the state. */
		pp_source_free(source);
		free_lex_state(pp);
	}

	/* Releases the buffer and the scratch stream. */
	free(buffer);
	fclose(stream);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_trigraphs();
	test_splice_and_loc();
	test_crlf();
	test_missing_newline();
	test_comments();
	test_pp_numbers();
	test_punctuators();
	test_chars_strings();
	test_header_name();
	test_other_chars();
	test_assembler_quotes();
	test_spelling_lexer();
	test_system_flag_from_source();
	test_random_bytes();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_pp_lex");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
