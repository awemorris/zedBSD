/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The tokens of WGSL, the shading language of WebGPU.
 *
 * A shader comes from a page, so it is untrusted text.  Reading it gives
 * either the array of its tokens or the place and the text of its first
 * error.  The reader knows nothing of the VM, of JavaScript or of the GPU,
 * and may run on any thread.
 *
 * A '<' or '>' that begins or ends a template list (vec2<f32>) is told
 * from the comparison and shift signs here, by the algorithm the language
 * defines for it, so a parser never has to guess.
 */

#ifndef KEILAND_BROWSER_WGSL_TOKEN_H
#define KEILAND_BROWSER_WGSL_TOKEN_H

#include <stddef.h>
#include <stdint.h>

/* The most bytes a shader's source may have. */
#define WGSL_MAX_SOURCE		(1024U * 1024U)

/* The room of an error's text, the terminating NUL included. */
#define WGSL_ERROR_TEXT		200U

/* The kinds of token. */
enum wgsl_token_kind {
	WGSL_TOKEN_END,
	WGSL_TOKEN_IDENTIFIER, WGSL_TOKEN_UNDERSCORE, WGSL_TOKEN_INTEGER, WGSL_TOKEN_FLOAT,
	/* The keywords, in the order of their names. */
	WGSL_TOKEN_ALIAS, WGSL_TOKEN_BREAK, WGSL_TOKEN_CASE, WGSL_TOKEN_CONST, WGSL_TOKEN_CONST_ASSERT,
	WGSL_TOKEN_CONTINUE, WGSL_TOKEN_CONTINUING, WGSL_TOKEN_DEFAULT, WGSL_TOKEN_DIAGNOSTIC, WGSL_TOKEN_DISCARD,
	WGSL_TOKEN_ELSE, WGSL_TOKEN_ENABLE, WGSL_TOKEN_FALSE, WGSL_TOKEN_FN, WGSL_TOKEN_FOR,
	WGSL_TOKEN_IF, WGSL_TOKEN_LET, WGSL_TOKEN_LOOP, WGSL_TOKEN_OVERRIDE, WGSL_TOKEN_REQUIRES,
	WGSL_TOKEN_RETURN, WGSL_TOKEN_STRUCT, WGSL_TOKEN_SWITCH, WGSL_TOKEN_TRUE, WGSL_TOKEN_VAR,
	WGSL_TOKEN_WHILE,
	/* The punctuation. */
	WGSL_TOKEN_AND, WGSL_TOKEN_AND_AND, WGSL_TOKEN_ARROW, WGSL_TOKEN_AT, WGSL_TOKEN_SLASH, WGSL_TOKEN_BANG,
	WGSL_TOKEN_BRACKET_LEFT, WGSL_TOKEN_BRACKET_RIGHT, WGSL_TOKEN_BRACE_LEFT, WGSL_TOKEN_BRACE_RIGHT,
	WGSL_TOKEN_COLON, WGSL_TOKEN_COMMA, WGSL_TOKEN_ASSIGN, WGSL_TOKEN_EQUAL, WGSL_TOKEN_NOT_EQUAL,
	WGSL_TOKEN_LESS, WGSL_TOKEN_LESS_EQUAL, WGSL_TOKEN_SHIFT_LEFT,
	WGSL_TOKEN_GREATER, WGSL_TOKEN_GREATER_EQUAL, WGSL_TOKEN_SHIFT_RIGHT,
	WGSL_TOKEN_TEMPLATE_START, WGSL_TOKEN_TEMPLATE_END,
	WGSL_TOKEN_PERCENT, WGSL_TOKEN_MINUS, WGSL_TOKEN_MINUS_MINUS, WGSL_TOKEN_PERIOD,
	WGSL_TOKEN_PLUS, WGSL_TOKEN_PLUS_PLUS, WGSL_TOKEN_OR, WGSL_TOKEN_OR_OR,
	WGSL_TOKEN_PARENTHESIS_LEFT, WGSL_TOKEN_PARENTHESIS_RIGHT, WGSL_TOKEN_SEMICOLON, WGSL_TOKEN_STAR,
	WGSL_TOKEN_TILDE, WGSL_TOKEN_CARET,
	WGSL_TOKEN_PLUS_ASSIGN, WGSL_TOKEN_MINUS_ASSIGN, WGSL_TOKEN_STAR_ASSIGN, WGSL_TOKEN_SLASH_ASSIGN,
	WGSL_TOKEN_PERCENT_ASSIGN, WGSL_TOKEN_AND_ASSIGN, WGSL_TOKEN_OR_ASSIGN, WGSL_TOKEN_CARET_ASSIGN,
	WGSL_TOKEN_SHIFT_LEFT_ASSIGN, WGSL_TOKEN_SHIFT_RIGHT_ASSIGN,
	WGSL_TOKEN_COUNT
};

/* The type a number's suffix names. */
enum wgsl_suffix {
	WGSL_SUFFIX_NONE,
	WGSL_SUFFIX_I,
	WGSL_SUFFIX_U,
	WGSL_SUFFIX_F,
	WGSL_SUFFIX_H
};

/* One token: where it is in the source's bytes, and its value when it is a number. */
struct wgsl_token {
	enum wgsl_token_kind kind;
	enum wgsl_suffix suffix;
	uint32_t offset;
	uint32_t length;
	union {
		int64_t integer;
		double number;
	} value;
};

/* What is wrong with a source, and the bytes it is about. */
struct wgsl_error {
	uint32_t offset;
	uint32_t length;
	char text[WGSL_ERROR_TEXT];
};

/* A place as a page is told it: a line from 1, and UTF-16 units (the column from 1, the offset from 0). */
struct wgsl_place {
	uint32_t line;
	uint32_t column;
	uint32_t offset;
	uint32_t length;
};

/* Reading a source into its tokens (lexer.c). */
int wgsl_tokens_read(const char *source, size_t length, struct wgsl_token **tokens, uint32_t *count, struct wgsl_error *error);
const char *wgsl_token_name(enum wgsl_token_kind kind);
void wgsl_place_of(const char *source, size_t length, uint32_t offset, uint32_t bytes, struct wgsl_place *place);

#endif
