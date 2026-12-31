/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The values of anchor positioning: anchor() in the insets and
 * anchor-size() in the insets and the sizes of a box, alone or in a
 * calculation, and the anchor names of anchor-name and anchor-scope.
 *
 * A value with an anchor function is kept as a sum the layout finishes:
 * pixels, a percentage of the containing block, and up to
 * CSS_ANCHOR_TERMS anchor functions times a factor, each with its
 * fallback (a length and a percentage).  The calculation may add,
 * subtract, multiply and divide by numbers, and nest calc() and
 * parentheses; min(), max() and clamp() around an anchor function are not
 * kept (the declaration is dropped).
 * https://drafts.csswg.org/css-anchor-position-1/#anchor-pos
 * https://drafts.csswg.org/css-anchor-position-1/#anchor-size-fn
 */

#include "css/internal.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * The deepest nesting of functions and parentheses in a value with anchor
 * functions: each level is a recursion with a frame of a few KiB.
 */
#define ANCHOR_NEST_MAX	32

/* A part of a calculation while it is parsed: a sum of lengths and anchor functions, or a plain number. */
struct anchor_sum {
	struct css_anchor_expr expr;
	int is_number;
	float number;
};

/* The tokens of a value and where the parse is. */
struct anchor_reader {
	struct css_parse *parse;
	const struct css_token *tokens;
	size_t count;
	size_t at;
	int sizes;
	/* How many values are being read around the current one. */
	int depth;
};

static int anchor_sum(struct anchor_reader *reader, struct anchor_sum *sum);
static int anchor_product(struct anchor_reader *reader, struct anchor_sum *sum);
static int anchor_atom(struct anchor_reader *reader, struct anchor_sum *sum);
static int anchor_atom_read(struct anchor_reader *reader, struct anchor_sum *sum);
static int anchor_function(struct anchor_reader *reader, int size_function, struct anchor_sum *sum);
static int anchor_math(struct anchor_reader *reader, int kind, struct anchor_sum *sum);
static int anchor_math_kind(const struct css_token *token);
static int anchor_percent_of(const struct css_anchor_expr *expr, float *percent);
static int anchor_fallback(struct anchor_reader *reader, struct css_anchor_query *query);
static int anchor_side(const struct css_token *token, int size_function, int *side);
static void anchor_skip_space(struct anchor_reader *reader);
static int anchor_at_close(struct anchor_reader *reader);
static void anchor_scale(struct anchor_sum *sum, float factor);
static int anchor_add(struct anchor_sum *sum, const struct anchor_sum *other, float sign);
static int anchor_is_dashed(const struct css_token *token);
static int anchor_relative(const struct css_anchor_expr *expr);
static size_t anchor_units_close(const struct wb_units *source, size_t open);
static int anchor_units_call(const struct wb_units *source, size_t start, size_t end);
static int anchor_calc_canonical(const struct wb_units *source, struct wb_units *out, int *handled);
static int anchor_zero_fallback(const struct wb_units *source, struct wb_units *out, int *handled);
static size_t anchor_units_word(const struct wb_units *source, size_t at, size_t limit);

/* Tells whether a value's tokens hold an anchor() or anchor-size() function (at any depth). */
int
css_anchor_mentioned(
	const struct css_token *tokens,
	size_t count)
{
	size_t index;

	/* Each function token. */
	for (index = 0; index < count; index++) {
		if (tokens[index].type != CSS_TOKEN_FUNCTION)
			continue;
		if (css_ident_equal(&tokens[index], "anchor") || css_ident_equal(&tokens[index], "anchor-size"))
			return 1;
	}

	/* None. */
	return 0;
}

/*
 * Parses an inset (sizes 0) or a size (sizes 1) that holds an anchor
 * function into a sum in the parse's arena.  anchor() is only for the
 * insets.
 */
int
css_anchor_parse(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	int sizes,
	const struct css_anchor_expr **expr)
{
	struct anchor_reader reader;
	struct anchor_sum sum;
	struct css_anchor_expr *made;
	int error;

	/* The whole value is one sum of lengths and anchor functions. */
	memset(&reader, 0, sizeof(reader));
	reader.parse = parse;
	reader.tokens = tokens;
	reader.count = count;
	reader.sizes = sizes;
	anchor_skip_space(&reader);
	error = anchor_sum(&reader, &sum);
	if (error != 0)
		return error;
	anchor_skip_space(&reader);
	if (reader.at != reader.count || sum.is_number || sum.expr.count == 0)
		return EINVAL;

	/* Kept in the arena. */
	made = wb_arena_alloc(parse->arena, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	*made = sum.expr;
	*expr = made;

	/* Succeeded: the sum is parsed. */
	return 0;
}

/*
 * Parses the names of anchor-name or anchor-scope: dashed identifiers
 * separated by commas, into a list in the parse's arena.
 */
int
css_anchor_names_parse(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	const struct css_anchor_names **names)
{
	struct css_anchor_names *made;
	size_t index;
	int expect_name;

	/* The list. */
	made = wb_arena_alloc(parse->arena, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	memset(made, 0, sizeof(*made));

	/* Names and commas in turn. */
	expect_name = 1;
	for (index = 0; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE)
			continue;
		if (expect_name) {
			if (!anchor_is_dashed(&tokens[index]) || made->count == CSS_ANCHOR_NAMES)
				return EINVAL;
			made->names[made->count] = css_atom_from_units(parse->heap, tokens[index].text, tokens[index].length);
			if (made->names[made->count] == NULL)
				return ENOMEM;
			made->count++;
			expect_name = 0;
			continue;
		}
		if (tokens[index].type != CSS_TOKEN_COMMA)
			return EINVAL;
		expect_name = 1;
	}
	if (expect_name)
		return EINVAL;

	/* Succeeded: the names are parsed. */
	*names = made;
	return 0;
}

/* Parses terms joined by + and - (which have whitespace around them). */
static int
anchor_sum(
	struct anchor_reader *reader,
	struct anchor_sum *sum)
{
	struct anchor_sum other;
	float sign;
	int error;

	/* The first term. */
	error = anchor_product(reader, sum);
	if (error != 0)
		return error;

	/* Each further term. */
	for (;;) {
		anchor_skip_space(reader);
		if (reader->at >= reader->count || reader->tokens[reader->at].type != CSS_TOKEN_DELIM ||
		    (reader->tokens[reader->at].delim != '+' && reader->tokens[reader->at].delim != '-'))
			return 0;
		sign = reader->tokens[reader->at].delim == '+' ? 1.0f : -1.0f;
		reader->at++;
		anchor_skip_space(reader);
		error = anchor_product(reader, &other);
		if (error != 0)
			return error;
		error = anchor_add(sum, &other, sign);
		if (error != 0)
			return error;
	}
}

/* Parses factors joined by * and / (one side of each a number). */
static int
anchor_product(
	struct anchor_reader *reader,
	struct anchor_sum *sum)
{
	struct anchor_sum other;
	uint32_t operation;
	int error;

	/* The first factor. */
	error = anchor_atom(reader, sum);
	if (error != 0)
		return error;

	/* Each further factor. */
	for (;;) {
		anchor_skip_space(reader);
		if (reader->at >= reader->count || reader->tokens[reader->at].type != CSS_TOKEN_DELIM ||
		    (reader->tokens[reader->at].delim != '*' && reader->tokens[reader->at].delim != '/'))
			return 0;
		operation = reader->tokens[reader->at].delim;
		reader->at++;
		anchor_skip_space(reader);
		error = anchor_atom(reader, &other);
		if (error != 0)
			return error;

		/* Division is by a number that is not zero. */
		if (operation == '/') {
			if (!other.is_number || other.number == 0.0f)
				return EINVAL;
			anchor_scale(sum, 1.0f / other.number);
			continue;
		}

		/* Multiplication has a number on one side. */
		if (other.is_number) {
			anchor_scale(sum, other.number);
		} else if (sum->is_number) {
			anchor_scale(&other, sum->number);
			*sum = other;
		} else {
			return EINVAL;
		}
	}
}

/* Parses a number, a length, a percentage, calc() or parentheses, or an anchor function, no deeper than ANCHOR_NEST_MAX. */
static int
anchor_atom(
	struct anchor_reader *reader,
	struct anchor_sum *sum)
{
	int error;

	/* Too deep a value is none. */
	if (reader->depth >= ANCHOR_NEST_MAX)
		return EINVAL;

	/* Reads the value, one level deeper. */
	reader->depth++;
	error = anchor_atom_read(reader, sum);
	reader->depth--;

	/* Propagates a value that does not parse. */
	if (error != 0)
		return error;

	/* Succeeded: the value is read. */
	return 0;
}

/* Reads one value for anchor_atom(), which counts its level. */
static int
anchor_atom_read(
	struct anchor_reader *reader,
	struct anchor_sum *sum)
{
	const struct css_token *token;
	int error;

	/* The token. */
	memset(sum, 0, sizeof(*sum));
	if (reader->at >= reader->count)
		return EINVAL;
	token = &reader->tokens[reader->at];

	/* A number. */
	if (token->type == CSS_TOKEN_NUMBER) {
		sum->is_number = 1;
		sum->number = (float)token->number;
		reader->at++;
		return 0;
	}

	/* A CSS math constant inside a calculation. */
	if (token->type == CSS_TOKEN_IDENT) {
		if (css_ident_equal(token, "e")) {
			sum->number = 2.71828182845904523536f;
		} else if (css_ident_equal(token, "pi")) {
			sum->number = 3.14159265358979323846f;
		} else if (css_ident_equal(token, "infinity")) {
			sum->number = INFINITY;
		} else if (css_ident_equal(token, "-infinity")) {
			sum->number = -INFINITY;
		} else if (css_ident_equal(token, "nan")) {
			sum->number = NAN;
		} else {
			return EINVAL;
		}
		sum->is_number = 1;
		reader->at++;
		return 0;
	}

	/* A percentage. */
	if (token->type == CSS_TOKEN_PERCENTAGE) {
		sum->expr.percent = (float)token->number;
		sum->expr.has_percent = 1;
		reader->at++;
		return 0;
	}

	/* A length, in the field of its unit as calc() has it. */
	if (token->type == CSS_TOKEN_DIMENSION) {
		struct css_calc_sum length;

		memset(&length, 0, sizeof(length));
		if (css_calc_unit(token, &length) != 0)
			return EINVAL;
		sum->expr.px = length.px;
		sum->expr.em = length.em;
		sum->expr.rem = length.rem;
		sum->expr.ex = length.ex;
		sum->expr.ch = length.ch;
		sum->expr.cap = length.cap;
		sum->expr.ic = length.ic;
		sum->expr.rex = length.rex;
		sum->expr.rcap = length.rcap;
		sum->expr.rch = length.rch;
		sum->expr.ric = length.ric;
		sum->expr.lh = length.lh;
		sum->expr.rlh = length.rlh;
		sum->expr.vw = length.vw;
		sum->expr.vh = length.vh;
		sum->expr.vi = length.vi;
		sum->expr.vb = length.vb;
		sum->expr.vmin = length.vmin;
		sum->expr.vmax = length.vmax;
		sum->expr.cqw = length.cqw;
		sum->expr.cqh = length.cqh;
		sum->expr.cqi = length.cqi;
		sum->expr.cqb = length.cqb;
		sum->expr.cqmin = length.cqmin;
		sum->expr.cqmax = length.cqmax;
		reader->at++;
		return 0;
	}

	/* calc() and parentheses hold a sum. */
	if ((token->type == CSS_TOKEN_FUNCTION && css_ident_equal(token, "calc")) || token->type == CSS_TOKEN_OPEN_PAREN) {
		reader->at++;
		anchor_skip_space(reader);
		error = anchor_sum(reader, sum);
		if (error != 0)
			return error;
		if (!anchor_at_close(reader))
			return EINVAL;
		reader->at++;
		return 0;
	}

	/* min(), max() and clamp() of sums. */
	if (anchor_math_kind(token) != CSS_ANCHOR_MATH_NONE)
		return anchor_math(reader, anchor_math_kind(token), sum);

	/* The anchor functions. */
	if (token->type == CSS_TOKEN_FUNCTION && css_ident_equal(token, "anchor"))
		return anchor_function(reader, 0, sum);
	if (token->type == CSS_TOKEN_FUNCTION && css_ident_equal(token, "anchor-size"))
		return anchor_function(reader, 1, sum);

	/* Anything else. */
	return EINVAL;
}

/* Tells which of min(), max() and clamp() a token opens. */
static int
anchor_math_kind(
	const struct css_token *token)
{
	if (token->type != CSS_TOKEN_FUNCTION)
		return CSS_ANCHOR_MATH_NONE;
	if (css_ident_equal(token, "min"))
		return CSS_ANCHOR_MATH_MIN;
	if (css_ident_equal(token, "max"))
		return CSS_ANCHOR_MATH_MAX;
	if (css_ident_equal(token, "clamp"))
		return CSS_ANCHOR_MATH_CLAMP;
	return CSS_ANCHOR_MATH_NONE;
}

/* Parses min(), max() or clamp() of sums into one term (a sum of lengths and anchor functions is each argument). */
static int
anchor_math(
	struct anchor_reader *reader,
	int kind,
	struct anchor_sum *sum)
{
	struct css_anchor_expr args[CSS_ANCHOR_MATH_ARGS];
	struct css_anchor_expr *made;
	struct css_anchor_query *query;
	struct anchor_sum part;
	size_t count;
	int error;

	/* The arguments, separated by commas. */
	reader->at++;
	count = 0;
	for (;;) {
		anchor_skip_space(reader);
		error = anchor_sum(reader, &part);
		if (error != 0)
			return error;
		if (part.is_number || count == CSS_ANCHOR_MATH_ARGS)
			return EINVAL;
		args[count++] = part.expr;
		anchor_skip_space(reader);
		if (reader->at < reader->count && reader->tokens[reader->at].type == CSS_TOKEN_COMMA) {
			reader->at++;
			continue;
		}
		break;
	}
	if (!anchor_at_close(reader))
		return EINVAL;
	reader->at++;
	if (kind == CSS_ANCHOR_MATH_CLAMP ? count != 3U : count < 1U)
		return EINVAL;
	made = wb_arena_alloc(reader->parse->arena, count * sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	memcpy(made, args, count * sizeof(*made));

	/* One term whose value is the function's. */
	memset(sum, 0, sizeof(*sum));
	query = &sum->expr.terms[0];
	sum->expr.count = 1;
	query->coef = 1.0f;
	query->side = -1;
	query->math = kind;
	query->math_count = (int)count;
	query->math_args = made;
	return 0;
}

/* Works out the percentage a sum comes to when it holds nothing but percentages (min(), max() and clamp() of them included); EINVAL when it holds more. */
static int
anchor_percent_of(
	const struct css_anchor_expr *expr,
	float *percent)
{
	const struct css_anchor_query *query;
	float value;
	float other;
	int index;
	int at;

	if (expr->px != 0.0f || expr->em != 0.0f || expr->rem != 0.0f || anchor_relative(expr))
		return EINVAL;
	value = expr->percent;
	for (index = 0; index < expr->count; index++) {
		query = &expr->terms[index];
		if (query->math == CSS_ANCHOR_MATH_NONE)
			return EINVAL;
		if (anchor_percent_of(&query->math_args[0], &other) != 0)
			return EINVAL;
		for (at = 1; at < query->math_count; at++) {
			float next;

			if (anchor_percent_of(&query->math_args[at], &next) != 0)
				return EINVAL;
			if (query->math == CSS_ANCHOR_MATH_MIN)
				other = next < other ? next : other;
			else if (query->math == CSS_ANCHOR_MATH_MAX)
				other = next > other ? next : other;
			else if (at == 1)
				other = next;
			else
				other = other > next ? next : other;
		}
		if (query->math == CSS_ANCHOR_MATH_CLAMP) {
			float low;
			float mid;
			float high;

			if (anchor_percent_of(&query->math_args[0], &low) != 0 || anchor_percent_of(&query->math_args[1], &mid) != 0 ||
			    anchor_percent_of(&query->math_args[2], &high) != 0)
				return EINVAL;
			other = mid > high ? high : mid;
			if (other < low)
				other = low;
		}
		value += other * query->coef;
	}
	*percent = value;
	return 0;
}

/* Parses anchor(name? side, fallback?) or anchor-size(name? size?, fallback?). */
static int
anchor_function(
	struct anchor_reader *reader,
	int size_function,
	struct anchor_sum *sum)
{
	struct css_anchor_query *query;
	const struct css_token *token;
	struct anchor_sum percent;
	int found;
	int error;

	/* anchor() is for the insets only. */
	if (!size_function && reader->sizes)
		return EINVAL;
	reader->at++;
	query = &sum->expr.terms[0];
	sum->expr.count = 1;
	query->coef = 1.0f;
	query->side = size_function ? CSS_ANCHOR_SIZE_DEFAULT : -1;

	/* The name and the side, in either order. */
	anchor_skip_space(reader);
	while (reader->at < reader->count) {
		token = &reader->tokens[reader->at];
		if (token->type == CSS_TOKEN_COMMA || token->type == CSS_TOKEN_CLOSE_PAREN)
			break;
		if (token->type == CSS_TOKEN_WHITESPACE) {
			reader->at++;
			continue;
		}
		if (anchor_is_dashed(token)) {
			if (query->name != NULL)
				return EINVAL;
			query->name = css_atom_from_units(reader->parse->heap, token->text, token->length);
			if (query->name == NULL)
				return ENOMEM;
			reader->at++;
			continue;
		}
		if (token->type == CSS_TOKEN_PERCENTAGE && !size_function &&
		    query->side == -1) {
			query->side = CSS_ANCHOR_PERCENT;
			query->percent = (float)token->number;
			reader->at++;
			continue;
		}

		/* A calculation of percentages is a percentage too. */
		if (token->type == CSS_TOKEN_FUNCTION && (css_ident_equal(token, "calc") || anchor_math_kind(token) != CSS_ANCHOR_MATH_NONE) &&
		    !size_function && query->side == -1) {
			error = anchor_atom(reader, &percent);
			if (error != 0)
				return error;
			if (percent.is_number || anchor_percent_of(&percent.expr, &query->percent) != 0)
				return EINVAL;
			query->side = CSS_ANCHOR_PERCENT;
			continue;
		}
		found = anchor_side(token, size_function, &query->side);
		if (!found || (!size_function && query->side == -1))
			return EINVAL;
		reader->at++;
	}

	/* anchor() needs its side. */
	if (!size_function && query->side == -1)
		return EINVAL;

	/* The fallback (after a name or a side: a comma alone is not one). */
	if (reader->at < reader->count && reader->tokens[reader->at].type == CSS_TOKEN_COMMA) {
		if (query->name == NULL && query->side == CSS_ANCHOR_SIZE_DEFAULT)
			return EINVAL;
		reader->at++;
		error = anchor_fallback(reader, query);
		if (error != 0)
			return error;
	}

	/* The closing parenthesis (the end of the value closes it too). */
	if (!anchor_at_close(reader) && reader->at < reader->count)
		return EINVAL;
	if (reader->at < reader->count)
		reader->at++;

	/* Succeeded: one anchor function. */
	return 0;
}

/* Parses a fallback: a length, a percentage or a calculation of them (without anchor functions). */
static int
anchor_fallback(
	struct anchor_reader *reader,
	struct css_anchor_query *query)
{
	struct anchor_sum fallback;
	struct css_anchor_expr *made;
	int error;

	/* A sum. */
	anchor_skip_space(reader);
	error = anchor_sum(reader, &fallback);
	if (error != 0)
		return error;
	anchor_skip_space(reader);

	/* A zero number is a zero length; another number is not a length. */
	if (fallback.is_number && fallback.number != 0.0f)
		return EINVAL;

	/* A fallback with anchor functions, or with lengths the query has no field for, is kept as a sum of its own. */
	if (fallback.expr.count != 0 || anchor_relative(&fallback.expr)) {
		made = wb_arena_alloc(reader->parse->arena, sizeof(*made));
		if (made == NULL)
			return ENOMEM;
		*made = fallback.expr;
		query->has_fallback = 1;
		query->fallback_expr = made;
		return 0;
	}

	/* Succeeded: the fallback is kept. */
	query->has_fallback = 1;
	query->fallback_px = fallback.expr.px;
	query->fallback_em = fallback.expr.em;
	query->fallback_rem = fallback.expr.rem;
	query->fallback_percent = fallback.expr.percent;
	query->fallback_has_percent = fallback.expr.has_percent;
	return 0;
}

/* Reads the side keyword of anchor() or the size keyword of anchor-size(). */
static int
anchor_side(
	const struct css_token *token,
	int size_function,
	int *side)
{
	static const char *const sides[] = {
		"top", "right", "bottom", "left", "start", "end", "self-start", "self-end", "center", "",
		"inside", "outside"
	};
	static const char *const sizes[] = {
		"width", "height", "block", "inline", "self-block", "self-inline"
	};
	size_t index;

	/* Only words. */
	if (token->type != CSS_TOKEN_IDENT)
		return 0;

	/* A size. */
	if (size_function) {
		for (index = 0; index < sizeof(sizes) / sizeof(sizes[0]); index++) {
			if (css_ident_equal(token, sizes[index]) && *side == CSS_ANCHOR_SIZE_DEFAULT) {
				*side = CSS_ANCHOR_WIDTH + (int)index;
				return 1;
			}
		}
		return 0;
	}

	/* A side, once. */
	for (index = 0; index < sizeof(sides) / sizeof(sides[0]); index++) {
		if (sides[index][0] != '\0' && css_ident_equal(token, sides[index]) && *side == -1) {
			*side = (int)index;
			return 1;
		}
	}
	return 0;
}

/* Skips whitespace. */
static void
anchor_skip_space(
	struct anchor_reader *reader)
{
	/* Each whitespace token. */
	while (reader->at < reader->count && reader->tokens[reader->at].type == CSS_TOKEN_WHITESPACE)
		reader->at++;
}

/* Tells whether the reader is at a closing parenthesis (after whitespace). */
static int
anchor_at_close(
	struct anchor_reader *reader)
{
	/* After the whitespace. */
	anchor_skip_space(reader);
	return reader->at < reader->count && reader->tokens[reader->at].type == CSS_TOKEN_CLOSE_PAREN;
}

/* Multiplies a sum by a number. */
static void
anchor_scale(
	struct anchor_sum *sum,
	float factor)
{
	int index;

	/* A number, or each part of a sum. */
	if (sum->is_number) {
		sum->number *= factor;
		return;
	}
	sum->expr.px *= factor;
	sum->expr.em *= factor;
	sum->expr.rem *= factor;
	sum->expr.ex *= factor;
	sum->expr.ch *= factor;
	sum->expr.cap *= factor;
	sum->expr.ic *= factor;
	sum->expr.rex *= factor;
	sum->expr.rcap *= factor;
	sum->expr.rch *= factor;
	sum->expr.ric *= factor;
	sum->expr.lh *= factor;
	sum->expr.rlh *= factor;
	sum->expr.vw *= factor;
	sum->expr.vh *= factor;
	sum->expr.vi *= factor;
	sum->expr.vb *= factor;
	sum->expr.vmin *= factor;
	sum->expr.vmax *= factor;
	sum->expr.cqw *= factor;
	sum->expr.cqh *= factor;
	sum->expr.cqi *= factor;
	sum->expr.cqb *= factor;
	sum->expr.cqmin *= factor;
	sum->expr.cqmax *= factor;
	sum->expr.percent *= factor;
	for (index = 0; index < sum->expr.count; index++)
		sum->expr.terms[index].coef *= factor;
}

/* Adds another sum (times a sign) to a sum: numbers to numbers, lengths to lengths. */
static int
anchor_add(
	struct anchor_sum *sum,
	const struct anchor_sum *other,
	float sign)
{
	int index;

	/* Numbers. */
	if (sum->is_number != other->is_number)
		return EINVAL;
	if (sum->is_number) {
		sum->number += sign * other->number;
		return 0;
	}

	/* The lengths and the anchor functions. */
	sum->expr.px += sign * other->expr.px;
	sum->expr.em += sign * other->expr.em;
	sum->expr.rem += sign * other->expr.rem;
	sum->expr.ex += sign * other->expr.ex;
	sum->expr.ch += sign * other->expr.ch;
	sum->expr.cap += sign * other->expr.cap;
	sum->expr.ic += sign * other->expr.ic;
	sum->expr.rex += sign * other->expr.rex;
	sum->expr.rcap += sign * other->expr.rcap;
	sum->expr.rch += sign * other->expr.rch;
	sum->expr.ric += sign * other->expr.ric;
	sum->expr.lh += sign * other->expr.lh;
	sum->expr.rlh += sign * other->expr.rlh;
	sum->expr.vw += sign * other->expr.vw;
	sum->expr.vh += sign * other->expr.vh;
	sum->expr.vi += sign * other->expr.vi;
	sum->expr.vb += sign * other->expr.vb;
	sum->expr.vmin += sign * other->expr.vmin;
	sum->expr.vmax += sign * other->expr.vmax;
	sum->expr.cqw += sign * other->expr.cqw;
	sum->expr.cqh += sign * other->expr.cqh;
	sum->expr.cqi += sign * other->expr.cqi;
	sum->expr.cqb += sign * other->expr.cqb;
	sum->expr.cqmin += sign * other->expr.cqmin;
	sum->expr.cqmax += sign * other->expr.cqmax;
	sum->expr.percent += sign * other->expr.percent;
	sum->expr.has_percent |= other->expr.has_percent;
	for (index = 0; index < other->expr.count; index++) {
		if (sum->expr.count == CSS_ANCHOR_TERMS)
			return EINVAL;
		sum->expr.terms[sum->expr.count] = other->expr.terms[index];
		sum->expr.terms[sum->expr.count].coef *= sign;
		sum->expr.count++;
	}

	/* Succeeded: the sums are added. */
	return 0;
}

/* Tells whether a sum has lengths other than pixels, ems and rems (the query's fallback fields hold only those). */
static int
anchor_relative(
	const struct css_anchor_expr *expr)
{
	return expr->ex != 0.0f || expr->ch != 0.0f || expr->cap != 0.0f || expr->ic != 0.0f ||
	    expr->rex != 0.0f || expr->rcap != 0.0f || expr->rch != 0.0f || expr->ric != 0.0f ||
	    expr->lh != 0.0f || expr->rlh != 0.0f || expr->vw != 0.0f || expr->vh != 0.0f ||
	    expr->vi != 0.0f || expr->vb != 0.0f || expr->vmin != 0.0f || expr->vmax != 0.0f ||
	    expr->cqw != 0.0f || expr->cqh != 0.0f || expr->cqi != 0.0f || expr->cqb != 0.0f ||
	    expr->cqmin != 0.0f || expr->cqmax != 0.0f;
}

/* Tells whether a token is a dashed identifier (an author's name). */
static int
anchor_is_dashed(
	const struct css_token *token)
{
	/* An identifier that starts with two hyphens. */
	return token->type == CSS_TOKEN_IDENT && token->length > 2 && token->text[0] == '-' && token->text[1] == '-';
}

/*
 * The keywords of position-area: the axis each names (or none: the
 * generic start and end, center and span-all) and the regions of the 3x3
 * grid around the anchor it covers along it (0 before the anchor, 1 the
 * anchor, 2 after it).
 */
enum anchor_area_axis {
	ANCHOR_AREA_X,
	ANCHOR_AREA_Y,
	ANCHOR_AREA_BLOCK,
	ANCHOR_AREA_INLINE,
	ANCHOR_AREA_SELF_BLOCK,
	ANCHOR_AREA_SELF_INLINE,
	ANCHOR_AREA_GENERIC,
	ANCHOR_AREA_SELF_GENERIC,
	ANCHOR_AREA_CENTER,
	ANCHOR_AREA_ALL
};

/* One keyword: its name, its axis, its regions, and its short form (the generic keyword it is on its axis). */
struct anchor_area_keyword {
	const char *name;
	int axis;
	int first;
	int last;
	const char *brief;
};

static const struct anchor_area_keyword anchor_area_keywords[] = {
	{ "left", ANCHOR_AREA_X, 0, 0, NULL },
	{ "right", ANCHOR_AREA_X, 2, 2, NULL },
	{ "span-left", ANCHOR_AREA_X, 0, 1, NULL },
	{ "span-right", ANCHOR_AREA_X, 1, 2, NULL },
	{ "x-start", ANCHOR_AREA_X, 0, 0, NULL },
	{ "x-end", ANCHOR_AREA_X, 2, 2, NULL },
	{ "span-x-start", ANCHOR_AREA_X, 0, 1, NULL },
	{ "span-x-end", ANCHOR_AREA_X, 1, 2, NULL },
	{ "self-x-start", ANCHOR_AREA_X, 0, 0, NULL },
	{ "self-x-end", ANCHOR_AREA_X, 2, 2, NULL },
	{ "span-self-x-start", ANCHOR_AREA_X, 0, 1, NULL },
	{ "span-self-x-end", ANCHOR_AREA_X, 1, 2, NULL },
	{ "top", ANCHOR_AREA_Y, 0, 0, NULL },
	{ "bottom", ANCHOR_AREA_Y, 2, 2, NULL },
	{ "span-top", ANCHOR_AREA_Y, 0, 1, NULL },
	{ "span-bottom", ANCHOR_AREA_Y, 1, 2, NULL },
	{ "y-start", ANCHOR_AREA_Y, 0, 0, NULL },
	{ "y-end", ANCHOR_AREA_Y, 2, 2, NULL },
	{ "span-y-start", ANCHOR_AREA_Y, 0, 1, NULL },
	{ "span-y-end", ANCHOR_AREA_Y, 1, 2, NULL },
	{ "self-y-start", ANCHOR_AREA_Y, 0, 0, NULL },
	{ "self-y-end", ANCHOR_AREA_Y, 2, 2, NULL },
	{ "span-self-y-start", ANCHOR_AREA_Y, 0, 1, NULL },
	{ "span-self-y-end", ANCHOR_AREA_Y, 1, 2, NULL },
	{ "block-start", ANCHOR_AREA_BLOCK, 0, 0, "start" },
	{ "block-end", ANCHOR_AREA_BLOCK, 2, 2, "end" },
	{ "span-block-start", ANCHOR_AREA_BLOCK, 0, 1, "span-start" },
	{ "span-block-end", ANCHOR_AREA_BLOCK, 1, 2, "span-end" },
	{ "inline-start", ANCHOR_AREA_INLINE, 0, 0, "start" },
	{ "inline-end", ANCHOR_AREA_INLINE, 2, 2, "end" },
	{ "span-inline-start", ANCHOR_AREA_INLINE, 0, 1, "span-start" },
	{ "span-inline-end", ANCHOR_AREA_INLINE, 1, 2, "span-end" },
	{ "self-block-start", ANCHOR_AREA_SELF_BLOCK, 0, 0, "self-start" },
	{ "self-block-end", ANCHOR_AREA_SELF_BLOCK, 2, 2, "self-end" },
	{ "span-self-block-start", ANCHOR_AREA_SELF_BLOCK, 0, 1, "span-self-start" },
	{ "span-self-block-end", ANCHOR_AREA_SELF_BLOCK, 1, 2, "span-self-end" },
	{ "self-inline-start", ANCHOR_AREA_SELF_INLINE, 0, 0, "self-start" },
	{ "self-inline-end", ANCHOR_AREA_SELF_INLINE, 2, 2, "self-end" },
	{ "span-self-inline-start", ANCHOR_AREA_SELF_INLINE, 0, 1, "span-self-start" },
	{ "span-self-inline-end", ANCHOR_AREA_SELF_INLINE, 1, 2, "span-self-end" },
	{ "start", ANCHOR_AREA_GENERIC, 0, 0, NULL },
	{ "end", ANCHOR_AREA_GENERIC, 2, 2, NULL },
	{ "span-start", ANCHOR_AREA_GENERIC, 0, 1, NULL },
	{ "span-end", ANCHOR_AREA_GENERIC, 1, 2, NULL },
	{ "self-start", ANCHOR_AREA_SELF_GENERIC, 0, 0, NULL },
	{ "self-end", ANCHOR_AREA_SELF_GENERIC, 2, 2, NULL },
	{ "span-self-start", ANCHOR_AREA_SELF_GENERIC, 0, 1, NULL },
	{ "span-self-end", ANCHOR_AREA_SELF_GENERIC, 1, 2, NULL },
	{ "center", ANCHOR_AREA_CENTER, 1, 1, NULL },
	{ "span-all", ANCHOR_AREA_ALL, 0, 2, NULL }
};

#define ANCHOR_AREA_KEYWORDS	(sizeof(anchor_area_keywords) / sizeof(anchor_area_keywords[0]))

static int anchor_area_pair(int first, int second);
static int anchor_area_append(struct wb_units *out, const char *ascii);

/*
 * Parses position-area: none, or one or two keywords on different axes
 * (physical with physical, logical with logical, the generic ones
 * together; center and span-all with any).  The value is packed as
 * first + 256 * (second + 1), -1 for none.
 */
int
css_position_area_parse(
	const struct css_token *tokens,
	size_t count,
	int *packed)
{
	int keywords[2];
	int found;
	size_t index;
	size_t used;

	/* Up to two words. */
	used = 0;
	for (index = 0; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE)
			continue;
		if (tokens[index].type != CSS_TOKEN_IDENT || used == 2)
			return EINVAL;
		if (used == 0 && css_ident_equal(&tokens[index], "none")) {
			keywords[used++] = -2;
			continue;
		}
		for (found = 0; found < (int)ANCHOR_AREA_KEYWORDS; found++) {
			if (css_ident_equal(&tokens[index], anchor_area_keywords[found].name))
				break;
		}
		if (found == (int)ANCHOR_AREA_KEYWORDS)
			return EINVAL;
		keywords[used++] = found;
	}
	if (used == 0)
		return EINVAL;

	/* none alone. */
	if (keywords[0] == -2) {
		if (used != 1)
			return EINVAL;
		*packed = -1;
		return 0;
	}
	if (used == 2 && (keywords[1] == -2 || !anchor_area_pair(keywords[0], keywords[1])))
		return EINVAL;

	/* Succeeded: the keywords are kept. */
	*packed = keywords[0] + 256 * (used == 2 ? keywords[1] + 1 : 0);
	return 0;
}

/* Writes a position-area value as it is computed: the logical keywords in their short forms. */
int
css_position_area_serialize(
	int packed,
	struct wb_units *out)
{
	const struct anchor_area_keyword *first;
	const struct anchor_area_keyword *second;
	const struct anchor_area_keyword *swap;
	const char *a;
	const char *b;
	int axis;

	/* none, and one keyword. */
	if (packed < 0)
		return anchor_area_append(out, "none");
	first = &anchor_area_keywords[packed % 256];
	if (packed / 256 == 0)
		return anchor_area_append(out, first->name);
	second = &anchor_area_keywords[packed / 256 - 1];

	/* The same keyword twice is one, as are center center and span-all span-all. */
	if (first == second)
		return anchor_area_append(out, first->name);
	if ((first->axis == ANCHOR_AREA_CENTER || first->axis == ANCHOR_AREA_ALL) &&
	    (second->axis == ANCHOR_AREA_CENTER || second->axis == ANCHOR_AREA_ALL))
		goto both;

	/* The generic keywords: span-all makes the other a block (first) or inline (second) keyword. */
	if (first->axis == ANCHOR_AREA_GENERIC || first->axis == ANCHOR_AREA_SELF_GENERIC ||
	    second->axis == ANCHOR_AREA_GENERIC || second->axis == ANCHOR_AREA_SELF_GENERIC) {
		if (second->axis == ANCHOR_AREA_ALL || first->axis == ANCHOR_AREA_ALL) {
			swap = first->axis == ANCHOR_AREA_ALL ? second : first;
			axis = first->axis == ANCHOR_AREA_ALL ? ANCHOR_AREA_INLINE : ANCHOR_AREA_BLOCK;
			if (swap->axis == ANCHOR_AREA_SELF_GENERIC)
				axis = axis == ANCHOR_AREA_BLOCK ? ANCHOR_AREA_SELF_BLOCK : ANCHOR_AREA_SELF_INLINE;
			for (a = NULL, packed = 0; packed < (int)ANCHOR_AREA_KEYWORDS; packed++) {
				if (anchor_area_keywords[packed].axis == axis && anchor_area_keywords[packed].brief != NULL &&
				    strcmp(anchor_area_keywords[packed].brief, swap->name) == 0)
					a = anchor_area_keywords[packed].name;
			}
			return anchor_area_append(out, a != NULL ? a : swap->name);
		}
		goto both;
	}

	/* span-all leaves the other keyword alone. */
	if (first->axis == ANCHOR_AREA_ALL)
		return anchor_area_append(out, second->name);
	if (second->axis == ANCHOR_AREA_ALL)
		return anchor_area_append(out, first->name);

	/* Horizontal before vertical, block before inline (the logical ones in their short forms), center in the missing place. */
	if (first->axis == ANCHOR_AREA_Y || first->axis == ANCHOR_AREA_INLINE || first->axis == ANCHOR_AREA_SELF_INLINE ||
	    (first->axis == ANCHOR_AREA_CENTER && (second->axis == ANCHOR_AREA_X || second->axis == ANCHOR_AREA_BLOCK ||
	    second->axis == ANCHOR_AREA_SELF_BLOCK))) {
		swap = first;
		first = second;
		second = swap;
	}
	a = first->brief != NULL && second->axis != ANCHOR_AREA_CENTER ? first->brief : first->name;
	b = second->brief != NULL ? second->brief : second->name;
	if (first->brief != NULL && second->axis == ANCHOR_AREA_CENTER)
		a = first->brief;
	if (strcmp(a, b) == 0)
		return anchor_area_append(out, a);
	if (anchor_area_append(out, a) != 0 || anchor_area_append(out, " ") != 0)
		return ENOMEM;
	return anchor_area_append(out, b);

both:
	/* The two as they are. */
	if (anchor_area_append(out, first->name) != 0 || anchor_area_append(out, " ") != 0)
		return ENOMEM;
	return anchor_area_append(out, second->name);
}

/* Writes a position-area value as a declaration sets it: the keywords as given, in their canonical order. */
int
css_position_area_serialize_declared(
	int packed,
	struct wb_units *out)
{
	const struct anchor_area_keyword *first;
	const struct anchor_area_keyword *second;
	const struct anchor_area_keyword *swap;
	const char *a;
	const char *b;

	/* none, and one keyword. */
	if (packed < 0)
		return anchor_area_append(out, "none");
	first = &anchor_area_keywords[packed % 256];
	if (packed / 256 == 0)
		return anchor_area_append(out, first->name);
	second = &anchor_area_keywords[packed / 256 - 1];

	/* The same keyword twice is one, as are center center and span-all span-all. */
	if (first == second)
		return anchor_area_append(out, first->name);
	if ((first->axis == ANCHOR_AREA_CENTER || first->axis == ANCHOR_AREA_ALL) &&
	    (second->axis == ANCHOR_AREA_CENTER || second->axis == ANCHOR_AREA_ALL))
		goto both;

	/* The generic keywords stay as they are, whatever they are paired with. */
	if (first->axis == ANCHOR_AREA_GENERIC || first->axis == ANCHOR_AREA_SELF_GENERIC ||
	    second->axis == ANCHOR_AREA_GENERIC || second->axis == ANCHOR_AREA_SELF_GENERIC) {
		goto both;
	}

	/* span-all leaves the other keyword alone. */
	if (first->axis == ANCHOR_AREA_ALL)
		return anchor_area_append(out, second->name);
	if (second->axis == ANCHOR_AREA_ALL)
		return anchor_area_append(out, first->name);

	/* Horizontal before vertical, block before inline (the logical ones in their short forms), center in the missing place. */
	if (first->axis == ANCHOR_AREA_Y || first->axis == ANCHOR_AREA_INLINE || first->axis == ANCHOR_AREA_SELF_INLINE ||
	    (first->axis == ANCHOR_AREA_CENTER && (second->axis == ANCHOR_AREA_X || second->axis == ANCHOR_AREA_BLOCK ||
	    second->axis == ANCHOR_AREA_SELF_BLOCK))) {
		swap = first;
		first = second;
		second = swap;
	}
	a = first->name;
	b = second->name;
	if (strcmp(a, b) == 0)
		return anchor_area_append(out, a);
	if (anchor_area_append(out, a) != 0 || anchor_area_append(out, " ") != 0)
		return ENOMEM;
	return anchor_area_append(out, b);

both:
	/* The two as they are. */
	if (anchor_area_append(out, first->name) != 0 || anchor_area_append(out, " ") != 0)
		return ENOMEM;
	return anchor_area_append(out, second->name);
}

/*
 * Finds the regions of the 3x3 grid around the anchor a position-area
 * covers, across (x0 to x1) and down (y0 to y1), for a box of a writing
 * mode and direction (its containing block's taken to be the same).
 * Returns 0 for none.
 */
int
css_position_area_regions(
	int packed,
	int cb_mode,
	int cb_direction,
	int self_mode,
	int self_direction,
	int *x0,
	int *x1,
	int *y0,
	int *y1)
{
	const struct anchor_area_keyword *keys[2];
	const struct anchor_area_keyword *key;
	int count;
	int index;
	int axis;
	int first;
	int last;
	int flip;
	int across;
	int self;
	int writing_mode;
	int direction;
	int logical;

	/* The keywords (one alone stands for both axes when it names none). */
	if (packed < 0)
		return 0;
	keys[0] = &anchor_area_keywords[packed % 256];
	count = 1;
	if (packed / 256 != 0) {
		keys[1] = &anchor_area_keywords[packed / 256 - 1];
		count = 2;
	}
	*x0 = 0;
	*x1 = 2;
	*y0 = 0;
	*y1 = 2;

	/* Each keyword's axis: across or down, and whether it runs from the far side. */
	for (index = 0; index < count; index++) {
		key = keys[index];
		axis = key->axis;
		if (axis == ANCHOR_AREA_ALL)
			continue;
		if (axis == ANCHOR_AREA_GENERIC || axis == ANCHOR_AREA_SELF_GENERIC || axis == ANCHOR_AREA_CENTER) {
			if (count == 1) {
				/* Both axes. */
				css_position_area_regions(key - anchor_area_keywords + 256 * (int)(key - anchor_area_keywords + 1),
				    cb_mode, cb_direction, self_mode, self_direction, x0, x1, y0, y1);
				if (axis != ANCHOR_AREA_CENTER)
					return 1;
				*x0 = *x1 = *y0 = *y1 = 1;
				return 1;
			}
			if (axis == ANCHOR_AREA_CENTER) {
				/* The axis the other keyword leaves. */
				axis = keys[1 - index]->axis;
				if (axis == ANCHOR_AREA_X)
					axis = ANCHOR_AREA_Y;
				else if (axis == ANCHOR_AREA_Y)
					axis = ANCHOR_AREA_X;
				else if (axis == ANCHOR_AREA_BLOCK || axis == ANCHOR_AREA_SELF_BLOCK)
					axis = ANCHOR_AREA_INLINE;
				else if (axis == ANCHOR_AREA_INLINE || axis == ANCHOR_AREA_SELF_INLINE)
					axis = ANCHOR_AREA_BLOCK;
				else
					axis = index == 0 ? ANCHOR_AREA_BLOCK : ANCHOR_AREA_INLINE;
			} else {
				axis = index == 0 ? ANCHOR_AREA_BLOCK : ANCHOR_AREA_INLINE;
			}
		}
		if (axis == ANCHOR_AREA_SELF_BLOCK)
			axis = ANCHOR_AREA_BLOCK;
		if (axis == ANCHOR_AREA_SELF_INLINE)
			axis = ANCHOR_AREA_INLINE;

		/* The keywords with self use the box's own writing mode and direction, the others the containing block's. */
		self = strstr(key->name, "self") != NULL;
		writing_mode = self ? self_mode : cb_mode;
		direction = self ? self_direction : cb_direction;

		/* sideways-lr (the mode 3) is vertical-lr with its inline axis the other way up. */
		if (writing_mode == 3) {
			writing_mode = CSS_WRITING_VERTICAL_LR;
			direction = direction == CSS_DIRECTION_RTL ? CSS_DIRECTION_LTR : CSS_DIRECTION_RTL;
		}

		/* The physical axis and its direction (left, right, top and bottom do not turn with the mode). */
		logical = strstr(key->name, "start") != NULL || strstr(key->name, "end") != NULL;
		flip = 0;
		across = axis == ANCHOR_AREA_X;
		if (axis == ANCHOR_AREA_X && logical) {
			/* The x axis is the inline axis of a horizontal mode, the block axis of a vertical one. */
			flip = writing_mode == CSS_WRITING_HORIZONTAL_TB ? direction == CSS_DIRECTION_RTL :
			    writing_mode == CSS_WRITING_VERTICAL_RL;
		}
		if (axis == ANCHOR_AREA_Y && logical) {
			/* The y axis is the inline axis of a vertical mode. */
			flip = writing_mode != CSS_WRITING_HORIZONTAL_TB && direction == CSS_DIRECTION_RTL;
		}
		if (axis == ANCHOR_AREA_BLOCK) {
			across = writing_mode != CSS_WRITING_HORIZONTAL_TB;
			flip = writing_mode == CSS_WRITING_VERTICAL_RL;
		}
		if (axis == ANCHOR_AREA_INLINE) {
			across = writing_mode == CSS_WRITING_HORIZONTAL_TB;
			flip = direction == CSS_DIRECTION_RTL;
		}
		first = key->first;
		last = key->last;
		if (flip) {
			first = 2 - key->last;
			last = 2 - key->first;
		}
		if (across) {
			*x0 = first;
			*x1 = last;
		} else {
			*y0 = first;
			*y1 = last;
		}
	}

	/* Succeeded: the regions are known. */
	return 1;
}

/* Tells whether two keywords can make a position-area together. */
static int
anchor_area_pair(
	int first,
	int second)
{
	int a;
	int b;

	/* center and span-all go with any keyword. */
	a = anchor_area_keywords[first].axis;
	b = anchor_area_keywords[second].axis;
	if (a == ANCHOR_AREA_CENTER || a == ANCHOR_AREA_ALL || b == ANCHOR_AREA_CENTER || b == ANCHOR_AREA_ALL)
		return 1;

	/* Otherwise the two axes of one kind. */
	if ((a == ANCHOR_AREA_X && b == ANCHOR_AREA_Y) || (a == ANCHOR_AREA_Y && b == ANCHOR_AREA_X))
		return 1;
	if ((a == ANCHOR_AREA_BLOCK && b == ANCHOR_AREA_INLINE) || (a == ANCHOR_AREA_INLINE && b == ANCHOR_AREA_BLOCK))
		return 1;
	if ((a == ANCHOR_AREA_SELF_BLOCK && b == ANCHOR_AREA_SELF_INLINE) || (a == ANCHOR_AREA_SELF_INLINE && b == ANCHOR_AREA_SELF_BLOCK))
		return 1;
	return (a == ANCHOR_AREA_GENERIC && b == ANCHOR_AREA_GENERIC) ||
	    (a == ANCHOR_AREA_SELF_GENERIC && b == ANCHOR_AREA_SELF_GENERIC);
}

/* Appends ASCII characters. */
static int
anchor_area_append(
	struct wb_units *out,
	const char *ascii)
{
	uint16_t unit;
	size_t index;
	int error;

	/* Each character. */
	for (index = 0; ascii[index] != '\0'; index++) {
		unit = (uint16_t)(unsigned char)ascii[index];
		error = wb_units_append(out, &unit, 1);
		if (error != 0)
			return error;
	}
	return 0;
}

/* The try-tactics of position-try-fallbacks, by their ids. */
static const char *const anchor_tactics[CSS_TRY_TACTICS] = {
	"flip-block", "flip-inline", "flip-start", "flip-x", "flip-y"
};

/* The keywords of position-try-order, by their values. */
static const char *const anchor_try_orders[5] = {
	"normal", "most-width", "most-height", "most-block-size", "most-inline-size"
};

/* The keywords of position-visibility, by their bits. */
static const char *const anchor_visibilities[3] = {
	"anchors-valid", "anchors-visible", "no-overflow"
};

static int anchor_try_entry(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_try_entry *entry);

/*
 * Parses position-try-fallbacks: none, or entries a comma apart, each a
 * position-area, or a name of a @position-try rule and try-tactics (in
 * either order), into a list in the parse's arena (NULL for none).
 */
int
css_try_fallbacks_parse(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	const struct css_try_list **list)
{
	struct css_try_list *made;
	size_t start;
	size_t index;
	int error;

	/* none alone. */
	while (count > 0 && tokens[count - 1U].type == CSS_TOKEN_WHITESPACE)
		count--;
	start = 0;
	while (start < count && tokens[start].type == CSS_TOKEN_WHITESPACE)
		start++;
	if (start + 1U == count && css_ident_equal(&tokens[start], "none")) {
		*list = NULL;
		return 0;
	}

	/* The entries. */
	made = wb_arena_alloc(parse->arena, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	memset(made, 0, sizeof(*made));
	for (index = start; index <= count; index++) {
		if (index < count && tokens[index].type != CSS_TOKEN_COMMA)
			continue;
		if (made->count == CSS_TRY_ENTRIES)
			return EINVAL;
		error = anchor_try_entry(parse, tokens + start, index - start, &made->entries[made->count]);
		if (error != 0)
			return error;
		made->count++;
		start = index + 1U;
	}

	/* Succeeded: the list is parsed. */
	*list = made;
	return 0;
}

/* Parses one entry of position-try-fallbacks. */
static int
anchor_try_entry(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_try_entry *entry)
{
	size_t index;
	int tactic;
	int other;
	int area;
	int name_after;
	int error;

	/* A position-area. */
	name_after = 0;
	memset(entry, 0, sizeof(*entry));
	entry->area = -2;
	error = css_position_area_parse(tokens, count, &area);
	if (error == 0 && area >= 0) {
		entry->area = area;
		return 0;
	}

	/* Otherwise a name and tactics (each once, side by side, with the name before or after them). */
	for (index = 0; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE)
			continue;
		if (anchor_is_dashed(&tokens[index]) && entry->name == NULL) {
			if (entry->tactic_count > 0)
				name_after = 1;
			entry->name = css_atom_from_units(parse->heap, tokens[index].text, tokens[index].length);
			if (entry->name == NULL)
				return ENOMEM;
			continue;
		}
		for (tactic = 0; tactic < CSS_TRY_TACTICS; tactic++) {
			if (css_ident_equal(&tokens[index], anchor_tactics[tactic]))
				break;
		}
		if (tactic == CSS_TRY_TACTICS || entry->tactic_count == CSS_TRY_TACTICS || name_after)
			return EINVAL;
		for (other = 0; other < entry->tactic_count; other++) {
			if (entry->tactics[other] == tactic)
				return EINVAL;
		}
		entry->tactics[entry->tactic_count++] = tactic;
	}
	if (entry->name == NULL && entry->tactic_count == 0)
		return EINVAL;

	/* Succeeded: the entry is parsed. */
	return 0;
}

/* Writes position-try-fallbacks (NULL is none). */
int
css_try_fallbacks_serialize(
	const struct css_try_list *list,
	struct wb_units *out)
{
	const struct css_try_entry *entry;
	int index;
	int tactic;
	int error;

	/* none. */
	if (list == NULL || list->count == 0)
		return anchor_area_append(out, "none");

	/* Each entry: its area, or its name then its tactics. */
	for (index = 0; index < list->count; index++) {
		entry = &list->entries[index];
		if (index > 0 && anchor_area_append(out, ", ") != 0)
			return ENOMEM;
		if (entry->area >= 0) {
			error = css_position_area_serialize(entry->area, out);
			if (error != 0)
				return error;
			continue;
		}
		if (entry->name != NULL) {
			error = css_serialize_ident(entry->name, out);
			if (error != 0)
				return error;
		}
		for (tactic = 0; tactic < entry->tactic_count; tactic++) {
			if ((entry->name != NULL || tactic > 0) && anchor_area_append(out, " ") != 0)
				return ENOMEM;
			if (anchor_area_append(out, anchor_tactics[entry->tactics[tactic]]) != 0)
				return ENOMEM;
		}
	}
	return 0;
}

/* Parses position-try-order's keyword. */
int
css_try_order_parse(
	const struct css_token *tokens,
	size_t count,
	int *order)
{
	size_t index;
	int found;

	/* One word. */
	found = -1;
	for (index = 0; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE)
			continue;
		if (found >= 0 || tokens[index].type != CSS_TOKEN_IDENT)
			return EINVAL;
		for (found = 0; found < 5; found++) {
			if (css_ident_equal(&tokens[index], anchor_try_orders[found]))
				break;
		}
		if (found == 5)
			return EINVAL;
	}
	if (found < 0)
		return EINVAL;
	*order = found;
	return 0;
}

/* Writes position-try-order. */
int
css_try_order_serialize(
	int order,
	struct wb_units *out)
{
	/* The keyword. */
	if (order < 0 || order > 4)
		order = 0;
	return anchor_area_append(out, anchor_try_orders[order]);
}

/*
 * Parses position-visibility: always (0), or each of anchors-valid (1),
 * anchors-visible (2) and no-overflow (4) once.
 */
int
css_position_visibility_parse(
	const struct css_token *tokens,
	size_t count,
	int *bits)
{
	size_t index;
	int seen;
	int words;
	int bit;

	/* The words. */
	seen = 0;
	words = 0;
	for (index = 0; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE)
			continue;
		if (tokens[index].type != CSS_TOKEN_IDENT)
			return EINVAL;
		words++;
		if (css_ident_equal(&tokens[index], "always")) {
			if (words != 1)
				return EINVAL;
			seen = -1;
			continue;
		}
		if (seen < 0)
			return EINVAL;
		for (bit = 0; bit < 3; bit++) {
			if (css_ident_equal(&tokens[index], anchor_visibilities[bit]))
				break;
		}
		if (bit == 3 || (seen & (1 << bit)) != 0)
			return EINVAL;
		seen |= 1 << bit;
	}
	if (words == 0)
		return EINVAL;
	*bits = seen < 0 ? 0 : seen;
	return 0;
}

/* Writes position-visibility. */
int
css_position_visibility_serialize(
	int bits,
	struct wb_units *out)
{
	int bit;
	int written;

	/* always, or the keywords in order. */
	if (bits == 0)
		return anchor_area_append(out, "always");
	written = 0;
	for (bit = 0; bit < 3; bit++) {
		if ((bits & (1 << bit)) == 0)
			continue;
		if (written++ > 0 && anchor_area_append(out, " ") != 0)
			return ENOMEM;
		if (anchor_area_append(out, anchor_visibilities[bit]) != 0)
			return ENOMEM;
	}
	return 0;
}

/* Tells whether units hold the ASCII text at an index, ignoring case. */
static int
anchor_units_match(
	const struct wb_units *units,
	size_t at,
	const char *text)
{
	size_t index;
	uint16_t unit;

	for (index = 0; text[index] != '\0'; index++) {
		if (at + index >= units->length)
			return 0;
		unit = units->data[at + index];
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit + ('a' - 'A'));
		if (unit != (uint16_t)text[index])
			return 0;
	}
	return 1;
}

/* Tells whether a unit can be part of an identifier. */
static int
anchor_units_ident(
	uint16_t unit)
{
	return (unit >= 'a' && unit <= 'z') || (unit >= 'A' && unit <= 'Z') || (unit >= '0' && unit <= '9') ||
	    unit == '-' || unit == '_' || unit >= 0x80U;
}

/* Finds the end of the word at a place in units (a space at parenthesis depth 0 ends it, or the limit). */
static size_t
anchor_units_word(
	const struct wb_units *source,
	size_t at,
	size_t limit)
{
	int depth;

	depth = 0;
	while (at < limit) {
		if (source->data[at] == '(')
			depth++;
		else if (source->data[at] == ')')
			depth--;
		else if (source->data[at] == ' ' && depth == 0)
			break;
		at++;
	}
	return at;
}

/* Finds the parenthesis that closes the one at a place (SIZE_MAX when there is none). */
static size_t
anchor_units_close(
	const struct wb_units *source,
	size_t open)
{
	size_t at;
	int depth;

	depth = 0;
	for (at = open; at < source->length; at++) {
		if (source->data[at] == '(')
			depth++;
		else if (source->data[at] == ')' && --depth == 0)
			return at;
	}
	return (size_t)-1;
}

/* The names of min() (0), max() (1) and clamp() (2) as they are written. */
static const char *const anchor_math_names[] = { "min(", "max(", "clamp(" };

/* Tells which of min() (0), max() (1) and clamp() (2) opens at a place (-1 when none), and where its parenthesis is. */
static int
anchor_units_math(
	const struct wb_units *source,
	size_t at,
	size_t *open)
{
	size_t which;

	for (which = 0; which < sizeof(anchor_math_names) / sizeof(anchor_math_names[0]); which++) {
		if (anchor_units_match(source, at, anchor_math_names[which])) {
			*open = at + strlen(anchor_math_names[which]) - 1U;
			return (int)which;
		}
	}
	return -1;
}

/* Tells whether a range is one anchor() or anchor-size() call. */
static int
anchor_units_call(
	const struct wb_units *source,
	size_t start,
	size_t end)
{
	size_t open;

	if (anchor_units_match(source, start, "anchor-size("))
		open = start + 11U;
	else if (anchor_units_match(source, start, "anchor("))
		open = start + 6U;
	else
		return 0;
	return anchor_units_close(source, open) == end - 1U;
}

/* The most terms a sum is collected into, and how deep its parentheses are followed. */
#define ANCHOR_SUM_TERMS 32
#define ANCHOR_SUM_DEPTH 4

/* A term of a sum while its calculation is put in order. */
struct anchor_term {
	int numeric;		/* 1: a number with a unit, 0: an anchor function or a product written as it is */
	double value;
	char unit[8];		/* "" is a number, "%" a percentage, else a lowercase unit (a unit with a fixed ratio to another is that one, as px) */
	int negative;		/* the sign of an anchor function or a product */
	size_t start;		/* the source range of an anchor function, min(), max() or clamp() */
	size_t end;
	int product;		/* 1: coef times the source range [inner_start, inner_end) */
	double coef;
	size_t inner_start;
	size_t inner_end;
	int inner_sum;		/* the product's factor is a parenthesized sum */
};

static int anchor_append_text(struct wb_units *out, const char *text);
static int anchor_append_number(struct wb_units *out, double value);
static int anchor_number_unit(const struct wb_units *source, size_t start, size_t end, double *value, char *unit);
static int anchor_has_function(const struct wb_units *source, size_t start, size_t end);
static int anchor_units_wrapped(const struct wb_units *source, size_t start, size_t end, size_t *inner_start, size_t *inner_end);
static int anchor_term_before(const struct anchor_term *first, const struct anchor_term *second);
static int anchor_sum_collect(const struct wb_units *source, size_t start, size_t end, int negate, struct anchor_term *terms, size_t *count, int depth);
static int anchor_sum_term(const struct wb_units *source, size_t start, size_t end, int negate, struct anchor_term *terms, size_t *count, int depth);
static int anchor_sum_product(const struct wb_units *source, size_t start, size_t end, int negate, struct anchor_term *term, int depth);
static int anchor_term_add(struct anchor_term *terms, size_t *count, double value, const char *unit);
static int anchor_product_split(const struct wb_units *source, size_t start, size_t end, double *number, size_t *factor_start, size_t *factor_end);
static int anchor_sum_scaled(const struct wb_units *source, size_t start, size_t end, int negate, struct anchor_term *terms, size_t *count, int depth, int *matched);
static int anchor_sum_write(const struct wb_units *source, const struct anchor_term *terms, size_t count, struct wb_units *out);
static int anchor_function_write(const struct wb_units *source, size_t start, size_t end, struct wb_units *out, struct anchor_term *single);
static int anchor_sum_rewrite(const struct wb_units *source, size_t start, size_t end, struct wb_units *out, int *found, struct anchor_term *single);
static int anchor_space_operators(const struct wb_units *source, size_t start, size_t end, struct wb_units *out);
static int anchor_math_all(const struct wb_units *source, struct wb_units *out, int *handled);
static int anchor_math_canonical(const struct wb_units *source, struct wb_units *out, int *handled);
static int anchor_fold_constants(const struct wb_units *source, struct wb_units *out, int *changed);
static int anchor_math_piece(const struct wb_units *source, struct wb_units *out, int *changed);

/*
 * Writes the form of a math function as style values are written; handled is
 * 0 when the value is as it was.
 */
int
css_math_canonical(
	const struct wb_units *source,
	struct wb_units *out,
	int *handled)
{
	int error;

	/* The same writing as a value's calc(). */
	error = anchor_math_piece(source, out, handled);
	if (error != 0)
		return error;

	/* Succeeded: handled tells whether it was written. */
	return 0;
}

/* Appends ASCII text. */
static int
anchor_append_text(
	struct wb_units *out,
	const char *text)
{
	size_t index;
	int error;

	error = 0;
	for (index = 0; error == 0 && text[index] != '\0'; index++)
		error = wb_units_append_code_point(out, (uint32_t)(unsigned char)text[index]);
	return error;
}

/* Appends a number with the six digits a value is written with. */
static int
anchor_append_number(
	struct wb_units *out,
	double value)
{
	char text[32];

	snprintf(text, sizeof(text), "%.6g", value);
	if (strcmp(text, "-0") == 0)
		strcpy(text, "0");
	return anchor_append_text(out, text);
}

/*
 * Reads a number and its unit (a percentage, letters, or none) from a
 * range.  A unit that has a fixed ratio to another (inches to pixels,
 * turns to degrees, milliseconds to seconds, and so on) is made that
 * one.  Returns 0 when the range is something else.
 */
static int
anchor_number_unit(
	const struct wb_units *source,
	size_t start,
	size_t end,
	double *value,
	char *unit)
{
	static const struct {
		const char *name;
		double factor;
		const char *canonical;
	} canonical_units[] = {
		{ "in", 96.0, "px" }, { "cm", 96.0 / 2.54, "px" }, { "mm", 96.0 / 25.4, "px" }, { "q", 96.0 / 101.6, "px" },
		{ "pt", 4.0 / 3.0, "px" }, { "pc", 16.0, "px" }, { "rad", 57.29577951308232, "deg" }, { "grad", 0.9, "deg" },
		{ "turn", 360.0, "deg" }, { "ms", 0.001, "s" }, { "khz", 1000.0, "hz" }, { "dpi", 1.0 / 96.0, "dppx" },
		{ "dpcm", 2.54 / 96.0, "dppx" }, { "x", 1.0, "dppx" }
	};
	char text[32];
	size_t at;
	size_t used;
	size_t probe;
	size_t index;
	int digits;

	/* The number: a sign, digits, a fraction and an exponent. */
	at = start;
	used = 0;
	digits = 0;
	if (at < end && (source->data[at] == '+' || source->data[at] == '-'))
		text[used++] = (char)source->data[at++];
	while (at < end && source->data[at] >= '0' && source->data[at] <= '9' && used < sizeof(text) - 1U)
		text[used++] = (char)source->data[at++], digits++;
	if (at < end && source->data[at] == '.' && used < sizeof(text) - 1U) {
		text[used++] = '.';
		at++;
		while (at < end && source->data[at] >= '0' && source->data[at] <= '9' && used < sizeof(text) - 1U)
			text[used++] = (char)source->data[at++], digits++;
	}
	if (digits == 0 || used >= sizeof(text) - 1U)
		return 0;
	if (at < end && (source->data[at] == 'e' || source->data[at] == 'E')) {
		probe = at + 1U;
		if (probe < end && (source->data[probe] == '+' || source->data[probe] == '-'))
			probe++;
		if (probe < end && source->data[probe] >= '0' && source->data[probe] <= '9') {
			while (at < probe && used < sizeof(text) - 1U)
				text[used++] = (char)source->data[at++];
			while (at < end && source->data[at] >= '0' && source->data[at] <= '9' && used < sizeof(text) - 1U)
				text[used++] = (char)source->data[at++];
		}
	}
	text[used] = '\0';
	*value = strtod(text, NULL);

	/* The unit. */
	memset(unit, 0, 8U);
	if (end - at == 1U && source->data[at] == '%') {
		unit[0] = '%';
		return 1;
	}
	if (end - at > 7U)
		return 0;
	for (index = 0; at + index < end; index++) {
		uint16_t letter;

		letter = source->data[at + index];
		if (letter >= 'A' && letter <= 'Z')
			letter = (uint16_t)(letter + ('a' - 'A'));
		if (letter < 'a' || letter > 'z')
			return 0;
		unit[index] = (char)letter;
	}
	for (index = 0; index < sizeof(canonical_units) / sizeof(canonical_units[0]); index++) {
		if (strcmp(unit, canonical_units[index].name) == 0) {
			*value *= canonical_units[index].factor;
			strcpy(unit, canonical_units[index].canonical);
			break;
		}
	}
	return 1;
}

/* Tells whether a range holds an anchor() or anchor-size() call. */
static int
anchor_has_function(
	const struct wb_units *source,
	size_t start,
	size_t end)
{
	size_t index;

	for (index = start; index < end; index++) {
		if (index > start && anchor_units_ident(source->data[index - 1U]))
			continue;
		if (anchor_units_match(source, index, "anchor(") || anchor_units_match(source, index, "anchor-size("))
			return 1;
	}
	return 0;
}

/* Tells whether a range is one parenthesis or calc() and gives what is inside. */
static int
anchor_units_wrapped(
	const struct wb_units *source,
	size_t start,
	size_t end,
	size_t *inner_start,
	size_t *inner_end)
{
	size_t open;

	if (end <= start + 2U || source->data[end - 1U] != ')')
		return 0;
	if (source->data[start] == '(')
		open = start;
	else if (end > start + 6U && anchor_units_match(source, start, "calc("))
		open = start + 4U;
	else
		return 0;
	if (anchor_units_close(source, open) != end - 1U)
		return 0;
	*inner_start = open + 1U;
	*inner_end = end - 1U;
	return 1;
}

/*
 * Collects the terms of a sum (a range split at the " + " and " - " that
 * are not inside parentheses).  Parenthesized sums and calc() are made
 * flat.  Returns EINVAL for a form that is not handled.
 */
static int
anchor_sum_collect(
	const struct wb_units *source,
	size_t start,
	size_t end,
	int negate,
	struct anchor_term *terms,
	size_t *count,
	int depth)
{
	size_t term_start;
	size_t term_end;
	int sign;
	int level;
	int error;

	if (depth > ANCHOR_SUM_DEPTH)
		return EINVAL;
	term_start = start;
	sign = negate;
	for (;;) {
		term_end = term_start;
		level = 0;
		while (term_end < end) {
			if (source->data[term_end] == '(')
				level++;
			else if (source->data[term_end] == ')')
				level--;
			else if (level == 0 && source->data[term_end] == ' ' && term_end + 2U < end &&
			    (source->data[term_end + 1U] == '+' || source->data[term_end + 1U] == '-') && source->data[term_end + 2U] == ' ')
				break;
			term_end++;
		}
		error = anchor_sum_term(source, term_start, term_end, sign, terms, count, depth);
		if (error != 0)
			return error;
		if (term_end >= end)
			return 0;
		sign = negate ^ (source->data[term_end + 1U] == '-');
		term_start = term_end + 3U;
	}
}

/* Collects one term of a sum. */
static int
anchor_sum_term(
	const struct wb_units *source,
	size_t start,
	size_t end,
	int negate,
	struct anchor_term *terms,
	size_t *count,
	int depth)
{
	struct anchor_term *term;
	struct anchor_term single;
	struct wb_units text;
	size_t inner_start;
	size_t inner_end;
	size_t index;
	double value;
	char unit[8];
	int level;
	int matched;
	int error;

	if (end <= start)
		return EINVAL;

	/* A parenthesis or calc(): its terms are the terms of this sum. */
	if (anchor_units_wrapped(source, start, end, &inner_start, &inner_end))
		return anchor_sum_collect(source, inner_start, inner_end, negate, terms, count, depth + 1);

	/* A number with a unit is added to the term of the same unit. */
	if (anchor_number_unit(source, start, end, &value, unit))
		return anchor_term_add(terms, count, negate ? -value : value, unit);

	/* A product or quotient. */
	level = 0;
	for (index = start; index + 2U < end; index++) {
		if (source->data[index] == '(')
			level++;
		else if (source->data[index] == ')')
			level--;
		else if (level == 0 && source->data[index] == ' ' && (source->data[index + 1U] == '*' || source->data[index + 1U] == '/') &&
		    source->data[index + 2U] == ' ') {
			error = anchor_sum_scaled(source, start, end, negate, terms, count, depth, &matched);
			if (matched)
				return error;
			if (*count >= ANCHOR_SUM_TERMS)
				return EINVAL;
			term = &terms[*count];
			memset(term, 0, sizeof(*term));
			if (anchor_sum_product(source, start, end, negate, term, depth) != 0)
				return EINVAL;
			(*count)++;
			return 0;
		}
	}

	/* min(), max() or clamp() of one number is that number. */
	if (anchor_units_math(source, start, &index) >= 0 && anchor_units_close(source, index) == end - 1U) {
		wb_units_init(&text);
		error = anchor_function_write(source, start, end, &text, &single);
		wb_units_release(&text);
		if (error != 0)
			return error;
		if (single.numeric)
			return anchor_term_add(terms, count, negate ? -single.value : single.value, single.unit);
	} else if (!anchor_units_call(source, start, end))
		return EINVAL;

	/* An anchor function, min(), max() or clamp() is written as it is. */
	if (*count >= ANCHOR_SUM_TERMS)
		return EINVAL;
	term = &terms[(*count)++];
	memset(term, 0, sizeof(*term));
	term->negative = negate;
	term->start = start;
	term->end = end;
	return 0;
}

/* Adds a number with a unit to the term of the same unit, or as a new term. */
static int
anchor_term_add(
	struct anchor_term *terms,
	size_t *count,
	double value,
	const char *unit)
{
	struct anchor_term *term;
	size_t index;

	for (index = 0; index < *count; index++) {
		if (terms[index].numeric && strcmp(terms[index].unit, unit) == 0) {
			terms[index].value += value;
			return 0;
		}
	}
	if (*count >= ANCHOR_SUM_TERMS)
		return EINVAL;
	term = &terms[(*count)++];
	memset(term, 0, sizeof(*term));
	term->numeric = 1;
	term->value = value;
	memcpy(term->unit, unit, sizeof(term->unit));
	return 0;
}

/*
 * Splits a term into its factors at the " * " and " / " that are not inside
 * parentheses: the number the plain ones make (one divided by counts as its
 * inverse) and the range of the only other one.  When all are plain the
 * first is that one.  EINVAL for any other form.
 */
static int
anchor_product_split(
	const struct wb_units *source,
	size_t start,
	size_t end,
	double *number,
	size_t *factor_start,
	size_t *factor_end)
{
	size_t at;
	size_t stop;
	double leading;
	double value;
	char unit[8];
	int found;
	int plain;
	int divide;
	int level;

	/* Each factor in turn. */
	leading = 1.0;
	*number = 1.0;
	*factor_start = start;
	found = 0;
	divide = 0;
	for (at = start; at < end; at = stop + 3U) {
		/* It goes to the next operator at depth 0. */
		level = 0;
		for (stop = at; stop < end; stop++) {
			if (source->data[stop] == '(')
				level++;
			else if (source->data[stop] == ')')
				level--;
			else if (level == 0 && source->data[stop] == ' ' && stop + 2U < end &&
			    (source->data[stop + 1U] == '*' || source->data[stop + 1U] == '/') && source->data[stop + 2U] == ' ')
				break;
		}

		/* The first one is the other factor until another that is not plain is found. */
		if (at == start)
			*factor_end = stop;
		plain = anchor_number_unit(source, at, stop, &value, unit) && unit[0] == '\0';
		if (!plain) {
			if (found || divide)
				return EINVAL;
			found = 1;
			*factor_start = at;
			*factor_end = stop;
		} else if (at == start) {
			leading = value;
		} else if (divide) {
			if (value == 0.0)
				return EINVAL;
			*number /= value;
		} else {
			*number *= value;
		}

		/* The operator after it. */
		if (stop < end)
			divide = source->data[stop + 1U] == '/';
	}

	/* A leading number counts with the others. */
	if (found)
		*number *= leading;
	return 0;
}

/*
 * Collects a term that is a number times, or divided into, numbers with
 * units (one, or a parenthesized sum of them): each is multiplied and added
 * to the term of its unit.  *matched is 0 when the term is another form
 * (nothing is collected, and it is left to be read as a product), else 1
 * and the result is that of collecting it.
 */
static int
anchor_sum_scaled(
	const struct wb_units *source,
	size_t start,
	size_t end,
	int negate,
	struct anchor_term *terms,
	size_t *count,
	int depth,
	int *matched)
{
	struct anchor_term inner[ANCHOR_SUM_TERMS];
	size_t inner_count;
	size_t factor_start;
	size_t factor_end;
	size_t inner_start;
	size_t inner_end;
	size_t index;
	double number;
	int error;

	*matched = 0;

	/* The number its other factors make, and the one that is no plain number. */
	error = anchor_product_split(source, start, end, &number, &factor_start, &factor_end);
	if (error != 0)
		return error;
	if (negate)
		number = -number;

	/* The other side holds numbers with units alone. */
	if (anchor_has_function(source, factor_start, factor_end))
		return EINVAL;
	inner_count = 0;
	if (anchor_units_wrapped(source, factor_start, factor_end, &inner_start, &inner_end))
		error = anchor_sum_collect(source, inner_start, inner_end, 0, inner, &inner_count, depth + 1);
	else
		error = anchor_sum_term(source, factor_start, factor_end, 0, inner, &inner_count, depth + 1);
	if (error != 0)
		return error;
	for (index = 0; index < inner_count; index++) {
		if (!inner[index].numeric)
			return EINVAL;
	}

	/* The form is this one: a failure from here on fails the whole sum. */
	*matched = 1;
	for (index = 0; index < inner_count; index++) {
		error = anchor_term_add(terms, count, inner[index].value * number, inner[index].unit);
		if (error != 0)
			return error;
	}
	return 0;
}

/* Reads a term that is a number times, or divided into, an anchor function, min(), max(), clamp() or a parenthesized sum. */
static int
anchor_sum_product(
	const struct wb_units *source,
	size_t start,
	size_t end,
	int negate,
	struct anchor_term *term,
	int depth)
{
	struct anchor_term inner[ANCHOR_SUM_TERMS];
	size_t inner_count;
	size_t factor_start;
	size_t factor_end;
	size_t inner_start;
	size_t inner_end;
	double value;
	int error;

	/* The number its other factors make, and the one that is no plain number. */
	error = anchor_product_split(source, start, end, &value, &factor_start, &factor_end);
	if (error != 0)
		return error;

	/* The factor, flattening nested scalar multipliers such as 2 * (0.2 * min(...)). */
	if (anchor_units_call(source, factor_start, factor_end) ||
	    (anchor_units_math(source, factor_start, &inner_start) >= 0 && anchor_units_close(source, inner_start) == factor_end - 1U)) {
		term->inner_sum = 0;
	} else if (anchor_units_wrapped(source, factor_start, factor_end, &inner_start, &inner_end)) {
		inner_count = 0;
		if (anchor_sum_collect(source, inner_start, inner_end, 0, inner, &inner_count, depth + 1) != 0)
			return EINVAL;
		if (inner_count == 1U && inner[0].product) {
			value *= inner[0].coef;
			negate ^= inner[0].negative;
			factor_start = inner[0].inner_start;
			factor_end = inner[0].inner_end;
			term->inner_sum = inner[0].inner_sum;
		} else {
			factor_start = inner_start;
			factor_end = inner_end;
			term->inner_sum = 1;
		}
	} else {
		return EINVAL;
	}
	term->product = 1;
	term->negative = negate;
	term->coef = value;
	term->inner_start = factor_start;
	term->inner_end = factor_end;
	return 0;
}

/* Tells whether the first of two numeric terms is written before the second (a number, a percentage, then the units in order). */
static int
anchor_term_before(
	const struct anchor_term *first,
	const struct anchor_term *second)
{
	int first_rank;
	int second_rank;

	first_rank = first->unit[0] == '\0' ? 0 : first->unit[0] == '%' ? 1 : 2;
	second_rank = second->unit[0] == '\0' ? 0 : second->unit[0] == '%' ? 1 : 2;
	if (first_rank != second_rank)
		return first_rank < second_rank;
	return strcmp(first->unit, second->unit) < 0;
}

/* Writes collected terms: the numbers with units in order, then the anchor functions and products in the order they were written. */
static int
anchor_sum_write(
	const struct wb_units *source,
	const struct anchor_term *terms,
	size_t count,
	struct wb_units *out)
{
	struct anchor_term inner[ANCHOR_SUM_TERMS];
	unsigned char done[ANCHOR_SUM_TERMS];
	size_t written;
	size_t pick;
	size_t index;
	size_t inner_count;
	int first;
	int error;
	int alone;

	memset(done, 0, sizeof(done));
	first = 1;
	alone = count == 1U;
	error = 0;

	/* The numbers with units. */
	for (written = 0; error == 0 && written < count; written++) {
		pick = (size_t)-1;
		for (index = 0; index < count; index++) {
			if (terms[index].numeric && !done[index] && (pick == (size_t)-1 || anchor_term_before(&terms[index], &terms[pick])))
				pick = index;
		}
		if (pick == (size_t)-1)
			break;
		done[pick] = 1;
		if (!first)
			error = anchor_append_text(out, terms[pick].value < 0.0 ? " - " : " + ");
		if (error == 0)
			error = anchor_append_number(out, first || terms[pick].value >= 0.0 ? terms[pick].value : -terms[pick].value);
		if (error == 0)
			error = anchor_append_text(out, terms[pick].unit);
		first = 0;
	}

	/* The anchor functions and products. */
	for (index = 0; error == 0 && index < count; index++) {
		if (terms[index].numeric)
			continue;
		if (terms[index].product) {
			/* A product taken away keeps its factor's sign (calc(1px - (2 * a))). */
			if (!first)
				error = anchor_append_text(out, terms[index].negative ? " - " : " + ");
			if (error == 0 && !alone)
				error = anchor_append_text(out, "(");
			if (error == 0)
				error = anchor_append_number(out, first && terms[index].negative ? -terms[index].coef : terms[index].coef);
			if (error == 0)
				error = anchor_append_text(out, " * ");
			inner_count = 0;
			if (error == 0 && terms[index].inner_sum &&
			    anchor_sum_collect(source, terms[index].inner_start, terms[index].inner_end, 0, inner, &inner_count, 0) != 0)
				return EINVAL;

			/* A parenthesized sum, or one function alone without its parenthesis. */
			if (error == 0 && terms[index].inner_sum && (inner_count != 1U || inner[0].numeric || inner[0].product)) {
				error = anchor_append_text(out, "(");
				if (error == 0)
					error = anchor_sum_write(source, inner, inner_count, out);
				if (error == 0)
					error = anchor_append_text(out, ")");
			} else if (error == 0 && terms[index].inner_sum)
				error = anchor_function_write(source, inner[0].start, inner[0].end, out, NULL);
			else if (error == 0)
				error = anchor_function_write(source, terms[index].inner_start, terms[index].inner_end, out, NULL);
			if (error == 0 && !alone)
				error = anchor_append_text(out, ")");
		} else {
			if (first && terms[index].negative)
				return EINVAL;
			if (!first)
				error = anchor_append_text(out, terms[index].negative ? " - " : " + ");
			if (error == 0)
				error = anchor_function_write(source, terms[index].start, terms[index].end, out, NULL);
		}
		first = 0;
	}
	return error;
}

/*
 * Writes a function of a sum: min(), max() and clamp() as
 * anchor_math_canonical writes them (as they are when they nest deeper
 * than a sum is followed), another as it is.  When one is a number alone,
 * that number is also stored in *single (numeric 0 otherwise; single may
 * be NULL).
 */
static int
anchor_function_write(
	const struct wb_units *source,
	size_t start,
	size_t end,
	struct wb_units *out,
	struct anchor_term *single)
{
	struct wb_units text;
	struct wb_units written;
	size_t index;
	int level;
	int deepest;
	int handled;
	int error;

	if (single != NULL)
		single->numeric = 0;
	level = 0;
	deepest = 0;
	for (index = start; index < end; index++) {
		level += source->data[index] == '(' ? 1 : source->data[index] == ')' ? -1 : 0;
		deepest = level > deepest ? level : deepest;
	}
	if (deepest > ANCHOR_SUM_DEPTH || anchor_units_math(source, start, &index) < 0)
		return wb_units_append(out, source->data + start, end - start);
	wb_units_init(&text);
	wb_units_init(&written);
	handled = 0;
	error = wb_units_append(&text, source->data + start, end - start);
	if (error == 0)
		error = anchor_math_canonical(&text, &written, &handled);
	if (error == 0 && !handled)
		error = wb_units_append(&written, text.data, text.length);

	/* One number is written by anchor_math_canonical as calc() of it. */
	if (error == 0 && single != NULL && anchor_units_match(&written, 0, "calc(") &&
	    anchor_number_unit(&written, 5U, written.length - 1U, &single->value, single->unit))
		single->numeric = 1;
	if (error == 0)
		error = wb_units_append(out, written.data, written.length);
	wb_units_release(&written);
	wb_units_release(&text);
	return error;
}

/*
 * Writes a sum in order (found 1) from a range: the numbers with units added
 * and put first, then the anchor functions.  found is 0, with nothing
 * written, when the range has a form that is not handled.  When the sum is
 * one number with a unit alone, it is also stored in *single (numeric 0
 * otherwise; single may be NULL).
 */
static int
anchor_sum_rewrite(
	const struct wb_units *source,
	size_t start,
	size_t end,
	struct wb_units *out,
	int *found,
	struct anchor_term *single)
{
	struct anchor_term terms[ANCHOR_SUM_TERMS];
	struct wb_units spaced;
	struct wb_units written;
	size_t count;
	int error;

	*found = 0;
	count = 0;
	if (single != NULL)
		single->numeric = 0;
	/* The products and quotients are read with spaces around their operators. */
	wb_units_init(&spaced);
	error = anchor_space_operators(source, start, end, &spaced);
	if (error != 0 || anchor_sum_collect(&spaced, 0, spaced.length, 0, terms, &count, 0) != 0 || count == 0) {
		wb_units_release(&spaced);
		return error;
	}
	if (single != NULL && count == 1U && terms[0].numeric)
		*single = terms[0];
	wb_units_init(&written);
	error = anchor_sum_write(&spaced, terms, count, &written);
	if (error == 0)
		error = wb_units_append(out, written.data, written.length);
	wb_units_release(&written);
	wb_units_release(&spaced);
	if (error == EINVAL)
		return 0;
	*found = error == 0;
	return error;
}

/*
 * Copies a sum, giving each * and / the spaces around it that may be left
 * out; a text with a comment in it is copied as it is.
 */
static int
anchor_space_operators(
	const struct wb_units *source,
	size_t start,
	size_t end,
	struct wb_units *out)
{
	uint16_t space;
	uint16_t unit;
	size_t index;
	int operator;
	int error;

	/* A comment is left alone. */
	for (index = start; index + 1U < end; index++) {
		if (source->data[index] == '/' && source->data[index + 1U] == '*')
			return wb_units_append(out, source->data + start, end - start);
	}

	/* Unit by unit, a space put before and after an operator that has none. */
	space = ' ';
	error = 0;
	for (index = start; index < end && error == 0; index++) {
		unit = source->data[index];
		operator = unit == '*' || unit == '/';
		if (operator && out->length != 0 && out->data[out->length - 1U] != ' ')
			error = wb_units_append(out, &space, 1U);
		if (error == 0)
			error = wb_units_append(out, &unit, 1U);
		if (error == 0 && operator && index + 1U < end && source->data[index + 1U] != ' ')
			error = wb_units_append(out, &space, 1U);
	}
	return error;
}

/*
 * Writes min(), max() or clamp() (in lowercase) with the sum of each argument
 * in order.  When every argument is one number of the same unit, it is the
 * calc() of the least (min), the greatest (max) or the middle (clamp) one.
 * handled is 0 when the value is as it was.
 */
static int
anchor_math_canonical(
	const struct wb_units *source,
	struct wb_units *out,
	int *handled)
{
	struct anchor_term single;
	struct anchor_term picked;
	double bounds[3];
	struct wb_units built;
	struct wb_units sum;
	size_t open;
	size_t length;
	size_t arg_start;
	size_t arg_end;
	size_t trim_start;
	size_t trim_end;
	size_t args;
	size_t body_len;
	int which;
	int level;
	int found;
	int any;
	int same;
	int error;

	*handled = 0;
	length = source->length;
	which = anchor_units_math(source, 0, &open);
	if (which < 0)
		return 0;
	if (length < open + 3U || source->data[length - 1U] != ')' || anchor_units_close(source, open) != length - 1U)
		return 0;
	wb_units_init(&built);
	wb_units_init(&sum);
	error = anchor_append_text(&built, anchor_math_names[which]);
	any = 0;
	args = 0;
	same = 1;
	memset(&picked, 0, sizeof(picked));
	arg_start = open + 1U;
	while (error == 0 && arg_start <= length - 1U) {

		/* The argument up to a comma at depth 0 or the close. */
		level = 0;
		for (arg_end = arg_start; arg_end < length - 1U; arg_end++) {
			if (source->data[arg_end] == '(')
				level++;
			else if (source->data[arg_end] == ')')
				level--;
			else if (source->data[arg_end] == ',' && level == 0)
				break;
		}
		trim_start = arg_start;
		trim_end = arg_end;
		while (trim_start < trim_end && source->data[trim_start] == ' ')
			trim_start++;
		while (trim_end > trim_start && source->data[trim_end - 1U] == ' ')
			trim_end--;
		if (arg_start > open + 1U)
			error = anchor_append_text(&built, ", ");
		found = 0;
		if (error == 0)
			error = anchor_sum_rewrite(source, trim_start, trim_end, &sum, &found, &single);

		/* The arguments of one unit alone are compared: min() and max() keep the least or greatest, clamp() the middle. */
		if (!found || !single.numeric || (args != 0 && strcmp(single.unit, picked.unit) != 0) || (which == 2 && args >= 3U))
			same = 0;
		else if (args == 0 || (which == 0 && single.value < picked.value) || (which == 1 && single.value > picked.value))
			picked = single;
		if (which == 2 && args < 3U)
			bounds[args] = single.value;
		args++;
		if (error == 0 && found) {
			any = 1;
			error = wb_units_append(&built, sum.data, sum.length);
			wb_units_release(&sum);
			wb_units_init(&sum);
		} else if (error == 0)
			error = wb_units_append(&built, source->data + trim_start, trim_end - trim_start);
		arg_start = arg_end + 1U;
	}
	if (error == 0 && same && (which != 2 || args == 3U)) {
		if (which == 2)
			picked.value = bounds[1] < bounds[2] ? bounds[1] : bounds[2];
		if (which == 2 && bounds[0] > picked.value)
			picked.value = bounds[0];
		built.length = 0;
		error = anchor_append_text(&built, "calc(");
		if (error == 0)
			error = anchor_append_number(&built, picked.value);
		if (error == 0)
			error = anchor_append_text(&built, picked.unit);
		any = 1;
	} else if (error == 0 && which != 2 && args == 1U && built.length >= 4U) {
		/* One-argument min() and max() collapse to calc() even with mixed units. */
		body_len = built.length - 4U;
		error = wb_units_append_code_point(&built, 0);
		if (error == 0) {
			memmove(built.data + 5U, built.data + 4U, body_len * sizeof(uint16_t));
			built.data[0] = 'c';
			built.data[1] = 'a';
			built.data[2] = 'l';
			built.data[3] = 'c';
			built.data[4] = '(';
			any = 1;
		}
	}
	if (error == 0 && any)
		error = wb_units_append(&built, source->data + length - 1U, 1U);
	if (error == 0 && any && (built.length != length || memcmp(built.data, source->data, length * sizeof(uint16_t)) != 0)) {
		error = wb_units_append(out, built.data, built.length);
		*handled = error == 0;
	}
	wb_units_release(&sum);
	wb_units_release(&built);
	return error;
}

/*
 * Writes the simplified form of a calc(), min(), max() or clamp():
 * calc() of one anchor function, min(), max() or clamp() is that function,
 * and the terms of a sum are put in the order Chromium writes them (the
 * numbers with units added, a percentage first, then the anchor
 * functions), a quotient is a product
 * (calc((a + b) / 2) is calc(0.5 * (a + b))), and the sums in min(), max()
 * and clamp() are put in order the same way.  handled is 0 when the value is
 * as it was.
 */
static int
anchor_calc_canonical(
	const struct wb_units *source,
	struct wb_units *out,
	int *handled)
{
	struct wb_units sum;
	struct wb_units built;
	size_t length;
	size_t inner;
	size_t open;
	size_t end;
	int found;
	int error;

	*handled = 0;
	length = source->length;
	inner = 0;
	if (anchor_units_match(source, 0, "calc("))
		inner = 5U;
	else if (anchor_units_match(source, 0, "-webkit-calc("))
		inner = 13U;
	if (inner == 0 || length < inner + 2U || source->data[length - 1U] != ')' || anchor_units_close(source, inner - 1U) != length - 1U)
		return anchor_math_canonical(source, out, handled);
	end = length - 1U;

	/* calc() of one function. */
	if (anchor_units_call(source, inner, end)) {
		*handled = 1;
		return wb_units_append(out, source->data + inner, end - inner);
	}

	/* calc() of one min(), max() or clamp() is that function. */
	wb_units_init(&sum);
	wb_units_init(&built);
	if (anchor_units_math(source, inner, &open) >= 0 && anchor_units_close(source, open) == end - 1U) {
		error = wb_units_append(&sum, source->data + inner, end - inner);
		if (error == 0)
			error = anchor_math_canonical(&sum, out, handled);
		if (error == 0 && !*handled)
			error = wb_units_append(out, sum.data, sum.length);
		*handled = error == 0;
		wb_units_release(&sum);
		return error;
	}

	/* The sum in order, written as calc(), when it is not as it was written. */
	error = anchor_sum_rewrite(source, inner, end, &sum, &found, NULL);
	if (error == 0 && found)
		error = anchor_append_text(&built, "calc(");
	if (error == 0 && found)
		error = wb_units_append(&built, sum.data, sum.length);
	if (error == 0 && found)
		error = anchor_append_text(&built, ")");
	if (error == 0 && found && (built.length != length || memcmp(built.data, source->data, length * sizeof(uint16_t)) != 0)) {
		error = wb_units_append(out, built.data, built.length);
		*handled = error == 0;
	}
	wb_units_release(&built);
	wb_units_release(&sum);
	return error;
}

/* Appends one synthesized token produced by css_math_fold_constants. */
static int
anchor_append_folded_token(
	struct wb_units *out,
	const struct css_token *token)
{
	size_t index;
	uint16_t ch;
	int error;

	/* Formats numbers, dimensions, constants, operators, and wrappers canonically. */
	error = 0;
	if (token->type == CSS_TOKEN_FUNCTION) {
		error = wb_units_append(out, token->text, token->length);
		if (error == 0)
			error = wb_units_append_code_point(out, '(');
	} else if (token->type == CSS_TOKEN_OPEN_PAREN) {
		error = wb_units_append_code_point(out, '(');
	} else if (token->type == CSS_TOKEN_CLOSE_PAREN) {
		error = wb_units_append_code_point(out, ')');
	} else if (token->type == CSS_TOKEN_DELIM) {
		error = anchor_append_text(out, " ");
		if (error == 0)
			error = wb_units_append_code_point(out, token->delim);
		if (error == 0)
			error = anchor_append_text(out, " ");
	} else if (token->type == CSS_TOKEN_NUMBER) {
		error = anchor_append_number(out, token->number);
	} else if (token->type == CSS_TOKEN_PERCENTAGE) {
		error = anchor_append_number(out, token->number);
		if (error == 0)
			error = wb_units_append_code_point(out, '%');
	} else if (token->type == CSS_TOKEN_DIMENSION) {
		error = anchor_append_number(out, token->number);
		for (index = 0; error == 0 && index < token->length; index++) {
			ch = token->text[index];
			if (ch >= 'A' && ch <= 'Z')
				ch = (uint16_t)(ch + ('a' - 'A'));
			error = wb_units_append_code_point(out, ch);
		}
	} else if (token->type == CSS_TOKEN_IDENT) {
		error = wb_units_append(out, token->text, token->length);
	}
	return error;
}

/* Folds constant math expressions in source via css_math_fold_constants before canonicalization. */
static int
anchor_fold_constants(
	const struct wb_units *source,
	struct wb_units *out,
	int *changed)
{
	struct wb_arena arena;
	struct css_token *tokens;
	struct css_token *folded;
	size_t count;
	size_t folded_count;
	size_t cursor;
	size_t index;
	size_t start;
	size_t end;
	int any_synth;
	int error;

	*changed = 0;
	wb_arena_init(&arena, 0U);
	tokens = NULL;
	count = 0U;
	error = css_tokenize(&arena, source->data, source->length, &tokens, &count);
	if (error != 0) {
		wb_arena_release(&arena);
		return error;
	}
	while (count > 0U && tokens[count - 1U].type == CSS_TOKEN_EOF)
		count--;
	if (count == 0U || css_value_nests_too_deeply(tokens, count)) {
		wb_arena_release(&arena);
		return 0;
	}

	/* Folds constant math spans using the shared values evaluator. */
	folded = NULL;
	folded_count = 0U;
	error = css_math_fold_constants(&arena, tokens, count, &folded, &folded_count);
	if (error != 0 || folded == tokens) {
		wb_arena_release(&arena);
		return error;
	}
	any_synth = 0;
	for (index = 0U; index < folded_count && !any_synth; index++) {
		if (folded[index].synthesized)
			any_synth = 1;
	}
	if (!any_synth) {
		wb_arena_release(&arena);
		return 0;
	}

	/* Rebuilds the source text, replacing only the synthesized spans. */
	cursor = 0U;
	index = 0U;
	while (error == 0 && index < folded_count) {
		if (!folded[index].synthesized) {
			index++;
			continue;
		}
		start = folded[index].source_start;
		end = folded[index].source_end;
		if (start > cursor && start <= source->length)
			error = wb_units_append(out, source->data + cursor, start - cursor);
		while (error == 0 && index < folded_count && folded[index].synthesized &&
		       folded[index].source_start == start && folded[index].source_end == end) {
			error = anchor_append_folded_token(out, &folded[index]);
			index++;
		}
		if (end <= source->length && end > cursor)
			cursor = end;
	}
	if (error == 0 && cursor < source->length)
		error = wb_units_append(out, source->data + cursor, source->length - cursor);
	wb_arena_release(&arena);
	if (error == 0 && (out->length != source->length || memcmp(out->data, source->data, source->length * sizeof(uint16_t)) != 0))
		*changed = 1;
	return error;
}

/*
 * Writes one math function in the form a declaration writes it: by the tree
 * of math-text.c, or, for a form it does not read (anchor()), by folding its
 * constants and putting its sum in order as text.  out gets it only when it
 * is not as it was (changed 1).
 */
static int
anchor_math_piece(
	const struct wb_units *source,
	struct wb_units *out,
	int *changed)
{
	struct wb_arena arena;
	struct css_token *tokens;
	struct wb_units written;
	struct wb_units folded;
	const struct wb_units *active;
	size_t count;
	int read;
	int folded_changed;
	int handled;
	int error;

	/* The tokens of the function. */
	*changed = 0;
	wb_arena_init(&arena, 0U);
	tokens = NULL;
	count = 0U;
	error = css_tokenize(&arena, source->data, source->length, &tokens, &count);
	if (error != 0) {
		wb_arena_release(&arena);
		return error;
	}

	/* Read into a tree and written in order. */
	wb_units_init(&written);
	read = 0;
	error = css_math_text(&arena, tokens, count, &written, &read);
	wb_arena_release(&arena);
	if (error != 0 || read) {
		if (error == 0 && (written.length != source->length || memcmp(written.data, source->data, source->length * sizeof(uint16_t)) != 0)) {
			error = wb_units_append(out, written.data, written.length);
			if (error == 0)
				*changed = 1;
		}
		wb_units_release(&written);
		return error;
	}
	wb_units_release(&written);

	/* Else its constants folded, then its sum put in order as text. */
	wb_units_init(&folded);
	wb_units_init(&written);
	folded_changed = 0;
	error = anchor_fold_constants(source, &folded, &folded_changed);
	active = source;
	if (folded_changed)
		active = &folded;
	handled = 0;
	if (error == 0)
		error = anchor_calc_canonical(active, &written, &handled);
	if (error == 0 && handled) {
		error = wb_units_append(out, written.data, written.length);
		if (error == 0)
			*changed = 1;
	} else if (error == 0 && folded_changed) {
		error = wb_units_append(out, folded.data, folded.length);
		if (error == 0)
			*changed = 1;
	}
	wb_units_release(&written);
	wb_units_release(&folded);
	return error;
}

/*
 * Writes a value with each math function in it, outside strings and url(), in
 * the form anchor_math_piece gives it.  A value with var(), env(), attr() or
 * if() is kept as it is (handled 0), as it is until they are substituted.
 */
static int
anchor_math_all(
	const struct wb_units *source,
	struct wb_units *out,
	int *handled)
{
	static const char *const names[] = {
		"-webkit-calc(", "calc(", "min(", "max(", "clamp(", "round(", "mod(", "rem(", "abs(", "sign(",
		"sin(", "cos(", "tan(", "asin(", "acos(", "atan(", "atan2(", "pow(", "sqrt(", "hypot(",
		"log(", "exp(", "progress(", "sibling-index(", "sibling-count("
	};
	static const char *const substituted[] = { "var(", "env(", "attr(", "if(" };
	struct wb_units piece;
	struct wb_units simplified;
	size_t at;
	size_t close;
	size_t open;
	size_t which;
	uint16_t quote;
	int changed;
	int error;

	/* A value with a substitution function is kept as it is. */
	*handled = 0;
	for (at = 0; at < source->length; at++) {
		if (at > 0 && anchor_units_ident(source->data[at - 1U]))
			continue;
		for (which = 0; which < sizeof(substituted) / sizeof(substituted[0]); which++) {
			if (anchor_units_match(source, at, substituted[which]))
				return 0;
		}
	}

	/* The value piece by piece: strings and url() copied, each math function rewritten. */
	wb_units_init(&piece);
	wb_units_init(&simplified);
	error = 0;
	at = 0;
	while (error == 0 && at < source->length) {
		/* A string is copied to its closing quote, a url() to its parenthesis. */
		quote = source->data[at];
		open = (size_t)-1;
		if (quote == '"' || quote == '\'') {
			for (close = at + 1U; close < source->length && source->data[close] != quote; close++) {
				if (source->data[close] == '\\')
					close++;
			}
			close = close < source->length ? close : source->length - 1U;
			error = wb_units_append(out, source->data + at, close + 1U - at);
			at = close + 1U;
			continue;
		}
		if (at == 0 || !anchor_units_ident(source->data[at - 1U])) {
			if (anchor_units_match(source, at, "url("))
				open = at + 3U;
			for (which = 0; open == (size_t)-1 && which < sizeof(names) / sizeof(names[0]); which++) {
				if (anchor_units_match(source, at, names[which]))
					open = at + strlen(names[which]) - 1U;
			}
		}
		close = open == (size_t)-1 ? (size_t)-1 : anchor_units_close(source, open);
		if (close == (size_t)-1) {
			error = wb_units_append(out, source->data + at, 1U);
			at++;
			continue;
		}

		/* A math function, written as a declaration writes it. */
		piece.length = 0;
		simplified.length = 0;
		changed = 0;
		error = wb_units_append(&piece, source->data + at, close + 1U - at);
		if (error == 0 && !anchor_units_match(source, at, "url("))
			error = anchor_math_piece(&piece, &simplified, &changed);
		if (error == 0 && changed)
			error = wb_units_append(out, simplified.data, simplified.length);
		else if (error == 0)
			error = wb_units_append(out, piece.data, piece.length);
		*handled |= changed;
		at = close + 1U;
	}
	wb_units_release(&simplified);
	wb_units_release(&piece);
	if (error != 0)
		*handled = 0;
	return error;
}

/* Writes a value with the bare zero that ends an anchor function's fallback as a length (anchor(--a left, 0) is anchor(--a left, 0px)). */
static int
anchor_zero_fallback(
	const struct wb_units *source,
	struct wb_units *out,
	int *handled)
{
	size_t index;
	size_t open;
	size_t close;
	int error;

	*handled = 0;
	for (index = 0; index < source->length; index++) {
		open = (size_t)-1;
		if ((index == 0 || !anchor_units_ident(source->data[index - 1U])) && anchor_units_match(source, index, "anchor-size("))
			open = index + 11U;
		else if ((index == 0 || !anchor_units_ident(source->data[index - 1U])) && anchor_units_match(source, index, "anchor("))
			open = index + 6U;
		error = wb_units_append(out, source->data + index, 1U);
		if (error != 0)
			return error;
		if (open == (size_t)-1)
			continue;
		close = anchor_units_close(source, open);

		/* A zero right before the close, after a comma at depth 0 of this call. */
		if (close != (size_t)-1 && close >= open + 3U && source->data[close - 1U] == '0' && source->data[close - 2U] == ' ' &&
		    source->data[close - 3U] == ',') {
			error = wb_units_append(out, source->data + index + 1U, close - index - 1U);
			if (error == 0)
				error = wb_units_append(out, (const uint16_t *)u"px", 2U);
			if (error != 0)
				return error;
			index = close - 1U;
			*handled = 1;
		}
	}
	return 0;
}

/*
 * Writes a value that holds anchor() or anchor-size() with each function's
 * anchor name first (anchor(--a inside), anchor-size(--a width)), the other
 * text as it is.  handled is 0 when the value holds neither.
 */
static int
anchor_functions_canonical(
	const struct wb_units *source,
	struct wb_units *out,
	int *handled)
{
	size_t index;
	size_t open;
	size_t end;
	size_t first_start;
	size_t first_end;
	size_t second_start;
	size_t second_end;
	size_t width;
	int depth;
	int error;

	*handled = 0;
	index = 0;
	while (index < source->length) {
		width = 0;
		if ((index == 0 || !anchor_units_ident(source->data[index - 1U])) && anchor_units_match(source, index, "anchor-size("))
			width = 12;
		else if ((index == 0 || !anchor_units_ident(source->data[index - 1U])) && anchor_units_match(source, index, "anchor("))
			width = 7;
		if (width == 0) {
			error = wb_units_append(out, source->data + index, 1U);
			if (error != 0)
				return error;
			index++;
			continue;
		}

		/* The function's name and parenthesis, then its first argument up to a comma or the close at depth 0. */
		open = index + width;
		error = wb_units_append(out, source->data + index, width);
		if (error != 0)
			return error;
		/* Up to the comma or the close at depth 0; the words are separated by spaces at depth 0. */
		end = open;
		depth = 0;
		while (end < source->length) {
			if (source->data[end] == '(')
				depth++;
			else if (source->data[end] == ')' && depth > 0)
				depth--;
			else if ((source->data[end] == ',' || source->data[end] == ')') && depth == 0)
				break;
			end++;
		}
		if (end >= source->length) {
			index = open;
			continue;
		}

		/* Two words, the second a dashed name: the name goes first. */
		first_start = open;
		while (first_start < end && source->data[first_start] == ' ')
			first_start++;
		first_end = anchor_units_word(source, first_start, end);
		second_start = first_end;
		while (second_start < end && source->data[second_start] == ' ')
			second_start++;
		second_end = anchor_units_word(source, second_start, end);
		if (first_end > first_start && second_end > second_start + 2U && second_end == end &&
		    second_start > first_end && source->data[second_start] == '-' && source->data[second_start + 1U] == '-' &&
		    !(first_end > first_start + 1U && source->data[first_start] == '-' && source->data[first_start + 1U] == '-')) {
			error = wb_units_append(out, source->data + second_start, second_end - second_start);
			if (error == 0)
				error = wb_units_append_code_point(out, ' ');
			if (error == 0)
				error = wb_units_append(out, source->data + first_start, first_end - first_start);
			if (error != 0)
				return error;
			index = end;
			*handled = 1;
			continue;
		}
		index = open;
	}
	return 0;
}

/*
 * Writes a declared value of position-try, position-try-fallbacks or
 * position-visibility in its canonical form (handled is 0 for another
 * property or a value that does not parse).
 */
int
css_anchor_canonical(
	struct vm_heap *heap,
	const struct vm_string *name,
	const struct vm_string *value,
	struct wb_units *out,
	int *handled)
{
	const struct css_try_list *list;
	struct css_parse parse;
	struct css_token *tokens;
	struct wb_units text;
	struct wb_arena arena;
	size_t count;
	size_t first;
	int shorthand;
	int fallbacks;
	int visibility;
	int area;
	int order;
	int error;

	/* The properties. */
	*handled = 0;
	shorthand = vm_string_equal_ascii(name, "position-try");
	fallbacks = vm_string_equal_ascii(name, "position-try-fallbacks");
	visibility = vm_string_equal_ascii(name, "position-visibility");
	area = vm_string_equal_ascii(name, "position-area");
	if (!shorthand && !fallbacks && !visibility && !area) {
		struct wb_units reordered;
		struct wb_units simplified;
		int changed;

		/* The other properties: the math functions in the value are simplified, and an anchor function's argument order is made canonical. */
		wb_units_init(&text);
		wb_units_init(&reordered);
		wb_units_init(&simplified);
		changed = 0;
		error = vm_string_append_units(value, &text);
		if (error == 0)
			error = anchor_math_all(&text, &simplified, &changed);
		if (error == 0 && changed) {
			wb_units_release(&text);
			text = simplified;
			wb_units_init(&simplified);
		}
		if (error == 0)
			error = anchor_functions_canonical(&text, &reordered, handled);
		if (error == 0 && *handled) {
			wb_units_release(&text);
			text = reordered;
			wb_units_init(&reordered);
		}
		*handled |= changed;
		wb_units_release(&reordered);
		if (error == 0)
			error = anchor_zero_fallback(&text, &reordered, &changed);
		if (error == 0 && changed) {
			wb_units_release(&text);
			text = reordered;
			wb_units_init(&reordered);
			*handled = 1;
		}
		if (error == 0 && *handled)
			error = wb_units_append(out, text.data, text.length);
		if (error != 0)
			*handled = 0;
		wb_units_release(&simplified);
		wb_units_release(&reordered);
		wb_units_release(&text);
		return error;
	}

	/* The value's tokens. */
	wb_units_init(&text);
	wb_arena_init(&arena, 0);
	error = vm_string_append_units(value, &text);
	if (error == 0)
		error = css_tokenize(&arena, text.data, text.length, &tokens, &count);
	if (error != 0)
		goto cleanup;
	while (count > 0 && (tokens[count - 1U].type == CSS_TOKEN_EOF || tokens[count - 1U].type == CSS_TOKEN_WHITESPACE))
		count--;
	parse.heap = heap;
	parse.arena = &arena;
	parse.quirks = 0;

	/* position-area. */
	if (area) {
		if (css_position_area_parse(tokens, count, &order) == 0) {
			error = css_position_area_serialize_declared(order, out);
			*handled = error == 0;
		}
		goto cleanup;
	}

	/* position-visibility. */
	if (visibility) {
		if (css_position_visibility_parse(tokens, count, &order) == 0) {
			error = css_position_visibility_serialize(order, out);
			*handled = error == 0;
		}
		goto cleanup;
	}

	/* position-try's order, when it has one other than normal. */
	first = 0;
	order = 0;
	if (shorthand) {
		while (first < count && tokens[first].type == CSS_TOKEN_WHITESPACE)
			first++;
		if (first < count && css_try_order_parse(tokens + first, 1, &order) == 0)
			first++;
	}

	/* The fallbacks. */
	if (css_try_fallbacks_parse(&parse, tokens + first, count - first, &list) != 0)
		goto cleanup;
	if (order != 0) {
		error = css_try_order_serialize(order, out);
		if (error == 0)
			error = anchor_area_append(out, " ");
	}
	if (error == 0)
		error = css_try_fallbacks_serialize(list, out);
	*handled = error == 0;

cleanup:
	wb_arena_release(&arena);
	wb_units_release(&text);
	return error;
}

/* The longhands of position-try (a list that ends with NULL), or NULL for another property. */
const char *const *
css_anchor_shorthand_longhands(
	const struct vm_string *name)
{
	static const char *const longhands[] = { "position-try-order", "position-try-fallbacks", NULL };

	/* position-try. */
	if (vm_string_equal_ascii(name, "position-try"))
		return longhands;
	return NULL;
}

/* Writes the value a position-try declaration gives one of its longhands (found 0 when it does not parse). */
int
css_anchor_shorthand_part(
	struct vm_heap *heap,
	const struct vm_string *value,
	const char *longhand,
	struct wb_units *out,
	int *found)
{
	const struct css_try_list *list;
	struct css_parse parse;
	struct css_token *tokens;
	struct wb_units text;
	struct wb_arena arena;
	size_t count;
	size_t first;
	int order;
	int error;

	/* The tokens. */
	*found = 0;
	wb_units_init(&text);
	wb_arena_init(&arena, 0);
	error = vm_string_append_units(value, &text);
	if (error == 0)
		error = css_tokenize(&arena, text.data, text.length, &tokens, &count);
	if (error != 0)
		goto cleanup;
	while (count > 0 && (tokens[count - 1U].type == CSS_TOKEN_EOF || tokens[count - 1U].type == CSS_TOKEN_WHITESPACE))
		count--;
	parse.heap = heap;
	parse.arena = &arena;
	parse.quirks = 0;

	/* The order, then the fallbacks. */
	first = 0;
	order = 0;
	while (first < count && tokens[first].type == CSS_TOKEN_WHITESPACE)
		first++;
	if (first < count && css_try_order_parse(tokens + first, 1, &order) == 0)
		first++;
	if (css_try_fallbacks_parse(&parse, tokens + first, count - first, &list) != 0)
		goto cleanup;
	if (strcmp(longhand, "position-try-order") == 0)
		error = css_try_order_serialize(order, out);
	else
		error = css_try_fallbacks_serialize(list, out);
	*found = error == 0;

cleanup:
	wb_arena_release(&arena);
	wb_units_release(&text);
	return error;
}
