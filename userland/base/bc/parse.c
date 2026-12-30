/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The grammar of bc (POSIX XCU bc).  A statement is an expression, a
 * string, a block in braces, if (with else), while, for, break, continue,
 * return or quit; a function is defined by define at the start of one.  The
 * operators of an expression, from the one that binds loosest:
 * the relations, assignment (to the right, to a variable or an element of an
 * array only), + and -, * / and %, ^ (to the right), unary -, and ++ and --.
 * A number, a variable, an element, a call of a function, a group in
 * parentheses and the built-in functions are the operands, and an argument
 * may be a whole array, name[].
 *
 * A newline ends a line, and nothing after it is read, except inside braces
 * or parentheses and after the parts that must be followed by a statement.
 * quit ends bc as soon as it is read: the statements of the line before the
 * one that holds it run.
 */

#include "userland/base/bc/parse.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How deeply the statements and expressions of one may nest. */
#define PARSE_DEPTH_MAXIMUM	128U

/*
 * The parse of one line: the source, how deeply it is nested, how many
 * parentheses and loops are open, whether it is inside a function, what the
 * next operand may be, and why it stopped, NULL while it has not.
 */
struct parser {
	struct bc_lexer *lexer;
	unsigned depth;
	unsigned parentheses;
	unsigned loops;
	int function;
	int array_allowed;	/* The operand may be a whole array. */
	int empty_allowed;	/* The group may be empty, as in return(). */
	const char *message;
};

static void free_tree(struct bc_node *node);
static struct bc_node *parse_statement(struct parser *parser);
static struct bc_node *parse_simple(struct parser *parser, enum bc_token token);
static struct bc_node *parse_value_statement(struct parser *parser);
static struct bc_node *parse_block(struct parser *parser);
static int parse_list(struct parser *parser, struct bc_node **list);
static struct bc_node *parse_if(struct parser *parser);
static struct bc_node *parse_while(struct parser *parser);
static struct bc_node *parse_for(struct parser *parser);
static int parse_for_part(struct parser *parser, enum bc_token closing, struct bc_node **part);
static struct bc_node *parse_loop_body(struct parser *parser);
static struct bc_node *parse_condition(struct parser *parser);
static enum bc_token peek(struct parser *parser);
static void skip_newlines(struct parser *parser);
static int expect(struct parser *parser, enum bc_token token);
static struct bc_node *parse_expression(struct parser *parser);
static struct bc_node *parse_assignment(struct parser *parser);
static struct bc_node *parse_sum(struct parser *parser);
static struct bc_node *parse_product(struct parser *parser);
static struct bc_node *parse_power(struct parser *parser);
static struct bc_node *parse_unary(struct parser *parser);
static struct bc_node *parse_primary(struct parser *parser);
static struct bc_node *parse_variable(struct parser *parser);
static struct bc_node *parse_named(struct parser *parser, int array);
static struct bc_node *parse_element(struct parser *parser, struct bc_node *node, int array);
static struct bc_node *parse_call(struct parser *parser, struct bc_node *node);
static struct bc_node *parse_return(struct parser *parser);
static struct bc_node *parse_define(struct parser *parser);
static int parse_auto(struct parser *parser, struct bc_function *function);
static int parse_local(struct parser *parser, struct bc_function *function);
static struct bc_node *new_zero_node(struct parser *parser);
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
	memset(&parser, 0, sizeof(parser));
	parser.lexer = lexer;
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

		/* NULL is an error, or quit. */
		if (kind == BC_TOKEN_DEFINE)
			statement = parse_define(&parser);
		else
			statement = parse_statement(&parser);
		if (statement == NULL)
			break;

		/* The statement joins the list. */
		if (last == NULL)
			first = statement;
		else
			last->next = statement;
		last = statement;

		/* A statement ends at a semicolon, the line or the source. */
		kind = peek(&parser);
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
 * Frees a tree and the statements after it.
 */
void
bc_node_free(
	struct bc_node *node)
{
	struct bc_node *following;

	/* Each statement of the list, one after the other. */
	while (node != NULL) {
		following = node->next;
		node->next = NULL;
		free_tree(node);
		node = following;
	}
}

/*
 * Frees a function and its body.
 */
void
bc_function_free(
	struct bc_function *function)
{
	size_t index;

	/* Its names, body and itself. */
	if (function == NULL)
		return;
	for (index = 0; index < function->local_count; index++)
		free(function->local[index].name);
	free(function->local);
	free(function->name);
	bc_node_free(function->body);
	free(function);
}

/*
 * Frees one tree.  Left children are rotated above their parents on the way,
 * so that a long sum takes no stack.
 */
static void
free_tree(
	struct bc_node *node)
{
	struct bc_node *child;
	struct bc_node *following;

	/* Down the tree. */
	while (node != NULL) {
		if (node->left != NULL) {
			child = node->left;
			node->left = child->right;
			child->right = node;
			node = child;
			continue;
		}

		/* What hangs beside it, then the node; its right one is next. */
		bc_node_free(node->next);
		bc_node_free(node->extra);
		bc_node_free(node->body);
		bc_function_free(node->function);
		following = node->right;
		free(node->text);
		free(node);
		node = following;
	}
}

/* One statement, or NULL after an error or quit. */
static struct bc_node *
parse_statement(
	struct parser *parser)
{
	struct bc_node *statement;
	enum bc_token token;
	int entered;

	/* Statements nest as expressions do. */
	entered = enter(parser);
	if (!entered)
		return NULL;

	/* By the token it starts with. */
	statement = NULL;
	token = peek(parser);
	switch (token) {
	case BC_TOKEN_QUIT:
		parser->lexer->quit = 1;
		break;
	case BC_TOKEN_SEMICOLON:
		/* An empty statement, as a loop body may be; the ; stays. */
		statement = new_node(parser, BC_BLOCK, NULL, NULL);
		break;
	case BC_TOKEN_LEFT_BRACE:
		statement = parse_block(parser);
		break;
	case BC_TOKEN_IF:
		statement = parse_if(parser);
		break;
	case BC_TOKEN_WHILE:
		statement = parse_while(parser);
		break;
	case BC_TOKEN_FOR:
		statement = parse_for(parser);
		break;
	case BC_TOKEN_RETURN:
		statement = parse_return(parser);
		break;
	case BC_TOKEN_STRING:
	case BC_TOKEN_BREAK:
	case BC_TOKEN_CONTINUE:
		statement = parse_simple(parser, token);
		break;
	default:
		statement = parse_value_statement(parser);
		break;
	}
	parser->depth--;
	return statement;
}

/* A string, break or continue: one token. */
static struct bc_node *
parse_simple(
	struct parser *parser,
	enum bc_token token)
{
	struct bc_node *statement;

	/* A string keeps its text. */
	if (token == BC_TOKEN_STRING) {
		statement = new_text_node(parser, BC_STRING);
		return statement;
	}

	/* break and continue need a loop around them. */
	if (parser->loops == 0) {
		fail(parser, "syntax error");
		return NULL;
	}
	if (token == BC_TOKEN_BREAK)
		statement = new_node(parser, BC_BREAK, NULL, NULL);
	else
		statement = new_node(parser, BC_CONTINUE, NULL, NULL);
	if (statement != NULL)
		bc_lexer_take(parser->lexer);
	return statement;
}

/* An expression as a statement: its value is written unless it assigns. */
static struct bc_node *
parse_value_statement(
	struct parser *parser)
{
	struct bc_node *expression;
	struct bc_node *statement;
	enum bc_node_kind kind;
	enum bc_token token;
	int grouped;

	/* A statement in parentheses writes what it assigns. */
	grouped = 0;
	token = peek(parser);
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

/* { and the statements up to }. */
static struct bc_node *
parse_block(
	struct parser *parser)
{
	struct bc_node *block;
	struct bc_node *list;
	int status;

	/* The statements inside. */
	bc_lexer_take(parser->lexer);
	status = parse_list(parser, &list);
	if (status != 0)
		return NULL;

	/* Succeeded: the block over them. */
	block = new_node(parser, BC_BLOCK, NULL, NULL);
	if (block == NULL) {
		bc_node_free(list);
		return NULL;
	}
	block->body = list;
	return block;
}

/* The statements of braces up to and including }; -1 after an error or quit. */
static int
parse_list(
	struct parser *parser,
	struct bc_node **list)
{
	struct bc_node *first;
	struct bc_node *last;
	struct bc_node *statement;
	enum bc_token token;

	/* Each statement, separated by semicolons and newlines. */
	first = NULL;
	last = NULL;
	for (;;) {
		token = peek(parser);
		if (token == BC_TOKEN_NEWLINE || token == BC_TOKEN_SEMICOLON) {
			bc_lexer_take(parser->lexer);
			continue;
		}
		if (token == BC_TOKEN_RIGHT_BRACE)
			break;
		statement = parse_statement(parser);
		if (statement == NULL) {
			bc_node_free(first);
			return -1;
		}
		if (last == NULL)
			first = statement;
		else
			last->next = statement;
		last = statement;

		/* A statement ends at a separator or the closing brace. */
		token = peek(parser);
		if (token != BC_TOKEN_SEMICOLON &&
		    token != BC_TOKEN_NEWLINE &&
		    token != BC_TOKEN_RIGHT_BRACE) {
			bc_node_free(first);
			fail(parser, "syntax error");
			return -1;
		}
	}
	bc_lexer_take(parser->lexer);

	/* Succeeded: the statements. */
	*list = first;
	return 0;
}

/* if, its condition and statement, and else on the same line as its end. */
static struct bc_node *
parse_if(
	struct parser *parser)
{
	struct bc_node *condition;
	struct bc_node *statement;
	enum bc_token token;

	/* The condition and the statement. */
	bc_lexer_take(parser->lexer);
	condition = parse_condition(parser);
	if (condition == NULL)
		return NULL;
	statement = new_node(parser, BC_IF, condition, NULL);
	if (statement == NULL)
		return NULL;
	skip_newlines(parser);
	statement->body = parse_statement(parser);
	if (statement->body == NULL) {
		bc_node_free(statement);
		return NULL;
	}

	/* The else statement, if one follows. */
	token = peek(parser);
	if (token == BC_TOKEN_ELSE) {
		bc_lexer_take(parser->lexer);
		skip_newlines(parser);
		statement->extra = parse_statement(parser);
		if (statement->extra == NULL) {
			bc_node_free(statement);
			return NULL;
		}
	}

	/* Succeeded: the if statement. */
	return statement;
}

/* while, its condition and statement. */
static struct bc_node *
parse_while(
	struct parser *parser)
{
	struct bc_node *condition;
	struct bc_node *statement;

	/* The condition and the statement. */
	bc_lexer_take(parser->lexer);
	condition = parse_condition(parser);
	if (condition == NULL)
		return NULL;
	statement = new_node(parser, BC_WHILE, condition, NULL);
	if (statement == NULL)
		return NULL;
	statement->body = parse_loop_body(parser);
	if (statement->body == NULL) {
		bc_node_free(statement);
		return NULL;
	}

	/* Succeeded: the loop. */
	return statement;
}

/* for (first; condition; step) and its statement; each part may be empty. */
static struct bc_node *
parse_for(
	struct parser *parser)
{
	struct bc_node *statement;
	int status;

	/* The statement and its (. */
	statement = new_node(parser, BC_FOR, NULL, NULL);
	if (statement == NULL)
		return NULL;
	bc_lexer_take(parser->lexer);
	status = expect(parser, BC_TOKEN_LEFT);
	if (status != 0) {
		bc_node_free(statement);
		return NULL;
	}

	/* The three parts, newlines between their tokens left out. */
	parser->parentheses++;
	status = parse_for_part(parser, BC_TOKEN_SEMICOLON, &statement->left);
	if (status == 0)
		status = parse_for_part(parser, BC_TOKEN_SEMICOLON, &statement->right);
	if (status == 0)
		status = parse_for_part(parser, BC_TOKEN_RIGHT, &statement->extra);
	parser->parentheses--;
	if (status != 0) {
		bc_node_free(statement);
		return NULL;
	}
	statement->body = parse_loop_body(parser);
	if (statement->body == NULL) {
		bc_node_free(statement);
		return NULL;
	}

	/* Succeeded: the loop. */
	return statement;
}

/* A part of for: an expression or nothing, then the token that closes it. */
static int
parse_for_part(
	struct parser *parser,
	enum bc_token closing,
	struct bc_node **part)
{
	enum bc_token token;

	/* The expression, unless the part is empty. */
	token = peek(parser);
	if (token != closing) {
		*part = parse_expression(parser);
		if (*part == NULL)
			return -1;
	}

	/* What closes it; the ) of the last is taken after the count drops. */
	token = peek(parser);
	if (token != closing) {
		fail(parser, "syntax error");
		return -1;
	}
	bc_lexer_take(parser->lexer);

	/* Succeeded. */
	return 0;
}

/* The statement of a loop, inside which break and continue may be. */
static struct bc_node *
parse_loop_body(
	struct parser *parser)
{
	struct bc_node *body;

	/* It may be on a later line. */
	skip_newlines(parser);
	parser->loops++;
	body = parse_statement(parser);
	parser->loops--;
	return body;
}

/* The condition of if and while, in parentheses. */
static struct bc_node *
parse_condition(
	struct parser *parser)
{
	struct bc_node *condition;
	enum bc_token token;

	/* The ( must be there. */
	token = peek(parser);
	if (token != BC_TOKEN_LEFT) {
		fail(parser, "syntax error");
		return NULL;
	}
	condition = parse_group(parser);
	return condition;
}

/* The token at hand; inside parentheses newlines are passed over. */
static enum bc_token
peek(
	struct parser *parser)
{
	enum bc_token token;

	/* A newline inside them is not the end of a line. */
	token = bc_lexer_peek(parser->lexer);
	while (token == BC_TOKEN_NEWLINE && parser->parentheses != 0) {
		bc_lexer_take(parser->lexer);
		token = bc_lexer_peek(parser->lexer);
	}

	/* Succeeded: the token. */
	return token;
}

/* Passes over the newlines before a statement that must come. */
static void
skip_newlines(
	struct parser *parser)
{
	enum bc_token token;

	/* Each one. */
	token = peek(parser);
	while (token == BC_TOKEN_NEWLINE) {
		bc_lexer_take(parser->lexer);
		token = peek(parser);
	}
}

/* Takes the wanted token, or refuses. */
static int
expect(
	struct parser *parser,
	enum bc_token token)
{
	enum bc_token found;

	/* It must be the one at hand. */
	found = peek(parser);
	if (found != token) {
		fail(parser, "syntax error");
		return -1;
	}
	bc_lexer_take(parser->lexer);

	/* Succeeded. */
	return 0;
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
		kind = peek(parser);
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
	kind = peek(parser);
	named = is_name_token(kind);
	left = parse_sum(parser);
	if (left == NULL)
		return NULL;

	/* Without = after a variable it is a sum. */
	kind = peek(parser);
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
		kind = peek(parser);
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
		kind = peek(parser);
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
	kind = peek(parser);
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
	kind = peek(parser);
	if (kind == BC_TOKEN_MINUS) {
		bc_lexer_take(parser->lexer);
		parser->array_allowed = 0;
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
	int array;

	/* Only an operand that starts an argument may be a whole array. */
	array = parser->array_allowed;
	parser->array_allowed = 0;

	/* The operand the token starts. */
	kind = peek(parser);
	switch (kind) {
	case BC_TOKEN_NUMBER:
		node = new_text_node(parser, BC_NUMBER);
		break;
	case BC_TOKEN_NAME:
		node = parse_named(parser, array);
		break;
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
		kind = peek(parser);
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

	/* A named one keeps its name, and [ makes it an element of an array. */
	kind = peek(parser);
	if (kind == BC_TOKEN_NAME) {
		node = new_text_node(parser, BC_VARIABLE);
		if (node == NULL)
			return NULL;
		kind = peek(parser);
		if (kind != BC_TOKEN_LEFT_BRACKET)
			return node;
		node = parse_element(parser, node, 0);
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

/* A name as an operand: a variable, an element, a whole array or a call. */
static struct bc_node *
parse_named(
	struct parser *parser,
	int array)
{
	struct bc_node *node;
	enum bc_token kind;

	/* The name, and what follows it. */
	node = new_text_node(parser, BC_VARIABLE);
	if (node == NULL)
		return NULL;
	kind = peek(parser);
	if (kind == BC_TOKEN_LEFT) {
		node = parse_call(parser, node);
		return node;
	}
	if (kind == BC_TOKEN_LEFT_BRACKET) {
		node = parse_element(parser, node, array);
		if (node == NULL || node->kind == BC_ARRAY)
			return node;
	}
	node = parse_postfix(parser, node);
	return node;
}

/*
 * [index] after the name of an array, the node becoming the element; [] where
 * a whole array may stand, which ends the argument.
 */
static struct bc_node *
parse_element(
	struct parser *parser,
	struct bc_node *node,
	int array)
{
	enum bc_token kind;
	int entered;
	int status;

	/* [] is the whole array, and nothing but , or ) may follow it. */
	bc_lexer_take(parser->lexer);
	kind = peek(parser);
	if (kind == BC_TOKEN_RIGHT_BRACKET) {
		bc_lexer_take(parser->lexer);
		kind = peek(parser);
		if (!array || (kind != BC_TOKEN_COMMA && kind != BC_TOKEN_RIGHT)) {
			bc_node_free(node);
			fail(parser, "syntax error");
			return NULL;
		}
		node->kind = BC_ARRAY;
		return node;
	}

	/* The index, which nests like a group. */
	entered = enter(parser);
	if (!entered) {
		bc_node_free(node);
		return NULL;
	}
	node->kind = BC_ELEMENT;
	node->left = parse_expression(parser);
	parser->depth--;
	if (node->left == NULL) {
		bc_node_free(node);
		return NULL;
	}
	status = expect(parser, BC_TOKEN_RIGHT_BRACKET);
	if (status != 0) {
		bc_node_free(node);
		return NULL;
	}

	/* Succeeded: the element. */
	return node;
}

/* The arguments of a call, the node holding the name becoming the call. */
static struct bc_node *
parse_call(
	struct parser *parser,
	struct bc_node *node)
{
	struct bc_node *argument;
	struct bc_node *last;
	enum bc_token kind;

	/* ( and the arguments, separated by commas. */
	node->kind = BC_CALL;
	bc_lexer_take(parser->lexer);
	parser->parentheses++;
	last = NULL;
	kind = peek(parser);
	while (kind != BC_TOKEN_RIGHT) {
		parser->array_allowed = 1;
		argument = parse_expression(parser);
		if (argument == NULL)
			break;
		if (last == NULL)
			node->left = argument;
		else
			last->next = argument;
		last = argument;
		kind = peek(parser);
		if (kind != BC_TOKEN_COMMA)
			break;
		bc_lexer_take(parser->lexer);
		kind = peek(parser);
		if (kind == BC_TOKEN_RIGHT) {
			kind = BC_TOKEN_ERROR;
			break;
		}
	}

	/* The ) is taken once newlines count again. */
	parser->parentheses--;
	if (parser->message == NULL && kind != BC_TOKEN_RIGHT)
		fail(parser, "syntax error");
	if (parser->message != NULL || parser->lexer->quit) {
		bc_node_free(node);
		return NULL;
	}
	bc_lexer_take(parser->lexer);

	/* Succeeded: the call. */
	return node;
}

/* return, with a value or none. */
static struct bc_node *
parse_return(
	struct parser *parser)
{
	struct bc_node *value;
	struct bc_node *statement;
	enum bc_token kind;

	/* Only inside a function. */
	if (!parser->function) {
		fail(parser, "syntax error");
		return NULL;
	}
	bc_lexer_take(parser->lexer);

	/* A value, unless the statement ends here; return() has none. */
	value = NULL;
	kind = peek(parser);
	if (kind != BC_TOKEN_SEMICOLON &&
	    kind != BC_TOKEN_NEWLINE &&
	    kind != BC_TOKEN_RIGHT_BRACE &&
	    kind != BC_TOKEN_ELSE &&
	    kind != BC_TOKEN_END) {
		if (kind == BC_TOKEN_LEFT)
			parser->empty_allowed = 1;
		value = parse_expression(parser);
		if (value == NULL)
			return NULL;
	}

	/* Succeeded: the return statement. */
	statement = new_node(parser, BC_RETURN, value, NULL);
	return statement;
}

/*
 * define name(parameters) { auto names; statements }, the { maybe on a later
 * line.
 */
static struct bc_node *
parse_define(
	struct parser *parser)
{
	struct bc_function *function;
	struct bc_node *statement;
	struct bc_node *body;
	struct bc_node *list;
	enum bc_token kind;
	int status;

	/* The name. */
	bc_lexer_take(parser->lexer);
	kind = peek(parser);
	if (kind != BC_TOKEN_NAME) {
		fail(parser, "syntax error");
		return NULL;
	}
	function = calloc(1, sizeof(*function));
	if (function != NULL)
		function->name = strdup(parser->lexer->text);
	if (function == NULL || function->name == NULL) {
		free(function);
		fail(parser, "out of memory");
		return NULL;
	}
	bc_lexer_take(parser->lexer);

	/* The parameters in parentheses. */
	status = expect(parser, BC_TOKEN_LEFT);
	if (status != 0)
		goto failed;
	parser->parentheses++;
	kind = peek(parser);
	while (kind != BC_TOKEN_RIGHT) {
		status = parse_local(parser, function);
		if (status != 0)
			break;
		kind = peek(parser);
		if (kind != BC_TOKEN_COMMA)
			break;
		bc_lexer_take(parser->lexer);
		kind = peek(parser);
	}
	parser->parentheses--;
	if (status != 0)
		goto failed;
	status = expect(parser, BC_TOKEN_RIGHT);
	if (status != 0)
		goto failed;
	function->parameter_count = function->local_count;

	/* The brace, the autos and the statements. */
	skip_newlines(parser);
	status = expect(parser, BC_TOKEN_LEFT_BRACE);
	if (status != 0)
		goto failed;
	status = parse_auto(parser, function);
	if (status != 0)
		goto failed;
	parser->function = 1;
	status = parse_list(parser, &list);
	parser->function = 0;
	if (status != 0)
		goto failed;
	body = new_node(parser, BC_BLOCK, NULL, NULL);
	if (body == NULL) {
		bc_node_free(list);
		goto failed;
	}
	body->body = list;
	function->body = body;

	/* Succeeded: the definition, which the run takes. */
	statement = new_node(parser, BC_DEFINE, NULL, NULL);
	if (statement == NULL)
		goto failed;
	statement->function = function;
	return statement;

failed:
	bc_function_free(function);
	return NULL;
}

/* auto and its names, when the function has them, at its start. */
static int
parse_auto(
	struct parser *parser,
	struct bc_function *function)
{
	enum bc_token kind;
	int status;

	/* The separators before it. */
	kind = peek(parser);
	while (kind == BC_TOKEN_NEWLINE || kind == BC_TOKEN_SEMICOLON) {
		bc_lexer_take(parser->lexer);
		kind = peek(parser);
	}
	if (kind != BC_TOKEN_AUTO)
		return 0;
	bc_lexer_take(parser->lexer);

	/* The names, separated by commas. */
	for (;;) {
		status = parse_local(parser, function);
		if (status != 0)
			return -1;
		kind = peek(parser);
		if (kind != BC_TOKEN_COMMA)
			break;
		bc_lexer_take(parser->lexer);
	}

	/* The line of them ends. */
	if (kind != BC_TOKEN_SEMICOLON &&
	    kind != BC_TOKEN_NEWLINE &&
	    kind != BC_TOKEN_RIGHT_BRACE) {
		fail(parser, "syntax error");
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/* name or name[] in the parameters or autos, added to the function. */
static int
parse_local(
	struct parser *parser,
	struct bc_function *function)
{
	struct bc_name *local;
	enum bc_token kind;
	char *name;
	int array;
	int status;

	/* The name. */
	kind = peek(parser);
	if (kind != BC_TOKEN_NAME) {
		fail(parser, "syntax error");
		return -1;
	}
	name = strdup(parser->lexer->text);
	local = realloc(function->local, (function->local_count + 1U) * sizeof(*local));
	if (local != NULL)
		function->local = local;
	if (name == NULL || local == NULL) {
		free(name);
		fail(parser, "out of memory");
		return -1;
	}
	bc_lexer_take(parser->lexer);

	/* [] makes it an array. */
	array = 0;
	kind = peek(parser);
	if (kind == BC_TOKEN_LEFT_BRACKET) {
		bc_lexer_take(parser->lexer);
		status = expect(parser, BC_TOKEN_RIGHT_BRACKET);
		if (status != 0) {
			free(name);
			return -1;
		}
		array = 1;
	}

	/* Succeeded: one more. */
	function->local[function->local_count].name = name;
	function->local[function->local_count].array = array;
	function->local_count++;
	return 0;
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
	kind = peek(parser);
	operation = BC_ADD;
	if (kind == BC_TOKEN_DECREMENT)
		operation = BC_SUBTRACT;
	bc_lexer_take(parser->lexer);

	/* Only a variable can follow. */
	kind = peek(parser);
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
	kind = peek(parser);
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
	int empty;

	/* Only the group that return starts with may be empty. */
	empty = parser->empty_allowed;
	parser->empty_allowed = 0;

	/* (, the expression and ). */
	bc_lexer_take(parser->lexer);
	parser->parentheses++;
	kind = peek(parser);
	if (empty && kind == BC_TOKEN_RIGHT) {
		parser->parentheses--;
		bc_lexer_take(parser->lexer);
		node = new_zero_node(parser);
		return node;
	}
	node = parse_expression(parser);
	if (node == NULL) {
		parser->parentheses--;
		return NULL;
	}
	kind = peek(parser);
	parser->parentheses--;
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
	token = peek(parser);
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

/* The constant 0, for return(). */
static struct bc_node *
new_zero_node(
	struct parser *parser)
{
	struct bc_node *node;

	/* The node and its digit. */
	node = new_node(parser, BC_NUMBER, NULL, NULL);
	if (node == NULL)
		return NULL;
	node->text = strdup("0");
	if (node->text == NULL) {
		bc_node_free(node);
		fail(parser, "out of memory");
		return NULL;
	}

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
	/* The variables and the elements of arrays. */
	if (node->kind == BC_VARIABLE || node->kind == BC_ELEMENT)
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
