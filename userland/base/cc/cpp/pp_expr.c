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
#include "cpp/pp.h"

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
	struct zc_loc loc;		/* the #if line, for diagnostics */
};

ZC_STUB_STATIC static int parse_conditional(struct pp_expr_state *state, struct pp_value *value);
ZC_STUB_STATIC static int parse_binary(struct pp_expr_state *state, int precedence, struct pp_value *value);
ZC_STUB_STATIC static int parse_unary(struct pp_expr_state *state, struct pp_value *value);
ZC_STUB_STATIC static int parse_primary(struct pp_expr_state *state, struct pp_value *value);
ZC_STUB_STATIC static int integer_constant(struct pp_expr_state *state, const struct pp_token *token, struct pp_value *value);
ZC_STUB_STATIC static int char_constant(struct pp_expr_state *state, const struct pp_token *token, struct pp_value *value);
ZC_STUB_STATIC static int binary_precedence(const char *spelling);
ZC_STUB_STATIC static void usual_conversions(struct pp_value *left, struct pp_value *right);
ZC_STUB_STATIC static int replace_defined(struct pp_state *pp, struct zc_vec *line);

/*
 * Reads the rest of the line; 0 ok (value is 0 or 1), -1 after a diagnostic (value 0).
 */
int
pp_eval_if(
	struct pp_state *pp,
	const struct zc_loc *loc,
	int *value)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(loc);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return -1;
}

/* Parses a conditional expression (lowest precedence) */
ZC_STUB_STATIC static int
parse_conditional(
	struct pp_expr_state *state,
	struct pp_value *value)
{
	ZC_UNUSED_PARAMETER(state);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Precedence climbing over the C90 binary operators. */
ZC_STUB_STATIC static int
parse_binary(
	struct pp_expr_state *state,
	int precedence,
	struct pp_value *value)
{
	ZC_UNUSED_PARAMETER(state);
	ZC_UNUSED_PARAMETER(precedence);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Parses a unary expression. */
ZC_STUB_STATIC static int
parse_unary(
	struct pp_expr_state *state,
	struct pp_value *value)
{
	ZC_UNUSED_PARAMETER(state);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Parses a constant or a parenthesized expression. */
ZC_STUB_STATIC static int
parse_primary(
	struct pp_expr_state *state,
	struct pp_value *value)
{
	ZC_UNUSED_PARAMETER(state);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Converts an integer pp-number with its suffix. */
ZC_STUB_STATIC static int
integer_constant(
	struct pp_expr_state *state,
	const struct pp_token *token,
	struct pp_value *value)
{
	ZC_UNUSED_PARAMETER(state);
	ZC_UNUSED_PARAMETER(token);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Converts a character constant as the front end does. */
ZC_STUB_STATIC static int
char_constant(
	struct pp_expr_state *state,
	const struct pp_token *token,
	struct pp_value *value)
{
	ZC_UNUSED_PARAMETER(state);
	ZC_UNUSED_PARAMETER(token);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* 0 when not a binary operator. */
ZC_STUB_STATIC static int
binary_precedence(
	const char *spelling)
{
	ZC_UNUSED_PARAMETER(spelling);

	ZC_STUB();
	return 0;
}

/* Applies the usual arithmetic conversions of two values. */
ZC_STUB_STATIC static void
usual_conversions(
	struct pp_value *left,
	struct pp_value *right)
{
	ZC_UNUSED_PARAMETER(left);
	ZC_UNUSED_PARAMETER(right);

	ZC_STUB();
}

/* Defined X -> 1/0 and expansion of the rest. */
ZC_STUB_STATIC static int
replace_defined(
	struct pp_state *pp,
	struct zc_vec *line)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(line);

	ZC_STUB();
	return 0;
}
