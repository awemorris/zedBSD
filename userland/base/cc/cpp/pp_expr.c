/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The expression of #if and #elif (C90 6.8.1).
 *
 * The line is macro-expanded once, after every "defined X" has been
 * replaced by 1 or 0; identifiers left over are 0.  The expression is
 * evaluated in 64 bits as long or unsigned long, which C90 prescribes and
 * which is intmax_t on every target, by precedence climbing; an operand
 * short-circuiting skips is parsed without diagnostics for division by
 * zero or overflow.
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"

/*
 * The deepest nesting of parentheses, unary operators and conditionals an
 * expression may have; one more is an error, so that a hostile line cannot
 * exhaust the stack.
 */
#define EXPR_DEPTH_MAX	200

/*
 * The longest escape of a character constant that the target's character
 * holds: an unsigned char.
 */
#define CHAR_ESCAPE_MAX	0xffUL

/*
 * The value of a #if subexpression: 64 bits read as long, or as unsigned
 * long after the usual arithmetic conversions made it unsigned.
 */
struct pp_value {
	uint64_t bits;
	int is_unsigned;
};

/*
 * The position in the expanded token list of one #if line and whether the
 * operand being parsed is evaluated.  It lives for one pp_eval_if call.
 */
struct pp_expr_state {
	struct pp_state *pp;
	const struct pp_token *tokens;
	size_t count;
	size_t position;
	int evaluating;			/* 0 inside an operand that short-circuiting skips */
	unsigned depth;			/* the nesting of the parse in progress, bounded */
	struct zc_loc loc;		/* the #if line, for diagnostics */
};

/*
 * The binary operators of a #if expression.
 */
enum pp_operator {
	OP_MULTIPLY, OP_DIVIDE, OP_REMAINDER, OP_ADD, OP_SUBTRACT,
	OP_SHIFT_LEFT, OP_SHIFT_RIGHT,
	OP_LESS, OP_GREATER, OP_LESS_EQUAL, OP_GREATER_EQUAL,
	OP_EQUAL, OP_NOT_EQUAL,
	OP_BIT_AND, OP_BIT_XOR, OP_BIT_OR,
	OP_LOGICAL_AND, OP_LOGICAL_OR
};

/*
 * One binary operator, its spelling and how tightly it binds (a higher
 * precedence binds tighter; the grammar of C90 6.3.5 to 6.3.14).
 */
struct pp_operator_row {
	const char *spelling;
	enum pp_operator op;
	int precedence;
};

/*
 * Every binary operator of the grammar, each left associative.
 */
static const struct pp_operator_row operator_rows[] = {
	{ "*", OP_MULTIPLY, 10 },
	{ "/", OP_DIVIDE, 10 },
	{ "%", OP_REMAINDER, 10 },
	{ "+", OP_ADD, 9 },
	{ "-", OP_SUBTRACT, 9 },
	{ "<<", OP_SHIFT_LEFT, 8 },
	{ ">>", OP_SHIFT_RIGHT, 8 },
	{ "<", OP_LESS, 7 },
	{ ">", OP_GREATER, 7 },
	{ "<=", OP_LESS_EQUAL, 7 },
	{ ">=", OP_GREATER_EQUAL, 7 },
	{ "==", OP_EQUAL, 6 },
	{ "!=", OP_NOT_EQUAL, 6 },
	{ "&", OP_BIT_AND, 5 },
	{ "^", OP_BIT_XOR, 4 },
	{ "|", OP_BIT_OR, 3 },
	{ "&&", OP_LOGICAL_AND, 2 },
	{ "||", OP_LOGICAL_OR, 1 },
	{ NULL, OP_MULTIPLY, 0 }
};

static int parse_conditional(struct pp_expr_state *state, struct pp_value *value);
static int parse_binary(struct pp_expr_state *state, int precedence, struct pp_value *value);
static int parse_unary(struct pp_expr_state *state, struct pp_value *value);
static int parse_primary(struct pp_expr_state *state, struct pp_value *value);
static int integer_constant(struct pp_expr_state *state, const struct pp_token *token, struct pp_value *value);
static int char_constant(struct pp_expr_state *state, const struct pp_token *token, struct pp_value *value);
static int binary_precedence(const char *spelling);
static void usual_conversions(struct pp_value *left, struct pp_value *right);
static int replace_defined(struct pp_state *pp, struct zc_vec *line);
static const struct pp_operator_row *find_operator(const char *spelling);
static int is_punctuator_token(const struct pp_token *token, const char *text);
static int apply_operator(struct pp_expr_state *state, const struct pp_token *token, enum pp_operator op, struct pp_value left, struct pp_value right, struct pp_value *result);
static int read_escape(struct pp_expr_state *state, const struct pp_token *token, size_t *index, size_t end, int is_wide, uint64_t *element);
static uint64_t decode_utf8(const char *text, size_t *index, size_t end);
static int enter_nest(struct pp_expr_state *state);
static void note_overflow(struct pp_expr_state *state, const struct pp_token *token);
ZC_STUB_STATIC static int replace_has_operators(struct pp_state *pp, struct zc_vec *line);

/*
 * Reads the rest of the line; 0 ok (value is 0 or 1), -1 after a diagnostic (value 0).
 *
 * Every error of the expression is diagnosed once, at the token it was
 * found at; reading goes on past the end of the line either way.
 */
int
pp_eval_if(
	struct pp_state *pp,
	const struct zc_loc *loc,
	int *value)
{
	struct pp_expr_state state;
	struct pp_value result;
	struct pp_token token;
	struct pp_token *slot;
	struct zc_vec line;
	int status;
	int lexed;

	*value = 0;

	/* Reads the rest of the directive line, unexpanded. */
	zc_vec_init(&line, sizeof(struct pp_token));
	for (;;) {
		lexed = pp_lex_token(pp, pp->source, 0, &token);
		if (lexed <= 0)
			break;

		slot = zc_vec_push(&line);
		*slot = token;
	}

	if (line.count == 0) {
		zc_error(pp->diag, loc, "#if with no expression");
		zc_vec_free(&line);
		return -1;
	}

	/* Replaces every "defined X" by its value, then expands the macros of the whole line once. */
	status = replace_defined(pp, &line);
	if (status < 0) {
		zc_vec_free(&line);
		return -1;
	}

	if (line.count == 0) {
		zc_error(pp->diag, loc, "#if with no expression");
		zc_vec_free(&line);
		return -1;
	}

	/* Evaluates the expression. */
	state.pp = pp;
	state.tokens = line.items;
	state.count = line.count;
	state.position = 0;
	state.evaluating = 1;
	state.depth = 0;
	state.loc = *loc;
	status = parse_conditional(&state, &result);

	/* Tokens left over after a complete expression are an error. */
	if (status == 0 && state.position < state.count) {
		if (is_punctuator_token(&state.tokens[state.position], ","))
			zc_error(pp->diag, &state.tokens[state.position].loc, "comma operator in preprocessor expression");
		else
			zc_error(pp->diag, &state.tokens[state.position].loc, "missing binary operator before token \"%s\"", state.tokens[state.position].spelling);
		status = -1;
	}

	/* A true expression takes the group. */
	if (status == 0 && result.bits != 0)
		*value = 1;

	zc_vec_free(&line);

	/* Reports whether the expression was well formed. */
	if (status < 0)
		return -1;

	/* Succeeded: *value is the truth of the expression. */
	return 0;
}

/*
 * Evaluates the constant expression of an embed parameter limit ( ... ).
 */
int
pp_eval_limit(
	struct pp_state *pp,
	const struct pp_token *tokens,
	size_t count,
	const struct zc_loc *loc,
	uint64_t *value)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(tokens);
	ZC_UNUSED_PARAMETER(count);
	ZC_UNUSED_PARAMETER(loc);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return -1;
}

/*
 * Returns the value of __has_c_attribute for one attribute token.
 */
long
pp_c_attribute_value(
	const char *prefix,
	const char *name,
	enum pp_standard standard)
{
	ZC_UNUSED_PARAMETER(prefix);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(standard);

	ZC_STUB();
	return 0;
}

/*
 * Parses a conditional expression (lowest precedence): logical-or, or
 * logical-or ? conditional : conditional.  Only the chosen arm is
 * evaluated; the other is parsed without diagnostics for its values.
 */
static int
parse_conditional(
	struct pp_expr_state *state,
	struct pp_value *value)
{
	struct pp_value condition;
	struct pp_value taken;
	struct pp_value other;
	int saved;
	int truth;
	int status;
	int closed;

	/* Bounds the nesting. */
	status = enter_nest(state);
	if (status < 0)
		return -1;

	/* Parses the controlling operand. */
	status = parse_binary(state, 1, &condition);
	if (status < 0) {
		state->depth--;
		return -1;
	}

	/* Without a '?' the expression is the operand. */
	if (state->position >= state->count || !is_punctuator_token(&state->tokens[state->position], "?")) {
		*value = condition;
		state->depth--;
		return 0;
	}

	state->position++;
	saved = state->evaluating;
	truth = 0;
	if (condition.bits != 0)
		truth = 1;

	/* Parses the arm taken when the condition is true. */
	state->evaluating = saved && truth;
	status = parse_conditional(state, &taken);
	state->evaluating = saved;
	if (status < 0) {
		state->depth--;
		return -1;
	}

	/* The ':' separates the arms. */
	closed = 0;
	if (state->position < state->count)
		closed = is_punctuator_token(&state->tokens[state->position], ":");
	if (closed == 0) {
		zc_error(state->pp->diag, &state->loc, "'?' without following ':' in preprocessor expression");
		state->depth--;
		return -1;
	}

	state->position++;

	/* Parses the arm taken when the condition is false. */
	state->evaluating = saved && !truth;
	status = parse_conditional(state, &other);
	state->evaluating = saved;
	if (status < 0) {
		state->depth--;
		return -1;
	}

	/* The arms have one type, found by the usual arithmetic conversions. */
	usual_conversions(&taken, &other);
	if (truth != 0)
		*value = taken;
	else
		*value = other;

	state->depth--;

	/* Succeeded: *value is the chosen arm. */
	return 0;
}

/*
 * Precedence climbing over the C90 binary operators: parses an operand,
 * then every operator at or above precedence together with its right operand.
 */
static int
parse_binary(
	struct pp_expr_state *state,
	int precedence,
	struct pp_value *value)
{
	struct pp_value left;
	struct pp_value right;
	struct pp_value result;
	const struct pp_token *token;
	const struct pp_operator_row *row;
	int saved;
	int status;
	int right_precedence;

	/* Parses the left operand. */
	status = parse_unary(state, &left);
	if (status < 0)
		return -1;

	/* Takes each following operator that binds at least as tightly as asked. */
	for (;;) {
		if (state->position >= state->count)
			break;

		token = &state->tokens[state->position];
		if (token->kind != PP_TOKEN_PUNCTUATOR)
			break;

		right_precedence = binary_precedence(token->spelling);
		if (right_precedence == 0 || right_precedence < precedence)
			break;

		row = find_operator(token->spelling);
		state->position++;

		/* && and || do not evaluate a right operand that cannot change the result. */
		saved = state->evaluating;
		if (row->op == OP_LOGICAL_AND && left.bits == 0)
			state->evaluating = 0;
		if (row->op == OP_LOGICAL_OR && left.bits != 0)
			state->evaluating = 0;

		/* Parses the right operand: operators of a higher precedence only, since all are left associative. */
		status = parse_binary(state, right_precedence + 1, &right);
		state->evaluating = saved;
		if (status < 0)
			return -1;

		/* Combines the two. */
		status = apply_operator(state, token, row->op, left, right, &result);
		if (status < 0)
			return -1;

		left = result;
	}

	*value = left;

	/* Succeeded: *value is the operand or the combined operators. */
	return 0;
}

/* Parses a unary expression: + - ~ ! and a primary. */
static int
parse_unary(
	struct pp_expr_state *state,
	struct pp_value *value)
{
	struct pp_value operand;
	const struct pp_token *token;
	enum zc_int_status int_status;
	uint64_t bits;
	char first;
	int status;

	/* Without an operand there is nothing to parse. */
	if (state->position >= state->count) {
		zc_error(state->pp->diag, &state->loc, "expression expected in preprocessor expression");
		return -1;
	}

	token = &state->tokens[state->position];

	/* Anything but a unary operator is a primary expression. */
	first = '\0';
	if (token->kind == PP_TOKEN_PUNCTUATOR && token->length == 1)
		first = token->spelling[0];
	if (first != '+' && first != '-' && first != '~' && first != '!') {
		status = parse_primary(state, value);
		return status;
	}

	/* Bounds the nesting, then parses the operand. */
	status = enter_nest(state);
	if (status < 0)
		return -1;

	state->position++;
	status = parse_unary(state, &operand);
	state->depth--;
	if (status < 0)
		return -1;

	/* Applies the operator; the type of the operand is kept except for !, which is a signed 0 or 1. */
	*value = operand;
	if (first == '-') {
		int_status = zc_int_binary(ZC_INT_SUB, 0, operand.bits, 64, !operand.is_unsigned, &bits);
		if (int_status == ZC_INT_OVERFLOW)
			note_overflow(state, token);
		value->bits = bits;
	} else if (first == '~') {
		value->bits = ~operand.bits;
	} else if (first == '!') {
		value->bits = 0;
		if (operand.bits == 0)
			value->bits = 1;
		value->is_unsigned = 0;
	}

	/* Succeeded: *value is the operator's result. */
	return 0;
}

/* Parses a constant, a name (always 0) or a parenthesized expression. */
static int
parse_primary(
	struct pp_expr_state *state,
	struct pp_value *value)
{
	const struct pp_token *token;
	int status;
	int closed;

	/* Without a token an operand is missing. */
	if (state->position >= state->count) {
		zc_error(state->pp->diag, &state->loc, "expression expected in preprocessor expression");
		return -1;
	}

	token = &state->tokens[state->position];

	/* A number, a character constant or a name is one token. */
	if (token->kind == PP_TOKEN_PP_NUMBER) {
		state->position++;
		status = integer_constant(state, token, value);
		return status;
	}

	if (token->kind == PP_TOKEN_CHAR_CONSTANT) {
		state->position++;
		status = char_constant(state, token, value);
		return status;
	}

	if (token->kind == PP_TOKEN_IDENTIFIER) {
		/* An identifier that is not a macro is 0 (C90 6.8.1), keywords and sizeof included. */
		state->position++;
		value->bits = 0;
		value->is_unsigned = 0;
		return 0;
	}

	if (token->kind == PP_TOKEN_STRING_LITERAL) {
		zc_error(state->pp->diag, &token->loc, "string literal in preprocessor expression");
		return -1;
	}

	/* A parenthesis opens a nested expression. */
	closed = 0;
	if (is_punctuator_token(token, "(")) {
		status = enter_nest(state);
		if (status < 0)
			return -1;

		state->position++;
		status = parse_conditional(state, value);
		state->depth--;
		if (status < 0)
			return -1;

		if (state->position < state->count)
			closed = is_punctuator_token(&state->tokens[state->position], ")");
		if (closed == 0) {
			zc_error(state->pp->diag, &token->loc, "missing ')' in preprocessor expression");
			return -1;
		}

		state->position++;
		return 0;
	}

	/* Everything else cannot start an operand. */
	zc_error(state->pp->diag, &token->loc, "token \"%s\" is not valid in a preprocessor expression", token->spelling);
	return -1;
}

/*
 * Converts an integer pp-number with its suffix.
 *
 * The digits are decimal, octal (leading 0) or hexadecimal (0x); the suffix
 * is u, l, ul, lu, and ll, ull, llu of the extension E1.  The type is
 * unsigned with a u, or when the value does not fit a signed 64 bits.
 */
static int
integer_constant(
	struct pp_expr_state *state,
	const struct pp_token *token,
	struct pp_value *value)
{
	const char *text;
	size_t length;
	size_t start;
	size_t end;
	size_t index;
	unsigned base;
	unsigned u_count;
	unsigned l_count;
	uint64_t parsed;
	int is_hex;
	int has_dot;
	int has_exponent;
	int bad_suffix;
	int pair;
	int status;
	char letter;

	text = token->spelling;
	length = token->length;

	/* Chooses the base from the prefix. */
	is_hex = 0;
	base = 10;
	start = 0;
	if (length >= 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
		is_hex = 1;
		base = 16;
		start = 2;
	} else if (length >= 2 && text[0] == '0') {
		base = 8;
		start = 1;
	}

	/* A decimal point or an exponent makes the number floating, which #if cannot use. */
	has_dot = 0;
	has_exponent = 0;
	for (index = 0; index < length; index++) {
		if (text[index] == '.')
			has_dot = 1;
		if (is_hex == 0 && (text[index] == 'e' || text[index] == 'E'))
			has_exponent = 1;
	}

	if (has_dot != 0 || has_exponent != 0) {
		zc_error(state->pp->diag, &token->loc, "floating constant in preprocessor expression");
		return -1;
	}

	/* Finds where the digits end. */
	end = start;
	while (end < length) {
		letter = text[end];
		if (letter >= '0' && letter <= '9') {
			end++;
		} else if (is_hex != 0 && ((letter >= 'a' && letter <= 'f') || (letter >= 'A' && letter <= 'F'))) {
			end++;
		} else {
			break;
		}
	}

	/* A number with no digits, or an octal number with an 8 or 9, is malformed. */
	if (end == start && base != 8) {
		zc_error(state->pp->diag, &token->loc, "invalid integer constant \"%s\"", text);
		return -1;
	}

	if (base == 8) {
		for (index = start; index < end; index++) {
			if (text[index] > '7') {
				zc_error(state->pp->diag, &token->loc, "invalid digit \"%c\" in octal constant", text[index]);
				return -1;
			}
		}
	}

	/* Reads the suffix: at most one u and one l or two adjacent l of the same case. */
	u_count = 0;
	l_count = 0;
	bad_suffix = 0;
	for (index = end; index < length; index++) {
		letter = text[index];
		if (letter == 'u' || letter == 'U')
			u_count++;
		else if (letter == 'l' || letter == 'L')
			l_count++;
		else
			bad_suffix = 1;
	}

	if (u_count > 1 || l_count > 2)
		bad_suffix = 1;

	if (l_count == 2) {
		pair = 0;
		for (index = end; index + 1 < length; index++) {
			if ((text[index] == 'l' && text[index + 1] == 'l') || (text[index] == 'L' && text[index + 1] == 'L'))
				pair = 1;
		}

		if (pair == 0)
			bad_suffix = 1;
	}

	if (bad_suffix != 0) {
		zc_error(state->pp->diag, &token->loc, "invalid suffix \"%s\" on integer constant", text + end);
		return -1;
	}

	/* A long long suffix is an extension of the C90 this compiler follows. */
	if (l_count == 2 && state->pp->options->pedantic != 0) {
		if (state->pp->options->pedantic_errors != 0) {
			zc_error(state->pp->diag, &token->loc, "'long long' integer constant in preprocessor expression");
			return -1;
		}

		zc_warning(state->pp->diag, &token->loc, "'long long' integer constant in preprocessor expression");
	}

	/* Reads the value. */
	if (end == start) {
		/* A lone 0, whose "digits" are the prefix itself. */
		parsed = 0;
	} else {
		status = zc_int_parse(text + start, end - start, base, &parsed);
		if (status != 0) {
			zc_error(state->pp->diag, &token->loc, "integer constant \"%s\" is too large", text);
			return -1;
		}
	}

	/* A u suffix, or a value that no signed 64-bit number holds, makes the constant unsigned. */
	value->bits = parsed;
	value->is_unsigned = 0;
	if (u_count != 0 || parsed > INT64_MAX)
		value->is_unsigned = 1;

	/* Succeeded: *value is the constant. */
	return 0;
}

/*
 * Converts a character constant as the front end does.
 *
 * A narrow constant of one character has the value of that byte as the
 * target's char (signed or unsigned) widened to int; one of several
 * characters is the bytes taken big endian into 32 bits, always warned
 * about, and warned about again when it has more characters than an int
 * has bytes (the extra characters shift the first ones out).  A wide constant
 * has the value of its first element as the target's wchar_t, an element
 * being an escape's value or a UTF-8 sequence's code point.
 */
static int
char_constant(
	struct pp_expr_state *state,
	const struct pp_token *token,
	struct pp_value *value)
{
	const struct zc_target *target;
	const char *text;
	size_t index;
	size_t end;
	uint64_t element;
	uint64_t first;
	uint32_t accumulated;
	unsigned elements;
	int is_wide;
	int char_is_signed;
	int wchar_is_signed;
	int status;

	target = state->pp->options->target;
	text = token->spelling;

	/* Without a target the types are those of the first one, where char and wchar_t are signed. */
	char_is_signed = 1;
	wchar_is_signed = 1;
	if (target != NULL) {
		char_is_signed = target->char_is_signed;
		wchar_is_signed = target->wchar_is_signed;
	}

	/* Skips the L prefix and the opening quote; the closing quote ends the body. */
	is_wide = 0;
	index = 0;
	if (text[0] == 'L') {
		is_wide = 1;
		index = 1;
	}

	index++;
	end = token->length - 1;

	/* Reads the elements of the constant. */
	elements = 0;
	first = 0;
	accumulated = 0;
	while (index < end) {
		if (text[index] == '\\') {
			index++;
			status = read_escape(state, token, &index, end, is_wide, &element);
			if (status < 0)
				return -1;
		} else if (is_wide != 0) {
			element = decode_utf8(text, &index, end);
		} else {
			element = (unsigned char)text[index];
			index++;
		}

		if (elements == 0)
			first = element;
		accumulated = (accumulated << 8) | (uint32_t)(element & 0xff);
		elements++;
	}

	if (elements == 0) {
		zc_error(state->pp->diag, &token->loc, "empty character constant");
		return -1;
	}

	/* A wide constant has exactly one element, which is a wchar_t. */
	if (is_wide != 0) {
		if (elements > 1)
			zc_warning(state->pp->diag, &token->loc, "wide character constant has more than one character");

		if (wchar_is_signed != 0 && (first & 0x80000000UL) != 0) {
			value->bits = first | ((uint64_t)0xffffffffUL << 32);
			value->is_unsigned = 0;
		} else {
			value->bits = first;
			value->is_unsigned = 0;
			if (wchar_is_signed == 0)
				value->is_unsigned = 1;
		}

		return 0;
	}

	value->is_unsigned = 0;
	if (elements == 1) {
		/* One character: the byte as a char, widened to int. */
		value->bits = first;
		if (char_is_signed != 0 && first >= 0x80)
			value->bits = first | ~(uint64_t)0xffUL;
		return 0;
	}

	/* Several characters: the value is implementation-defined, here the bytes big endian packed into an int. */
	zc_warning(state->pp->diag, &token->loc, "multi-character character constant");
	if (elements > 4)
		zc_warning(state->pp->diag, &token->loc, "character constant too long for its type");

	value->bits = accumulated;
	if ((accumulated & 0x80000000UL) != 0)
		value->bits = (uint64_t)accumulated | ((uint64_t)0xffffffffUL << 32);

	/* Succeeded: *value is the constant. */
	return 0;
}

/*
 * Reads the escape sequence after a backslash of a character constant.
 *
 * *index is just past the backslash and is moved past the escape.  The
 * simple escapes are those of C90 6.1.3.4; an unknown one is warned about
 * and stands for the character itself.  Returns 0 with the value, or -1
 * after a diagnostic.
 */
static int
read_escape(
	struct pp_expr_state *state,
	const struct pp_token *token,
	size_t *index,
	size_t end,
	int is_wide,
	uint64_t *element)
{
	const char *text;
	uint64_t limit;
	uint64_t result;
	unsigned digits;
	int digit;
	int character;

	text = token->spelling;

	/* A backslash must be followed by the escape. */
	if (*index >= end) {
		zc_error(state->pp->diag, &token->loc, "incomplete escape sequence in character constant");
		return -1;
	}

	limit = CHAR_ESCAPE_MAX;
	if (is_wide != 0)
		limit = 0xffffffffUL;

	character = (unsigned char)text[*index];
	(*index)++;

	/* The simple escapes. */
	switch (character) {
	case '\'':
	case '"':
	case '?':
	case '\\':
		*element = (uint64_t)character;
		return 0;
	case 'a':
		*element = 7;
		return 0;
	case 'b':
		*element = 8;
		return 0;
	case 'f':
		*element = 12;
		return 0;
	case 'n':
		*element = 10;
		return 0;
	case 'r':
		*element = 13;
		return 0;
	case 't':
		*element = 9;
		return 0;
	case 'v':
		*element = 11;
		return 0;
	default:
		break;
	}

	/* An octal escape has one to three digits. */
	if (character >= '0' && character <= '7') {
		result = (uint64_t)(character - '0');
		digits = 1;
		while (digits < 3 && *index < end && text[*index] >= '0' && text[*index] <= '7') {
			result = result * 8 + (uint64_t)(text[*index] - '0');
			(*index)++;
			digits++;
		}

		if (result > limit) {
			zc_error(state->pp->diag, &token->loc, "octal escape sequence out of range");
			return -1;
		}

		*element = result;
		return 0;
	}

	/* A hexadecimal escape has any number of digits and a value that must fit. */
	if (character == 'x') {
		result = 0;
		digits = 0;
		for (;;) {
			if (*index >= end)
				break;

			digit = (unsigned char)text[*index];
			if (digit >= '0' && digit <= '9')
				digit = digit - '0';
			else if (digit >= 'a' && digit <= 'f')
				digit = digit - 'a' + 10;
			else if (digit >= 'A' && digit <= 'F')
				digit = digit - 'A' + 10;
			else
				break;

			result = result * 16 + (uint64_t)digit;
			if (result > limit) {
				zc_error(state->pp->diag, &token->loc, "hex escape sequence out of range");
				return -1;
			}

			(*index)++;
			digits++;
		}

		if (digits == 0) {
			zc_error(state->pp->diag, &token->loc, "\\x used with no following hex digits");
			return -1;
		}

		*element = result;
		return 0;
	}

	/* Any other escape is undefined in C90; it stands for the character. */
	zc_warning(state->pp->diag, &token->loc, "unknown escape sequence '\\%c'", character);
	*element = (uint64_t)character;

	/* Succeeded: *element is the character. */
	return 0;
}

/* Returns the precedence of a binary operator, 0 when the spelling is not one. */
static int
binary_precedence(
	const char *spelling)
{
	const struct pp_operator_row *row;

	/* Looks the operator up. */
	row = find_operator(spelling);
	if (row == NULL)
		return 0;

	/* Succeeded: the operator's precedence. */
	return row->precedence;
}

/* Applies the usual arithmetic conversions of two values: if either is unsigned, both are. */
static void
usual_conversions(
	struct pp_value *left,
	struct pp_value *right)
{
	/* The signed operand takes the unsigned type; the bits stay, as in two's complement. */
	if (left->is_unsigned != 0 || right->is_unsigned != 0) {
		left->is_unsigned = 1;
		right->is_unsigned = 1;
	}
}

/*
 * Replaces each "defined X" and "defined ( X )" by 1 or 0 and expands the
 * macros of the line once; the line is replaced by the result.
 *
 * The operand of defined is not expanded.  A defined that a macro expansion
 * produces is undefined in C90 6.8.1, and is an error here.  Returns 0, or
 * -1 after a diagnostic.
 */
static int
replace_defined(
	struct pp_state *pp,
	struct zc_vec *line)
{
	const struct pp_token *tokens;
	struct pp_token *slot;
	struct zc_vec replaced;
	struct zc_vec expanded;
	struct pp_macro *macro;
	size_t count;
	size_t index;
	size_t operand;
	int parenthesized;
	int status;
	int closed;
	int failed;

	tokens = line->items;
	count = line->count;
	failed = 0;

	/* Copies the line, folding each defined operator into a number. */
	zc_vec_init(&replaced, sizeof(struct pp_token));
	index = 0;
	while (index < count && failed == 0) {
		if (tokens[index].kind != PP_TOKEN_IDENTIFIER || tokens[index].spelling != pp->name_defined) {
			slot = zc_vec_push(&replaced);
			*slot = tokens[index];
			index++;
			continue;
		}

		/* The operand is a name, or a name in parentheses. */
		operand = index + 1;
		parenthesized = 0;
		if (operand < count && is_punctuator_token(&tokens[operand], "(")) {
			parenthesized = 1;
			operand++;
		}

		if (operand >= count || tokens[operand].kind != PP_TOKEN_IDENTIFIER) {
			zc_error(pp->diag, &tokens[index].loc, "operator \"defined\" requires an identifier");
			failed = 1;
			continue;
		}

		macro = pp_macro_find(pp, tokens[operand].spelling);
		closed = 1;
		if (parenthesized != 0) {
			closed = 0;
			if (operand + 1 < count)
				closed = is_punctuator_token(&tokens[operand + 1], ")");
		}

		if (closed == 0) {
			zc_error(pp->diag, &tokens[index].loc, "missing ')' after \"defined\"");
			failed = 1;
			continue;
		}

		slot = zc_vec_push(&replaced);
		*slot = tokens[index];
		slot->kind = PP_TOKEN_PP_NUMBER;
		slot->spelling = pp_intern(pp, "0", 1);
		if (macro != NULL)
			slot->spelling = pp_intern(pp, "1", 1);
		slot->length = 1;
		slot->hide_set = 0;

		index = operand + 1;
		if (parenthesized != 0)
			index++;
	}

	if (failed != 0) {
		zc_vec_free(&replaced);
		return -1;
	}

	/* Expands the macros of the whole line at once, so that an invocation may span operators. */
	status = pp_expand_line(pp, replaced.items, replaced.count, &expanded);
	zc_vec_free(&replaced);
	if (status < 0) {
		zc_vec_free(&expanded);
		return -1;
	}

	/* A defined that came out of an expansion is not an operator. */
	tokens = expanded.items;
	for (index = 0; index < expanded.count; index++) {
		if (tokens[index].kind == PP_TOKEN_IDENTIFIER && tokens[index].spelling == pp->name_defined) {
			zc_error(pp->diag, &tokens[index].loc, "\"defined\" produced by macro expansion in #if");
			zc_vec_free(&expanded);
			return -1;
		}
	}

	/* The expanded tokens replace the line. */
	zc_vec_free(line);
	*line = expanded;

	/* Succeeded: line holds the tokens of the expression. */
	return 0;
}

/* Returns the row of a binary operator by its spelling, or NULL. */
static const struct pp_operator_row *
find_operator(
	const char *spelling)
{
	size_t index;
	int different;

	/* Searches the table. */
	for (index = 0; operator_rows[index].spelling != NULL; index++) {
		different = strcmp(operator_rows[index].spelling, spelling);
		if (different == 0)
			return &operator_rows[index];
	}

	/* No binary operator has this spelling. */
	return NULL;
}

/* Tells whether a token is the punctuator text. */
static int
is_punctuator_token(
	const struct pp_token *token,
	const char *text)
{
	int different;

	/* Only a punctuator can be an operator. */
	if (token->kind != PP_TOKEN_PUNCTUATOR)
		return 0;

	/* Compares the spelling. */
	different = strcmp(token->spelling, text);
	if (different != 0)
		return 0;

	/* Succeeded: the token is that punctuator. */
	return 1;
}

/*
 * Applies a binary operator to its operands.
 *
 * The arithmetic and comparison operators use the usual conversions; a
 * shift takes the type of its left operand; && and || and the comparisons
 * give a signed 0 or 1.  A division by zero is an error where the operand
 * is evaluated; overflow and a bad shift count are warnings there.
 */
static int
apply_operator(
	struct pp_expr_state *state,
	const struct pp_token *token,
	enum pp_operator op,
	struct pp_value left,
	struct pp_value right,
	struct pp_value *result)
{
	enum zc_int_op int_op;
	enum zc_int_status int_status;
	uint64_t bits;
	int comparison;
	int truth;

	/* The logical operators look only at whether the operands are zero. */
	if (op == OP_LOGICAL_AND || op == OP_LOGICAL_OR) {
		truth = 0;
		if (op == OP_LOGICAL_AND && left.bits != 0 && right.bits != 0)
			truth = 1;
		if (op == OP_LOGICAL_OR && (left.bits != 0 || right.bits != 0))
			truth = 1;

		result->bits = (uint64_t)truth;
		result->is_unsigned = 0;
		return 0;
	}

	/* The comparisons use the common type and give a signed result. */
	if (op >= OP_LESS && op <= OP_NOT_EQUAL) {
		usual_conversions(&left, &right);
		comparison = zc_int_compare(left.bits, right.bits, !left.is_unsigned);
		truth = 0;
		if (op == OP_LESS && comparison < 0)
			truth = 1;
		if (op == OP_GREATER && comparison > 0)
			truth = 1;
		if (op == OP_LESS_EQUAL && comparison <= 0)
			truth = 1;
		if (op == OP_GREATER_EQUAL && comparison >= 0)
			truth = 1;
		if (op == OP_EQUAL && comparison == 0)
			truth = 1;
		if (op == OP_NOT_EQUAL && comparison != 0)
			truth = 1;

		result->bits = (uint64_t)truth;
		result->is_unsigned = 0;
		return 0;
	}

	/* Chooses the operation of the integer routine. */
	int_op = ZC_INT_ADD;
	switch (op) {
	case OP_MULTIPLY:
		int_op = ZC_INT_MUL;
		break;
	case OP_DIVIDE:
		int_op = ZC_INT_DIV;
		break;
	case OP_REMAINDER:
		int_op = ZC_INT_REM;
		break;
	case OP_ADD:
		int_op = ZC_INT_ADD;
		break;
	case OP_SUBTRACT:
		int_op = ZC_INT_SUB;
		break;
	case OP_SHIFT_LEFT:
		int_op = ZC_INT_SHL;
		break;
	case OP_SHIFT_RIGHT:
		int_op = ZC_INT_SHR;
		break;
	case OP_BIT_AND:
		int_op = ZC_INT_AND;
		break;
	case OP_BIT_XOR:
		int_op = ZC_INT_XOR;
		break;
	case OP_BIT_OR:
		int_op = ZC_INT_OR;
		break;
	default:
		zc_internal_error(__FILE__, __LINE__, "unknown operator");
		break;
	}

	/* A shift keeps the left operand's type; the others convert both to a common one. */
	if (op != OP_SHIFT_LEFT && op != OP_SHIFT_RIGHT)
		usual_conversions(&left, &right);

	int_status = zc_int_binary(int_op, left.bits, right.bits, 64, !left.is_unsigned, &bits);
	result->bits = bits;
	result->is_unsigned = left.is_unsigned;

	/* Reports a result that C90 leaves undefined, where the operand is evaluated. */
	if (int_status == ZC_INT_DIVIDE_BY_ZERO) {
		if (state->evaluating != 0) {
			zc_error(state->pp->diag, &token->loc, "division by zero in preprocessor expression");
			return -1;
		}

		result->bits = 0;
	} else if (int_status == ZC_INT_OVERFLOW) {
		note_overflow(state, token);
	} else if (int_status == ZC_INT_BAD_SHIFT) {
		if (state->evaluating != 0)
			zc_warning(state->pp->diag, &token->loc, "shift count out of range in preprocessor expression");
	}

	/* Succeeded: *result is the operator's value. */
	return 0;
}

/*
 * Reads one source character of a wide character constant at *index and moves past it.
 *
 * A well formed UTF-8 sequence (up to four bytes, not overlong, not a
 * surrogate, not above U+10FFFF) is its code point; a byte that is not the
 * start of one is its own value, so that no byte string is an error.
 */
static uint64_t
decode_utf8(
	const char *text,
	size_t *index,
	size_t end)
{
	uint64_t code;
	uint64_t minimum;
	unsigned lead;
	unsigned length;
	unsigned position;
	unsigned next;

	lead = (unsigned char)text[*index];

	/* An ASCII byte is its own value. */
	if (lead < 0xc2 || lead > 0xf4) {
		(*index)++;
		return lead;
	}

	/* The lead byte gives the length of the sequence and its first bits. */
	if (lead < 0xe0) {
		length = 2;
		code = lead & 0x1f;
		minimum = 0x80;
	} else if (lead < 0xf0) {
		length = 3;
		code = lead & 0x0f;
		minimum = 0x800;
	} else {
		length = 4;
		code = lead & 0x07;
		minimum = 0x10000;
	}

	/* The sequence must fit in the constant. */
	if (*index + length > end) {
		(*index)++;
		return lead;
	}

	/* Each following byte is 10xxxxxx and adds six bits. */
	for (position = 1; position < length; position++) {
		next = (unsigned char)text[*index + position];
		if ((next & 0xc0) != 0x80) {
			(*index)++;
			return lead;
		}

		code = (code << 6) | (uint64_t)(next & 0x3f);
	}

	/* An overlong form, a surrogate and a value past U+10FFFF are not code points. */
	if (code < minimum || (code >= 0xd800 && code <= 0xdfff) || code > 0x10ffff) {
		(*index)++;
		return lead;
	}

	*index += length;

	/* Succeeded: the code point. */
	return code;
}

/* Counts one more level of nesting; an error past the limit. */
static int
enter_nest(
	struct pp_expr_state *state)
{
	/* A line nested this deep is not a real expression. */
	if (state->depth >= EXPR_DEPTH_MAX) {
		zc_error(state->pp->diag, &state->loc, "preprocessor expression nested more than %u deep", (unsigned)EXPR_DEPTH_MAX);
		return -1;
	}

	state->depth++;

	/* Succeeded: the level is counted. */
	return 0;
}

/* Warns that a signed result overflowed, where the operand is evaluated. */
static void
note_overflow(
	struct pp_expr_state *state,
	const struct pp_token *token)
{
	/* An operand that short-circuiting skips is not evaluated, so it cannot overflow. */
	if (state->evaluating == 0)
		return;

	zc_warning(state->pp->diag, &token->loc, "integer overflow in preprocessor expression");
}

/* Replaces every __has_include, __has_embed and __has_c_attribute operator of a #if line by its value; 0, or -1 after a diagnostic. */
ZC_STUB_STATIC static int
replace_has_operators(
	struct pp_state *pp,
	struct zc_vec *line)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(line);

	ZC_STUB();
	return -1;
}
