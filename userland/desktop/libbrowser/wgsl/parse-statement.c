/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reading the blocks and statements of a WGSL function.
 *
 * Statements recurse only through blocks, whose depth is bounded, so no source
 * can use up the stack; a chain of "else if" is read by a loop into one list
 * of branches.  Where a statement may stand (break, continue, return, discard)
 * and what it does is for a later stage.
 */

#include "wgsl/parse.h"
#include "wgsl/internal.h"

#include <errno.h>
#include <string.h>

/* What a block may hold besides statements. */
enum statement_role {
	STATEMENT_ROLE_ORDINARY,
	STATEMENT_ROLE_LOOP,		/* a loop's body, which may end with a continuing block */
	STATEMENT_ROLE_CONTINUING	/* a continuing block, which may end with a break if */
};

static int statement_block(struct wgsl_parser *parser, uint32_t start, uint32_t attributes, enum statement_role role, uint32_t *made, uint32_t *continuing);
static int statement_continuing(struct wgsl_parser *parser, uint32_t *made);
static int statement_break_if(struct wgsl_parser *parser, uint32_t *made);
static int statement_one(struct wgsl_parser *parser, uint32_t *made);
static int statement_compound(struct wgsl_parser *parser, uint32_t start, uint32_t attributes, uint32_t *made);
static int statement_keyword(struct wgsl_parser *parser, enum wgsl_node_kind kind, uint32_t *made);
static int statement_return(struct wgsl_parser *parser, uint32_t *made);
static int statement_simple(struct wgsl_parser *parser, uint32_t *made);
static int statement_discarding(struct wgsl_parser *parser, uint32_t *made);
static int statement_begins(enum wgsl_token_kind kind);
static int statement_is_change(enum wgsl_token_kind kind);
static int statement_assignable(const struct wgsl_parser *parser, uint32_t node);
static int statement_change(struct wgsl_parser *parser, uint32_t left, enum wgsl_token_kind sign, uint32_t *made);
static int statement_if(struct wgsl_parser *parser, uint32_t start, uint32_t attributes, uint32_t *made);
static int statement_branch(struct wgsl_parser *parser, uint32_t start, uint32_t *made);
static int statement_else(struct wgsl_parser *parser, uint32_t start, uint32_t *made);
static int statement_switch(struct wgsl_parser *parser, uint32_t start, uint32_t attributes, uint32_t *made);
static int statement_case(struct wgsl_parser *parser, uint32_t *values, uint32_t *made);
static int statement_selector(struct wgsl_parser *parser, uint32_t *values, struct wgsl_list *selectors);
static int statement_loop(struct wgsl_parser *parser, uint32_t start, uint32_t attributes, uint32_t *made);
static int statement_for(struct wgsl_parser *parser, uint32_t start, uint32_t attributes, uint32_t *made);
static int statement_while(struct wgsl_parser *parser, uint32_t start, uint32_t attributes, uint32_t *made);
static int statement_make(struct wgsl_parser *parser, struct wgsl_node *node, uint32_t *made);

/*
 * Reads a block, its attributes first: a function's body, or the block of an
 * if, a case, a for or a while.
 */
int
wgsl_parse_block(
	struct wgsl_parser *parser,
	uint32_t *made)
{
	uint32_t start;
	uint32_t attributes;
	int status;

	/* The attributes before the '{' belong to the block. */
	start = parser->position;
	attributes = 0;
	status = wgsl_parse_attributes(parser, &attributes);
	if (status != 0)
		return status;
	status = statement_block(parser, start, attributes, STATEMENT_ROLE_ORDINARY, made, NULL);
	if (status != 0)
		return status;

	/* Succeeded: the block is read. */
	return 0;
}

/*
 * Reads "{ statements }" of one role, the attributes read already from start.
 * For a loop's body, *continuing is set to its continuing block when it has
 * one.
 */
static int
statement_block(
	struct wgsl_parser *parser,
	uint32_t start,
	uint32_t attributes,
	enum statement_role role,
	uint32_t *made,
	uint32_t *continuing)
{
	struct wgsl_node node;
	struct wgsl_list statements;
	enum wgsl_token_kind kind;
	enum wgsl_token_kind following;
	uint32_t open;
	uint32_t one;
	int status;

	/* Refuses a '{' that is missing or a level too deep. */
	open = parser->position;
	kind = wgsl_parse_peek(parser);
	if (kind != WGSL_TOKEN_BRACE_LEFT) {
		status = wgsl_parse_expect(parser, WGSL_TOKEN_BRACE_LEFT);
		return status;
	}
	if (parser->blocks >= WGSL_MAX_BLOCKS) {
		status = wgsl_parse_refuse(parser, open, "the statements are nested more than 127 deep");
		return status;
	}
	parser->blocks++;
	wgsl_parse_advance(parser);

	/* Reads statements up to the '}'; a lone ';' is nothing. */
	memset(&statements, 0, sizeof(statements));
	for (;;) {
		kind = wgsl_parse_peek(parser);
		if (kind == WGSL_TOKEN_BRACE_RIGHT || kind == WGSL_TOKEN_END)
			break;
		if (kind == WGSL_TOKEN_SEMICOLON) {
			wgsl_parse_advance(parser);
			continue;
		}

		/* The continuing block is the last thing of a loop's body. */
		if (role == STATEMENT_ROLE_LOOP && kind == WGSL_TOKEN_CONTINUING) {
			status = statement_continuing(parser, continuing);
			if (status != 0)
				return status;
			break;
		}

		/* A break if is the last statement of a continuing block. */
		following = WGSL_TOKEN_END;
		if (kind == WGSL_TOKEN_BREAK)
			following = parser->tokens[parser->position + 1U].kind;
		if (role == STATEMENT_ROLE_CONTINUING && following == WGSL_TOKEN_IF) {
			status = statement_break_if(parser, &one);
			if (status != 0)
				return status;
			status = wgsl_parse_expect(parser, WGSL_TOKEN_SEMICOLON);
			if (status != 0)
				return status;
			wgsl_parse_append(parser, &statements, one);
			break;
		}

		/* Anything else is a statement. */
		status = statement_one(parser, &one);
		if (status != 0)
			return status;
		wgsl_parse_append(parser, &statements, one);
	}
	status = wgsl_parse_expect(parser, WGSL_TOKEN_BRACE_RIGHT);
	if (status != 0)
		return status;
	parser->blocks--;

	/* The block is named by its '{' and runs to its '}'. */
	memset(&node, 0, sizeof(node));
	node.kind = WGSL_NODE_BLOCK;
	node.token = open;
	node.first = start;
	node.attributes = attributes;
	node.a = statements.first;
	status = statement_make(parser, &node, made);
	if (status != 0)
		return status;

	/* Succeeded: the block is read. */
	return 0;
}

/* Reads "continuing { ... }" with the attributes of its block. */
static int
statement_continuing(
	struct wgsl_parser *parser,
	uint32_t *made)
{
	uint32_t start;
	uint32_t attributes;
	int status;

	/* Passes the keyword, then reads a block that may end with a break if. */
	wgsl_parse_advance(parser);
	start = parser->position;
	attributes = 0;
	status = wgsl_parse_attributes(parser, &attributes);
	if (status != 0)
		return status;
	status = statement_block(parser, start, attributes, STATEMENT_ROLE_CONTINUING, made, NULL);
	if (status != 0)
		return status;

	/* Succeeded: the continuing block is read. */
	return 0;
}

/* Reads "break if condition". */
static int
statement_break_if(
	struct wgsl_parser *parser,
	uint32_t *made)
{
	struct wgsl_node node;
	uint32_t keyword;
	uint32_t condition;
	int status;

	/* Passes both keywords. */
	keyword = parser->position;
	wgsl_parse_advance(parser);
	wgsl_parse_advance(parser);
	status = wgsl_parse_expression(parser, &condition);
	if (status != 0)
		return status;

	/* The node covers the keywords and the condition. */
	memset(&node, 0, sizeof(node));
	node.kind = WGSL_NODE_BREAK_IF;
	node.token = keyword;
	node.first = keyword;
	node.a = condition;
	status = statement_make(parser, &node, made);
	if (status != 0)
		return status;

	/* Succeeded: the break if is read. */
	return 0;
}

/* Reads one statement with its ';', if it has one. */
static int
statement_one(
	struct wgsl_parser *parser,
	uint32_t *made)
{
	enum wgsl_token_kind kind;
	uint32_t start;
	uint32_t attributes;
	int status;

	/* Attributes stand before the statements that have blocks only. */
	start = parser->position;
	attributes = 0;
	kind = wgsl_parse_peek(parser);
	if (kind == WGSL_TOKEN_AT) {
		status = wgsl_parse_attributes(parser, &attributes);
		if (status != 0)
			return status;
		kind = wgsl_parse_peek(parser);
		if (kind != WGSL_TOKEN_BRACE_LEFT && kind != WGSL_TOKEN_IF && kind != WGSL_TOKEN_SWITCH &&
		    kind != WGSL_TOKEN_LOOP && kind != WGSL_TOKEN_FOR && kind != WGSL_TOKEN_WHILE) {
			status = wgsl_parse_attribute_misplaced(parser);
			return status;
		}
	}

	/* The first token names the statement; those with blocks take no ';'. */
	switch (kind) {
	case WGSL_TOKEN_BRACE_LEFT:
	case WGSL_TOKEN_IF:
	case WGSL_TOKEN_SWITCH:
	case WGSL_TOKEN_LOOP:
	case WGSL_TOKEN_FOR:
	case WGSL_TOKEN_WHILE:
		status = statement_compound(parser, start, attributes, made);
		return status;
	case WGSL_TOKEN_VAR:
	case WGSL_TOKEN_LET:
	case WGSL_TOKEN_CONST:
		status = wgsl_parse_value(parser, 0U, made);
		break;
	case WGSL_TOKEN_CONST_ASSERT:
		status = wgsl_parse_const_assert(parser, made);
		break;
	case WGSL_TOKEN_RETURN:
		status = statement_return(parser, made);
		break;
	case WGSL_TOKEN_BREAK:
		status = statement_keyword(parser, WGSL_NODE_BREAK, made);
		break;
	case WGSL_TOKEN_CONTINUE:
		status = statement_keyword(parser, WGSL_NODE_CONTINUE, made);
		break;
	case WGSL_TOKEN_DISCARD:
		status = statement_keyword(parser, WGSL_NODE_DISCARD, made);
		break;
	default:
		status = statement_simple(parser, made);
		break;
	}
	if (status != 0)
		return status;
	status = wgsl_parse_expect(parser, WGSL_TOKEN_SEMICOLON);
	if (status != 0)
		return status;

	/* Succeeded: the statement is read. */
	return 0;
}

/* Reads a block, if, switch, loop, for or while, the attributes read already from start. */
static int
statement_compound(
	struct wgsl_parser *parser,
	uint32_t start,
	uint32_t attributes,
	uint32_t *made)
{
	enum wgsl_token_kind kind;
	int status;

	/* The token at the position says which one. */
	kind = wgsl_parse_peek(parser);
	switch (kind) {
	case WGSL_TOKEN_IF:
		status = statement_if(parser, start, attributes, made);
		break;
	case WGSL_TOKEN_SWITCH:
		status = statement_switch(parser, start, attributes, made);
		break;
	case WGSL_TOKEN_LOOP:
		status = statement_loop(parser, start, attributes, made);
		break;
	case WGSL_TOKEN_FOR:
		status = statement_for(parser, start, attributes, made);
		break;
	case WGSL_TOKEN_WHILE:
		status = statement_while(parser, start, attributes, made);
		break;
	default:
		status = statement_block(parser, start, attributes, STATEMENT_ROLE_ORDINARY, made, NULL);
		break;
	}
	if (status != 0)
		return status;

	/* Succeeded: the statement is read. */
	return 0;
}

/* Reads break, continue or discard. */
static int
statement_keyword(
	struct wgsl_parser *parser,
	enum wgsl_node_kind kind,
	uint32_t *made)
{
	struct wgsl_node node;
	int status;

	/* The keyword is the whole statement. */
	memset(&node, 0, sizeof(node));
	node.kind = (uint16_t)kind;
	node.token = parser->position;
	node.first = parser->position;
	wgsl_parse_advance(parser);
	status = statement_make(parser, &node, made);
	if (status != 0)
		return status;

	/* Succeeded: the statement is read. */
	return 0;
}

/* Reads "return" and the value it may have. */
static int
statement_return(
	struct wgsl_parser *parser,
	uint32_t *made)
{
	struct wgsl_node node;
	enum wgsl_token_kind kind;
	uint32_t keyword;
	uint32_t value;
	int status;

	/* Anything but a ';' after the keyword is the value. */
	keyword = parser->position;
	wgsl_parse_advance(parser);
	value = 0;
	kind = wgsl_parse_peek(parser);
	if (kind != WGSL_TOKEN_SEMICOLON) {
		status = wgsl_parse_expression(parser, &value);
		if (status != 0)
			return status;
	}

	/* The node covers the keyword and the value. */
	memset(&node, 0, sizeof(node));
	node.kind = WGSL_NODE_RETURN;
	node.token = keyword;
	node.first = keyword;
	node.a = value;
	status = statement_make(parser, &node, made);
	if (status != 0)
		return status;

	/* Succeeded: the return is read. */
	return 0;
}

/*
 * Reads an assignment, a step or a call, which may also begin or advance a
 * for.  It stops before the ';' or ')' that ends it.
 */
static int
statement_simple(
	struct wgsl_parser *parser,
	uint32_t *made)
{
	struct wgsl_node node;
	const struct wgsl_node *left_node;
	enum wgsl_token_kind kind;
	uint32_t start;
	uint32_t left;
	int begins;
	int change;
	int status;

	/* "_ = value" throws the value away. */
	kind = wgsl_parse_peek(parser);
	if (kind == WGSL_TOKEN_UNDERSCORE) {
		status = statement_discarding(parser, made);
		return status;
	}

	/*
	 * A name, '(', '*' and '&' begin a statement.  A sign or a literal does
	 * not, but is read as an operand so that an assignment to it can be told
	 * apart from text that is no statement at all.
	 */
	begins = statement_begins(kind);
	if (begins < 0) {
		status = wgsl_parse_unexpected(parser, "a statement");
		return status;
	}
	start = parser->position;
	status = wgsl_parse_unary(parser, &left);
	if (status != 0)
		return status;

	/* An assignment or a step, if the operand can take one. */
	kind = wgsl_parse_peek(parser);
	change = statement_is_change(kind);
	if (change != 0) {
		status = statement_change(parser, left, kind, made);
		return status;
	}
	if (begins == 0) {
		parser->position = start;
		status = wgsl_parse_unexpected(parser, "a statement");
		return status;
	}

	/* Otherwise only a call, not in parentheses, is a statement. */
	left_node = wb_vector_at(&parser->nodes, left);
	if (left_node->kind != WGSL_NODE_CALL || parser->tokens[start].kind == WGSL_TOKEN_PARENTHESIS_LEFT) {
		status = wgsl_parse_unexpected(parser, "an assignment");
		return status;
	}
	memset(&node, 0, sizeof(node));
	node.kind = WGSL_NODE_CALL_STATEMENT;
	node.token = left_node->token;
	node.first = left_node->first;
	node.a = left;
	status = statement_make(parser, &node, made);
	if (status != 0)
		return status;

	/* Succeeded: the call is a statement. */
	return 0;
}

/* Reads "_ = value". */
static int
statement_discarding(
	struct wgsl_parser *parser,
	uint32_t *made)
{
	struct wgsl_node node;
	uint32_t underscore;
	uint32_t sign;
	uint32_t value;
	int status;

	/* Only a plain '=' may follow the '_'. */
	underscore = parser->position;
	wgsl_parse_advance(parser);
	sign = parser->position;
	status = wgsl_parse_expect(parser, WGSL_TOKEN_ASSIGN);
	if (status != 0)
		return status;
	status = wgsl_parse_expression(parser, &value);
	if (status != 0)
		return status;

	/* There is no left side. */
	memset(&node, 0, sizeof(node));
	node.kind = WGSL_NODE_ASSIGN;
	node.detail = (uint16_t)WGSL_TOKEN_ASSIGN;
	node.token = sign;
	node.first = underscore;
	node.b = value;
	status = statement_make(parser, &node, made);
	if (status != 0)
		return status;

	/* Succeeded: the discarding is read. */
	return 0;
}

/*
 * What a token that is no keyword may do at the start of a statement: 1 begins
 * one, 0 begins an operand only, -1 neither.
 */
static int
statement_begins(
	enum wgsl_token_kind kind)
{
	/* The tokens of an operand that may be assigned to, then the others. */
	switch (kind) {
	case WGSL_TOKEN_IDENTIFIER:
	case WGSL_TOKEN_PARENTHESIS_LEFT:
	case WGSL_TOKEN_STAR:
	case WGSL_TOKEN_AND:
	case WGSL_TOKEN_AND_AND:
		return 1;
	case WGSL_TOKEN_MINUS:
	case WGSL_TOKEN_MINUS_MINUS:
	case WGSL_TOKEN_BANG:
	case WGSL_TOKEN_TILDE:
	case WGSL_TOKEN_INTEGER:
	case WGSL_TOKEN_FLOAT:
	case WGSL_TOKEN_TRUE:
	case WGSL_TOKEN_FALSE:
		return 0;
	default:
		break;
	}

	/* Anything else is no operand. */
	return -1;
}

/* Whether a sign changes what stands before it. */
static int
statement_is_change(
	enum wgsl_token_kind kind)
{
	if (kind == WGSL_TOKEN_ASSIGN || kind == WGSL_TOKEN_PLUS_PLUS || kind == WGSL_TOKEN_MINUS_MINUS)
		return 1;

	/* The compound assignments stand together among the kinds. */
	if (kind >= WGSL_TOKEN_PLUS_ASSIGN && kind <= WGSL_TOKEN_SHIFT_RIGHT_ASSIGN)
		return 1;

	/* Anything else changes nothing. */
	return 0;
}

/*
 * Whether an expression has the shape of a place to store into: a name or a
 * call, under '*', '&', indexes and members.
 */
static int
statement_assignable(
	const struct wgsl_parser *parser,
	uint32_t node)
{
	const struct wgsl_node *at;

	/* Goes down to what the signs and suffixes apply to. */
	for (;;) {
		at = wb_vector_at(&parser->nodes, node);
		if (at->kind == WGSL_NODE_UNARY && (at->detail == WGSL_TOKEN_STAR || at->detail == WGSL_TOKEN_AND))
			node = at->a;
		else if (at->kind == WGSL_NODE_INDEX || at->kind == WGSL_NODE_ACCESS)
			node = at->a;
		else
			break;
	}
	if (at->kind == WGSL_NODE_NAME || at->kind == WGSL_NODE_CALL)
		return 1;

	/* Anything else cannot be stored into. */
	return 0;
}

/* Reads the rest of "left = value", "left += value", "left++" or "left--". */
static int
statement_change(
	struct wgsl_parser *parser,
	uint32_t left,
	enum wgsl_token_kind sign,
	uint32_t *made)
{
	struct wgsl_node node;
	const struct wgsl_node *left_node;
	const struct wgsl_token *first;
	const struct wgsl_token *last;
	uint32_t token;
	uint32_t value;
	int assignable;
	int status;

	/* Refuses a left side that is no place to store into, covering it. */
	assignable = statement_assignable(parser, left);
	left_node = wb_vector_at(&parser->nodes, left);
	if (assignable == 0) {
		first = &parser->tokens[left_node->first];
		last = &parser->tokens[left_node->last];
		wgsl_error_set(parser->error, first->offset, last->offset + last->length - first->offset, "this cannot be assigned to");
		return EINVAL;
	}

	/* The node begins with the left side. */
	memset(&node, 0, sizeof(node));
	node.first = left_node->first;
	node.a = left;

	/* A step has no value; an assignment has one. */
	token = parser->position;
	wgsl_parse_advance(parser);
	value = 0;
	if (sign == WGSL_TOKEN_PLUS_PLUS || sign == WGSL_TOKEN_MINUS_MINUS) {
		node.kind = WGSL_NODE_STEP;
	} else {
		node.kind = WGSL_NODE_ASSIGN;
		status = wgsl_parse_expression(parser, &value);
		if (status != 0)
			return status;
	}

	/* The node is named by the sign. */
	node.detail = (uint16_t)sign;
	node.token = token;
	node.b = value;
	status = statement_make(parser, &node, made);
	if (status != 0)
		return status;

	/* Succeeded: the change is read. */
	return 0;
}

/* Reads "if condition block", with any number of "else if" and an "else". */
static int
statement_if(
	struct wgsl_parser *parser,
	uint32_t start,
	uint32_t attributes,
	uint32_t *made)
{
	struct wgsl_node node;
	struct wgsl_list branches;
	enum wgsl_token_kind kind;
	uint32_t keyword;
	uint32_t branch;
	uint32_t one;
	int status;

	/* Each branch is read in turn, so a long chain is a list and not a deep tree. */
	keyword = parser->position;
	branch = parser->position;
	memset(&branches, 0, sizeof(branches));
	for (;;) {
		status = statement_branch(parser, branch, &one);
		if (status != 0)
			return status;
		wgsl_parse_append(parser, &branches, one);

		/* An "else" after the block goes on with the chain. */
		kind = wgsl_parse_peek(parser);
		if (kind != WGSL_TOKEN_ELSE)
			break;
		branch = parser->position;
		wgsl_parse_advance(parser);
		kind = wgsl_parse_peek(parser);
		if (kind == WGSL_TOKEN_IF)
			continue;

		/* The last else has no condition. */
		status = statement_else(parser, branch, &one);
		if (status != 0)
			return status;
		wgsl_parse_append(parser, &branches, one);
		break;
	}

	/* The if holds its branches as one list. */
	memset(&node, 0, sizeof(node));
	node.kind = WGSL_NODE_IF;
	node.token = keyword;
	node.first = start;
	node.attributes = attributes;
	node.a = branches.first;
	status = statement_make(parser, &node, made);
	if (status != 0)
		return status;

	/* Succeeded: the if is read. */
	return 0;
}

/* Reads "if condition block" as one branch, which begins at start (its "else" or its "if"). */
static int
statement_branch(
	struct wgsl_parser *parser,
	uint32_t start,
	uint32_t *made)
{
	struct wgsl_node node;
	uint32_t keyword;
	uint32_t condition;
	uint32_t block;
	int status;

	/* Passes the "if" and reads the condition and the block. */
	keyword = parser->position;
	wgsl_parse_advance(parser);
	status = wgsl_parse_expression(parser, &condition);
	if (status != 0)
		return status;
	status = wgsl_parse_block(parser, &block);
	if (status != 0)
		return status;

	/* The branch holds the condition and the block. */
	memset(&node, 0, sizeof(node));
	node.kind = WGSL_NODE_BRANCH;
	node.token = keyword;
	node.first = start;
	node.a = condition;
	node.b = block;
	status = statement_make(parser, &node, made);
	if (status != 0)
		return status;

	/* Succeeded: the branch is read. */
	return 0;
}

/* Reads the block of an "else" that begins at start. */
static int
statement_else(
	struct wgsl_parser *parser,
	uint32_t start,
	uint32_t *made)
{
	struct wgsl_node node;
	uint32_t block;
	int status;

	/* The "else" is passed already. */
	status = wgsl_parse_block(parser, &block);
	if (status != 0)
		return status;

	/* A branch without a condition. */
	memset(&node, 0, sizeof(node));
	node.kind = WGSL_NODE_BRANCH;
	node.token = start;
	node.first = start;
	node.b = block;
	status = statement_make(parser, &node, made);
	if (status != 0)
		return status;

	/* Succeeded: the branch is read. */
	return 0;
}

/* Reads "switch value { cases }"; its "{" does not count as a level of blocks. */
static int
statement_switch(
	struct wgsl_parser *parser,
	uint32_t start,
	uint32_t attributes,
	uint32_t *made)
{
	struct wgsl_node node;
	struct wgsl_list cases;
	enum wgsl_token_kind kind;
	uint32_t keyword;
	uint32_t selector;
	uint32_t body_start;
	uint32_t body_attributes;
	uint32_t open;
	uint32_t block;
	uint32_t values;
	uint32_t one;
	int status;

	/* Passes the keyword, the value and the attributes of the body with its '{'. */
	keyword = parser->position;
	wgsl_parse_advance(parser);
	status = wgsl_parse_expression(parser, &selector);
	if (status != 0)
		return status;
	body_start = parser->position;
	body_attributes = 0;
	status = wgsl_parse_attributes(parser, &body_attributes);
	if (status != 0)
		return status;
	open = parser->position;
	status = wgsl_parse_expect(parser, WGSL_TOKEN_BRACE_LEFT);
	if (status != 0)
		return status;

	/* One case at least, and nothing but cases. */
	memset(&cases, 0, sizeof(cases));
	values = 0;
	for (;;) {
		kind = wgsl_parse_peek(parser);
		if (kind != WGSL_TOKEN_CASE && kind != WGSL_TOKEN_DEFAULT)
			break;

		/* Reads one clause and adds it. */
		status = statement_case(parser, &values, &one);
		if (status != 0)
			return status;
		wgsl_parse_append(parser, &cases, one);
	}
	if (cases.count == 0U) {
		status = wgsl_parse_unexpected(parser, "a case");
		return status;
	}
	status = wgsl_parse_expect(parser, WGSL_TOKEN_BRACE_RIGHT);
	if (status != 0)
		return status;

	/* The body is a block whose list is the cases. */
	memset(&node, 0, sizeof(node));
	node.kind = WGSL_NODE_BLOCK;
	node.token = open;
	node.first = body_start;
	node.attributes = body_attributes;
	node.a = cases.first;
	status = statement_make(parser, &node, &block);
	if (status != 0)
		return status;

	/* The body is a block whose list is the cases. */
	memset(&node, 0, sizeof(node));
	node.kind = WGSL_NODE_SWITCH;
	node.token = keyword;
	node.first = start;
	node.attributes = attributes;
	node.a = selector;
	node.b = block;
	status = statement_make(parser, &node, made);
	if (status != 0)
		return status;

	/* Succeeded: the switch is read. */
	return 0;
}

/* Reads "case value, ... : block" or "default : block"; *values counts the values of the whole switch. */
static int
statement_case(
	struct wgsl_parser *parser,
	uint32_t *values,
	uint32_t *made)
{
	struct wgsl_node node;
	struct wgsl_list selectors;
	enum wgsl_token_kind kind;
	uint32_t keyword;
	uint32_t block;
	int status;

	/* A "default" clause has that one value; a "case" lists its values. */
	keyword = parser->position;
	memset(&selectors, 0, sizeof(selectors));
	kind = wgsl_parse_peek(parser);
	if (kind == WGSL_TOKEN_DEFAULT) {
		status = statement_selector(parser, values, &selectors);
		if (status != 0)
			return status;
	} else {
		wgsl_parse_advance(parser);
		for (;;) {
			status = statement_selector(parser, values, &selectors);
			if (status != 0)
				return status;

			/* A ',' may follow the last value. */
			kind = wgsl_parse_peek(parser);
			if (kind != WGSL_TOKEN_COMMA)
				break;
			wgsl_parse_advance(parser);
			kind = wgsl_parse_peek(parser);
			if (kind == WGSL_TOKEN_COLON || kind == WGSL_TOKEN_BRACE_LEFT || kind == WGSL_TOKEN_AT)
				break;
		}
	}

	/* The ':' is optional. */
	kind = wgsl_parse_peek(parser);
	if (kind == WGSL_TOKEN_COLON)
		wgsl_parse_advance(parser);
	status = wgsl_parse_block(parser, &block);
	if (status != 0)
		return status;

	/* The clause holds its values and its block. */
	memset(&node, 0, sizeof(node));
	node.kind = WGSL_NODE_CASE;
	node.token = keyword;
	node.first = keyword;
	node.a = selectors.first;
	node.b = block;
	status = statement_make(parser, &node, made);
	if (status != 0)
		return status;

	/* Succeeded: the case is read. */
	return 0;
}

/* Reads one value of a case, an expression or "default", and adds it to the list. */
static int
statement_selector(
	struct wgsl_parser *parser,
	uint32_t *values,
	struct wgsl_list *selectors)
{
	struct wgsl_node node;
	enum wgsl_token_kind kind;
	uint32_t one;
	int status;

	/* The values of a whole switch are bounded. */
	if (*values >= WGSL_MAX_SELECTORS) {
		status = wgsl_parse_refuse(parser, parser->position, "a switch cannot have more than 1023 case values");
		return status;
	}

	/* A "default" is a value of its own. */
	kind = wgsl_parse_peek(parser);
	if (kind == WGSL_TOKEN_DEFAULT) {
		memset(&node, 0, sizeof(node));
		node.kind = WGSL_NODE_DEFAULT;
		node.token = parser->position;
		node.first = parser->position;
		wgsl_parse_advance(parser);
		status = statement_make(parser, &node, &one);
	} else {
		status = wgsl_parse_expression(parser, &one);
	}
	if (status != 0)
		return status;
	wgsl_parse_append(parser, selectors, one);
	(*values)++;

	/* Succeeded: the value is in the list. */
	return 0;
}

/* Reads "loop attributes { statements continuing }". */
static int
statement_loop(
	struct wgsl_parser *parser,
	uint32_t start,
	uint32_t attributes,
	uint32_t *made)
{
	struct wgsl_node node;
	uint32_t keyword;
	uint32_t body_start;
	uint32_t body_attributes;
	uint32_t body;
	uint32_t continuing;
	int status;

	/* Passes the keyword and reads the body with its continuing block. */
	keyword = parser->position;
	wgsl_parse_advance(parser);
	body_start = parser->position;
	body_attributes = 0;
	status = wgsl_parse_attributes(parser, &body_attributes);
	if (status != 0)
		return status;
	continuing = 0;
	status = statement_block(parser, body_start, body_attributes, STATEMENT_ROLE_LOOP, &body, &continuing);
	if (status != 0)
		return status;

	/* The loop holds its two blocks. */
	memset(&node, 0, sizeof(node));
	node.kind = WGSL_NODE_LOOP;
	node.token = keyword;
	node.first = start;
	node.attributes = attributes;
	node.a = body;
	node.b = continuing;
	status = statement_make(parser, &node, made);
	if (status != 0)
		return status;

	/* Succeeded: the loop is read. */
	return 0;
}

/* Reads "for (start; condition; update) block", each of the three optional. */
static int
statement_for(
	struct wgsl_parser *parser,
	uint32_t start,
	uint32_t attributes,
	uint32_t *made)
{
	struct wgsl_node node;
	enum wgsl_token_kind kind;
	uint32_t keyword;
	uint32_t initializer;
	uint32_t condition;
	uint32_t update;
	uint32_t block;
	int status;

	/* Passes the keyword and the '('. */
	keyword = parser->position;
	wgsl_parse_advance(parser);
	status = wgsl_parse_expect(parser, WGSL_TOKEN_PARENTHESIS_LEFT);
	if (status != 0)
		return status;

	/* The start is a value declaration or a simple statement. */
	initializer = 0;
	kind = wgsl_parse_peek(parser);
	if (kind != WGSL_TOKEN_SEMICOLON) {
		if (kind == WGSL_TOKEN_VAR || kind == WGSL_TOKEN_LET || kind == WGSL_TOKEN_CONST)
			status = wgsl_parse_value(parser, 0U, &initializer);
		else
			status = statement_simple(parser, &initializer);
		if (status != 0)
			return status;
	}
	status = wgsl_parse_expect(parser, WGSL_TOKEN_SEMICOLON);
	if (status != 0)
		return status;

	/* The condition; a ')' in its place means a ';' is missing. */
	condition = 0;
	kind = wgsl_parse_peek(parser);
	if (kind != WGSL_TOKEN_SEMICOLON && kind != WGSL_TOKEN_PARENTHESIS_RIGHT) {
		status = wgsl_parse_expression(parser, &condition);
		if (status != 0)
			return status;
	}
	status = wgsl_parse_expect(parser, WGSL_TOKEN_SEMICOLON);
	if (status != 0)
		return status;

	/* The update is a simple statement. */
	update = 0;
	kind = wgsl_parse_peek(parser);
	if (kind != WGSL_TOKEN_PARENTHESIS_RIGHT) {
		status = statement_simple(parser, &update);
		if (status != 0)
			return status;
	}
	status = wgsl_parse_expect(parser, WGSL_TOKEN_PARENTHESIS_RIGHT);
	if (status != 0)
		return status;
	status = wgsl_parse_block(parser, &block);
	if (status != 0)
		return status;

	/* The for holds its three parts and its block. */
	memset(&node, 0, sizeof(node));
	node.kind = WGSL_NODE_FOR;
	node.token = keyword;
	node.first = start;
	node.attributes = attributes;
	node.a = initializer;
	node.b = condition;
	node.c = update;
	node.d = block;
	status = statement_make(parser, &node, made);
	if (status != 0)
		return status;

	/* Succeeded: the for is read. */
	return 0;
}

/* Reads "while condition block". */
static int
statement_while(
	struct wgsl_parser *parser,
	uint32_t start,
	uint32_t attributes,
	uint32_t *made)
{
	struct wgsl_node node;
	uint32_t keyword;
	uint32_t condition;
	uint32_t block;
	int status;

	/* Passes the keyword and reads the condition and the block. */
	keyword = parser->position;
	wgsl_parse_advance(parser);
	status = wgsl_parse_expression(parser, &condition);
	if (status != 0)
		return status;
	status = wgsl_parse_block(parser, &block);
	if (status != 0)
		return status;

	/* The while holds its condition and its block. */
	memset(&node, 0, sizeof(node));
	node.kind = WGSL_NODE_WHILE;
	node.token = keyword;
	node.first = start;
	node.attributes = attributes;
	node.a = condition;
	node.b = block;
	status = statement_make(parser, &node, made);
	if (status != 0)
		return status;

	/* Succeeded: the while is read. */
	return 0;
}

/* Adds a node that ends at the token before the position. */
static int
statement_make(
	struct wgsl_parser *parser,
	struct wgsl_node *node,
	uint32_t *made)
{
	int status;

	/* The node ends at the token just passed. */
	node->last = parser->position - 1U;
	status = wgsl_parse_node(parser, node, made);
	if (status != 0)
		return status;

	/* Succeeded: the node has its number. */
	return 0;
}
