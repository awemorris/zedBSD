/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Expression syntax (C90 6.3): precedence climbing over the binary
 * operators, casts, unary and postfix expressions, the va_* and offsetof
 * builtins, and an S-expression dump for tests.  Typing is left to the
 * semantic checks.
 *
 * The parser builds the tree exactly as it is written: a name stays a name,
 * a constant keeps the facts of its token, and the left side of an
 * assignment is whatever conditional expression was read.  After a
 * diagnostic a parse function still returns a tree (an int 0), so a caller
 * never meets NULL, and it does not consume the token it could not use, so
 * the statement parser can resynchronize on it.
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"

/* The largest alignment an object of automatic storage can have: the stack slots of every target are laid out at 16 at most. */
#define AUTOMATIC_ALIGN_LIMIT		16U

/*
 * The storage-class specifiers a compound literal was written with.
 *
 * One of these lives while the literal is read: it says whether the unnamed
 * object has static storage, thread storage or is a constant, which the
 * object is made from.
 */
struct fe_literal_storage {
	int is_static;		/* static was written */
	int is_constexpr;	/* constexpr was written */
	int is_register;	/* register was written */
	int is_thread_local;	/* thread_local was written */
};

/*
 * The spelling of one binary or compound-assignment operator, for the
 * S-expression dump.
 */
struct operator_name {
	enum fe_punct punct;
	const char *text;
};

/*
 * The spellings of the operators that FE_E_BINARY and FE_E_COMPOUND carry in
 * their op field; a compound assignment is dumped with an '=' added.  The
 * table is read-only and lives for the whole run.
 *
 * Values referenced: [C90] 6.1.5 Operators.
 */
static const struct operator_name operator_names[] = {
	{ FE_P_STAR, "*" },
	{ FE_P_SLASH, "/" },
	{ FE_P_PERCENT, "%" },
	{ FE_P_PLUS, "+" },
	{ FE_P_MINUS, "-" },
	{ FE_P_SHL, "<<" },
	{ FE_P_SHR, ">>" },
	{ FE_P_LT, "<" },
	{ FE_P_GT, ">" },
	{ FE_P_LE, "<=" },
	{ FE_P_GE, ">=" },
	{ FE_P_EQ, "==" },
	{ FE_P_NE, "!=" },
	{ FE_P_AMP, "&" },
	{ FE_P_CARET, "^" },
	{ FE_P_PIPE, "|" }
};

static struct fe_expr *parse_binary(struct fe_ctx *ctx, unsigned min_level);
static unsigned binary_level(enum fe_punct punct);
static struct fe_expr *parse_cast(struct fe_ctx *ctx);
static struct fe_expr *parse_unary(struct fe_ctx *ctx);
static struct fe_expr *parse_unary_nested(struct fe_ctx *ctx);
static struct fe_expr *nested_cast(struct fe_ctx *ctx);
static struct fe_expr *nested_assignment(struct fe_ctx *ctx);
static struct fe_expr *nested_expression(struct fe_ctx *ctx);
static struct fe_expr *nested_conditional(struct fe_ctx *ctx);
static struct fe_expr *parse_postfix(struct fe_ctx *ctx);
static struct fe_expr *parse_postfix_tail(struct fe_ctx *ctx, struct fe_expr *expr);
static void skip_braces(struct fe_ctx *ctx);
static struct fe_expr *parse_primary(struct fe_ctx *ctx);
static struct fe_expr *parse_statement_expression(struct fe_ctx *ctx);
static struct fe_expr *parse_arguments(struct fe_ctx *ctx, struct fe_expr *callee);
static struct fe_expr *parse_va_builtin(struct fe_ctx *ctx, enum fe_keyword keyword);
static void parse_va_start_rest(struct fe_ctx *ctx, struct fe_expr *node);
static struct fe_expr *parse_offsetof(struct fe_ctx *ctx);
static struct fe_expr *parse_types_compatible(struct fe_ctx *ctx);
static enum fe_punct compound_operator(enum fe_punct punct);
static void dump_expr(const struct fe_expr *expr, struct zc_buf *out);
static struct fe_expr *parse_compound_literal(struct fe_ctx *ctx, const struct fe_type *type, const struct zc_loc *loc, const struct fe_literal_storage *storage);
static struct fe_expr *parse_compound_literal_nested(struct fe_ctx *ctx, const struct fe_type *type, const struct zc_loc *loc, const struct fe_literal_storage *storage);
static int starts_literal_storage(struct fe_ctx *ctx, unsigned distance);
static void parse_literal_storage(struct fe_ctx *ctx, struct fe_literal_storage *storage);
static struct fe_expr *parse_storage_literal(struct fe_ctx *ctx, const struct zc_loc *loc);
static const char *literal_type_problem(const struct fe_type *type);
static void skip_to_closing_parenthesis(struct fe_ctx *ctx);
static struct fe_expr *parse_generic(struct fe_ctx *ctx);
static struct fe_expr *parse_alignof(struct fe_ctx *ctx, int is_gnu);
static int token_is_punct(struct fe_ctx *ctx, unsigned distance, enum fe_punct punct);
static void expect_closing(struct fe_ctx *ctx, enum fe_punct punct, const char *context, unsigned long errors_before);
static struct fe_expr *error_expression(struct fe_ctx *ctx, const struct zc_loc *loc);
static struct fe_expr *operand_node(struct fe_ctx *ctx, enum fe_expr_kind kind, const struct zc_loc *loc, struct fe_expr *operand);
static struct fe_expr *unary_expression(struct fe_ctx *ctx, enum fe_expr_kind kind);
static struct fe_expr *string_literal(struct fe_ctx *ctx);
static struct fe_expr *imaginary_constant(struct fe_ctx *ctx, struct fe_expr *value);
static const char *operator_text(enum fe_punct punct);
static void append_decimal(struct zc_buf *out, uint64_t value, int negative);
static void dump_integer(const struct fe_expr *expr, struct zc_buf *out);
static void dump_float(const struct fe_expr *expr, struct zc_buf *out);
static void dump_string(const struct fe_string *string, struct zc_buf *out);
static void dump_type(const struct fe_type *type, struct zc_buf *out);
static void dump_operator(const char *name, const struct fe_expr *left, const struct fe_expr *right, const struct fe_expr *third, struct zc_buf *out);
static void dump_operator_text(const char *prefix, enum fe_punct punct, const char *suffix, const struct fe_expr *left, const struct fe_expr *right, struct zc_buf *out);

/*
 * Parses an expression (C90 6.3.17): assignment-expressions joined by commas.
 *
 * A comma expression is a left-leaning chain, so a, b, c is (a, b), c.
 */
struct fe_expr *
fe_parse_expression(
	struct fe_ctx *ctx)
{
	struct fe_expr *left;
	struct fe_expr *right;
	struct fe_expr *node;
	const struct fe_token *token;
	struct zc_loc loc;
	int is_comma;

	/* Reads the first assignment-expression. */
	left = fe_parse_assignment(ctx);

	/* Joins every following ", assignment-expression" to what was read. */
	for (;;) {
		is_comma = token_is_punct(ctx, 0, FE_P_COMMA);
		if (is_comma == 0)
			break;

		token = fe_peek(&ctx->lexer, 0);
		loc = token->loc;
		fe_advance(&ctx->lexer);

		right = fe_parse_assignment(ctx);

		node = fe_expr_new(ctx, FE_E_COMMA, &loc);
		node->left = left;
		node->right = right;
		left = node;
	}

	/* Succeeded: the whole comma expression. */
	return left;
}

/*
 * Parses an assignment-expression (C90 6.3.16).
 *
 * The grammar wants a unary expression on the left of the operator; the
 * parser reads a conditional expression there and leaves the check that it is
 * a modifiable lvalue to the semantic pass, so that a mistake is reported with
 * its type.  The right side is another assignment-expression.
 */
struct fe_expr *
fe_parse_assignment(
	struct fe_ctx *ctx)
{
	struct fe_expr *left;
	struct fe_expr *right;
	struct fe_expr *node;
	const struct fe_token *token;
	struct zc_loc loc;
	enum fe_punct punct;
	enum fe_punct binary;

	/* Reads the left side, or the whole expression when no assignment follows. */
	left = fe_parse_conditional(ctx);

	/* Only an assignment operator continues the expression. */
	token = fe_peek(&ctx->lexer, 0);
	if (token->kind != FE_T_PUNCT)
		return left;

	punct = token->punct;
	loc = token->loc;

	/* A plain assignment. */
	if (punct == FE_P_ASSIGN) {
		fe_advance(&ctx->lexer);
		right = nested_assignment(ctx);

		node = fe_expr_new(ctx, FE_E_ASSIGN, &loc);
		node->left = left;
		node->right = right;

		/* Succeeded: the assignment. */
		return node;
	}

	/* An operator that is not an assignment operator ends the expression. */
	binary = compound_operator(punct);
	if (binary == FE_P_NONE)
		return left;

	/* A compound assignment keeps the binary operator it applies. */
	fe_advance(&ctx->lexer);
	right = nested_assignment(ctx);

	node = fe_expr_new(ctx, FE_E_COMPOUND, &loc);
	node->op = binary;
	node->left = left;
	node->right = right;

	/* Succeeded: the compound assignment. */
	return node;
}

/*
 * Parses a conditional-expression, which is also the syntax of a constant
 * expression (C90 6.3.15, 6.4).
 *
 * The result is the right-associative chain a ? b : c ? d : e, with a comma
 * expression allowed between the ? and the :.
 */
struct fe_expr *
fe_parse_conditional(
	struct fe_ctx *ctx)
{
	struct fe_expr *condition;
	struct fe_expr *then_part;
	struct fe_expr *else_part;
	struct fe_expr *node;
	const struct fe_token *token;
	struct zc_loc loc;
	unsigned long errors_before;
	int is_question;
	int has_colon;

	/* Reads the part that is a condition when a ? follows. */
	condition = parse_binary(ctx, 1);

	/* Without a ? the expression is complete. */
	is_question = token_is_punct(ctx, 0, FE_P_QUESTION);
	if (is_question == 0)
		return condition;

	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	fe_advance(&ctx->lexer);

	/* Reads the first arm, which is a full expression, and the colon after it. */
	errors_before = ctx->diag->error_count;
	then_part = nested_expression(ctx);
	has_colon = fe_accept_punct(&ctx->lexer, FE_P_COLON);
	if (has_colon == 0 && ctx->diag->error_count == errors_before)
		fe_expect_punct(&ctx->lexer, FE_P_COLON, "the true arm of '?'");

	/* Without the colon the second arm cannot be told from what follows, so it is not read. */
	if (has_colon == 0) {
		else_part = error_expression(ctx, &loc);
	} else {
		else_part = nested_conditional(ctx);
	}

	node = fe_expr_new(ctx, FE_E_COND, &loc);
	node->left = condition;
	node->right = then_part;
	node->third = else_part;

	/* Succeeded: the conditional expression. */
	return node;
}

/*
 * Returns a new zero-filled expression node (arena).
 *
 * The node is of the given kind at the given place; every other field starts
 * at zero, which is "not typed yet" for the semantic pass.
 */
struct fe_expr *
fe_expr_new(
	struct fe_ctx *ctx,
	enum fe_expr_kind kind,
	const struct zc_loc *loc)
{
	struct fe_expr *expr;

	/* Takes zero-filled storage for the node. */
	expr = zc_arena_alloc(&ctx->arena, sizeof(*expr), 8);
	expr->kind = kind;

	/* A node made without a place keeps the zero place. */
	if (loc != NULL)
		expr->loc = *loc;

	/* Succeeded: the new node. */
	return expr;
}

/*
 * Writes an expression as an S-expression.
 *
 * Constants are written as numbers, floating constants as the hexadecimal
 * bits of their format, strings in quotes, an identifier as its name, and
 * every operator as (operator operands); the exact forms are fixed by what
 * the tests compare against.
 */
void
fe_expr_dump(
	const struct fe_expr *expr,
	struct zc_buf *out)
{
	/* Writes the tree. */
	dump_expr(expr, out);
}

/*
 * Reads the binary operators of levels min_level to 10 by precedence climbing.
 *
 * The level of an operator is 10 for * / %, 9 for + -, 8 for << >>, 7 for the
 * relational operators, 6 for == !=, 5 for &, 4 for ^, 3 for |, 2 for && and
 * 1 for ||; all of them associate to the left.
 *
 * Procedure referenced: [C90] 6.3.5 to 6.3.14.
 */
static struct fe_expr *
parse_binary(
	struct fe_ctx *ctx,
	unsigned min_level)
{
	struct fe_expr *left;
	struct fe_expr *right;
	struct fe_expr *node;
	const struct fe_token *token;
	struct zc_loc loc;
	enum fe_punct punct;
	enum fe_expr_kind kind;
	unsigned level;

	/* Reads the left operand, which binds tighter than any binary operator. */
	left = parse_cast(ctx);

	/* Folds in each operator of at least the wanted level, from left to right. */
	for (;;) {
		token = fe_peek(&ctx->lexer, 0);

		/* Only a punctuator can be an operator. */
		if (token->kind != FE_T_PUNCT)
			break;

		/* An operator of a lower level belongs to a caller further out. */
		punct = token->punct;
		level = binary_level(punct);
		if (level == 0)
			break;

		/* An operator that binds more loosely than this call is allowed to read ends the operand. */
		if (level < min_level)
			break;

		loc = token->loc;
		fe_advance(&ctx->lexer);

		/* The right operand binds only operators of a higher level, which makes the operator left-associative. */
		right = parse_binary(ctx, level + 1);

		/* The logical operators have nodes of their own; the others share one. */
		kind = FE_E_BINARY;
		if (punct == FE_P_ANDAND)
			kind = FE_E_ANDAND;
		else if (punct == FE_P_OROR)
			kind = FE_E_OROR;

		node = fe_expr_new(ctx, kind, &loc);
		node->op = punct;
		node->left = left;
		node->right = right;
		left = node;
	}

	/* Succeeded: the operand or the chain of operators. */
	return left;
}

/*
 * Returns the precedence level of a binary operator, or 0 when it is not one.
 */
static unsigned
binary_level(
	enum fe_punct punct)
{
	unsigned level;

	level = 0;

	/* Looks the operator up by its group in the grammar. */
	switch (punct) {
	case FE_P_STAR:
	case FE_P_SLASH:
	case FE_P_PERCENT:
		level = 10;
		break;
	case FE_P_PLUS:
	case FE_P_MINUS:
		level = 9;
		break;
	case FE_P_SHL:
	case FE_P_SHR:
		level = 8;
		break;
	case FE_P_LT:
	case FE_P_GT:
	case FE_P_LE:
	case FE_P_GE:
		level = 7;
		break;
	case FE_P_EQ:
	case FE_P_NE:
		level = 6;
		break;
	case FE_P_AMP:
		level = 5;
		break;
	case FE_P_CARET:
		level = 4;
		break;
	case FE_P_PIPE:
		level = 3;
		break;
	case FE_P_ANDAND:
		level = 2;
		break;
	case FE_P_OROR:
		level = 1;
		break;
	default:
		break;
	}

	/* Reports the level; 0 stands for "not a binary operator". */
	return level;
}

/*
 * Parses a cast-expression (C90 6.3.4): a parenthesized type name and its
 * operand, or a unary expression.
 *
 * A '(' starts a cast exactly when a type name follows it, which the
 * typedef-name rule decides.
 */
static struct fe_expr *
parse_cast(
	struct fe_ctx *ctx)
{
	struct fe_expr *node;
	struct fe_expr *operand;
	struct fe_expr *typeof_operand;
	const struct fe_token *token;
	const struct fe_type *type;
	struct zc_loc loc;
	unsigned long errors_before;
	int is_paren;
	int starts_type;
	int has_storage;
	int is_brace;

	/* Anything that does not start with '(' is not a cast. */
	is_paren = token_is_punct(ctx, 0, FE_P_LPAREN);
	if (is_paren == 0) {
		node = parse_unary(ctx);
		return node;
	}

	/* From C23 storage-class specifiers after the parenthesis begin a compound literal, which no cast is. */
	has_storage = starts_literal_storage(ctx, 1);
	if (has_storage != 0) {
		token = fe_peek(&ctx->lexer, 0);
		loc = token->loc;
		fe_advance(&ctx->lexer);
		node = parse_storage_literal(ctx, &loc);
		return node;
	}

	/* A parenthesized expression is not a cast. */
	starts_type = fe_is_type_name_start(ctx, 1);
	if (starts_type == 0) {
		node = parse_unary(ctx);
		return node;
	}

	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	fe_advance(&ctx->lexer);

	/* Reads the type name and the closing parenthesis. */
	errors_before = ctx->diag->error_count;
	type = fe_parse_type_name(ctx, &typeof_operand);
	expect_closing(ctx, FE_P_RPAREN, "the type name of a cast", errors_before);

	/* A brace after the type name is a compound literal, which only the later standards have. */
	is_brace = token_is_punct(ctx, 0, FE_P_LBRACE);
	if (is_brace != 0 && ctx->options->standard != FE_STD_C89) {
		node = parse_compound_literal(ctx, type, &loc, NULL);
		return node;
	}

	/* The operand of the cast is itself a cast-expression. */
	operand = nested_cast(ctx);

	node = fe_expr_new(ctx, FE_E_CAST, &loc);
	node->type_operand = type;
	node->typeof_operand = typeof_operand;
	node->left = operand;

	/* Succeeded: the cast. */
	return node;
}

/*
 * Parses a unary-expression as one nesting level: past the limit it is an
 * error and reads as the stand-in expression.
 */
static struct fe_expr *
parse_unary(
	struct fe_ctx *ctx)
{
	struct fe_expr *node;
	struct zc_loc loc;
	int status;

	loc = fe_peek(&ctx->lexer, 0)->loc;
	status = fe_nest_enter(ctx, "expression");
	if (status != 0) {
		node = error_expression(ctx, &loc);
		return node;
	}

	node = parse_unary_nested(ctx);
	fe_nest_leave(ctx);
	return node;
}

/*
 * Parses &&label from the && (GNU): the address of a label of the function.
 *
 * The label is the one a goto of that name would find, and it counts as used,
 * so a label that is never defined is reported at the end of its scope.  The
 * operator is an error outside a function.
 */
static struct fe_expr *
parse_label_address(
	struct fe_ctx *ctx)
{
	struct fe_expr *node;
	const struct fe_token *token;
	struct zc_loc loc;

	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	fe_advance(&ctx->lexer);

	token = fe_peek(&ctx->lexer, 0);
	node = fe_expr_new(ctx, FE_E_LABEL_ADDR, &loc);
	node->name = token->spelling;
	if (ctx->function == NULL) {
		zc_error(ctx->diag, &loc, "the address of a label is taken outside a function");
		fe_advance(&ctx->lexer);
		return node;
	}

	node->symbol = fe_label_lookup(ctx, token->spelling, &token->loc);
	node->symbol->used = 1;
	fe_advance(&ctx->lexer);

	/* Succeeded: the address of the label. */
	return node;
}

/*
 * Parses a unary-expression (C90 6.3.3).
 *
 * The prefix ++ and -- take a unary expression; the other unary operators
 * take a cast-expression; sizeof takes either a parenthesized type name or a
 * unary expression.
 */
static struct fe_expr *
parse_unary_nested(
	struct fe_ctx *ctx)
{
	struct fe_expr *node;
	struct fe_expr *operand;
	struct fe_expr *typeof_operand;
	const struct fe_token *token;
	const struct fe_type *type;
	struct zc_loc loc;
	struct zc_loc paren_loc;
	unsigned long errors_before;
	enum fe_expr_kind kind;
	int starts_type;
	int has_storage;
	int is_paren;
	int is_brace;
	int is_gnu;

	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;

	/* && before a label name is the address of the label (GNU), the value of a computed goto. */
	if (token->kind == FE_T_PUNCT && token->punct == FE_P_ANDAND) {
		token = fe_peek(&ctx->lexer, 1);
		if (token->kind == FE_T_IDENT) {
			node = parse_label_address(ctx);
			return node;
		}

		token = fe_peek(&ctx->lexer, 0);
	}

	/* A prefix operator is read from its punctuator. */
	if (token->kind == FE_T_PUNCT) {
		kind = FE_E_INT;
		switch (token->punct) {
		case FE_P_INC:
			kind = FE_E_PRE_INC;
			break;
		case FE_P_DEC:
			kind = FE_E_PRE_DEC;
			break;
		case FE_P_AMP:
			kind = FE_E_ADDR;
			break;
		case FE_P_STAR:
			kind = FE_E_DEREF;
			break;
		case FE_P_PLUS:
			kind = FE_E_POS;
			break;
		case FE_P_MINUS:
			kind = FE_E_NEG;
			break;
		case FE_P_TILDE:
			kind = FE_E_BITNOT;
			break;
		case FE_P_BANG:
			kind = FE_E_NOT;
			break;
		default:
			break;
		}

		/* Reads the operand of the operator that was found. */
		if (kind != FE_E_INT) {
			node = unary_expression(ctx, kind);
			return node;
		}
	}

	/* The GNU __real__ and __imag__ take a cast-expression, like the other prefix operators. */
	if (token->kind == FE_T_KEYWORD &&
	    (token->keyword == FE_KW_REAL || token->keyword == FE_KW_IMAG)) {
		kind = FE_E_REAL;
		if (token->keyword == FE_KW_IMAG)
			kind = FE_E_IMAG;

		node = unary_expression(ctx, kind);
		return node;
	}

	/* Later standards add _Alignof, which has the form of sizeof; the GNU spellings are read in every standard. */
	if (token->kind == FE_T_KEYWORD &&
	    token->keyword == FE_KW_ALIGNOF) {
		is_gnu = (token->spelling[0] == '_' && token->spelling[1] == '_');
		if (is_gnu != 0 || ctx->options->standard != FE_STD_C89) {
			node = parse_alignof(ctx, is_gnu);
			return node;
		}
	}

	/* __extension__ marks its operand, a cast-expression, as suppressing pedantic diagnostics. */
	if (token->kind == FE_T_KEYWORD && token->keyword == FE_KW_EXTENSION) {
		fe_advance(&ctx->lexer);
		ctx->extension_depth++;
		node = nested_cast(ctx);
		ctx->extension_depth--;
		return node;
	}

	/* Anything but sizeof is a postfix expression. */
	if (token->kind != FE_T_KEYWORD || token->keyword != FE_KW_SIZEOF) {
		node = parse_postfix(ctx);
		return node;
	}

	fe_advance(&ctx->lexer);

	/* "sizeof ( type-name )" is the size of a type; any other operand is a unary expression. */
	is_paren = token_is_punct(ctx, 0, FE_P_LPAREN);
	starts_type = 0;
	has_storage = 0;
	if (is_paren != 0) {
		starts_type = fe_is_type_name_start(ctx, 1);
		has_storage = starts_literal_storage(ctx, 1);
	}

	/* From C23 a compound literal that begins with storage-class specifiers is the operand: a unary expression. */
	if (has_storage != 0) {
		token = fe_peek(&ctx->lexer, 0);
		paren_loc = token->loc;
		fe_advance(&ctx->lexer);
		operand = parse_storage_literal(ctx, &paren_loc);
		node = fe_expr_new(ctx, FE_E_SIZEOF_EXPR, &loc);
		node->left = operand;

		/* Succeeded: the size of the compound literal. */
		return node;
	}

	/* The size of a type is written with a parenthesized type name. */
	if (starts_type != 0) {
		token = fe_peek(&ctx->lexer, 0);
		paren_loc = token->loc;
		fe_advance(&ctx->lexer);

		errors_before = ctx->diag->error_count;
		type = fe_parse_type_name(ctx, &typeof_operand);
		expect_closing(ctx, FE_P_RPAREN, "the type name of sizeof", errors_before);

		/* A brace after the type name makes the operand a compound literal (C99 6.5.3.4: the operand is a unary expression). */
		is_brace = token_is_punct(ctx, 0, FE_P_LBRACE);
		if (is_brace != 0 && ctx->options->standard != FE_STD_C89) {
			operand = parse_compound_literal(ctx, type, &paren_loc, NULL);
			node = fe_expr_new(ctx, FE_E_SIZEOF_EXPR, &loc);
			node->left = operand;

			/* Succeeded: the size of the compound literal. */
			return node;
		}

		node = fe_expr_new(ctx, FE_E_SIZEOF_TYPE, &loc);
		node->type_operand = type;
		node->typeof_operand = typeof_operand;

		/* Succeeded: the size of a type. */
		return node;
	}

	/* The operand of sizeof is not evaluated, but it is read like any unary expression. */
	operand = parse_unary(ctx);

	node = fe_expr_new(ctx, FE_E_SIZEOF_EXPR, &loc);
	node->left = operand;

	/* Succeeded: the size of an expression. */
	return node;
}

/*
 * Parses a postfix-expression (C90 6.3.2): a primary expression followed by
 * any number of subscripts, calls, member selections and postfix ++ and --.
 */
static struct fe_expr *
parse_postfix(
	struct fe_ctx *ctx)
{
	struct fe_expr *expr;

	/* Reads the operand the suffixes apply to, then the suffixes. */
	expr = parse_primary(ctx);
	expr = parse_postfix_tail(ctx, expr);

	/* Succeeded: the primary expression with its suffixes. */
	return expr;
}

/*
 * Applies any number of subscripts, calls, member selections and postfix ++ and -- to expr (C90 6.3.2).
 *
 * The suffixes follow a primary expression or a compound literal, one after
 * another, each applying to the result so far.
 */
static struct fe_expr *
parse_postfix_tail(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_expr *node;
	struct fe_expr *index;
	const struct fe_token *token;
	struct zc_loc loc;
	unsigned long errors_before;
	enum fe_punct punct;
	enum fe_expr_kind kind;

	/* Applies the suffixes one after another, each to the result so far. */
	for (;;) {
		token = fe_peek(&ctx->lexer, 0);
		if (token->kind != FE_T_PUNCT)
			break;

		punct = token->punct;
		loc = token->loc;

		/* A subscript takes an expression in brackets. */
		if (punct == FE_P_LBRACKET) {
			fe_advance(&ctx->lexer);

			errors_before = ctx->diag->error_count;
			index = fe_parse_expression(ctx);
			expect_closing(ctx, FE_P_RBRACKET, "the subscript", errors_before);

			node = fe_expr_new(ctx, FE_E_INDEX, &loc);
			node->left = expr;
			node->right = index;
			expr = node;
			continue;
		}

		/* A call takes its arguments in parentheses. */
		if (punct == FE_P_LPAREN) {
			expr = parse_arguments(ctx, expr);
			continue;
		}

		/* A member selection takes the name of a member. */
		if (punct == FE_P_DOT || punct == FE_P_ARROW) {
			fe_advance(&ctx->lexer);

			kind = FE_E_MEMBER;
			if (punct == FE_P_ARROW)
				kind = FE_E_ARROW;

			node = fe_expr_new(ctx, kind, &loc);
			node->left = expr;

			/* The member name is an identifier. */
			token = fe_peek(&ctx->lexer, 0);
			if (token->kind == FE_T_IDENT) {
				node->member_name = token->spelling;
				fe_advance(&ctx->lexer);
			} else {
				zc_error(ctx->diag, &token->loc, "expected a member name after the selection operator");
				node->member_name = "";
			}

			expr = node;
			continue;
		}

		/* A postfix increment or decrement ends the chain of suffixes it can take. */
		if (punct == FE_P_INC || punct == FE_P_DEC) {
			fe_advance(&ctx->lexer);

			kind = FE_E_POST_INC;
			if (punct == FE_P_DEC)
				kind = FE_E_POST_DEC;

			node = fe_expr_new(ctx, kind, &loc);
			node->left = expr;
			expr = node;
			continue;
		}

		/* Any other punctuator ends the expression. */
		break;
	}

	/* Succeeded: the primary expression with its suffixes. */
	return expr;
}

/*
 * Parses a primary-expression (C90 6.3.1): an identifier, a constant, a
 * string literal, a parenthesized expression, or one of the builtins that
 * have a syntax of their own.
 *
 * An identifier is kept by name; the semantic pass resolves it.  When no
 * expression starts here the error is reported and an int 0 is returned
 * without consuming the token, so the caller can resynchronize on it.
 */
static struct fe_expr *
parse_primary(
	struct fe_ctx *ctx)
{
	struct fe_expr *expr;
	struct fe_symbol *visible;
	const struct fe_token *token;
	struct zc_loc loc;
	unsigned long errors_before;
	enum fe_keyword keyword;
	int is_func_name;
	int is_block;

	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;

	/* Chooses by the kind of the current token. */
	switch (token->kind) {
	case FE_T_IDENT:
		/* The predefined identifier of a function body is typed by its own check, unless a declaration of the name is visible (C99 6.4.2.2). */
		is_func_name = 0;
		if (ctx->options->standard != FE_STD_C89 && ctx->function != NULL)
			is_func_name = strcmp(token->spelling, "__func__") == 0;

		if (is_func_name != 0) {
			visible = fe_scope_lookup(ctx, token->spelling);
			if (visible != NULL)
				is_func_name = 0;
		}

		if (is_func_name != 0) {
			expr = fe_expr_new(ctx, FE_E_FUNC_NAME, &loc);
			fe_advance(&ctx->lexer);
			return expr;
		}

		/* A name; the semantic pass finds what it denotes. */
		expr = fe_expr_new(ctx, FE_E_IDENT, &loc);
		expr->name = token->spelling;
		fe_advance(&ctx->lexer);
		return expr;

	case FE_T_INT_CONST:
		/* A binary constant is an extension before C23; the spelling ends with a NUL, so a one-digit number has no second letter. */
		if (token->spelling[0] == '0' && (token->spelling[1] == 'b' || token->spelling[1] == 'B'))
			fe_extension(ctx, &loc, token->from_system_header, FE_EXT_BINARY_CONSTANT, "binary constants");

		/* An integer constant keeps the type its suffix and size gave it. */
		expr = fe_expr_new(ctx, FE_E_INT, &loc);
		expr->int_value = token->int_value;
		expr->int_type = token->int_type;
		expr->int_bit_width = token->bit_width;
		expr->from_system_header = token->from_system_header;
		if (ctx->extension_depth != 0)
			expr->from_system_header = 1;
		fe_advance(&ctx->lexer);
		return expr;

	case FE_T_CHAR_CONST:
		/* A character constant is an integer whose type depends on its prefix. */
		expr = fe_expr_new(ctx, FE_E_INT, &loc);
		expr->int_value = token->int_value;
		expr->int_type = token->int_type;
		expr->is_char_constant = 1;
		expr->char_kind = token->char_kind;
		fe_advance(&ctx->lexer);
		return expr;

	case FE_T_FLOAT_CONST:
		/* A floating constant keeps its value and the type its suffix gave it. */
		expr = fe_expr_new(ctx, FE_E_FLOAT, &loc);
		expr->float_value = token->float_value;
		expr->float_type = token->float_type;

		/* The GNU imaginary suffix makes it the imaginary part of a complex constant. */
		if (token->imaginary != 0) {
			fe_extension(ctx, &loc, token->from_system_header, FE_EXT_IMAGINARY_CONSTANT, "imaginary constants");
			expr = imaginary_constant(ctx, expr);
		}

		fe_advance(&ctx->lexer);
		return expr;

	case FE_T_STRING:
		/* A string literal keeps the element values of the concatenated literals. */
		expr = string_literal(ctx);
		return expr;

	case FE_T_PUNCT:
		/* A brace after the parenthesis begins a statement expression. */
		is_block = token_is_punct(ctx, 1, FE_P_LBRACE);
		if (token->punct == FE_P_LPAREN && is_block != 0) {
			expr = parse_statement_expression(ctx);
			return expr;
		}

		/* Only a parenthesis starts a primary expression among the punctuators. */
		if (token->punct == FE_P_LPAREN) {
			fe_advance(&ctx->lexer);

			errors_before = ctx->diag->error_count;
			expr = fe_parse_expression(ctx);
			expect_closing(ctx, FE_P_RPAREN, "the parenthesized expression", errors_before);
			expr->parenthesized = 1;
			return expr;
		}
		break;

	case FE_T_KEYWORD:
		/* The builtins that look like keywords have their own syntax. */
		keyword = token->keyword;
		if (keyword == FE_KW_VA_START ||
		    keyword == FE_KW_VA_ARG ||
		    keyword == FE_KW_VA_END ||
		    keyword == FE_KW_VA_COPY) {
			expr = parse_va_builtin(ctx, keyword);
			return expr;
		}

		/*
		 * The predefined constants true and false have type bool.
		 *
		 * Values referenced: [C23] 6.4.4.6 paragraph 3 (true has the value 1
		 * and false the value 0, both of type bool).
		 */
		if (keyword == FE_KW_TRUE || keyword == FE_KW_FALSE) {
			expr = fe_expr_new(ctx, FE_E_INT, &loc);
			expr->int_value = 0;
			if (keyword == FE_KW_TRUE)
				expr->int_value = 1;

			expr->int_type = FE_ICT_BOOL;
			fe_advance(&ctx->lexer);
			return expr;
		}

		/*
		 * The predefined constant nullptr has type nullptr_t.
		 *
		 * Values referenced: [C23] 6.4.4.6 paragraph 4 (the keyword nullptr
		 * is a predefined constant that has type nullptr_t and the value of
		 * a null pointer).
		 */
		if (keyword == FE_KW_NULLPTR) {
			expr = fe_expr_new(ctx, FE_E_NULLPTR, &loc);
			fe_advance(&ctx->lexer);
			return expr;
		}

		/* The member offset builtin names a type and a member designator. */
		if (keyword == FE_KW_OFFSETOF) {
			expr = parse_offsetof(ctx);
			return expr;
		}

		/* The type compatibility builtin names two types and is an integer constant. */
		if (keyword == FE_KW_TYPES_COMPATIBLE_P) {
			expr = parse_types_compatible(ctx);
			return expr;
		}

		/* A generic selection belongs to the later standards. */
		if (keyword == FE_KW_GENERIC && ctx->options->standard != FE_STD_C89) {
			expr = parse_generic(ctx);
			return expr;
		}
		break;

	default:
		break;
	}

	/* Nothing that starts an expression is here. */
	zc_error(ctx->diag, &loc, "expected an expression");
	expr = error_expression(ctx, &loc);

	/* The token stays where it is; the caller decides how to go on. */
	return expr;
}

/*
 * Parses a statement expression, a GNU extension: a compound statement in
 * parentheses, from the opening parenthesis.
 *
 * The block is read in a scope of its own and its full expressions are typed
 * as they are read, like those of any block; the value is found by the
 * typing of the node.  Only a function body may hold one.
 *
 * Procedure referenced: GCC 14 manual, 6.1 Statements and Declarations in
 * Expressions.
 */
static struct fe_expr *
parse_statement_expression(
	struct fe_ctx *ctx)
{
	struct fe_stmt_expr_scope *scope;
	struct fe_expr *expr;
	struct zc_loc loc;
	unsigned long errors_before;

	loc = fe_peek(&ctx->lexer, 0)->loc;
	fe_advance(&ctx->lexer);
	errors_before = ctx->diag->error_count;

	/* Outside a function there is no block for the statements to run in. */
	if (ctx->function == NULL) {
		zc_error(ctx->diag, &loc, "a statement expression is allowed only inside a function");
		skip_braces(ctx);
		expect_closing(ctx, FE_P_RPAREN, "the statement expression", errors_before);
		expr = error_expression(ctx, &loc);
		return expr;
	}

	/* The block is a scope that a jump from outside may not enter. */
	scope = zc_arena_alloc(&ctx->arena, sizeof(*scope), 8);
	scope->parent = ctx->function->stmt_expr_scope;
	ctx->function->stmt_expr_scope = scope;

	expr = fe_expr_new(ctx, FE_E_STMT_EXPR, &loc);
	expr->body = fe_parse_compound(ctx, 1);
	ctx->function->stmt_expr_scope = scope->parent;
	expect_closing(ctx, FE_P_RPAREN, "the statement expression", errors_before);

	/* Succeeded: the statement expression, typed later with its full expression. */
	return expr;
}

/*
 * Parses the argument list of a call, from the opening parenthesis.
 *
 * The arguments are assignment-expressions separated by commas, so a comma
 * expression has to be parenthesized to be one argument.
 */
static struct fe_expr *
parse_arguments(
	struct fe_ctx *ctx,
	struct fe_expr *callee)
{
	struct fe_expr *node;
	struct fe_expr *argument;
	struct fe_expr **arguments;
	const struct fe_token *token;
	struct zc_vec list;
	struct zc_loc loc;
	unsigned long errors_before;
	unsigned count;
	unsigned index;
	int is_close;
	int is_comma;

	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	fe_advance(&ctx->lexer);

	/* Collects the arguments, if there are any. */
	zc_vec_init(&list, sizeof(struct fe_expr *));
	errors_before = ctx->diag->error_count;
	is_close = token_is_punct(ctx, 0, FE_P_RPAREN);
	if (is_close == 0) {
		for (;;) {
			argument = fe_parse_assignment(ctx);
			*(struct fe_expr **)zc_vec_push(&list) = argument;

			/* Another argument follows a comma. */
			is_comma = token_is_punct(ctx, 0, FE_P_COMMA);
			if (is_comma == 0)
				break;

			fe_advance(&ctx->lexer);
		}
	}

	expect_closing(ctx, FE_P_RPAREN, "the arguments of a call", errors_before);

	/* Moves the arguments into the arena, where the tree keeps them. */
	node = fe_expr_new(ctx, FE_E_CALL, &loc);
	node->left = callee;
	count = (unsigned)list.count;
	if (count != 0) {
		arguments = zc_arena_alloc(&ctx->arena, (size_t)count * sizeof(struct fe_expr *), 8);
		for (index = 0; index < count; index++)
			arguments[index] = *(struct fe_expr **)zc_vec_at(&list, index);

		node->args = arguments;
		node->arg_count = count;
	}

	zc_vec_free(&list);

	/* Succeeded: the call. */
	return node;
}

/*
 * Parses __builtin_va_start, __builtin_va_arg, __builtin_va_end or
 * __builtin_va_copy, from the keyword.
 *
 * va_start(ap, last) and va_copy(dest, src) take two assignment-expressions,
 * va_end(ap) takes one, and va_arg(ap, type) takes an expression and a type
 * name.
 */
static struct fe_expr *
parse_va_builtin(
	struct fe_ctx *ctx,
	enum fe_keyword keyword)
{
	struct fe_expr *node;
	const struct fe_token *token;
	struct zc_loc loc;
	unsigned long errors_before;
	enum fe_expr_kind kind;
	int starts_type;
	int status;

	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	fe_advance(&ctx->lexer);

	/* The builtin that was named decides the kind of node. */
	kind = FE_E_VA_END;
	if (keyword == FE_KW_VA_START)
		kind = FE_E_VA_START;
	else if (keyword == FE_KW_VA_ARG)
		kind = FE_E_VA_ARG;
	else if (keyword == FE_KW_VA_COPY)
		kind = FE_E_VA_COPY;

	node = fe_expr_new(ctx, kind, &loc);
	errors_before = ctx->diag->error_count;

	/* The arguments are in parentheses; a missing one is reported by the closing check. */
	status = fe_expect_punct(&ctx->lexer, FE_P_LPAREN, "the name of the builtin");
	if (status == 0)
		return node;

	/* The first operand is the va_list object (the destination of a copy). */
	node->left = fe_parse_assignment(ctx);

	/* va_copy names the list to copy, which is an expression. */
	if (kind == FE_E_VA_COPY) {
		fe_expect_punct(&ctx->lexer, FE_P_COMMA, "the first argument of the builtin");
		node->right = fe_parse_assignment(ctx);
	}

	/* va_start may be given the list alone, and from C23 anything after it is read and never evaluated. */
	if (kind == FE_E_VA_START)
		parse_va_start_rest(ctx, node);

	/* va_arg names the type of the argument it fetches. */
	if (kind == FE_E_VA_ARG) {
		fe_expect_punct(&ctx->lexer, FE_P_COMMA, "the first argument of __builtin_va_arg");

		starts_type = fe_is_type_name_start(ctx, 0);
		if (starts_type != 0) {
			node->type_operand = fe_parse_type_name(ctx, NULL);
		} else {
			token = fe_peek(&ctx->lexer, 0);
			zc_error(ctx->diag, &token->loc, "expected a type name in __builtin_va_arg");
			node->type_operand = ctx->basic[FE_TY_INT];
		}
	}

	expect_closing(ctx, FE_P_RPAREN, "the arguments of the builtin", errors_before);

	/* Succeeded: the builtin. */
	return node;
}

/*
 * Reads the arguments of __builtin_va_start after the va_list.
 *
 * The builtin takes the list alone in every standard.  Before C23 a second
 * argument names the last named parameter and is kept for the semantic
 * check.  From C23 the arguments after the list are read as expressions and
 * dropped, so they are neither evaluated nor looked up.
 *
 * Procedure referenced: [C23] 7.16.1.4p4 (only the first argument passed to
 * va_start is evaluated), p5 (the additional arguments are allowed for
 * compatibility with older revisions only).
 */
static void
parse_va_start_rest(
	struct fe_ctx *ctx,
	struct fe_expr *node)
{
	struct fe_expr *argument;
	int is_comma;

	/* The list alone is the whole call. */
	is_comma = token_is_punct(ctx, 0, FE_P_COMMA);
	if (is_comma == 0)
		return;

	/* The argument after the list names the last named parameter. */
	fe_advance(&ctx->lexer);
	argument = fe_parse_assignment(ctx);
	if (ctx->options->standard < FE_STD_C23) {
		node->right = argument;
		return;
	}

	/* From C23 every argument after the list is read over. */
	for (;;) {
		is_comma = token_is_punct(ctx, 0, FE_P_COMMA);
		if (is_comma == 0)
			break;

		fe_advance(&ctx->lexer);
		fe_parse_assignment(ctx);
	}
}

/*
 * Parses __builtin_offsetof(type-name, member-designator), from the keyword.
 *
 * The designator is a member name followed by any number of .member and
 * [constant-expression] steps; the semantic pass sums their offsets.
 */
static struct fe_expr *
parse_offsetof(
	struct fe_ctx *ctx)
{
	struct fe_expr *node;
	struct fe_designator *designators;
	struct fe_designator *step;
	const struct fe_token *token;
	struct zc_vec list;
	struct zc_loc loc;
	unsigned long errors_before;
	unsigned count;
	unsigned index;
	int starts_type;
	int status;
	int is_dot;
	int is_bracket;

	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	fe_advance(&ctx->lexer);

	node = fe_expr_new(ctx, FE_E_OFFSETOF, &loc);
	errors_before = ctx->diag->error_count;
	node->type_operand = ctx->basic[FE_TY_INT];

	status = fe_expect_punct(&ctx->lexer, FE_P_LPAREN, "__builtin_offsetof");
	if (status == 0)
		return node;

	/* Reads the type of the structure or union. */
	starts_type = fe_is_type_name_start(ctx, 0);
	if (starts_type != 0) {
		node->type_operand = fe_parse_type_name(ctx, NULL);
	} else {
		token = fe_peek(&ctx->lexer, 0);
		zc_error(ctx->diag, &token->loc, "expected a type name in __builtin_offsetof");
	}

	fe_expect_punct(&ctx->lexer, FE_P_COMMA, "the type of __builtin_offsetof");

	/* Reads the designator: a member name, then any number of .member and [index] steps. */
	zc_vec_init(&list, sizeof(struct fe_designator));
	token = fe_peek(&ctx->lexer, 0);
	if (token->kind == FE_T_IDENT) {
		step = zc_vec_push(&list);
		step->member = token->spelling;
		fe_advance(&ctx->lexer);

		/* Reads the steps that follow the first member name. */
		for (;;) {
			is_dot = token_is_punct(ctx, 0, FE_P_DOT);
			is_bracket = token_is_punct(ctx, 0, FE_P_LBRACKET);

			/* A dot names a member of the member found so far. */
			if (is_dot != 0) {
				fe_advance(&ctx->lexer);

				token = fe_peek(&ctx->lexer, 0);
				if (token->kind != FE_T_IDENT) {
					zc_error(ctx->diag, &token->loc, "expected a member name in __builtin_offsetof");
					break;
				}

				step = zc_vec_push(&list);
				step->member = token->spelling;
				fe_advance(&ctx->lexer);
				continue;
			}

			/* A bracket selects an element of the array found so far. */
			if (is_bracket != 0) {
				fe_advance(&ctx->lexer);

				step = zc_vec_push(&list);
				step->index = fe_parse_conditional(ctx);
				expect_closing(ctx, FE_P_RBRACKET, "the index in __builtin_offsetof", errors_before);
				continue;
			}

			/* Anything else ends the designator. */
			break;
		}
	} else {
		zc_error(ctx->diag, &token->loc, "expected a member name in __builtin_offsetof");
	}

	expect_closing(ctx, FE_P_RPAREN, "the arguments of __builtin_offsetof", errors_before);

	/* Moves the designator steps into the arena, where the tree keeps them. */
	count = (unsigned)list.count;
	if (count != 0) {
		designators = zc_arena_alloc(&ctx->arena, (size_t)count * sizeof(struct fe_designator), 8);
		for (index = 0; index < count; index++) {
			step = zc_vec_at(&list, index);
			designators[index] = *step;
		}

		node->designators = designators;
		node->designator_count = count;
	}

	zc_vec_free(&list);

	/* Succeeded: the offsetof expression. */
	return node;
}

/*
 * Parses __builtin_types_compatible_p(type-name, type-name), from the keyword.
 *
 * The value is the int constant 1 when the two types are compatible, ignoring
 * the qualifiers of each at its outermost level, and 0 when they are not; it
 * is known here, so no later pass sees the types.
 */
static struct fe_expr *
parse_types_compatible(
	struct fe_ctx *ctx)
{
	struct fe_expr *node;
	const struct fe_type *first;
	const struct fe_type *second;
	const struct fe_token *token;
	struct zc_loc loc;
	unsigned long errors_before;
	int starts_type;
	int status;

	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	fe_advance(&ctx->lexer);

	node = fe_expr_new(ctx, FE_E_INT, &loc);
	node->int_type = FE_ICT_INT;
	node->int_value = 0;
	errors_before = ctx->diag->error_count;

	status = fe_expect_punct(&ctx->lexer, FE_P_LPAREN, "__builtin_types_compatible_p");
	if (status == 0)
		return node;

	/* Reads the first type. */
	first = ctx->basic[FE_TY_INT];
	starts_type = fe_is_type_name_start(ctx, 0);
	if (starts_type != 0) {
		first = fe_parse_type_name(ctx, NULL);
	} else {
		token = fe_peek(&ctx->lexer, 0);
		zc_error(ctx->diag, &token->loc, "expected a type name in __builtin_types_compatible_p");
	}

	/* Without the comma there is no second type to read. */
	second = ctx->basic[FE_TY_INT];
	status = fe_expect_punct(&ctx->lexer, FE_P_COMMA, "the first type of __builtin_types_compatible_p");
	if (status != 0) {
		/* Reads the second type. */
		starts_type = fe_is_type_name_start(ctx, 0);
		if (starts_type != 0) {
			second = fe_parse_type_name(ctx, NULL);
		} else {
			token = fe_peek(&ctx->lexer, 0);
			zc_error(ctx->diag, &token->loc, "expected a type name in __builtin_types_compatible_p");
		}
	}

	expect_closing(ctx, FE_P_RPAREN, "the arguments of __builtin_types_compatible_p", errors_before);

	/* The answer is a constant of the node. */
	node->int_value = (uint64_t)fe_type_compatible_unqualified(first, second);

	/* Succeeded: the constant. */
	return node;
}

/*
 * Returns the binary operator a compound assignment operator applies, or
 * FE_P_NONE when punct is not one.
 */
static enum fe_punct
compound_operator(
	enum fe_punct punct)
{
	enum fe_punct binary;

	binary = FE_P_NONE;

	/* Pairs each op= with its operator. */
	switch (punct) {
	case FE_P_MUL_ASSIGN:
		binary = FE_P_STAR;
		break;
	case FE_P_DIV_ASSIGN:
		binary = FE_P_SLASH;
		break;
	case FE_P_MOD_ASSIGN:
		binary = FE_P_PERCENT;
		break;
	case FE_P_ADD_ASSIGN:
		binary = FE_P_PLUS;
		break;
	case FE_P_SUB_ASSIGN:
		binary = FE_P_MINUS;
		break;
	case FE_P_SHL_ASSIGN:
		binary = FE_P_SHL;
		break;
	case FE_P_SHR_ASSIGN:
		binary = FE_P_SHR;
		break;
	case FE_P_AND_ASSIGN:
		binary = FE_P_AMP;
		break;
	case FE_P_XOR_ASSIGN:
		binary = FE_P_CARET;
		break;
	case FE_P_OR_ASSIGN:
		binary = FE_P_PIPE;
		break;
	default:
		break;
	}

	/* Reports the operator, or FE_P_NONE for a punctuator that is no compound assignment. */
	return binary;
}

/*
 * Writes one expression as an S-expression.
 *
 * Every kind has one fixed form; an operand that is missing (a call without
 * arguments, an expression not read because of an error) is written as
 * nothing at all.
 */
static void
dump_expr(
	const struct fe_expr *expr,
	struct zc_buf *out)
{
	const char *name;
	unsigned index;

	/* A missing expression has no text of its own. */
	if (expr == NULL) {
		zc_buf_puts(out, "(null)");
		return;
	}

	/* Writes the form of the kind. */
	switch (expr->kind) {
	case FE_E_INT:
		dump_integer(expr, out);
		break;
	case FE_E_FLOAT:
		dump_float(expr, out);
		break;
	case FE_E_STRING:
		dump_string(expr->string, out);
		break;
	case FE_E_IDENT:
		zc_buf_puts(out, expr->name);
		break;
	case FE_E_CALL:
		/* The callee, then each argument. */
		zc_buf_puts(out, "(call ");
		dump_expr(expr->left, out);
		for (index = 0; index < expr->arg_count; index++) {
			zc_buf_putc(out, ' ');
			dump_expr(expr->args[index], out);
		}

		zc_buf_putc(out, ')');
		break;
	case FE_E_INDEX:
		dump_operator("index", expr->left, expr->right, NULL, out);
		break;
	case FE_E_MEMBER:
		zc_buf_puts(out, "(. ");
		dump_expr(expr->left, out);
		zc_buf_printf(out, " %s)", expr->member_name);
		break;
	case FE_E_ARROW:
		zc_buf_puts(out, "(-> ");
		dump_expr(expr->left, out);
		zc_buf_printf(out, " %s)", expr->member_name);
		break;
	case FE_E_POST_INC:
		dump_operator("post++", expr->left, NULL, NULL, out);
		break;
	case FE_E_POST_DEC:
		dump_operator("post--", expr->left, NULL, NULL, out);
		break;
	case FE_E_PRE_INC:
		dump_operator("pre++", expr->left, NULL, NULL, out);
		break;
	case FE_E_PRE_DEC:
		dump_operator("pre--", expr->left, NULL, NULL, out);
		break;
	case FE_E_ADDR:
		dump_operator("addr", expr->left, NULL, NULL, out);
		break;
	case FE_E_DEREF:
		dump_operator("deref", expr->left, NULL, NULL, out);
		break;
	case FE_E_POS:
		dump_operator("pos", expr->left, NULL, NULL, out);
		break;
	case FE_E_NEG:
		dump_operator("neg", expr->left, NULL, NULL, out);
		break;
	case FE_E_BITNOT:
		dump_operator("~", expr->left, NULL, NULL, out);
		break;
	case FE_E_NOT:
		dump_operator("!", expr->left, NULL, NULL, out);
		break;
	case FE_E_SIZEOF_EXPR:
		dump_operator("sizeof", expr->left, NULL, NULL, out);
		break;
	case FE_E_SIZEOF_TYPE:
		zc_buf_puts(out, "(sizeof-type ");
		dump_type(expr->type_operand, out);
		zc_buf_putc(out, ')');
		break;
	case FE_E_CAST:
		zc_buf_puts(out, "(cast ");
		dump_type(expr->type_operand, out);
		zc_buf_putc(out, ' ');
		dump_expr(expr->left, out);
		zc_buf_putc(out, ')');
		break;
	case FE_E_BINARY:
		dump_operator_text("(", expr->op, "", expr->left, expr->right, out);
		break;
	case FE_E_ANDAND:
		dump_operator("&&", expr->left, expr->right, NULL, out);
		break;
	case FE_E_OROR:
		dump_operator("||", expr->left, expr->right, NULL, out);
		break;
	case FE_E_COND:
		dump_operator("?:", expr->left, expr->right, expr->third, out);
		break;
	case FE_E_ASSIGN:
		dump_operator("=", expr->left, expr->right, NULL, out);
		break;
	case FE_E_COMPOUND:
		dump_operator_text("(", expr->op, "=", expr->left, expr->right, out);
		break;
	case FE_E_COMMA:
		dump_operator(",", expr->left, expr->right, NULL, out);
		break;
	case FE_E_CONVERT:
		zc_buf_puts(out, "(convert ");
		dump_type(expr->type, out);
		zc_buf_putc(out, ' ');
		dump_expr(expr->left, out);
		zc_buf_putc(out, ')');
		break;
	case FE_E_VA_START:
		dump_operator("va_start", expr->left, expr->right, NULL, out);
		break;
	case FE_E_VA_ARG:
		zc_buf_puts(out, "(va_arg ");
		dump_expr(expr->left, out);
		zc_buf_putc(out, ' ');
		dump_type(expr->type_operand, out);
		zc_buf_putc(out, ')');
		break;
	case FE_E_VA_END:
		dump_operator("va_end", expr->left, NULL, NULL, out);
		break;
	case FE_E_VA_COPY:
		dump_operator("va_copy", expr->left, expr->right, NULL, out);
		break;
	case FE_E_BUILTIN_CALL:
		/* The builtin's number, then each argument. */
		zc_buf_printf(out, "(builtin %u", (unsigned)expr->builtin);
		for (index = 0; index < expr->arg_count; index++) {
			zc_buf_putc(out, ' ');
			dump_expr(expr->args[index], out);
		}

		zc_buf_putc(out, ')');
		break;
	case FE_E_OFFSETOF:
		/* The type, then each step of the designator. */
		zc_buf_puts(out, "(offsetof ");
		dump_type(expr->type_operand, out);
		for (index = 0; index < expr->designator_count; index++) {
			zc_buf_putc(out, ' ');
			name = expr->designators[index].member;
			if (name != NULL) {
				zc_buf_putc(out, '.');
				zc_buf_puts(out, name);
			} else {
				zc_buf_putc(out, '[');
				dump_expr(expr->designators[index].index, out);
				zc_buf_putc(out, ']');
			}
		}

		zc_buf_putc(out, ')');
		break;
	case FE_E_COMPOUND_LITERAL:
		zc_buf_puts(out, "(compound-literal ");
		dump_type(expr->type_operand, out);
		zc_buf_putc(out, ')');
		break;
	case FE_E_GENERIC:
		dump_operator("generic", expr->left, NULL, NULL, out);
		break;
	case FE_E_ALIGNOF:
		if (expr->left != NULL) {
			dump_operator("alignof", expr->left, NULL, NULL, out);
			break;
		}

		zc_buf_puts(out, "(alignof ");
		dump_type(expr->type_operand, out);
		zc_buf_putc(out, ')');
		break;
	case FE_E_FUNC_NAME:
		zc_buf_puts(out, "__func__");
		break;
	case FE_E_SIZEOF_VLA:
		dump_operator("sizeof-vla", expr->left, NULL, NULL, out);
		break;
	case FE_E_NULLPTR:
		zc_buf_puts(out, "nullptr");
		break;
	case FE_E_STMT_EXPR:
		/* The block is a statement; only the value is written. */
		dump_operator("stmt-expr", expr->left, NULL, NULL, out);
		break;
	case FE_E_REAL:
		dump_operator("real", expr->left, NULL, NULL, out);
		break;
	case FE_E_IMAG:
		dump_operator("imag", expr->left, NULL, NULL, out);
		break;
	case FE_E_LABEL_ADDR:
		zc_buf_puts(out, "(label-addr ");
		zc_buf_puts(out, expr->name);
		zc_buf_putc(out, ')');
		break;
	default:
		zc_buf_puts(out, "(unknown)");
		break;
	}
}

/*
 * Parses a compound literal as one nesting level: past the limit it is an
 * error and reads as the stand-in expression.
 */
static struct fe_expr *
parse_compound_literal(
	struct fe_ctx *ctx,
	const struct fe_type *type,
	const struct zc_loc *loc,
	const struct fe_literal_storage *storage)
{
	struct fe_expr *node;
	int status;

	status = fe_nest_enter(ctx, "expression");
	if (status != 0) {
		node = error_expression(ctx, loc);
		return node;
	}

	node = parse_compound_literal_nested(ctx, type, loc, storage);
	fe_nest_leave(ctx);
	return node;
}

/*
 * Parses what follows the ) of a compound literal (C99 6.5.2.5).
 *
 * The brace list is an initializer for the type, which may be an array of
 * unknown length that the list completes (6.5.2.5p4).  The literal is an
 * unnamed object: it has static storage outside every function and
 * automatic storage inside one (p5), so its initializer is constant in the
 * first case only.  The storage-class specifiers a C23 literal was written
 * with decide otherwise: static and thread_local give it static or thread
 * storage inside a function too, and constexpr makes it a constant, which
 * is an object of static storage with an initializer of constants (p7).  The
 * postfix operators that follow the literal apply to it, as to a primary
 * expression.  storage is NULL when no specifier was written.
 *
 * Values referenced: [C99] 6.5.2.5p1 (a complete object type or an array of
 * unknown size, and not a variable length array), 6.5.2.5p3 (constant
 * initializers at file scope); [C23] 6.5.3.6p4 to p7 and p10 (a constexpr
 * compound literal need not be distinct from another).
 */
static struct fe_expr *
parse_compound_literal_nested(
	struct fe_ctx *ctx,
	const struct fe_type *type,
	const struct zc_loc *loc,
	const struct fe_literal_storage *storage)
{
	struct fe_expr *node;
	struct fe_symbol *object;
	struct fe_init *init;
	struct fe_literal_storage written;
	const char *problem;
	unsigned align;
	int is_static;
	int is_variable;
	int status;

	memset(&written, 0, sizeof(written));
	if (storage != NULL)
		written = *storage;

	/* A type that has no object, and a variable length array, cannot be a compound literal; the list is read over. */
	is_variable = fe_type_is_variably_modified(type);
	if (type->kind == FE_TY_VOID || type->kind == FE_TY_FUNCTION || is_variable != 0) {
		if (is_variable != 0)
			zc_error(ctx->diag, loc, "a compound literal cannot have a variable length array type");
		else
			zc_error(ctx->diag, loc, "a compound literal needs a complete object type");

		skip_braces(ctx);
		node = error_expression(ctx, loc);
		node = parse_postfix_tail(ctx, node);
		return node;
	}

	/* A constant is an object of a type that constexpr allows, and it is const. */
	if (written.is_constexpr != 0) {
		problem = literal_type_problem(type);
		if (problem != NULL) {
			zc_error(ctx->diag, loc, "a constexpr compound literal cannot have %s", problem);
			skip_braces(ctx);
			node = error_expression(ctx, loc);
			node = parse_postfix_tail(ctx, node);
			return node;
		}

		type = fe_type_qualified(ctx, type, FE_QUAL_CONST);
	}

	/* The syntax-only mode has no typing, so the list is read over and kept as a node with no object. */
	if (ctx->options->syntax_only != 0) {
		skip_braces(ctx);
		node = fe_expr_new(ctx, FE_E_COMPOUND_LITERAL, loc);
		node->type_operand = type;
		node = parse_postfix_tail(ctx, node);
		return node;
	}

	/*
	 * The initializer, with the constant rules of static storage outside every
	 * function, for a static or thread literal, and for a constant.
	 *
	 * Procedure referenced: [C23] 6.5.3.6p7 (the behavior is as if the object
	 * were declared with these storage-class specifiers; a constexpr
	 * initializer is evaluated at translation time), p10 (compound literals
	 * with const-qualified types, including those specified with constexpr,
	 * are not required to designate distinct objects, so one static object
	 * serves a constant in a block).
	 */
	is_static = 0;
	if (ctx->function == NULL ||
	    written.is_static != 0 ||
	    written.is_thread_local != 0 ||
	    written.is_constexpr != 0)
		is_static = 1;

	init = fe_init_parse(ctx, type, is_static, loc);
	if (init == NULL) {
		node = error_expression(ctx, loc);
		node = parse_postfix_tail(ctx, node);
		return node;
	}

	/* The values of a constant have to be the ones its type holds. */
	if (written.is_constexpr != 0) {
		status = fe_init_check_constexpr(ctx, init, loc);
		if (status != 0) {
			node = error_expression(ctx, loc);
			node = parse_postfix_tail(ctx, node);
			return node;
		}
	}

	/* A literal of automatic storage lives in a stack slot, which cannot be aligned more than 16 (C17 6.7.5p4). */
	if (is_static == 0) {
		align = fe_type_align(ctx, init->type);
		if (align > AUTOMATIC_ALIGN_LIMIT) {
			zc_error(ctx->diag, loc, "requested alignment is not supported for a compound literal of automatic storage");
			node = error_expression(ctx, loc);
			node = parse_postfix_tail(ctx, node);
			return node;
		}
	}

	/* The unnamed object of the completed type. */
	object = zc_arena_alloc(&ctx->arena, sizeof(*object), 8);
	memset(object, 0, sizeof(*object));
	object->kind = FE_SYM_OBJECT;
	object->type = init->type;
	object->loc = *loc;
	object->defined = 1;
	object->has_initializer = 1;
	object->used = 1;
	object->address_taken = 1;
	if (is_static != 0) {
		object->storage = FE_SC_STATIC;
		object->linkage = FE_LINK_INTERNAL;
	} else if (written.is_register != 0) {
		object->storage = FE_SC_REGISTER;
	}

	/* A thread literal has an instance for each thread. */
	if (written.is_thread_local != 0)
		object->is_thread_local = 1;

	/* A constant is a named value: its initializer is where a constant expression reads it. */
	if (written.is_constexpr != 0) {
		object->is_constexpr = 1;
		object->constexpr_init = init;
	}

	/* The expression is the object, with its initializer. */
	node = fe_expr_new(ctx, FE_E_COMPOUND_LITERAL, loc);
	node->type_operand = init->type;
	node->init = init;
	node->literal_object = object;

	/* The suffixes that follow apply to the literal. */
	node = parse_postfix_tail(ctx, node);

	/* Succeeded: the compound literal. */
	return node;
}

/*
 * Tells whether the token at distance is a storage-class specifier that can follow the ( of a compound literal.
 *
 * From C23 a compound literal may begin with storage-class specifiers, and
 * none of them can begin an expression, so the parenthesis then opens one.
 *
 * Values referenced: [C23] 6.5.3.6p1 (the syntax of a compound literal).
 */
static int
starts_literal_storage(
	struct fe_ctx *ctx,
	unsigned distance)
{
	const struct fe_token *token;

	/* Before C23 the parenthesis opens a cast or a parenthesized expression. */
	if (ctx->options->standard < FE_STD_C23)
		return 0;

	token = fe_peek(&ctx->lexer, distance);
	if (token->kind != FE_T_KEYWORD)
		return 0;

	/* Every storage-class specifier is read here; the ones a literal cannot have are refused after. */
	switch (token->keyword) {
	case FE_KW_STATIC:
	case FE_KW_CONSTEXPR:
	case FE_KW_REGISTER:
	case FE_KW_THREAD_LOCAL:
	case FE_KW_EXTERN:
	case FE_KW_TYPEDEF:
	case FE_KW_AUTO:
		return 1;

	default:
		break;
	}

	/* Anything else is the start of a type name or an expression. */
	return 0;
}

/*
 * Reads the storage-class specifiers of a compound literal into storage.
 *
 * The ones that are refused are reported and left out, so the literal goes
 * on to be read as one without them.
 *
 * Procedure referenced: [C23] 6.5.3.6p4 (all the constraints of 6.7.2
 * apply), p7 (a literal has constexpr, static, register or thread_local, or
 * none; another specifier makes the behavior undefined and is refused),
 * 6.7.2p2 (constexpr stands only with auto, register or static; thread_local
 * with static or extern), p3 (thread_local in block scope needs static),
 * footnote 97 (the same specifier twice violates the constraint).
 */
static void
parse_literal_storage(
	struct fe_ctx *ctx,
	struct fe_literal_storage *storage)
{
	const struct fe_token *token;
	struct zc_loc loc;
	const char *spelling;
	int *flag;
	int wanted;

	memset(storage, 0, sizeof(*storage));

	/* Reads specifiers until the type name begins. */
	for (;;) {
		wanted = starts_literal_storage(ctx, 0);
		if (wanted == 0)
			break;

		token = fe_peek(&ctx->lexer, 0);
		loc = token->loc;
		spelling = token->spelling;
		flag = NULL;
		switch (token->keyword) {
		case FE_KW_STATIC:
			flag = &storage->is_static;
			break;

		case FE_KW_CONSTEXPR:
			flag = &storage->is_constexpr;
			break;

		case FE_KW_REGISTER:
			flag = &storage->is_register;
			break;

		case FE_KW_THREAD_LOCAL:
			flag = &storage->is_thread_local;
			break;

		default:
			/* extern, typedef and auto make no object a literal can be. */
			zc_error(ctx->diag, &loc, "'%s' cannot be a storage class of a compound literal", spelling);
			break;
		}

		/* A specifier cannot be written twice. */
		if (flag != NULL) {
			if (*flag != 0)
				zc_error(ctx->diag, &loc, "duplicate '%s' in a compound literal", spelling);

			*flag = 1;
		}

		fe_advance(&ctx->lexer);
	}

	/* The combinations that 6.7.2p2 and p3 forbid. */
	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	if (storage->is_static != 0 && storage->is_register != 0)
		zc_error(ctx->diag, &loc, "multiple storage classes in a compound literal");

	if (storage->is_constexpr != 0 && storage->is_thread_local != 0) {
		zc_error(ctx->diag, &loc, "'constexpr' cannot be combined with 'thread_local' in a compound literal");
		storage->is_thread_local = 0;
	}

	if (storage->is_thread_local != 0 && storage->is_static == 0 && ctx->function != NULL) {
		zc_error(ctx->diag, &loc, "'thread_local' in a block needs 'static' in a compound literal");
		storage->is_thread_local = 0;
	}
}

/*
 * Reads a compound literal that begins with storage-class specifiers, after its opening parenthesis.
 *
 * The specifiers are followed by a type name, the closing parenthesis and
 * the braces, which no cast has, so the construct is a compound literal
 * whatever follows the parenthesis.
 *
 * Values referenced: [C23] 6.5.3.6p1.
 */
static struct fe_expr *
parse_storage_literal(
	struct fe_ctx *ctx,
	const struct zc_loc *loc)
{
	struct fe_literal_storage storage;
	struct fe_expr *node;
	const struct fe_type *type;
	unsigned long errors_before;
	int is_brace;

	/* Reads the specifiers, the type name and the closing parenthesis. */
	parse_literal_storage(ctx, &storage);
	errors_before = ctx->diag->error_count;
	type = fe_parse_type_name(ctx, NULL);
	expect_closing(ctx, FE_P_RPAREN, "the type name of a compound literal", errors_before);

	/* The braces are what make it a literal. */
	is_brace = token_is_punct(ctx, 0, FE_P_LBRACE);
	if (is_brace == 0) {
		if (ctx->diag->error_count == errors_before)
			zc_error(ctx->diag, loc, "a compound literal with storage-class specifiers needs a list in braces");

		node = error_expression(ctx, loc);
		return node;
	}

	node = parse_compound_literal(ctx, type, loc, &storage);

	/* Succeeded: the compound literal. */
	return node;
}

/*
 * Tells what keeps a type from being the type of a constexpr compound literal: a message, or NULL when nothing does.
 *
 * Procedure referenced: [C23] 6.7.2p5 (an object declared constexpr, or any
 * of its members, even recursively, shall not have an atomic type, a
 * variably modified type, or a type that is volatile or restrict qualified);
 * the qualifiers of an array are those of its element.
 */
static const char *
literal_type_problem(
	const struct fe_type *type)
{
	const struct fe_member *member;
	const char *problem;
	unsigned index;
	int is_variable;

	/* A variably modified type is checked as a whole. */
	is_variable = fe_type_is_variably_modified(type);
	if (is_variable != 0)
		return "a variably modified type";

	/* The qualifiers the standard forbids are on the type itself. */
	if ((type->quals & FE_QUAL_ATOMIC) != 0)
		return "an atomic type";

	if ((type->quals & FE_QUAL_VOLATILE) != 0)
		return "a volatile qualified type";

	if ((type->quals & FE_QUAL_RESTRICT) != 0)
		return "a restrict qualified type";

	/* The elements of an array are members of it. */
	if (type->kind == FE_TY_ARRAY) {
		problem = literal_type_problem(type->base);
		return problem;
	}

	/* The members of a structure or union are members of it, recursively. */
	if ((type->kind == FE_TY_STRUCT || type->kind == FE_TY_UNION) && type->record->complete != 0) {
		for (index = 0; index < type->record->member_count; index++) {
			member = &type->record->members[index];
			problem = literal_type_problem(member->type);
			if (problem != NULL)
				return problem;
		}
	}

	/* Nothing forbids the type. */
	return NULL;
}

/* Reads over a list in braces, with any lists nested in it, when the next token opens one. */
static void
skip_braces(
	struct fe_ctx *ctx)
{
	const struct fe_token *token;
	unsigned depth;
	int is_open;

	/* Only a brace starts a list. */
	is_open = token_is_punct(ctx, 0, FE_P_LBRACE);
	if (is_open == 0)
		return;

	/* Drops tokens up to the brace that closes the first one. */
	depth = 0;
	for (;;) {
		token = fe_peek(&ctx->lexer, 0);
		if (token->kind == FE_T_EOF)
			return;

		if (token->kind == FE_T_PUNCT && token->punct == FE_P_LBRACE)
			depth++;

		if (token->kind == FE_T_PUNCT && token->punct == FE_P_RBRACE) {
			depth--;
			if (depth == 0) {
				fe_advance(&ctx->lexer);
				return;
			}
		}

		fe_advance(&ctx->lexer);
	}
}

/*
 * Reads over the tokens up to and including the parenthesis that closes the construct being read, after a mistake in it.
 */
static void
skip_to_closing_parenthesis(
	struct fe_ctx *ctx)
{
	const struct fe_token *token;
	unsigned depth;

	depth = 0;

	/* Drops tokens, keeping track of the parentheses opened in between. */
	for (;;) {
		token = fe_peek(&ctx->lexer, 0);
		if (token->kind == FE_T_EOF)
			return;

		if (token->kind == FE_T_PUNCT) {
			if (token->punct == FE_P_LPAREN)
				depth++;

			/* The parenthesis of the construct ends the skip. */
			if (token->punct == FE_P_RPAREN) {
				fe_advance(&ctx->lexer);
				if (depth == 0)
					return;

				depth--;
				continue;
			}

			/* A semicolon or a brace belongs to the statement around the construct. */
			if (token->punct == FE_P_SEMICOLON ||
			    token->punct == FE_P_LBRACE ||
			    token->punct == FE_P_RBRACE)
				return;
		}

		fe_advance(&ctx->lexer);
	}
}

/*
 * Parses a _Generic selection, from the keyword (C17 6.5.1.1).
 *
 * Procedure referenced: [C17] 6.5.1.1 (the syntax: the controlling
 * assignment-expression, then a comma-separated list of associations, each a
 * type name or default, a colon and an assignment-expression).
 *
 * The associations are kept in written order; the semantic pass chooses.
 */
static struct fe_expr *
parse_generic(
	struct fe_ctx *ctx)
{
	struct fe_expr *node;
	struct fe_generic_assoc *assocs;
	struct fe_generic_assoc entry;
	struct fe_generic_assoc *slot;
	const struct fe_token *token;
	struct zc_vec list;
	struct zc_loc loc;
	unsigned long errors_before;
	unsigned count;
	int status;
	int starts_type;

	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	fe_advance(&ctx->lexer);

	node = fe_expr_new(ctx, FE_E_GENERIC, &loc);
	errors_before = ctx->diag->error_count;

	/* The controlling expression is in parentheses; a missing parenthesis is reported once. */
	status = fe_expect_punct(&ctx->lexer, FE_P_LPAREN, "_Generic");
	if (status == 0)
		return error_expression(ctx, &loc);

	node->left = fe_parse_assignment(ctx);
	status = fe_expect_punct(&ctx->lexer, FE_P_COMMA, "the controlling expression of _Generic");
	if (status == 0) {
		skip_to_closing_parenthesis(ctx);
		return error_expression(ctx, &loc);
	}

	/* Reads the associations: a type name or default, a colon, an expression. */
	zc_vec_init(&list, sizeof(struct fe_generic_assoc));
	for (;;) {
		token = fe_peek(&ctx->lexer, 0);
		memset(&entry, 0, sizeof(entry));

		/* default names no type. */
		if (token->kind == FE_T_KEYWORD && token->keyword == FE_KW_DEFAULT) {
			fe_advance(&ctx->lexer);
		} else {
			starts_type = fe_is_type_name_start(ctx, 0);
			if (starts_type == 0) {
				zc_error(ctx->diag, &token->loc, "expected a type name or 'default' in a _Generic association");
				zc_vec_free(&list);
				skip_to_closing_parenthesis(ctx);
				return error_expression(ctx, &loc);
			}

			entry.type = fe_parse_type_name(ctx, NULL);
		}

		status = fe_expect_punct(&ctx->lexer, FE_P_COLON, "the type name of a _Generic association");
		if (status == 0) {
			zc_vec_free(&list);
			skip_to_closing_parenthesis(ctx);
			return error_expression(ctx, &loc);
		}

		entry.expr = fe_parse_assignment(ctx);
		slot = zc_vec_push(&list);
		*slot = entry;

		/* Another association follows a comma. */
		status = fe_accept_punct(&ctx->lexer, FE_P_COMMA);
		if (status == 0)
			break;
	}

	expect_closing(ctx, FE_P_RPAREN, "the associations of _Generic", errors_before);

	/* Every pass of the loop added an association or left the function. */
	count = (unsigned)list.count;

	/* Keeps the associations in the arena. */
	assocs = zc_arena_alloc(&ctx->arena, count * sizeof(*assocs), 8);
	memcpy(assocs, list.items, count * sizeof(*assocs));
	zc_vec_free(&list);
	node->assocs = assocs;
	node->assoc_count = count;

	/* Succeeded: the selection. */
	return node;
}

/*
 * Parses _Alignof ( type-name ), from the keyword (C17 6.5.3.4).
 *
 * The GNU spellings __alignof__ and __alignof (is_gnu) also take a unary
 * expression, the alignment of whose type is the value, as sizeof does, and
 * give the preferred alignment (fe_type_preferred_align) rather than the one
 * of the ABI.
 *
 * Procedure referenced: [C17] 6.5.3.4 paragraph 1 (the operand of _Alignof is
 * a parenthesized type name; an expression operand is not standard).
 */
static struct fe_expr *
parse_alignof(
	struct fe_ctx *ctx,
	int is_gnu)
{
	struct fe_expr *node;
	struct fe_expr *operand;
	const struct fe_token *token;
	struct zc_loc loc;
	unsigned long errors_before;
	int starts_type;
	int is_paren;

	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	fe_advance(&ctx->lexer);
	errors_before = ctx->diag->error_count;

	/* Only a parenthesized type name is an operand. */
	is_paren = token_is_punct(ctx, 0, FE_P_LPAREN);
	starts_type = 0;
	if (is_paren != 0)
		starts_type = fe_is_type_name_start(ctx, 1);

	if (starts_type == 0 && is_gnu != 0) {
		operand = parse_unary(ctx);
		node = fe_expr_new(ctx, FE_E_ALIGNOF, &loc);
		node->left = operand;
		node->gnu_alignof = 1;

		/* Succeeded: the alignment of the type of an expression. */
		return node;
	}

	if (starts_type == 0) {
		token = fe_peek(&ctx->lexer, 0);
		zc_error(ctx->diag, &token->loc, "_Alignof needs a parenthesized type name");

		/* The operand that was written instead is read over, so the mistake is reported once. */
		parse_unary(ctx);
		return error_expression(ctx, &loc);
	}

	fe_advance(&ctx->lexer);
	node = fe_expr_new(ctx, FE_E_ALIGNOF, &loc);
	node->gnu_alignof = is_gnu;
	node->type_operand = fe_parse_type_name(ctx, NULL);
	expect_closing(ctx, FE_P_RPAREN, "the type name of _Alignof", errors_before);

	/* Succeeded: the alignment of a type. */
	return node;
}

/* Tells whether the token at distance is the punctuator. */
static int
token_is_punct(
	struct fe_ctx *ctx,
	unsigned distance,
	enum fe_punct punct)
{
	const struct fe_token *token;

	/* Looks at the token. */
	token = fe_peek(&ctx->lexer, distance);
	if (token->kind != FE_T_PUNCT)
		return 0;

	/* Only the wanted punctuator matches. */
	if (token->punct != punct)
		return 0;

	/* The punctuator is there. */
	return 1;
}

/*
 * Takes the closing punctuator of a construct.
 *
 * When the construct already reported an error since errors_before, the
 * punctuator is taken if it is there and its absence is not reported, so one
 * mistake is not diagnosed twice.
 */
static void
expect_closing(
	struct fe_ctx *ctx,
	enum fe_punct punct,
	const char *context,
	unsigned long errors_before)
{
	/* After an error the missing token is probably a consequence of it. */
	if (ctx->diag->error_count != errors_before) {
		fe_accept_punct(&ctx->lexer, punct);
		return;
	}

	/* Otherwise the punctuator has to be there. */
	fe_expect_punct(&ctx->lexer, punct, context);
}

/*
 * Reads a cast-expression as one nesting level: past the limit it is an error and reads
 * as the stand-in expression.
 */
static struct fe_expr *
nested_cast(
	struct fe_ctx *ctx)
{
	struct fe_expr *node;
	struct zc_loc loc;
	int status;

	loc = fe_peek(&ctx->lexer, 0)->loc;
	status = fe_nest_enter(ctx, "expression");
	if (status != 0) {
		node = error_expression(ctx, &loc);
		return node;
	}

	node = parse_cast(ctx);
	fe_nest_leave(ctx);
	return node;
}

/*
 * Reads an assignment-expression as one nesting level: past the limit it is an error and reads
 * as the stand-in expression.
 */
static struct fe_expr *
nested_assignment(
	struct fe_ctx *ctx)
{
	struct fe_expr *node;
	struct zc_loc loc;
	int status;

	loc = fe_peek(&ctx->lexer, 0)->loc;
	status = fe_nest_enter(ctx, "expression");
	if (status != 0) {
		node = error_expression(ctx, &loc);
		return node;
	}

	node = fe_parse_assignment(ctx);
	fe_nest_leave(ctx);
	return node;
}

/*
 * Reads an expression as one nesting level: past the limit it is an error and reads
 * as the stand-in expression.
 */
static struct fe_expr *
nested_expression(
	struct fe_ctx *ctx)
{
	struct fe_expr *node;
	struct zc_loc loc;
	int status;

	loc = fe_peek(&ctx->lexer, 0)->loc;
	status = fe_nest_enter(ctx, "expression");
	if (status != 0) {
		node = error_expression(ctx, &loc);
		return node;
	}

	node = fe_parse_expression(ctx);
	fe_nest_leave(ctx);
	return node;
}

/*
 * Reads a conditional-expression as one nesting level: past the limit it is an error and reads
 * as the stand-in expression.
 */
static struct fe_expr *
nested_conditional(
	struct fe_ctx *ctx)
{
	struct fe_expr *node;
	struct zc_loc loc;
	int status;

	loc = fe_peek(&ctx->lexer, 0)->loc;
	status = fe_nest_enter(ctx, "expression");
	if (status != 0) {
		node = error_expression(ctx, &loc);
		return node;
	}

	node = fe_parse_conditional(ctx);
	fe_nest_leave(ctx);
	return node;
}

/*
 * Makes the int 0 that stands for an expression that could not be read.
 */
static struct fe_expr *
error_expression(
	struct fe_ctx *ctx,
	const struct zc_loc *loc)
{
	struct fe_expr *expr;

	/* An int 0 with the place of the mistake. */
	expr = fe_expr_new(ctx, FE_E_INT, loc);
	expr->int_type = FE_ICT_INT;

	/*
	 * The mark that the mistake is reported already: the semantic checks
	 * and the constant evaluation recognize a node by the context in its
	 * symbol field and add no second report for it.
	 */
	expr->symbol = (struct fe_symbol *)(void *)ctx;

	/* Succeeded: the stand-in node. */
	return expr;
}

/*
 * Makes a node of a unary kind over operand.
 */
static struct fe_expr *
operand_node(
	struct fe_ctx *ctx,
	enum fe_expr_kind kind,
	const struct zc_loc *loc,
	struct fe_expr *operand)
{
	struct fe_expr *node;

	/* The node holds its operand on the left. */
	node = fe_expr_new(ctx, kind, loc);
	node->left = operand;

	/* Succeeded: the unary node. */
	return node;
}

/*
 * Reads a prefix operator of kind and its operand.
 *
 * ++ and -- take a unary expression; every other prefix operator takes a
 * cast-expression.
 */
static struct fe_expr *
unary_expression(
	struct fe_ctx *ctx,
	enum fe_expr_kind kind)
{
	struct fe_expr *node;
	struct fe_expr *operand;
	const struct fe_token *token;
	struct zc_loc loc;
	int from_system;

	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	from_system = token->from_system_header;
	if (ctx->extension_depth != 0)
		from_system = 1;
	fe_advance(&ctx->lexer);

	/* The operand of an increment or decrement is a unary expression, the others a cast-expression. */
	if (kind == FE_E_PRE_INC || kind == FE_E_PRE_DEC)
		operand = parse_unary(ctx);
	else
		operand = parse_cast(ctx);

	node = operand_node(ctx, kind, &loc, operand);
	node->from_system_header = from_system;

	/* Succeeded: the operator applied to its operand. */
	return node;
}

/*
 * Makes the complex constant 0 + value * i of an imaginary constant (GNU).
 *
 * The node is the call of the builtin that builds a complex number from its
 * two parts, as the imaginary unit of <complex.h> is written, so it is typed,
 * folded and generated as that call is.  The real part is +0 of the type of
 * value, which names the complex type.
 */
static struct fe_expr *
imaginary_constant(
	struct fe_ctx *ctx,
	struct fe_expr *value)
{
	struct fe_expr *call;
	struct fe_expr *zero;
	struct fe_expr **arguments;

	/* The real part is a positive zero of the same type. */
	zero = fe_expr_new(ctx, FE_E_FLOAT, &value->loc);
	zero->float_type = value->float_type;
	memset(&zero->float_value, 0, sizeof(zero->float_value));
	zero->float_value.kind = ZC_FP_ZERO;

	/* The call takes the real part first. */
	arguments = zc_arena_alloc(&ctx->arena, 2 * sizeof(struct fe_expr *), 8);
	arguments[0] = zero;
	arguments[1] = value;
	call = fe_expr_new(ctx, FE_E_BUILTIN_CALL, &value->loc);
	call->builtin = FE_BUILTIN_COMPLEX;
	call->name = "__zcc_complex";
	call->args = arguments;
	call->arg_count = 2;

	/* Succeeded: the complex constant. */
	return call;
}

/*
 * Makes the node of the current string literal token.
 */
static struct fe_expr *
string_literal(
	struct fe_ctx *ctx)
{
	struct fe_expr *expr;
	struct fe_string *string;
	const struct fe_token *token;
	struct zc_loc loc;

	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;

	/* The node keeps the element bytes the lexer put in the arena. */
	string = zc_arena_alloc(&ctx->arena, sizeof(*string), 8);
	string->bytes = token->bytes;
	string->element_count = token->element_count;
	string->element_size = token->element_size;
	string->wide = token->wide;
	string->big_endian = ctx->target->big_endian;
	string->char_kind = token->char_kind;

	expr = fe_expr_new(ctx, FE_E_STRING, &loc);
	expr->string = string;
	fe_advance(&ctx->lexer);

	/* Succeeded: the string literal. */
	return expr;
}

/*
 * Returns the spelling of a binary operator for the dump.
 */
static const char *
operator_text(
	enum fe_punct punct)
{
	size_t index;

	/* Looks the operator up in the table. */
	for (index = 0; index < ZC_COUNTOF(operator_names); index++) {
		if (operator_names[index].punct == punct)
			return operator_names[index].text;
	}

	/* An operator the table lacks is shown as a question mark. */
	return "?";
}

/*
 * Appends value in decimal, with a minus sign when negative is set.
 */
static void
append_decimal(
	struct zc_buf *out,
	uint64_t value,
	int negative)
{
	char digits[24];
	unsigned count;

	count = 0;

	/* Peels off the digits, least significant first. */
	do {
		digits[count] = (char)('0' + (unsigned)(value % 10U));
		count++;
		value = value / 10U;
	} while (value != 0);

	/* Writes the sign and the digits, most significant first. */
	if (negative != 0)
		zc_buf_putc(out, '-');

	while (count > 0) {
		count--;
		zc_buf_putc(out, digits[count]);
	}
}

/*
 * Writes an integer constant in decimal.
 *
 * A character constant can be negative (a char that is signed holds its
 * sign-extended value), so it is written as a signed number; the others are
 * written as unsigned numbers.
 */
static void
dump_integer(
	const struct fe_expr *expr,
	struct zc_buf *out)
{
	uint64_t value;
	int negative;

	value = expr->int_value;
	negative = 0;

	/* A character constant whose top bit is set is a negative number. */
	if (expr->is_char_constant != 0 && (value & ((uint64_t)1 << 63)) != 0) {
		value = 0 - value;
		negative = 1;
	}

	append_decimal(out, value, negative);
}

/*
 * Writes a floating constant as f: and the hexadecimal bits of its format
 * (binary32 for float, binary64 for double, binary128 for long double).
 */
static void
dump_float(
	const struct fe_expr *expr,
	struct zc_buf *out)
{
	unsigned char bytes[16];
	enum zc_fp_format format;
	unsigned size;
	unsigned index;

	/* Chooses the format of the constant's type. */
	format = ZC_FP_BINARY64;
	size = 8;
	if (expr->float_type == FE_FCT_FLOAT) {
		format = ZC_FP_BINARY32;
		size = 4;
	} else if (expr->float_type == FE_FCT_LONG_DOUBLE) {
		format = ZC_FP_BINARY128;
		size = 16;
	}

	zc_fp_encode(&expr->float_value, format, bytes);

	/* Writes the bytes from the most significant, which is the last in little-endian order. */
	zc_buf_puts(out, "f:");
	for (index = size; index > 0; index--)
		zc_buf_printf(out, "%02x", (unsigned)bytes[index - 1]);
}

/*
 * Writes a string literal in quotes.
 *
 * The terminating zero is left out.  A printable ASCII element is written as
 * itself except for the quote and the backslash, which are escaped; any other
 * element is written as \x and its hexadecimal value.  A wide string has an L
 * in front.
 */
static void
dump_string(
	const struct fe_string *string,
	struct zc_buf *out)
{
	uint64_t value;
	size_t count;
	size_t index;

	/* A wide string is marked by its prefix. */
	if (string->wide != 0)
		zc_buf_putc(out, 'L');

	zc_buf_putc(out, '"');

	/* The last element is the terminating zero, which is not part of the text. */
	count = 0;
	if (string->element_count > 0)
		count = string->element_count - 1;

	/* Writes each element. */
	for (index = 0; index < count; index++) {
		value = zc_get_endian(string->bytes + index * string->element_size, string->element_size, string->big_endian);

		/* The quote and the backslash need an escape to stay readable. */
		if (value == '"' || value == '\\') {
			zc_buf_putc(out, '\\');
			zc_buf_putc(out, (int)value);
			continue;
		}

		/* Printable ASCII stands for itself; everything else is a hexadecimal escape. */
		if (value >= 0x20 && value < 0x7f)
			zc_buf_putc(out, (int)value);
		else
			zc_buf_printf(out, "\\x%02x", (unsigned)value);
	}

	zc_buf_putc(out, '"');
}

/*
 * Writes a type between angle brackets, as fe_type_print words it.
 */
static void
dump_type(
	const struct fe_type *type,
	struct zc_buf *out)
{
	/* A type that was never set has no words. */
	if (type == NULL) {
		zc_buf_puts(out, "<?>");
		return;
	}

	zc_buf_putc(out, '<');
	fe_type_print(type, out);
	zc_buf_putc(out, '>');
}

/*
 * Writes (name operand...) for one, two or three operands; a NULL operand is
 * not written.
 */
static void
dump_operator(
	const char *name,
	const struct fe_expr *left,
	const struct fe_expr *right,
	const struct fe_expr *third,
	struct zc_buf *out)
{
	zc_buf_putc(out, '(');
	zc_buf_puts(out, name);
	zc_buf_putc(out, ' ');
	dump_expr(left, out);

	/* The second operand follows when there is one. */
	if (right != NULL) {
		zc_buf_putc(out, ' ');
		dump_expr(right, out);
	}

	/* The third operand follows when there is one. */
	if (third != NULL) {
		zc_buf_putc(out, ' ');
		dump_expr(third, out);
	}

	zc_buf_putc(out, ')');
}

/*
 * Writes (operator operands) where the operator is the spelling of punct with
 * a prefix and a suffix added.
 */
static void
dump_operator_text(
	const char *prefix,
	enum fe_punct punct,
	const char *suffix,
	const struct fe_expr *left,
	const struct fe_expr *right,
	struct zc_buf *out)
{
	zc_buf_puts(out, prefix);
	zc_buf_puts(out, operator_text(punct));
	zc_buf_puts(out, suffix);
	zc_buf_putc(out, ' ');
	dump_expr(left, out);
	zc_buf_putc(out, ' ');
	dump_expr(right, out);
	zc_buf_putc(out, ')');
}
