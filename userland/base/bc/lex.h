/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The tokens of bc, read from a stream one character at a time so that no
 * line is waited for before the one before it was run.
 */

#ifndef KERN_BC_LEX_H
#define KERN_BC_LEX_H

#include "userland/base/bc/program.h"

#include <stddef.h>
#include <stdio.h>

/* The kinds of token. */
enum bc_token {
	BC_TOKEN_END,
	BC_TOKEN_NEWLINE,
	BC_TOKEN_SEMICOLON,
	BC_TOKEN_NUMBER,
	BC_TOKEN_NAME,
	BC_TOKEN_SCALE,
	BC_TOKEN_IBASE,
	BC_TOKEN_OBASE,
	BC_TOKEN_LENGTH,
	BC_TOKEN_SQRT,
	BC_TOKEN_QUIT,
	BC_TOKEN_IF,
	BC_TOKEN_ELSE,
	BC_TOKEN_WHILE,
	BC_TOKEN_FOR,
	BC_TOKEN_BREAK,
	BC_TOKEN_CONTINUE,
	BC_TOKEN_DEFINE,
	BC_TOKEN_RETURN,
	BC_TOKEN_AUTO,
	BC_TOKEN_STRING,
	BC_TOKEN_PLUS,
	BC_TOKEN_MINUS,
	BC_TOKEN_STAR,
	BC_TOKEN_SLASH,
	BC_TOKEN_PERCENT,
	BC_TOKEN_CARET,
	BC_TOKEN_INCREMENT,
	BC_TOKEN_DECREMENT,
	BC_TOKEN_ASSIGN,		/* = and op=, the operation in operation */
	BC_TOKEN_RELATION,		/* < <= > >= == !=, the operation in operation */
	BC_TOKEN_LEFT,
	BC_TOKEN_RIGHT,
	BC_TOKEN_LEFT_BRACE,
	BC_TOKEN_RIGHT_BRACE,
	BC_TOKEN_LEFT_BRACKET,
	BC_TOKEN_RIGHT_BRACKET,
	BC_TOKEN_COMMA,
	BC_TOKEN_ERROR
};

/*
 * One source being read.  The token at hand is kept until it is taken; the
 * end of the source is never taken, so that a terminal is not read past it.
 */
struct bc_lexer {
	FILE *stream;
	const char *name;		/* for messages */
	unsigned line;			/* the line being read */
	int held[2];			/* characters read and given back */
	size_t held_count;
	int present;			/* a token is at hand */
	enum bc_token kind;
	unsigned token_line;
	enum bc_node_kind operation;	/* of BC_TOKEN_ASSIGN and BC_TOKEN_RELATION */
	char *text;			/* of BC_TOKEN_NUMBER, NAME and STRING */
	size_t length;
	size_t capacity;
	int failed;			/* out of memory */
	int quit;			/* quit was read */
};

void bc_lexer_init(struct bc_lexer *lexer, FILE *stream, const char *name);
void bc_lexer_free(struct bc_lexer *lexer);
enum bc_token bc_lexer_peek(struct bc_lexer *lexer);
void bc_lexer_take(struct bc_lexer *lexer);

#endif
