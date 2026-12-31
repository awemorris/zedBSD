/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the files of the WGSL parser share among themselves.
 *
 * Every function that returns an int gives 0, EINVAL after writing the error,
 * or ENOMEM.
 */

#ifndef KEILAND_BROWSER_WGSL_PARSE_H
#define KEILAND_BROWSER_WGSL_PARSE_H

#include "wgsl/tree.h"
#include "base/base.h"

/* One reading of a token array into a tree. */
struct wgsl_parser {
	const char *source;	/* what the tokens are read from, for the names of attributes */
	const struct wgsl_token *tokens;
	struct wb_vector nodes;
	uint32_t position;
	int half;		/* whether the first half of the "--" or "&&" at position is used */
	uint32_t nesting;
	uint32_t blocks;
	struct wgsl_error *error;
};

/* A list being built: its first and last node, and how many. */
struct wgsl_list {
	uint32_t first;
	uint32_t last;
	uint32_t count;
};

/* Moving over the tokens (parse-expression.c). */
enum wgsl_token_kind wgsl_parse_peek(const struct wgsl_parser *parser);
void wgsl_parse_advance(struct wgsl_parser *parser);
int wgsl_parse_expect(struct wgsl_parser *parser, enum wgsl_token_kind kind);
int wgsl_parse_unexpected(struct wgsl_parser *parser, const char *expected);

/* Making nodes (tree.c). */
int wgsl_parse_node(struct wgsl_parser *parser, const struct wgsl_node *node, uint32_t *made);
void wgsl_parse_append(struct wgsl_parser *parser, struct wgsl_list *list, uint32_t node);

/* Reading expressions and types (parse-expression.c). */
int wgsl_parse_expression(struct wgsl_parser *parser, uint32_t *made);
int wgsl_parse_unary(struct wgsl_parser *parser, uint32_t *made);
int wgsl_parse_type(struct wgsl_parser *parser, uint32_t *made);
int wgsl_parse_list(struct wgsl_parser *parser, enum wgsl_token_kind end, struct wgsl_list *list);
int wgsl_parse_template(struct wgsl_parser *parser, struct wgsl_list *list);

/* Reading declarations, attributes and the module (parse.c). */
int wgsl_parse_value(struct wgsl_parser *parser, uint32_t attributes, uint32_t *made);
int wgsl_parse_word(struct wgsl_parser *parser, uint32_t *made);
int wgsl_parse_diagnostic(struct wgsl_parser *parser, struct wgsl_list *words);
int wgsl_parse_attributes(struct wgsl_parser *parser, uint32_t *first);
int wgsl_parse_attribute_misplaced(struct wgsl_parser *parser);
int wgsl_parse_const_assert(struct wgsl_parser *parser, uint32_t *made);
int wgsl_parse_refuse(struct wgsl_parser *parser, uint32_t token, const char *text);
int wgsl_parse_module(struct wgsl_parser *parser, uint32_t *made);

/* Reading blocks and statements (parse-statement.c). */
int wgsl_parse_block(struct wgsl_parser *parser, uint32_t *made);

#endif
