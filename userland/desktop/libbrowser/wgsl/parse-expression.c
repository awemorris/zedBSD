/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reading the expressions and the types of WGSL, and moving over the tokens.
 *
 * The language lets only some binary operators stand next to one another
 * without parentheses, so an expression is read by the shape of its grammar:
 * a chain of one bit operator, or comparisons joined by one logical operator,
 * each side of a comparison being a shift or a sum of products.  An operator
 * left over after that is refused.
 *
 * The lexer takes the longest sign, so "--" and "&&" may stand where one '-'
 * or '&' is wanted.  The parser then uses the token one half at a time.
 *
 * Only parentheses, argument lists, template lists, indexes and unary
 * operators recurse, and their depth is bounded, so no source can use up the
 * stack; the chains are read by loops.
 */

#include "wgsl/parse.h"
#include "wgsl/internal.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

static int expression_enter(struct wgsl_parser *parser);
static int expression_is_unary(enum wgsl_token_kind kind);
static int expression_is_comparison(enum wgsl_token_kind kind);
static int expression_is_binary(enum wgsl_token_kind kind);
static int expression_binary(struct wgsl_parser *parser, uint32_t token, enum wgsl_token_kind sign, uint32_t left, uint32_t right, uint32_t *made);
static int expression_bits(struct wgsl_parser *parser, uint32_t left, uint32_t *made);
static int expression_logic(struct wgsl_parser *parser, uint32_t left, uint32_t *made);
static int expression_comparison(struct wgsl_parser *parser, uint32_t left, uint32_t *made);
static int expression_arithmetic(struct wgsl_parser *parser, uint32_t left, uint32_t *made);
static int expression_product(struct wgsl_parser *parser, uint32_t left, uint32_t *made);
static int expression_postfix(struct wgsl_parser *parser, uint32_t *made);
static int expression_index(struct wgsl_parser *parser, uint32_t base, uint32_t *made);
static int expression_member(struct wgsl_parser *parser, uint32_t base, uint32_t *made);
static int expression_primary(struct wgsl_parser *parser, uint32_t *made);
static int expression_literal(struct wgsl_parser *parser, uint32_t *made);
static int expression_name(struct wgsl_parser *parser, uint32_t *made);
static int expression_call(struct wgsl_parser *parser, uint32_t name, uint32_t *made);
static int expression_group(struct wgsl_parser *parser, uint32_t *made);

/*
 * Tells the kind of the token at the position.
 *
 * A "--" or "&&" whose first half is used reads as the '-' or '&' left.
 */
enum wgsl_token_kind
wgsl_parse_peek(
	const struct wgsl_parser *parser)
{
	enum wgsl_token_kind kind;

	kind = parser->tokens[parser->position].kind;
	if (parser->half != 0) {
		if (kind == WGSL_TOKEN_MINUS_MINUS)
			return WGSL_TOKEN_MINUS;
		if (kind == WGSL_TOKEN_AND_AND)
			return WGSL_TOKEN_AND;
	}

	/* Succeeded: the token's own kind. */
	return kind;
}

/*
 * Moves past the token at the position, or the half of it that is left.
 * The END of the source is never passed.
 */
void
wgsl_parse_advance(
	struct wgsl_parser *parser)
{
	/* The second half of a split sign ends its token. */
	if (parser->half != 0) {
		parser->half = 0;
		parser->position++;
		return;
	}

	/* The END stays, so that a check after it still reads a token. */
	if (parser->tokens[parser->position].kind != WGSL_TOKEN_END)
		parser->position++;
}

/*
 * Passes the token of a kind, or refuses the source.
 */
int
wgsl_parse_expect(
	struct wgsl_parser *parser,
	enum wgsl_token_kind kind)
{
	enum wgsl_token_kind found;
	const char *name;
	int status;

	/* Refuses anything else, naming what is wanted. */
	found = wgsl_parse_peek(parser);
	if (found != kind) {
		name = wgsl_token_name(kind);
		status = wgsl_parse_unexpected(parser, name);
		return status;
	}
	wgsl_parse_advance(parser);

	/* Succeeded: the token is passed. */
	return 0;
}

/*
 * Refuses the token at the position, saying what was expected there.
 *
 * Gives EINVAL.
 */
int
wgsl_parse_unexpected(
	struct wgsl_parser *parser,
	const char *expected)
{
	const struct wgsl_token *token;
	enum wgsl_token_kind found;
	const char *name;
	char text[WGSL_ERROR_TEXT];

	/* The text names the kinds only, never the source's own characters. */
	found = wgsl_parse_peek(parser);
	name = wgsl_token_name(found);
	snprintf(text, sizeof(text), "expected %s, found %s", expected, name);
	token = &parser->tokens[parser->position];
	wgsl_error_set(parser->error, token->offset, token->length, text);
	return EINVAL;
}

/*
 * Reads one expression, up to the first token that cannot be part of it.
 */
int
wgsl_parse_expression(
	struct wgsl_parser *parser,
	uint32_t *made)
{
	const struct wgsl_token *token;
	enum wgsl_token_kind kind;
	const char *name;
	char text[WGSL_ERROR_TEXT];
	uint32_t left;
	int binary;
	int status;

	/* The first operand decides nothing yet; what follows it does. */
	status = wgsl_parse_unary(parser, &left);
	if (status != 0)
		return status;

	/* A bit operator makes a chain of itself; anything else is read as comparisons under a logical operator. */
	kind = wgsl_parse_peek(parser);
	if (kind == WGSL_TOKEN_AND || kind == WGSL_TOKEN_CARET || kind == WGSL_TOKEN_OR)
		status = expression_bits(parser, left, &left);
	else
		status = expression_logic(parser, left, &left);
	if (status != 0)
		return status;

	/* An operator still here would mix groups that need parentheses. */
	kind = wgsl_parse_peek(parser);
	binary = expression_is_binary(kind);
	if (binary != 0) {
		name = wgsl_token_name(kind);
		snprintf(text, sizeof(text), "parentheses are needed before %s", name);
		token = &parser->tokens[parser->position];
		wgsl_error_set(parser->error, token->offset, token->length, text);
		return EINVAL;
	}

	*made = left;

	/* Succeeded: the expression is read. */
	return 0;
}

/*
 * Reads a unary expression: its operators, a primary expression and what
 * follows it.  It stops before a binary operator, "++", "--" or "=".
 */
int
wgsl_parse_unary(
	struct wgsl_parser *parser,
	uint32_t *made)
{
	struct wgsl_node node;
	const struct wgsl_node *operand_node;
	enum wgsl_token_kind kind;
	uint32_t token;
	uint32_t operand;
	int unary;
	int status;

	/* Without an operator this is a primary expression. */
	kind = wgsl_parse_peek(parser);
	unary = expression_is_unary(kind);
	if (unary == 0) {
		status = expression_postfix(parser, made);
		if (status != 0)
			return status;

		/* Succeeded: the operand itself is the unary expression. */
		return 0;
	}

	/* An operator is a level of its own, refused before it is passed. */
	status = expression_enter(parser);
	if (status != 0)
		return status;

	/* A "--" or "&&" gives only its first sign here; the rest belongs to the operand. */
	token = parser->position;
	if (kind == WGSL_TOKEN_MINUS_MINUS) {
		kind = WGSL_TOKEN_MINUS;
		parser->half = 1;
	} else if (kind == WGSL_TOKEN_AND_AND) {
		kind = WGSL_TOKEN_AND;
		parser->half = 1;
	} else {
		wgsl_parse_advance(parser);
	}

	/* The operand is a unary expression again, so operators apply right to left. */
	status = wgsl_parse_unary(parser, &operand);
	if (status != 0)
		return status;
	parser->nesting--;

	/* The node covers the sign and the operand. */
	operand_node = wb_vector_at(&parser->nodes, operand);
	memset(&node, 0, sizeof(node));
	node.kind = WGSL_NODE_UNARY;
	node.detail = (uint16_t)kind;
	node.token = token;
	node.first = token;
	node.last = operand_node->last;
	node.a = operand;
	status = wgsl_parse_node(parser, &node, made);
	if (status != 0)
		return status;

	/* Succeeded: the unary expression is read. */
	return 0;
}

/*
 * Reads a type: a name, and a template list when it has one.
 */
int
wgsl_parse_type(
	struct wgsl_parser *parser,
	uint32_t *made)
{
	enum wgsl_token_kind kind;
	int status;

	/* Only a name begins a type; no keyword does. */
	kind = wgsl_parse_peek(parser);
	if (kind != WGSL_TOKEN_IDENTIFIER) {
		status = wgsl_parse_unexpected(parser, "a type");
		return status;
	}

	/* A type is read as a name of an expression is. */
	status = expression_name(parser, made);
	if (status != 0)
		return status;

	/* Succeeded: the type is a NAME node. */
	return 0;
}

/*
 * Reads expressions separated by commas up to the end token, which is passed.
 *
 * The opening token is passed already.  A comma may follow the last one, and
 * the list may be empty; the caller decides whether that is allowed.
 */
int
wgsl_parse_list(
	struct wgsl_parser *parser,
	enum wgsl_token_kind end,
	struct wgsl_list *list)
{
	enum wgsl_token_kind kind;
	const char *name;
	uint32_t made;
	int status;

	list->first = 0;
	list->last = 0;
	list->count = 0;

	/* Takes one expression at a time until the end token. */
	for (;;) {
		kind = wgsl_parse_peek(parser);
		if (kind == end)
			break;

		status = wgsl_parse_expression(parser, &made);
		if (status != 0)
			return status;
		wgsl_parse_append(parser, list, made);

		/* A comma separates; without one the list ends here. */
		kind = wgsl_parse_peek(parser);
		if (kind == WGSL_TOKEN_COMMA) {
			wgsl_parse_advance(parser);
			continue;
		}
		if (kind != end) {
			name = wgsl_token_name(end);
			status = wgsl_parse_unexpected(parser, name);
			return status;
		}
	}
	wgsl_parse_advance(parser);

	/* Succeeded: the list is read. */
	return 0;
}

/*
 * Reads a template list, which must have an argument, from its '<' on.
 */
int
wgsl_parse_template(
	struct wgsl_parser *parser,
	struct wgsl_list *list)
{
	enum wgsl_token_kind kind;
	int status;

	/* The arguments are a level deeper. */
	status = expression_enter(parser);
	if (status != 0)
		return status;
	wgsl_parse_advance(parser);

	/* An empty list means nothing. */
	kind = wgsl_parse_peek(parser);
	if (kind == WGSL_TOKEN_TEMPLATE_END) {
		status = wgsl_parse_unexpected(parser, "an expression");
		return status;
	}

	/* The arguments are expressions, and the '>' ends them. */
	status = wgsl_parse_list(parser, WGSL_TOKEN_TEMPLATE_END, list);
	if (status != 0)
		return status;
	parser->nesting--;

	/* Succeeded: the list is read. */
	return 0;
}

/* Goes one level deeper, refusing the source at the token that opens a level too many. */
static int
expression_enter(
	struct wgsl_parser *parser)
{
	const struct wgsl_token *token;

	/* The depth of the recursion is what keeps the stack small. */
	if (parser->nesting >= WGSL_MAX_NESTING) {
		token = &parser->tokens[parser->position];
		wgsl_error_set(parser->error, token->offset, token->length, "the expression is nested more than 128 deep");
		return EINVAL;
	}
	parser->nesting++;

	/* Succeeded: the caller is a level deeper and leaves it when done. */
	return 0;
}

/* Whether a sign may stand before an operand, "--" and "&&" as two of them. */
static int
expression_is_unary(
	enum wgsl_token_kind kind)
{
	/* The signs of the unary operators. */
	switch (kind) {
	case WGSL_TOKEN_MINUS:
	case WGSL_TOKEN_MINUS_MINUS:
	case WGSL_TOKEN_BANG:
	case WGSL_TOKEN_TILDE:
	case WGSL_TOKEN_STAR:
	case WGSL_TOKEN_AND:
	case WGSL_TOKEN_AND_AND:
		return 1;
	default:
		break;
	}

	/* Anything else is no unary operator. */
	return 0;
}

/* Whether a sign compares. */
static int
expression_is_comparison(
	enum wgsl_token_kind kind)
{
	/* The six comparisons. */
	switch (kind) {
	case WGSL_TOKEN_LESS:
	case WGSL_TOKEN_GREATER:
	case WGSL_TOKEN_LESS_EQUAL:
	case WGSL_TOKEN_GREATER_EQUAL:
	case WGSL_TOKEN_EQUAL:
	case WGSL_TOKEN_NOT_EQUAL:
		return 1;
	default:
		break;
	}

	/* Anything else compares nothing. */
	return 0;
}

/* Whether a sign joins two operands; a "--" does, as its two halves. */
static int
expression_is_binary(
	enum wgsl_token_kind kind)
{
	int comparison;

	comparison = expression_is_comparison(kind);
	if (comparison != 0)
		return 1;

	/* The arithmetic, shift, bit and logical operators. */
	switch (kind) {
	case WGSL_TOKEN_STAR:
	case WGSL_TOKEN_SLASH:
	case WGSL_TOKEN_PERCENT:
	case WGSL_TOKEN_PLUS:
	case WGSL_TOKEN_MINUS:
	case WGSL_TOKEN_MINUS_MINUS:
	case WGSL_TOKEN_SHIFT_LEFT:
	case WGSL_TOKEN_SHIFT_RIGHT:
	case WGSL_TOKEN_AND:
	case WGSL_TOKEN_CARET:
	case WGSL_TOKEN_OR:
	case WGSL_TOKEN_AND_AND:
	case WGSL_TOKEN_OR_OR:
		return 1;
	default:
		break;
	}

	/* Anything else ends the expression. */
	return 0;
}

/* Makes the node of a binary operator over two operands. */
static int
expression_binary(
	struct wgsl_parser *parser,
	uint32_t token,
	enum wgsl_token_kind sign,
	uint32_t left,
	uint32_t right,
	uint32_t *made)
{
	struct wgsl_node node;
	const struct wgsl_node *operand;
	int status;

	/* The operator's token names the node. */
	memset(&node, 0, sizeof(node));
	node.kind = WGSL_NODE_BINARY;
	node.detail = (uint16_t)sign;
	node.token = token;

	/* The node covers both operands. */
	operand = wb_vector_at(&parser->nodes, left);
	node.first = operand->first;
	operand = wb_vector_at(&parser->nodes, right);
	node.last = operand->last;

	node.a = left;
	node.b = right;
	status = wgsl_parse_node(parser, &node, made);
	if (status != 0)
		return status;

	/* Succeeded: the operators are joined. */
	return 0;
}

/* Reads more of the same bit operator after its first operand. */
static int
expression_bits(
	struct wgsl_parser *parser,
	uint32_t left,
	uint32_t *made)
{
	enum wgsl_token_kind sign;
	enum wgsl_token_kind kind;
	uint32_t token;
	uint32_t right;
	int status;

	/* The chain joins from the left, with the one operator only. */
	sign = wgsl_parse_peek(parser);
	for (kind = sign; kind == sign; kind = wgsl_parse_peek(parser)) {
		token = parser->position;
		wgsl_parse_advance(parser);
		status = wgsl_parse_unary(parser, &right);
		if (status != 0)
			return status;
		status = expression_binary(parser, token, sign, left, right, &left);
		if (status != 0)
			return status;
	}
	*made = left;

	/* Succeeded: the chain is read. */
	return 0;
}

/* Reads comparisons joined by one logical operator, after the first operand. */
static int
expression_logic(
	struct wgsl_parser *parser,
	uint32_t left,
	uint32_t *made)
{
	enum wgsl_token_kind sign;
	enum wgsl_token_kind kind;
	uint32_t token;
	uint32_t right;
	int status;

	/* The first side of a logical operator is a comparison or what a comparison may be. */
	status = expression_comparison(parser, left, &left);
	if (status != 0)
		return status;

	/* Without a logical operator that comparison is all. */
	sign = wgsl_parse_peek(parser);
	if (sign != WGSL_TOKEN_AND_AND && sign != WGSL_TOKEN_OR_OR) {
		*made = left;
		return 0;
	}

	/* Joins the comparisons from the left, with the one operator only. */
	for (kind = sign; kind == sign; kind = wgsl_parse_peek(parser)) {
		token = parser->position;
		wgsl_parse_advance(parser);
		status = wgsl_parse_unary(parser, &right);
		if (status != 0)
			return status;
		status = expression_comparison(parser, right, &right);
		if (status != 0)
			return status;
		status = expression_binary(parser, token, sign, left, right, &left);
		if (status != 0)
			return status;
	}
	*made = left;

	/* Succeeded: the chain is read. */
	return 0;
}

/* Reads at most one comparison after the first operand. */
static int
expression_comparison(
	struct wgsl_parser *parser,
	uint32_t left,
	uint32_t *made)
{
	enum wgsl_token_kind kind;
	uint32_t token;
	uint32_t right;
	int comparison;
	int status;

	/* The left side of a comparison is a shift or a sum. */
	status = expression_arithmetic(parser, left, &left);
	if (status != 0)
		return status;

	/* Without a comparison sign the left side is all. */
	kind = wgsl_parse_peek(parser);
	comparison = expression_is_comparison(kind);
	if (comparison == 0) {
		*made = left;
		return 0;
	}

	/* The right side is a shift or a sum again, but takes no second comparison. */
	token = parser->position;
	wgsl_parse_advance(parser);
	status = wgsl_parse_unary(parser, &right);
	if (status != 0)
		return status;
	status = expression_arithmetic(parser, right, &right);
	if (status != 0)
		return status;
	status = expression_binary(parser, token, kind, left, right, made);
	if (status != 0)
		return status;

	/* Succeeded: the comparison is read. */
	return 0;
}

/* Reads one shift, or products added and subtracted, after the first operand. */
static int
expression_arithmetic(
	struct wgsl_parser *parser,
	uint32_t left,
	uint32_t *made)
{
	enum wgsl_token_kind kind;
	enum wgsl_token_kind sign;
	uint32_t token;
	uint32_t right;
	int status;

	/* A shift takes one unary operand on each side and nothing more. */
	kind = wgsl_parse_peek(parser);
	if (kind == WGSL_TOKEN_SHIFT_LEFT || kind == WGSL_TOKEN_SHIFT_RIGHT) {
		token = parser->position;
		wgsl_parse_advance(parser);
		status = wgsl_parse_unary(parser, &right);
		if (status != 0)
			return status;
		status = expression_binary(parser, token, kind, left, right, made);
		if (status != 0)
			return status;
		return 0;
	}

	/* Without a shift the first operand begins a product. */
	status = expression_product(parser, left, &left);
	if (status != 0)
		return status;

	/* Adds and subtracts products from the left; a "--" subtracts a negation. */
	for (kind = wgsl_parse_peek(parser);
	     kind == WGSL_TOKEN_PLUS || kind == WGSL_TOKEN_MINUS || kind == WGSL_TOKEN_MINUS_MINUS;
	     kind = wgsl_parse_peek(parser)) {
		token = parser->position;
		sign = kind;
		if (kind == WGSL_TOKEN_MINUS_MINUS) {
			sign = WGSL_TOKEN_MINUS;
			parser->half = 1;
		} else {
			wgsl_parse_advance(parser);
		}

		status = wgsl_parse_unary(parser, &right);
		if (status != 0)
			return status;
		status = expression_product(parser, right, &right);
		if (status != 0)
			return status;
		status = expression_binary(parser, token, sign, left, right, &left);
		if (status != 0)
			return status;
	}
	*made = left;

	/* Succeeded: the sum is read. */
	return 0;
}

/* Reads multiplications, divisions and remainders after the first operand. */
static int
expression_product(
	struct wgsl_parser *parser,
	uint32_t left,
	uint32_t *made)
{
	enum wgsl_token_kind kind;
	uint32_t token;
	uint32_t right;
	int status;

	/* Joins from the left. */
	for (kind = wgsl_parse_peek(parser);
	     kind == WGSL_TOKEN_STAR || kind == WGSL_TOKEN_SLASH || kind == WGSL_TOKEN_PERCENT;
	     kind = wgsl_parse_peek(parser)) {
		token = parser->position;
		wgsl_parse_advance(parser);
		status = wgsl_parse_unary(parser, &right);
		if (status != 0)
			return status;
		status = expression_binary(parser, token, kind, left, right, &left);
		if (status != 0)
			return status;
	}
	*made = left;

	/* Succeeded: the product is read. */
	return 0;
}

/* Reads a primary expression and the indexes and members that follow it. */
static int
expression_postfix(
	struct wgsl_parser *parser,
	uint32_t *made)
{
	enum wgsl_token_kind kind;
	uint32_t node;
	int status;

	/* The primary expression comes first. */
	status = expression_primary(parser, &node);
	if (status != 0)
		return status;

	/* Each one applies to all before it. */
	for (;;) {
		kind = wgsl_parse_peek(parser);
		if (kind == WGSL_TOKEN_BRACKET_LEFT) {
			status = expression_index(parser, node, &node);
		} else if (kind == WGSL_TOKEN_PERIOD) {
			status = expression_member(parser, node, &node);
		} else {
			break;
		}
		if (status != 0)
			return status;
	}
	*made = node;

	/* Succeeded: the whole operand is read. */
	return 0;
}

/* Reads "[index]" after a base. */
static int
expression_index(
	struct wgsl_parser *parser,
	uint32_t base,
	uint32_t *made)
{
	struct wgsl_node node;
	const struct wgsl_node *below;
	uint32_t token;
	uint32_t index;
	int status;

	/* The index is a level deeper. */
	status = expression_enter(parser);
	if (status != 0)
		return status;
	token = parser->position;
	wgsl_parse_advance(parser);

	/* Reads the index and the ']' that ends it. */
	status = wgsl_parse_expression(parser, &index);
	if (status != 0)
		return status;
	status = wgsl_parse_expect(parser, WGSL_TOKEN_BRACKET_RIGHT);
	if (status != 0)
		return status;
	parser->nesting--;

	/* The node runs from the base to the ']'. */
	below = wb_vector_at(&parser->nodes, base);
	memset(&node, 0, sizeof(node));
	node.kind = WGSL_NODE_INDEX;
	node.token = token;
	node.first = below->first;
	node.last = parser->position - 1U;
	node.a = base;
	node.b = index;
	status = wgsl_parse_node(parser, &node, made);
	if (status != 0)
		return status;

	/* Succeeded: the indexing is read. */
	return 0;
}

/* Reads ".name" after a base. */
static int
expression_member(
	struct wgsl_parser *parser,
	uint32_t base,
	uint32_t *made)
{
	struct wgsl_node node;
	const struct wgsl_node *below;
	enum wgsl_token_kind kind;
	uint32_t token;
	int status;

	/* Passes the '.'. */
	wgsl_parse_advance(parser);

	/* A member or a swizzle is a name. */
	kind = wgsl_parse_peek(parser);
	if (kind != WGSL_TOKEN_IDENTIFIER) {
		status = wgsl_parse_unexpected(parser, "a name");
		return status;
	}
	token = parser->position;
	wgsl_parse_advance(parser);

	/* The node runs from the base to the name. */
	below = wb_vector_at(&parser->nodes, base);
	memset(&node, 0, sizeof(node));
	node.kind = WGSL_NODE_ACCESS;
	node.token = token;
	node.first = below->first;
	node.last = token;
	node.a = base;
	status = wgsl_parse_node(parser, &node, made);
	if (status != 0)
		return status;

	/* Succeeded: the member access is read. */
	return 0;
}

/* Reads a literal, a name with or without arguments, or an expression in parentheses. */
static int
expression_primary(
	struct wgsl_parser *parser,
	uint32_t *made)
{
	enum wgsl_token_kind kind;
	uint32_t name;
	int status;

	/* What begins it decides which it is. */
	kind = wgsl_parse_peek(parser);
	switch (kind) {
	case WGSL_TOKEN_INTEGER:
	case WGSL_TOKEN_FLOAT:
	case WGSL_TOKEN_TRUE:
	case WGSL_TOKEN_FALSE:
		status = expression_literal(parser, made);
		break;
	case WGSL_TOKEN_IDENTIFIER:
		status = expression_name(parser, &name);
		if (status != 0)
			return status;

		/* An argument list right after the name makes it a call. */
		kind = wgsl_parse_peek(parser);
		if (kind == WGSL_TOKEN_PARENTHESIS_LEFT) {
			status = expression_call(parser, name, made);
			break;
		}
		*made = name;
		break;
	case WGSL_TOKEN_PARENTHESIS_LEFT:
		status = expression_group(parser, made);
		break;
	default:
		status = wgsl_parse_unexpected(parser, "an expression");
		break;
	}
	if (status != 0)
		return status;

	/* Succeeded: the primary expression is read. */
	return 0;
}

/* Reads a number or a truth value. */
static int
expression_literal(
	struct wgsl_parser *parser,
	uint32_t *made)
{
	struct wgsl_node node;
	int status;

	/* The value stays in the token. */
	memset(&node, 0, sizeof(node));
	node.kind = WGSL_NODE_LITERAL;
	node.token = parser->position;
	node.first = parser->position;
	node.last = parser->position;
	wgsl_parse_advance(parser);
	status = wgsl_parse_node(parser, &node, made);
	if (status != 0)
		return status;

	/* Succeeded: the literal is read. */
	return 0;
}

/* Reads a name and its template list when it has one; the position is at a name. */
static int
expression_name(
	struct wgsl_parser *parser,
	uint32_t *made)
{
	struct wgsl_node node;
	struct wgsl_list arguments;
	enum wgsl_token_kind kind;
	uint32_t token;
	int status;

	/* Passes the name. */
	token = parser->position;
	wgsl_parse_advance(parser);

	/* The lexer marked the '<' that begins a template list. */
	arguments.first = 0;
	kind = wgsl_parse_peek(parser);
	if (kind == WGSL_TOKEN_TEMPLATE_START) {
		status = wgsl_parse_template(parser, &arguments);
		if (status != 0)
			return status;
	}

	/* The node covers the name and its list. */
	memset(&node, 0, sizeof(node));
	node.kind = WGSL_NODE_NAME;
	node.token = token;
	node.first = token;
	node.last = parser->position - 1U;
	node.a = arguments.first;
	status = wgsl_parse_node(parser, &node, made);
	if (status != 0)
		return status;

	/* Succeeded: the name is read. */
	return 0;
}

/* Reads the arguments of a call of the name just read. */
static int
expression_call(
	struct wgsl_parser *parser,
	uint32_t name,
	uint32_t *made)
{
	struct wgsl_node node;
	const struct wgsl_node *callee;
	struct wgsl_list arguments;
	int status;

	/* The arguments are a level deeper. */
	status = expression_enter(parser);
	if (status != 0)
		return status;
	wgsl_parse_advance(parser);

	/* The list ends with the ')', which it passes. */
	status = wgsl_parse_list(parser, WGSL_TOKEN_PARENTHESIS_RIGHT, &arguments);
	if (status != 0)
		return status;
	parser->nesting--;

	/* The call is named by the callee's name and runs to the ')'. */
	callee = wb_vector_at(&parser->nodes, name);
	memset(&node, 0, sizeof(node));
	node.kind = WGSL_NODE_CALL;
	node.token = callee->token;
	node.first = callee->first;
	node.last = parser->position - 1U;
	node.a = name;
	node.b = arguments.first;
	status = wgsl_parse_node(parser, &node, made);
	if (status != 0)
		return status;

	/* Succeeded: the call is read. */
	return 0;
}

/* Reads "(expression)", which makes no node; the node inside covers the parentheses. */
static int
expression_group(
	struct wgsl_parser *parser,
	uint32_t *made)
{
	struct wgsl_node *inner;
	uint32_t open;
	uint32_t node;
	int status;

	/* The contents are a level deeper. */
	status = expression_enter(parser);
	if (status != 0)
		return status;
	open = parser->position;
	wgsl_parse_advance(parser);

	/* Reads the expression and the ')' that ends it. */
	status = wgsl_parse_expression(parser, &node);
	if (status != 0)
		return status;
	status = wgsl_parse_expect(parser, WGSL_TOKEN_PARENTHESIS_RIGHT);
	if (status != 0)
		return status;
	parser->nesting--;

	/* The node grows to cover the parentheses. */
	inner = wb_vector_at(&parser->nodes, node);
	inner->first = open;
	inner->last = parser->position - 1U;
	*made = node;

	/* Succeeded: the group is read. */
	return 0;
}
