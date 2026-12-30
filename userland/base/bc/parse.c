/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The grammar of bc's expressions (POSIX XCU bc), from the operators that
 * bind loosest: the relations, assignment (to the right, to a variable
 * only), + and -, * / and %, ^ (to the right), unary -, and ++ and --.  A
 * number, a name, a group in parentheses and the built-in functions are the
 * operands.  A newline ends a line and nothing after it is read.
 */

#include "userland/base/bc/parse.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How deeply one expression may nest. */
#define PARSE_DEPTH_MAXIMUM	128U

/*
 * The parse of one line: the source, how deeply it is nested, and why it
 * stopped, NULL while it has not.
 */
struct parser {
	struct bc_lexer *lexer;
	unsigned depth;
	const char *message;
};

static struct bc_node *parse_statement(struct parser *parser);
static struct bc_node *parse_expression(struct parser *parser);
static struct bc_node *parse_assignment(struct parser *parser);
static struct bc_node *parse_sum(struct parser *parser);
static struct bc_node *parse_product(struct parser *parser);
static struct bc_node *parse_power(struct parser *parser);
static struct bc_node *parse_unary(struct parser *parser);
static struct bc_node *parse_primary(struct parser *parser);
static struct bc_node *parse_variable(struct parser *parser);
static struct bc_node *parse_prefix_adjust(struct parser *parser);
static struct bc_node *parse_postfix(struct parser *parser, struct bc_node *target);
static struct bc_node *parse_group(struct parser *parser);
static struct bc_node *parse_call_of(struct parser *parser, enum bc_node_kind kind);
static struct bc_node *new_node(struct parser *parser, enum bc_node_kind kind, struct bc_node *left, struct bc_node *right);
static struct bc_node *new_text_node(struct parser *parser, enum bc_node_kind kind);
static int enter(struct parser *parser);
static int is_name_token(enum bc_token kind);
static int is_assignable(const struct bc_node *node);
static void fail(struct parser *parser, const char *message);
static void skip_line(struct bc_lexer *lexer);

/*
 * Parses the statements of the next line.
 */
int
bc_parse_line(
	struct bc_lexer *lexer,
	struct bc_node **tree)
{
	struct parser parser;
	struct bc_node *first;
	struct bc_node *last;
	struct bc_node *statement;
	enum bc_token kind;

	/* Nothing is read after quit, nor after the end. */
	*tree = NULL;
	if (lexer->quit)
		return 1;
	kind = bc_lexer_peek(lexer);
	if (kind == BC_TOKEN_END)
		return 1;

	/* The statements of the line, separated by semicolons. */
	parser.lexer = lexer;
	parser.depth = 0;
	parser.message = NULL;
	first = NULL;
	last = NULL;
	for (;;) {
		kind = bc_lexer_peek(lexer);
		if (kind == BC_TOKEN_END)
			break;
		if (kind == BC_TOKEN_NEWLINE) {
			bc_lexer_take(lexer);
			break;
		}
		if (kind == BC_TOKEN_SEMICOLON) {
			bc_lexer_take(lexer);
			continue;
		}

		/* quit ends bc once what came before it on the line has run. */
		if (kind == BC_TOKEN_QUIT) {
			lexer->quit = 1;
			statement = new_node(&parser, BC_QUIT, NULL, NULL);
		} else {
			statement = parse_statement(&parser);
		}
		if (statement == NULL)
			break;

		/* The statement joins the list. */
		if (last == NULL)
			first = statement;
		else
			last->next = statement;
		last = statement;
		if (lexer->quit)
			break;

		/* A statement ends at a semicolon, the line or the source. */
		kind = bc_lexer_peek(lexer);
		if (kind != BC_TOKEN_SEMICOLON && kind != BC_TOKEN_NEWLINE && kind != BC_TOKEN_END) {
			fail(&parser, "syntax error");
			break;
		}
	}

	/* An error drops the whole line. */
	if (parser.message != NULL) {
		fprintf(stderr, "bc: %s:%u: %s\n", lexer->name, lexer->token_line, parser.message);
		bc_node_free(first);
		skip_line(lexer);
		return -1;
	}

	/* Succeeded: the statements. */
	*tree = first;
	return 0;
}

/*
 * Frees a tree and the statements after it.  Left children are rotated
 * above their parents on the way, so that a long sum takes no stack.
 */
void
bc_node_free(
	struct bc_node *node)
{
	struct bc_node *child;
	struct bc_node *following;

	/* Each node of the list, and of its tree. */
	while (node != NULL) {
		if (node->left != NULL) {
			child = node->left;
			node->left = child->right;
			child->right = node;
			node = child;
			continue;
		}

		/* The node goes; its right child is next, or else its list. */
		following = node->right;
		if (following == NULL)
			following = node->next;
		else if (node->next != NULL)
			bc_node_free(node->next);
		free(node->text);
		free(node);
		node = following;
	}
}

/* A statement: an expression, whose value is written unless it assigns. */
static struct bc_node *
parse_statement(
	struct parser *parser)
{
	struct bc_node *expression;
	struct bc_node *statement;
	enum bc_node_kind kind;
	enum bc_token token;
	int grouped;

	/* A statement in parentheses writes what it assigns. */
	grouped = 0;
	token = bc_lexer_peek(parser->lexer);
	if (token == BC_TOKEN_LEFT)
		grouped = 1;
	expression = parse_expression(parser);
	if (expression == NULL)
		return NULL;

	/* The statement over it. */
	kind = BC_PRINT;
	if (expression->kind == BC_ASSIGN && !grouped)
		kind = BC_DISCARD;
	statement = new_node(parser, kind, expression, NULL);
	return statement;
}

/* The relations, which bind loosest. */
static struct bc_node *
parse_expression(
	struct parser *parser)
{
	struct bc_node *left;
	struct bc_node *right;
	enum bc_node_kind operation;
	enum bc_token kind;

	/* Left to right. */
	left = parse_assignment(parser);
	while (left != NULL) {
		kind = bc_lexer_peek(parser->lexer);
		if (kind != BC_TOKEN_RELATION)
			break;
		operation = parser->lexer->operation;
		bc_lexer_take(parser->lexer);
		right = parse_assignment(parser);
		if (right == NULL) {
			bc_node_free(left);
			return NULL;
		}
		left = new_node(parser, operation, left, right);
	}

	/* Succeeded: the expression, or NULL after an error. */
	return left;
}

/* An assignment, or a sum. */
static struct bc_node *
parse_assignment(
	struct parser *parser)
{
	struct bc_node *left;
	struct bc_node *right;
	struct bc_node *assignment;
	enum bc_node_kind operation;
	enum bc_token kind;
	int named;
	int entered;
	int assignable;

	/* Only an expression that starts with a name can be assigned to. */
	kind = bc_lexer_peek(parser->lexer);
	named = is_name_token(kind);
	left = parse_sum(parser);
	if (left == NULL)
		return NULL;

	/* Without = after a variable it is a sum. */
	kind = bc_lexer_peek(parser->lexer);
	if (kind != BC_TOKEN_ASSIGN || !named)
		return left;
	assignable = is_assignable(left);
	if (!assignable)
		return left;

	/* The value, itself an assignment maybe: to the right. */
	operation = parser->lexer->operation;
	bc_lexer_take(parser->lexer);
	entered = enter(parser);
	if (!entered) {
		bc_node_free(left);
		return NULL;
	}
	right = parse_assignment(parser);
	parser->depth--;
	if (right == NULL) {
		bc_node_free(left);
		return NULL;
	}
	assignment = new_node(parser, BC_ASSIGN, left, right);
	if (assignment == NULL)
		return NULL;

	/* Succeeded: the assignment. */
	assignment->operation = operation;
	return assignment;
}

/* Terms added and subtracted, left to right. */
static struct bc_node *
parse_sum(
	struct parser *parser)
{
	struct bc_node *left;
	struct bc_node *right;
	enum bc_node_kind operation;
	enum bc_token kind;

	/* The first term, then each more. */
	left = parse_product(parser);
	while (left != NULL) {
		kind = bc_lexer_peek(parser->lexer);
		if (kind == BC_TOKEN_PLUS)
			operation = BC_ADD;
		else if (kind == BC_TOKEN_MINUS)
			operation = BC_SUBTRACT;
		else
			break;
		bc_lexer_take(parser->lexer);
		right = parse_product(parser);
		if (right == NULL) {
			bc_node_free(left);
			return NULL;
		}
		left = new_node(parser, operation, left, right);
	}

	/* Succeeded: the sum, or NULL after an error. */
	return left;
}

/* Factors multiplied, divided and their remainders, left to right. */
static struct bc_node *
parse_product(
	struct parser *parser)
{
	struct bc_node *left;
	struct bc_node *right;
	enum bc_node_kind operation;
	enum bc_token kind;

	/* The first factor, then each more. */
	left = parse_power(parser);
	while (left != NULL) {
		kind = bc_lexer_peek(parser->lexer);
		if (kind == BC_TOKEN_STAR)
			operation = BC_MULTIPLY;
		else if (kind == BC_TOKEN_SLASH)
			operation = BC_DIVIDE;
		else if (kind == BC_TOKEN_PERCENT)
			operation = BC_REMAINDER;
		else
			break;
		bc_lexer_take(parser->lexer);
		right = parse_power(parser);
		if (right == NULL) {
			bc_node_free(left);
			return NULL;
		}
		left = new_node(parser, operation, left, right);
	}

	/* Succeeded: the product, or NULL after an error. */
	return left;
}

/* A power, to the right. */
static struct bc_node *
parse_power(
	struct parser *parser)
{
	struct bc_node *left;
	struct bc_node *right;
	struct bc_node *power;
	enum bc_token kind;
	int entered;

	/* The base, and the exponent if there is one. */
	left = parse_unary(parser);
	if (left == NULL)
		return NULL;
	kind = bc_lexer_peek(parser->lexer);
	if (kind != BC_TOKEN_CARET)
		return left;
	bc_lexer_take(parser->lexer);
	entered = enter(parser);
	if (!entered) {
		bc_node_free(left);
		return NULL;
	}
	right = parse_power(parser);
	parser->depth--;
	if (right == NULL) {
		bc_node_free(left);
		return NULL;
	}
	power = new_node(parser, BC_POWER, left, right);
	return power;
}

/* A unary minus, which binds tighter than ^, or an operand. */
static struct bc_node *
parse_unary(
	struct parser *parser)
{
	struct bc_node *operand;
	struct bc_node *result;
	enum bc_token kind;
	int entered;

	/* Every nesting passes here. */
	entered = enter(parser);
	if (!entered)
		return NULL;
	kind = bc_lexer_peek(parser->lexer);
	if (kind == BC_TOKEN_MINUS) {
		bc_lexer_take(parser->lexer);
		result = NULL;
		operand = parse_unary(parser);
		if (operand != NULL)
			result = new_node(parser, BC_NEGATE, operand, NULL);
	} else {
		result = parse_primary(parser);
	}
	parser->depth--;
	return result;
}

/* An operand. */
static struct bc_node *
parse_primary(
	struct parser *parser)
{
	struct bc_node *node;
	enum bc_token kind;

	/* The operand the token starts. */
	kind = bc_lexer_peek(parser->lexer);
	switch (kind) {
	case BC_TOKEN_NUMBER:
		node = new_text_node(parser, BC_NUMBER);
		break;
	case BC_TOKEN_NAME:
	case BC_TOKEN_IBASE:
	case BC_TOKEN_OBASE:
		node = parse_variable(parser);
		node = parse_postfix(parser, node);
		break;
	case BC_TOKEN_SCALE:
		/* scale(e) is a function; scale alone is the variable. */
		node = parse_variable(parser);
		if (node == NULL)
			break;
		kind = bc_lexer_peek(parser->lexer);
		if (kind == BC_TOKEN_LEFT) {
			bc_node_free(node);
			node = parse_call_of(parser, BC_SCALE_OF);
			break;
		}
		node = parse_postfix(parser, node);
		break;
	case BC_TOKEN_INCREMENT:
	case BC_TOKEN_DECREMENT:
		node = parse_prefix_adjust(parser);
		break;
	case BC_TOKEN_LEFT:
		node = parse_group(parser);
		break;
	case BC_TOKEN_LENGTH:
		bc_lexer_take(parser->lexer);
		node = parse_call_of(parser, BC_LENGTH);
		break;
	case BC_TOKEN_SQRT:
		bc_lexer_take(parser->lexer);
		node = parse_call_of(parser, BC_SQRT);
		break;
	default:
		fail(parser, "syntax error");
		node = NULL;
		break;
	}
	return node;
}

/* A variable, by its name or its keyword, which is at hand. */
static struct bc_node *
parse_variable(
	struct parser *parser)
{
	struct bc_node *node;
	enum bc_token kind;

	/* A named one keeps its name. */
	kind = bc_lexer_peek(parser->lexer);
	if (kind == BC_TOKEN_NAME) {
		node = new_text_node(parser, BC_VARIABLE);
		return node;
	}

	/* One of the three with a meaning. */
	if (kind == BC_TOKEN_SCALE)
		node = new_node(parser, BC_SCALE, NULL, NULL);
	else if (kind == BC_TOKEN_IBASE)
		node = new_node(parser, BC_IBASE, NULL, NULL);
	else
		node = new_node(parser, BC_OBASE, NULL, NULL);
	if (node != NULL)
		bc_lexer_take(parser->lexer);
	return node;
}

/* ++ or -- before a variable. */
static struct bc_node *
parse_prefix_adjust(
	struct parser *parser)
{
	struct bc_node *target;
	struct bc_node *adjust;
	enum bc_node_kind operation;
	enum bc_token kind;
	int named;

	/* Which way it goes. */
	kind = bc_lexer_peek(parser->lexer);
	operation = BC_ADD;
	if (kind == BC_TOKEN_DECREMENT)
		operation = BC_SUBTRACT;
	bc_lexer_take(parser->lexer);

	/* Only a variable can follow. */
	kind = bc_lexer_peek(parser->lexer);
	named = is_name_token(kind);
	if (!named) {
		fail(parser, "syntax error");
		return NULL;
	}
	target = parse_variable(parser);
	if (target == NULL)
		return NULL;
	adjust = new_node(parser, BC_PRE_ADJUST, target, NULL);
	if (adjust == NULL)
		return NULL;

	/* Succeeded: the adjusted variable. */
	adjust->operation = operation;
	return adjust;
}

/* A variable just parsed, with a ++ or -- after it maybe; NULL stays NULL. */
static struct bc_node *
parse_postfix(
	struct parser *parser,
	struct bc_node *target)
{
	struct bc_node *adjust;
	enum bc_node_kind operation;
	enum bc_token kind;

	/* Without ++ or -- it is the variable. */
	if (target == NULL)
		return NULL;
	kind = bc_lexer_peek(parser->lexer);
	if (kind != BC_TOKEN_INCREMENT && kind != BC_TOKEN_DECREMENT)
		return target;
	operation = BC_ADD;
	if (kind == BC_TOKEN_DECREMENT)
		operation = BC_SUBTRACT;
	bc_lexer_take(parser->lexer);
	adjust = new_node(parser, BC_POST_ADJUST, target, NULL);
	if (adjust == NULL)
		return NULL;

	/* Succeeded: the adjusted variable. */
	adjust->operation = operation;
	return adjust;
}

/* An expression in parentheses. */
static struct bc_node *
parse_group(
	struct parser *parser)
{
	struct bc_node *node;
	enum bc_token kind;

	/* (, the expression and ). */
	bc_lexer_take(parser->lexer);
	node = parse_expression(parser);
	if (node == NULL)
		return NULL;
	kind = bc_lexer_peek(parser->lexer);
	if (kind != BC_TOKEN_RIGHT) {
		bc_node_free(node);
		fail(parser, "syntax error");
		return NULL;
	}
	bc_lexer_take(parser->lexer);

	/* Succeeded: the expression. */
	return node;
}

/* A built-in function after its name: its argument in parentheses. */
static struct bc_node *
parse_call_of(
	struct parser *parser,
	enum bc_node_kind kind)
{
	struct bc_node *argument;
	struct bc_node *call;
	enum bc_token token;

	/* The ( must be there. */
	token = bc_lexer_peek(parser->lexer);
	if (token != BC_TOKEN_LEFT) {
		fail(parser, "syntax error");
		return NULL;
	}

	/* The group is the argument. */
	argument = parse_group(parser);
	if (argument == NULL)
		return NULL;
	call = new_node(parser, kind, argument, NULL);
	return call;
}

/* Makes a node over its children, which it frees when it cannot. */
static struct bc_node *
new_node(
	struct parser *parser,
	enum bc_node_kind kind,
	struct bc_node *left,
	struct bc_node *right)
{
	struct bc_node *node;

	/* The node. */
	node = calloc(1, sizeof(*node));
	if (node == NULL) {
		bc_node_free(left);
		bc_node_free(right);
		fail(parser, "out of memory");
		return NULL;
	}

	/* Succeeded: with its children and line. */
	node->kind = kind;
	node->operation = BC_ASSIGN;
	node->left = left;
	node->right = right;
	node->line = parser->lexer->token_line;
	return node;
}

/* Makes a node that keeps the text of the token at hand, and takes it. */
static struct bc_node *
new_text_node(
	struct parser *parser,
	enum bc_node_kind kind)
{
	struct bc_node *node;
	char *text;

	/* The node and a copy of the text. */
	node = new_node(parser, kind, NULL, NULL);
	if (node == NULL)
		return NULL;
	text = strdup(parser->lexer->text);
	if (text == NULL) {
		bc_node_free(node);
		fail(parser, "out of memory");
		return NULL;
	}
	node->text = text;
	bc_lexer_take(parser->lexer);

	/* Succeeded. */
	return node;
}

/* Goes one level deeper, or refuses. */
static int
enter(
	struct parser *parser)
{
	/* Too deep for the stack of the run. */
	if (parser->depth >= PARSE_DEPTH_MAXIMUM) {
		fail(parser, "expression too deeply nested");
		return 0;
	}

	/* Succeeded: one deeper. */
	parser->depth++;
	return 1;
}

/* Returns whether a token names a variable. */
static int
is_name_token(
	enum bc_token kind)
{
	/* A name, or one of the three with a meaning. */
	if (kind == BC_TOKEN_NAME)
		return 1;
	if (kind == BC_TOKEN_SCALE)
		return 1;
	if (kind == BC_TOKEN_IBASE)
		return 1;
	if (kind == BC_TOKEN_OBASE)
		return 1;
	return 0;
}

/* Returns whether a value can be assigned to the node. */
static int
is_assignable(
	const struct bc_node *node)
{
	/* The variables. */
	if (node->kind == BC_VARIABLE)
		return 1;
	if (node->kind == BC_SCALE)
		return 1;
	if (node->kind == BC_IBASE)
		return 1;
	if (node->kind == BC_OBASE)
		return 1;
	return 0;
}

/* Records why the line cannot be parsed, keeping the first reason. */
static void
fail(
	struct parser *parser,
	const char *message)
{
	/* Out of memory in the lexer is what stopped it. */
	if (parser->lexer->failed)
		message = "out of memory";
	if (parser->message == NULL)
		parser->message = message;
}

/* Skips the rest of the line, a newline already at hand included. */
static void
skip_line(
	struct bc_lexer *lexer)
{
	enum bc_token kind;

	/* Each token to the newline or the end. */
	for (;;) {
		kind = bc_lexer_peek(lexer);
		if (kind == BC_TOKEN_END)
			break;
		bc_lexer_take(lexer);
		if (kind == BC_TOKEN_NEWLINE)
			break;
	}
}
