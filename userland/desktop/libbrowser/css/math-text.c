/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * How a style declaration writes a math function.  The function is read
 * into a tree, the tree is put in order as it is built, and it is written out
 * again:
 *
 *  - an absolute length is in px, an angle in deg, a time in s, a resolution
 *    in dppx;
 *  - the terms of a sum with one unit are added, and the terms go a number
 *    first, then a percentage, then the units in ASCII order, then the rest
 *    as written;
 *  - a number multiplies a value into one value (or each value of a sum of
 *    values), and heads any other product;
 *  - a function of one argument of min() and max() is that argument, and a
 *    function of known values is its value;
 *  - a sum or product holding a division by a value with a unit keeps the
 *    two-by-two tree it was written as;
 *  - a zero is written without a sign, except within a function's arguments.
 *
 * https://drafts.csswg.org/css-values-4/#calc-serialize
 */

#include "css/internal.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* The values of the constants pi and e. */
#define MATH_PI 3.14159265358979323846
#define MATH_E 2.71828182845904523536

/*
 * The most terms of one sum or factors of one product that are read: a sum
 * that keeps its two-by-two tree is as deep as it is long, and the tree is
 * walked by recursion.
 */
#define MATH_TERMS_MAX 256U

/* The longest unit name that is read, with its terminating zero. */
#define MATH_UNIT_LENGTH 8

/* What a node of the tree is. */
enum math_kind {
	MATH_LEAF,	/* a number with a unit */
	MATH_SUM,	/* terms added and subtracted */
	MATH_PRODUCT,	/* factors multiplied */
	MATH_QUOTIENT,	/* a value divided by another */
	MATH_CALL,	/* a function of arguments */
	MATH_NONE	/* the none of clamp() */
};

/*
 * A part of a calculation, kept in the arena of the call that reads it.  A
 * leaf holds its value and unit, a call its function and arguments, the
 * others their operands.
 */
struct math_node {
	int kind;
	double value;
	char unit[MATH_UNIT_LENGTH];	/* "" is a number, "%" a percentage, else a lowercase unit */
	const char *name;		/* a call's function */
	const char *strategy;		/* the rounding of round(), NULL for nearest */
	struct math_node **children;
	unsigned char *negative;	/* a sum's term is subtracted */
	size_t count;
	size_t capacity;
	int typed;			/* holds a division by a value with a unit */
};

/* A unit that is written as another, with the number of the other it is worth. */
struct math_ratio {
	const char *from;
	const char *to;
	double ratio;
};

/* The units with a fixed ratio to the unit a declaration writes. */
static const struct math_ratio math_ratios[] = {
	{ "cm", "px", 96.0 / 2.54 },
	{ "mm", "px", 96.0 / 25.4 },
	{ "q", "px", 96.0 / 101.6 },
	{ "in", "px", 96.0 },
	{ "pt", "px", 96.0 / 72.0 },
	{ "pc", "px", 16.0 },
	{ "grad", "deg", 0.9 },
	{ "rad", "deg", 180.0 / MATH_PI },
	{ "turn", "deg", 360.0 },
	{ "ms", "s", 0.001 },
	{ "x", "dppx", 1.0 },
	{ "dpi", "dppx", 1.0 / 96.0 },
	{ "dpcm", "dppx", 2.54 / 96.0 },
	{ "khz", "hz", 1000.0 }
};

/* A math function: its name, how many arguments it takes, and whether it stands without calc() around it. */
struct math_function {
	const char *name;
	size_t fewest;
	size_t most;
	int alone;
};

/* The functions that are read; calc() and -webkit-calc() are read as parentheses. */
static const struct math_function math_functions[] = {
	{ "calc", 1U, 1U, 0 },
	{ "-webkit-calc", 1U, 1U, 0 },
	{ "min", 1U, (size_t)-1, 1 },
	{ "max", 1U, (size_t)-1, 1 },
	{ "clamp", 3U, 3U, 1 },
	{ "round", 1U, 2U, 1 },
	{ "mod", 2U, 2U, 1 },
	{ "rem", 2U, 2U, 1 },
	{ "abs", 1U, 1U, 1 },
	{ "sign", 1U, 1U, 1 },
	{ "sin", 1U, 1U, 0 },
	{ "cos", 1U, 1U, 0 },
	{ "tan", 1U, 1U, 0 },
	{ "asin", 1U, 1U, 0 },
	{ "acos", 1U, 1U, 0 },
	{ "atan", 1U, 1U, 0 },
	{ "atan2", 2U, 2U, 0 },
	{ "pow", 2U, 2U, 0 },
	{ "sqrt", 1U, 1U, 0 },
	{ "hypot", 1U, (size_t)-1, 1 },
	{ "log", 1U, 2U, 0 },
	{ "exp", 1U, 1U, 0 },
	{ "progress", 3U, 3U, 0 },
	{ "sibling-index", 0U, 0U, 1 },
	{ "sibling-count", 0U, 0U, 1 }
};

/* The words round() takes for its rounding, nearest (the default, which is not written) first. */
static const char *const math_strategies[] = { "nearest", "up", "down", "to-zero" };

/* A constant of a calculation and its value. */
struct math_constant {
	const char *name;
	double value;
};

/* The constants a value may be named by. */
static const struct math_constant math_constants[] = {
	{ "pi", MATH_PI },
	{ "e", MATH_E },
	{ "infinity", HUGE_VAL },
	{ "-infinity", -HUGE_VAL },
	{ "nan", NAN }
};

/* The tokens being read, where the read is, and the arena the tree is made in. */
struct math_reader {
	struct wb_arena *arena;
	const struct css_token *tokens;
	size_t count;
	size_t at;
};

static int math_read(struct wb_arena *arena, const struct css_token *tokens, size_t count, struct math_node **out);
static int math_read_sum(struct math_reader *reader, struct math_node **out);
static int math_read_product(struct math_reader *reader, struct math_node **out);
static int math_read_value(struct math_reader *reader, struct math_node **out);
static int math_read_number(struct math_reader *reader, struct math_node **out);
static int math_read_call(struct math_reader *reader, struct math_node **out);
static int math_read_arguments(struct math_reader *reader, struct math_node *call);
static int math_read_close(struct math_reader *reader);
static void math_skip_space(struct math_reader *reader);
static int math_delim_next(struct math_reader *reader, uint32_t delim);
static int math_new(struct wb_arena *arena, int kind, struct math_node **out);
static int math_append(struct wb_arena *arena, struct math_node *parent, struct math_node *child, int negative);
static int math_leaf(struct wb_arena *arena, double value, const char *unit, struct math_node **out);
static int math_make_sum(struct wb_arena *arena, struct math_node *terms, struct math_node **out);
static int math_sum_typed(struct wb_arena *arena, struct math_node *terms, struct math_node **out);
static int math_sum_take(struct wb_arena *arena, struct math_node *flat, struct math_node *term, int negative);
static int math_sum_families(const struct math_node *sum);
static const char *math_family(const char *unit);
static void math_sum_order(struct math_node *sum);
static int math_rank(const struct math_node *node);
static int math_multiply(struct wb_arena *arena, struct math_node *left, struct math_node *right, struct math_node **out);
static int math_divide(struct wb_arena *arena, struct math_node *left, struct math_node *right, struct math_node **out);
static int math_pair(struct wb_arena *arena, int kind, struct math_node *left, struct math_node *right, int typed, struct math_node **out);
static int math_product_flat(struct wb_arena *arena, struct math_node *left, struct math_node *right, struct math_node **out);
static int math_scale(struct wb_arena *arena, const struct math_node *sum, double factor, struct math_node **out);
static int math_is_number(const struct math_node *node);
static int math_all_leaves(const struct math_node *node);
static int math_has_unit(const struct math_node *node);
static int math_is_absolute(const struct math_node *node);
static int math_make_call(struct math_reader *reader, size_t start, struct math_node *call, struct math_node **out);
static int math_make_clamp(struct math_reader *reader, struct math_node *call, struct math_node **out);
static int math_fold(struct math_reader *reader, size_t start, struct math_node **out);
static int math_write_top(const struct math_node *root, struct wb_units *out);
static int math_write(const struct math_node *node, int operand, int inside, struct wb_units *out);
static int math_write_sum(const struct math_node *sum, int inside, struct wb_units *out);
static int math_write_leaf(double value, const char *unit, int inside, struct wb_units *out);
static int math_write_ascii(const char *text, struct wb_units *out);

/*
 * Writes one math function, from its name to its closing parenthesis, in the
 * form a declaration writes it, appended to out.  read is 0, and nothing is
 * appended, for a form that is not read (anchor(), a function that is not a
 * math function, a sum of values of different kinds, or one nested too
 * deeply).  Returns 0 or ENOMEM.
 */
int
css_math_text(
	struct wb_arena *arena,
	const struct css_token *tokens,
	size_t count,
	struct wb_units *out,
	int *read)
{
	struct math_node *root;
	struct wb_units text;
	int too_deep;
	int error;

	*read = 0;

	/* The reading is by recursion: a value nested too deeply is left alone. */
	too_deep = css_value_nests_too_deeply(tokens, count);
	if (too_deep)
		return 0;

	/* The tree of the function, put in order; an unread form is not an error. */
	error = math_read(arena, tokens, count, &root);
	if (error == EINVAL)
		return 0;
	if (error != 0)
		return error;

	/* Written apart, so that out gets the whole of it or nothing. */
	wb_units_init(&text);
	error = math_write_top(root, &text);
	if (error == 0)
		error = wb_units_append(out, text.data, text.length);
	wb_units_release(&text);
	if (error != 0)
		return error;

	/* Succeeded: the function has been written. */
	*read = 1;
	return 0;
}

/* Reads one function that is the whole of a token list (EINVAL when it is not). */
static int
math_read(
	struct wb_arena *arena,
	const struct css_token *tokens,
	size_t count,
	struct math_node **out)
{
	struct math_reader reader;
	int error;

	/* The list starts with the function. */
	memset(&reader, 0, sizeof(reader));
	reader.arena = arena;
	reader.tokens = tokens;
	reader.count = count;
	if (count == 0U || tokens[0].type != CSS_TOKEN_FUNCTION)
		return EINVAL;
	error = math_read_call(&reader, out);
	if (error != 0)
		return error;

	/* Only spaces and the end may follow it. */
	math_skip_space(&reader);
	if (reader.at < reader.count && tokens[reader.at].type != CSS_TOKEN_EOF)
		return EINVAL;

	/* Succeeded: the tree of the function. */
	return 0;
}

/* Reads products joined by + and -. */
static int
math_read_sum(
	struct math_reader *reader,
	struct math_node **out)
{
	struct math_node *terms;
	struct math_node *term;
	int added;
	int taken;
	int error;

	/* The first term. */
	error = math_new(reader->arena, MATH_SUM, &terms);
	if (error != 0)
		return error;
	error = math_read_product(reader, &term);
	if (error != 0)
		return error;
	error = math_append(reader->arena, terms, term, 0);
	if (error != 0)
		return error;

	/* Each further term with its operator. */
	for (;;) {
		added = math_delim_next(reader, '+');
		taken = math_delim_next(reader, '-');
		if (!added && !taken)
			break;
		if (terms->count == MATH_TERMS_MAX)
			return EINVAL;
		reader->at++;
		error = math_read_product(reader, &term);
		if (error != 0)
			return error;
		error = math_append(reader->arena, terms, term, taken);
		if (error != 0)
			return error;
	}

	/* The terms in order. */
	error = math_make_sum(reader->arena, terms, out);
	if (error != 0)
		return error;

	/* Succeeded: the sum of the terms. */
	return 0;
}

/* Reads values joined by * and /. */
static int
math_read_product(
	struct math_reader *reader,
	struct math_node **out)
{
	struct math_node *product;
	struct math_node *next;
	size_t factors;
	int times;
	int over;
	int error;

	/* The first factor. */
	error = math_read_value(reader, &product);
	if (error != 0)
		return error;

	/* Each further one, taken into the product as it comes. */
	for (factors = 1U;; factors++) {
		times = math_delim_next(reader, '*');
		over = math_delim_next(reader, '/');
		if (!times && !over)
			break;
		if (factors == MATH_TERMS_MAX)
			return EINVAL;
		reader->at++;
		error = math_read_value(reader, &next);
		if (error != 0)
			return error;

		/* A division has its own rules. */
		if (over)
			error = math_divide(reader->arena, product, next, &product);
		else
			error = math_multiply(reader->arena, product, next, &product);
		if (error != 0)
			return error;
	}

	/* Succeeded: the product. */
	*out = product;
	return 0;
}

/* Reads a number, a parenthesized sum or a function. */
static int
math_read_value(
	struct math_reader *reader,
	struct math_node **out)
{
	const struct css_token *token;
	int error;

	/* Something must be there. */
	math_skip_space(reader);
	if (reader->at >= reader->count)
		return EINVAL;
	token = &reader->tokens[reader->at];

	/* A function, or parentheses around a sum. */
	if (token->type == CSS_TOKEN_FUNCTION) {
		error = math_read_call(reader, out);
		if (error != 0)
			return error;
	} else if (token->type == CSS_TOKEN_OPEN_PAREN) {
		reader->at++;
		error = math_read_sum(reader, out);
		if (error != 0)
			return error;
		error = math_read_close(reader);
		if (error != 0)
			return error;
	} else {
		error = math_read_number(reader, out);
		if (error != 0)
			return error;
	}

	/* Succeeded: the value. */
	return 0;
}

/* Reads a number, a percentage, a dimension or a constant into a leaf. */
static int
math_read_number(
	struct math_reader *reader,
	struct math_node **out)
{
	const struct css_token *token;
	char unit[MATH_UNIT_LENGTH];
	const char *written;
	double value;
	size_t index;
	size_t ratios;
	size_t constants;
	uint16_t ch;
	int equal;
	int error;

	token = &reader->tokens[reader->at];
	value = token->number;
	unit[0] = '\0';
	written = unit;

	/* The kinds of number, and the constants. */
	if (token->type == CSS_TOKEN_PERCENTAGE) {
		written = "%";
	} else if (token->type == CSS_TOKEN_DIMENSION) {
		/* The unit in lower case; no unit that long exists. */
		if (token->length == 0U || token->length >= MATH_UNIT_LENGTH)
			return EINVAL;
		for (index = 0; index < token->length; index++) {
			ch = token->text[index];
			if (ch > 0x7FU)
				return EINVAL;
			if (ch >= 'A' && ch <= 'Z')
				ch = (uint16_t)(ch + ('a' - 'A'));
			unit[index] = (char)ch;
		}
		unit[index] = '\0';

		/* A unit of a fixed ratio is written as the unit it is worth. */
		ratios = sizeof(math_ratios) / sizeof(math_ratios[0]);
		for (index = 0; index < ratios; index++) {
			equal = strcmp(unit, math_ratios[index].from);
			if (equal != 0)
				continue;
			value *= math_ratios[index].ratio;
			written = math_ratios[index].to;
			break;
		}
	} else if (token->type == CSS_TOKEN_IDENT) {
		/* One of the constants. */
		constants = sizeof(math_constants) / sizeof(math_constants[0]);
		for (index = 0; index < constants; index++) {
			equal = css_ident_equal(token, math_constants[index].name);
			if (equal)
				break;
		}
		if (index == constants)
			return EINVAL;
		value = math_constants[index].value;
	} else if (token->type != CSS_TOKEN_NUMBER) {
		return EINVAL;
	}
	reader->at++;

	/* The leaf of the value. */
	error = math_leaf(reader->arena, value, written, out);
	if (error != 0)
		return error;

	/* Succeeded: the leaf. */
	return 0;
}

/* Reads a math function, from its name to its closing parenthesis. */
static int
math_read_call(
	struct math_reader *reader,
	struct math_node **out)
{
	const struct css_token *token;
	const struct math_function *function;
	struct math_node *call;
	size_t functions;
	size_t index;
	size_t start;
	int equal;
	int error;

	/* The function of the name. */
	start = reader->at;
	token = &reader->tokens[start];
	function = NULL;
	functions = sizeof(math_functions) / sizeof(math_functions[0]);
	for (index = 0; index < functions; index++) {
		equal = css_ident_equal(token, math_functions[index].name);
		if (equal) {
			function = &math_functions[index];
			break;
		}
	}
	if (function == NULL)
		return EINVAL;
	reader->at++;

	/* calc() is its sum in parentheses. */
	if (index < 2U) {
		error = math_read_sum(reader, out);
		if (error != 0)
			return error;
		error = math_read_close(reader);
		if (error != 0)
			return error;
		return 0;
	}

	/* The arguments of any other function. */
	error = math_new(reader->arena, MATH_CALL, &call);
	if (error != 0)
		return error;
	call->name = function->name;
	error = math_read_arguments(reader, call);
	if (error != 0)
		return error;
	error = math_read_close(reader);
	if (error != 0)
		return error;
	if (call->count < function->fewest || call->count > function->most)
		return EINVAL;

	/* The function as it is written. */
	error = math_make_call(reader, start, call, out);
	if (error != 0)
		return error;

	/* Succeeded: the function's tree. */
	return 0;
}

/* Reads the comma separated arguments of a function into a call's children. */
static int
math_read_arguments(
	struct math_reader *reader,
	struct math_node *call)
{
	const struct css_token *token;
	struct math_node *argument;
	size_t index;
	size_t strategies;
	int round_order;
	int clamp_order;
	int equal;
	int error;

	/* A rounding word comes first in round(), before its comma. */
	round_order = strcmp(call->name, "round");
	math_skip_space(reader);
	if (round_order == 0 && reader->at < reader->count && reader->tokens[reader->at].type == CSS_TOKEN_IDENT) {
		strategies = sizeof(math_strategies) / sizeof(math_strategies[0]);
		for (index = 0; index < strategies; index++) {
			equal = css_ident_equal(&reader->tokens[reader->at], math_strategies[index]);
			if (!equal)
				continue;
			if (index != 0U)
				call->strategy = math_strategies[index];
			reader->at++;
			math_skip_space(reader);
			if (reader->at >= reader->count || reader->tokens[reader->at].type != CSS_TOKEN_COMMA)
				return EINVAL;
			reader->at++;
			break;
		}
	}

	/* Each argument; clamp()'s bounds may be none. */
	clamp_order = strcmp(call->name, "clamp");
	for (;;) {
		math_skip_space(reader);
		if (reader->at >= reader->count)
			return EINVAL;
		token = &reader->tokens[reader->at];
		if (token->type == CSS_TOKEN_CLOSE_PAREN)
			break;
		equal = 0;
		if (clamp_order == 0 && call->count != 1U && token->type == CSS_TOKEN_IDENT)
			equal = css_ident_equal(token, "none");
		if (equal) {
			reader->at++;
			error = math_new(reader->arena, MATH_NONE, &argument);
		} else {
			error = math_read_sum(reader, &argument);
		}
		if (error != 0)
			return error;
		error = math_append(reader->arena, call, argument, 0);
		if (error != 0)
			return error;

		/* A comma leads to the next argument. */
		math_skip_space(reader);
		if (reader->at >= reader->count || reader->tokens[reader->at].type != CSS_TOKEN_COMMA)
			break;
		reader->at++;
	}

	/* Succeeded: the arguments are read. */
	return 0;
}

/* Takes the closing parenthesis that must be next. */
static int
math_read_close(
	struct math_reader *reader)
{
	/* Anything else is a form that is not read. */
	math_skip_space(reader);
	if (reader->at >= reader->count || reader->tokens[reader->at].type != CSS_TOKEN_CLOSE_PAREN)
		return EINVAL;
	reader->at++;

	/* Succeeded: the parentheses are closed. */
	return 0;
}

/* Skips white space. */
static void
math_skip_space(
	struct math_reader *reader)
{
	/* Spaces separate the operators from the values. */
	while (reader->at < reader->count && reader->tokens[reader->at].type == CSS_TOKEN_WHITESPACE)
		reader->at++;
}

/* Tells whether an operator is the next token after spaces. */
static int
math_delim_next(
	struct math_reader *reader,
	uint32_t delim)
{
	/* The spaces before it go by either way. */
	math_skip_space(reader);
	if (reader->at >= reader->count || reader->tokens[reader->at].type != CSS_TOKEN_DELIM)
		return 0;
	if (reader->tokens[reader->at].delim != delim)
		return 0;

	/* It is there. */
	return 1;
}

/* Makes a node of a kind with nothing in it. */
static int
math_new(
	struct wb_arena *arena,
	int kind,
	struct math_node **out)
{
	struct math_node *node;

	/* One node in the arena. */
	node = wb_arena_alloc(arena, sizeof(*node));
	if (node == NULL)
		return ENOMEM;
	memset(node, 0, sizeof(*node));
	node->kind = kind;

	/* Succeeded: the empty node. */
	*out = node;
	return 0;
}

/* Adds a child to a node, subtracted or not. */
static int
math_append(
	struct wb_arena *arena,
	struct math_node *parent,
	struct math_node *child,
	int negative)
{
	struct math_node **children;
	unsigned char *signs;
	size_t capacity;

	/* A full list is made again twice as long. */
	if (parent->count == parent->capacity) {
		capacity = parent->capacity * 2U + 4U;
		children = wb_arena_alloc(arena, capacity * sizeof(*children));
		if (children == NULL)
			return ENOMEM;
		signs = wb_arena_alloc(arena, capacity * sizeof(*signs));
		if (signs == NULL)
			return ENOMEM;
		if (parent->count != 0U) {
			memcpy(children, parent->children, parent->count * sizeof(*children));
			memcpy(signs, parent->negative, parent->count * sizeof(*signs));
		}
		parent->children = children;
		parent->negative = signs;
		parent->capacity = capacity;
	}

	/* The child at the end. */
	parent->children[parent->count] = child;
	parent->negative[parent->count] = (unsigned char)negative;
	parent->count++;

	/* Succeeded: the child is in the list. */
	return 0;
}

/* Makes a leaf of a value and its unit. */
static int
math_leaf(
	struct wb_arena *arena,
	double value,
	const char *unit,
	struct math_node **out)
{
	struct math_node *leaf;
	size_t length;
	int error;

	/* The node. */
	error = math_new(arena, MATH_LEAF, &leaf);
	if (error != 0)
		return error;
	leaf->value = value;

	/* Every unit is shorter than the field; the node was made zeroed. */
	length = strlen(unit);
	memcpy(leaf->unit, unit, length);

	/* Succeeded: the leaf. */
	*out = leaf;
	return 0;
}

/* Puts the terms of a sum in order (a single term stands for itself). */
static int
math_make_sum(
	struct wb_arena *arena,
	struct math_node *terms,
	struct math_node **out)
{
	struct math_node *flat;
	size_t index;
	int error;

	/* A sum with a division by a unit keeps its own order. */
	for (index = 0; index < terms->count; index++) {
		if (!terms->children[index]->typed)
			continue;
		error = math_sum_typed(arena, terms, out);
		if (error != 0)
			return error;
		return 0;
	}

	/* The terms of the parentheses inside opened and the like ones added. */
	error = math_new(arena, MATH_SUM, &flat);
	if (error != 0)
		return error;
	for (index = 0; index < terms->count; index++) {
		error = math_sum_take(arena, flat, terms->children[index], terms->negative[index]);
		if (error != 0)
			return error;
	}

	/* A sum of values of different kinds is not read. */
	error = math_sum_families(flat);
	if (error != 0)
		return error;
	math_sum_order(flat);

	/* Succeeded: one term is the term itself. */
	*out = flat;
	if (flat->count == 1U && !flat->negative[0])
		*out = flat->children[0];
	return 0;
}

/* Adds the terms of a sum two by two, adding only two values of one unit. */
static int
math_sum_typed(
	struct wb_arena *arena,
	struct math_node *terms,
	struct math_node **out)
{
	struct math_node *sum;
	struct math_node *term;
	struct math_node *pair;
	double value;
	size_t index;
	int negative;
	int order;
	int error;

	/* Each term joins what was summed before it. */
	sum = terms->children[0];
	for (index = 1; index < terms->count; index++) {
		term = terms->children[index];
		negative = terms->negative[index];

		/* Two values of one unit are one value. */
		order = 1;
		if (sum->kind == MATH_LEAF && term->kind == MATH_LEAF)
			order = strcmp(sum->unit, term->unit);
		if (order == 0) {
			value = term->value;
			if (negative)
				value = -value;
			error = math_leaf(arena, sum->value + value, sum->unit, &sum);
			if (error != 0)
				return error;
			continue;
		}

		/* Else a pair; a subtracted value is a negative one, which is written with a minus. */
		if (negative && term->kind == MATH_LEAF) {
			error = math_leaf(arena, -term->value, term->unit, &term);
			if (error != 0)
				return error;
			negative = 0;
		}
		error = math_new(arena, MATH_SUM, &pair);
		if (error != 0)
			return error;
		pair->typed = 1;
		error = math_append(arena, pair, sum, 0);
		if (error != 0)
			return error;
		error = math_append(arena, pair, term, negative);
		if (error != 0)
			return error;
		sum = pair;
	}

	/* Succeeded: the tree of the sum. */
	*out = sum;
	return 0;
}

/* Takes a term into a flat sum: a sum's terms one by one, a value added to the one of its unit. */
static int
math_sum_take(
	struct wb_arena *arena,
	struct math_node *flat,
	struct math_node *term,
	int negative)
{
	struct math_node *leaf;
	double value;
	size_t index;
	int same;
	int error;

	/* The sum inside is opened, its signs turned by the term's. */
	if (term->kind == MATH_SUM) {
		for (index = 0; index < term->count; index++) {
			error = math_sum_take(arena, flat, term->children[index], negative ^ term->negative[index]);
			if (error != 0)
				return error;
		}
		return 0;
	}

	/* A function or a product keeps its sign. */
	if (term->kind != MATH_LEAF) {
		error = math_append(arena, flat, term, negative);
		if (error != 0)
			return error;
		return 0;
	}

	/* A value goes to the value of its unit. */
	value = term->value;
	if (negative)
		value = -value;
	for (index = 0; index < flat->count; index++) {
		if (flat->children[index]->kind != MATH_LEAF)
			continue;
		same = strcmp(flat->children[index]->unit, term->unit);
		if (same != 0)
			continue;
		flat->children[index]->value += value;
		return 0;
	}

	/* The first of its unit is a copy, which later ones add to. */
	error = math_leaf(arena, value, term->unit, &leaf);
	if (error != 0)
		return error;
	error = math_append(arena, flat, leaf, 0);
	if (error != 0)
		return error;

	/* Succeeded: the value is in the sum. */
	return 0;
}

/* Refuses a sum of a number and a value with a unit, or of two units of different kinds. */
static int
math_sum_families(
	const struct math_node *sum)
{
	const struct math_node *term;
	const char *family;
	const char *seen;
	size_t index;
	int number;
	int measured;
	int percent;
	int equal;

	/* The kinds the values have (a percentage goes with any unit). */
	seen = NULL;
	number = 0;
	measured = 0;
	for (index = 0; index < sum->count; index++) {
		term = sum->children[index];
		if (term->kind != MATH_LEAF)
			continue;
		if (term->unit[0] == '\0') {
			number = 1;
			continue;
		}
		measured = 1;
		percent = strcmp(term->unit, "%");
		if (percent == 0)
			continue;
		family = math_family(term->unit);
		if (seen != NULL) {
			equal = strcmp(seen, family);
			if (equal != 0)
				return EINVAL;
		}
		seen = family;
	}

	/* A plain number goes only with numbers. */
	if (number && measured)
		return EINVAL;

	/* Succeeded: the values go together. */
	return 0;
}

/* Gives the unit a unit's kind is written in: px for every length. */
static const char *
math_family(
	const char *unit)
{
	static const char *const own[] = { "deg", "s", "dppx", "hz", "fr" };
	size_t index;
	int equal;

	/* The other kinds name themselves; every other unit is a length. */
	for (index = 0; index < sizeof(own) / sizeof(own[0]); index++) {
		equal = strcmp(unit, own[index]);
		if (equal == 0)
			return own[index];
	}

	/* A length. */
	return "px";
}

/* Orders the terms of a sum: number, percentage, units in ASCII order, the rest as written. */
static void
math_sum_order(
	struct math_node *sum)
{
	struct math_node *term;
	struct math_node *previous;
	unsigned char negative;
	size_t index;
	size_t at;
	int rank;
	int before;
	int order;

	/* An insertion sort, which keeps the order of terms that compare as equal. */
	for (index = 1; index < sum->count; index++) {
		term = sum->children[index];
		negative = sum->negative[index];
		rank = math_rank(term);
		for (at = index; at > 0; at--) {
			previous = sum->children[at - 1U];
			before = math_rank(previous);
			if (before < rank)
				break;
			if (before == rank) {
				if (rank != 2)
					break;
				order = strcmp(previous->unit, term->unit);
				if (order <= 0)
					break;
			}
			sum->children[at] = previous;
			sum->negative[at] = sum->negative[at - 1U];
		}
		sum->children[at] = term;
		sum->negative[at] = negative;
	}
}

/* Gives where a term stands in a sum: 0 a number, 1 a percentage, 2 another value, 3 anything else. */
static int
math_rank(
	const struct math_node *node)
{
	int percent;

	/* Functions and products go last. */
	if (node->kind != MATH_LEAF)
		return 3;
	if (node->unit[0] == '\0')
		return 0;
	percent = strcmp(node->unit, "%");
	if (percent == 0)
		return 1;

	/* A value with a unit. */
	return 2;
}

/* Multiplies two parts of a product. */
static int
math_multiply(
	struct wb_arena *arena,
	struct math_node *left,
	struct math_node *right,
	struct math_node **out)
{
	struct math_node *part;
	int left_number;
	int right_number;
	int all;
	int typed;
	int error;

	/* What the parts are. */
	left_number = math_is_number(left);
	right_number = math_is_number(right);
	typed = 0;
	if (left->typed || right->typed)
		typed = 1;

	/* A number times a value is one value. */
	if (left->kind == MATH_LEAF && right->kind == MATH_LEAF && (left_number || right_number)) {
		if (left_number)
			error = math_leaf(arena, left->value * right->value, right->unit, out);
		else
			error = math_leaf(arena, left->value * right->value, left->unit, out);
		if (error != 0)
			return error;
		return 0;
	}

	/* A product with a division by a unit keeps its two parts. */
	if (typed) {
		error = math_pair(arena, MATH_PRODUCT, left, right, 1, out);
		if (error != 0)
			return error;
		return 0;
	}

	/* A number is distributed over a sum of values only. */
	if (left_number) {
		all = math_all_leaves(right);
		if (all) {
			error = math_scale(arena, right, left->value, out);
			if (error != 0)
				return error;
			return 0;
		}
	}
	if (right_number) {
		all = math_all_leaves(left);
		if (all) {
			error = math_scale(arena, left, right->value, out);
			if (error != 0)
				return error;
			return 0;
		}
	}

	/* A number times a quotient goes to its numerator. */
	if (left_number && right->kind == MATH_QUOTIENT) {
		error = math_multiply(arena, left, right->children[0], &part);
		if (error != 0)
			return error;
		error = math_pair(arena, MATH_QUOTIENT, part, right->children[1], 0, out);
		if (error != 0)
			return error;
		return 0;
	}
	if (right_number && left->kind == MATH_QUOTIENT) {
		error = math_multiply(arena, left->children[0], right, &part);
		if (error != 0)
			return error;
		error = math_pair(arena, MATH_QUOTIENT, part, left->children[1], 0, out);
		if (error != 0)
			return error;
		return 0;
	}

	/* Anything else is one flat product. */
	error = math_product_flat(arena, left, right, out);
	if (error != 0)
		return error;

	/* Succeeded: the product. */
	return 0;
}

/* Divides a part of a product by another. */
static int
math_divide(
	struct wb_arena *arena,
	struct math_node *left,
	struct math_node *right,
	struct math_node **out)
{
	struct math_node *inverse;
	int number;
	int typed;
	int error;

	/* A division by a number is a multiplication by its inverse. */
	number = math_is_number(right);
	if (number) {
		error = math_leaf(arena, 1.0 / right->value, "", &inverse);
		if (error != 0)
			return error;
		error = math_multiply(arena, left, inverse, out);
		if (error != 0)
			return error;
		return 0;
	}

	/* A divisor with a unit makes the whole keep its order. */
	typed = math_has_unit(right);
	if (left->typed || right->typed)
		typed = 1;
	error = math_pair(arena, MATH_QUOTIENT, left, right, typed, out);
	if (error != 0)
		return error;

	/* Succeeded: the quotient. */
	return 0;
}

/* Makes a node of two operands. */
static int
math_pair(
	struct wb_arena *arena,
	int kind,
	struct math_node *left,
	struct math_node *right,
	int typed,
	struct math_node **out)
{
	struct math_node *pair;
	int error;

	/* The node and its operands. */
	error = math_new(arena, kind, &pair);
	if (error != 0)
		return error;
	pair->typed = typed;
	error = math_append(arena, pair, left, 0);
	if (error != 0)
		return error;
	error = math_append(arena, pair, right, 0);
	if (error != 0)
		return error;

	/* Succeeded: the pair. */
	*out = pair;
	return 0;
}

/*
 * Makes one flat product of two parts: the numbers are one coefficient that
 * heads it, or goes into the first value with a unit, which heads it then; a
 * coefficient of 1 is not written.
 */
static int
math_product_flat(
	struct wb_arena *arena,
	struct math_node *left,
	struct math_node *right,
	struct math_node **out)
{
	struct math_node *factors;
	struct math_node *product;
	struct math_node *measured;
	struct math_node *head;
	struct math_node *parts[2];
	struct math_node *factor;
	double coefficient;
	size_t part;
	size_t index;
	int number;
	int error;

	/* The factors of both, the products among them opened. */
	error = math_new(arena, MATH_PRODUCT, &factors);
	if (error != 0)
		return error;
	parts[0] = left;
	parts[1] = right;
	for (part = 0; part < 2U; part++) {
		if (parts[part]->kind != MATH_PRODUCT) {
			error = math_append(arena, factors, parts[part], 0);
			if (error != 0)
				return error;
			continue;
		}
		for (index = 0; index < parts[part]->count; index++) {
			error = math_append(arena, factors, parts[part]->children[index], 0);
			if (error != 0)
				return error;
		}
	}

	/* The coefficient and the value with a unit. */
	coefficient = 1.0;
	measured = NULL;
	for (index = 0; index < factors->count; index++) {
		factor = factors->children[index];
		number = math_is_number(factor);
		if (number)
			coefficient *= factor->value;
		else if (factor->kind == MATH_LEAF && measured == NULL)
			measured = factor;
	}

	/* The head: that value times the coefficient, or the coefficient itself when it says anything. */
	head = NULL;
	if (measured != NULL) {
		error = math_leaf(arena, measured->value * coefficient, measured->unit, &head);
		if (error != 0)
			return error;
	} else if (coefficient != 1.0) {
		error = math_leaf(arena, coefficient, "", &head);
		if (error != 0)
			return error;
	}

	/* The head first, then every other factor as written. */
	error = math_new(arena, MATH_PRODUCT, &product);
	if (error != 0)
		return error;
	if (head != NULL) {
		error = math_append(arena, product, head, 0);
		if (error != 0)
			return error;
	}
	for (index = 0; index < factors->count; index++) {
		factor = factors->children[index];
		number = math_is_number(factor);
		if (number || factor == measured)
			continue;
		error = math_append(arena, product, factor, 0);
		if (error != 0)
			return error;
	}

	/* Succeeded: one factor is the factor itself. */
	*out = product;
	if (product->count == 1U)
		*out = product->children[0];
	return 0;
}

/* Multiplies each value of a sum of values by a number. */
static int
math_scale(
	struct wb_arena *arena,
	const struct math_node *sum,
	double factor,
	struct math_node **out)
{
	struct math_node *scaled;
	struct math_node *leaf;
	size_t index;
	int error;

	/* The sum again, each value times the number, in the order it has. */
	error = math_new(arena, MATH_SUM, &scaled);
	if (error != 0)
		return error;
	for (index = 0; index < sum->count; index++) {
		error = math_leaf(arena, sum->children[index]->value * factor, sum->children[index]->unit, &leaf);
		if (error != 0)
			return error;
		error = math_append(arena, scaled, leaf, sum->negative[index]);
		if (error != 0)
			return error;
	}

	/* Succeeded: the scaled sum. */
	*out = scaled;
	return 0;
}

/* Tells whether a node is a plain number. */
static int
math_is_number(
	const struct math_node *node)
{
	/* A leaf without a unit. */
	if (node->kind != MATH_LEAF || node->unit[0] != '\0')
		return 0;

	/* A number. */
	return 1;
}

/* Tells whether a node is a sum of values only. */
static int
math_all_leaves(
	const struct math_node *node)
{
	size_t index;

	/* Anything but a sum, or a sum with a function or a product, is not. */
	if (node->kind != MATH_SUM)
		return 0;
	for (index = 0; index < node->count; index++) {
		if (node->children[index]->kind != MATH_LEAF)
			return 0;
	}

	/* All values. */
	return 1;
}

/* Tells whether a part has a value with a unit outside every function. */
static int
math_has_unit(
	const struct math_node *node)
{
	size_t index;
	int found;

	/* A function hides what is inside it. */
	if (node->kind == MATH_CALL)
		return 0;
	if (node->kind == MATH_LEAF && node->unit[0] != '\0')
		return 1;
	for (index = 0; index < node->count; index++) {
		found = math_has_unit(node->children[index]);
		if (found)
			return 1;
	}

	/* None. */
	return 0;
}

/* Tells whether a node is a value that is known without an element: a number or an absolute unit. */
static int
math_is_absolute(
	const struct math_node *node)
{
	static const char *const units[] = { "", "px", "deg", "s", "dppx", "hz" };
	size_t index;
	int equal;

	/* Only a value can be. */
	if (node->kind != MATH_LEAF)
		return 0;
	for (index = 0; index < sizeof(units) / sizeof(units[0]); index++) {
		equal = strcmp(node->unit, units[index]);
		if (equal == 0)
			return 1;
	}

	/* A relative unit or a percentage. */
	return 0;
}

/*
 * Gives the node a function is written as: min() and max() of one argument are
 * that argument, clamp() without a bound is min() or max(), and a function of
 * known values is its value.  start is the function's first token and the
 * reader stands after its last.
 */
static int
math_make_call(
	struct math_reader *reader,
	size_t start,
	struct math_node *call,
	struct math_node **out)
{
	struct math_node *written;
	struct math_node *value;
	size_t index;
	int clamp_order;
	int min_order;
	int max_order;
	int known;
	int absolute;
	int error;

	/* Which of the functions with their own rules it is. */
	min_order = strcmp(call->name, "min");
	max_order = strcmp(call->name, "max");
	clamp_order = strcmp(call->name, "clamp");

	/* min() and max() of one argument are the argument. */
	if ((min_order == 0 || max_order == 0) && call->count == 1U) {
		*out = call->children[0];
		return 0;
	}

	/* Known arguments, none aside, make the function's value known. */
	known = 0;
	if (call->count != 0U)
		known = 1;
	for (index = 0; index < call->count; index++) {
		if (call->children[index]->kind == MATH_NONE)
			continue;
		absolute = math_is_absolute(call->children[index]);
		if (!absolute)
			known = 0;
	}

	/* clamp() without a bound is written as what it is. */
	written = call;
	if (clamp_order == 0) {
		error = math_make_clamp(reader, call, &written);
		if (error != 0)
			return error;
	}

	/* The value, worked out as a value's math is. */
	if (known) {
		value = NULL;
		error = math_fold(reader, start, &value);
		if (error != 0)
			return error;
		if (value != NULL) {
			*out = value;
			return 0;
		}
	}

	/* Succeeded: the function as written. */
	*out = written;
	return 0;
}

/* Gives clamp() with none as a bound as min() or max(), or the value alone when both are none. */
static int
math_make_clamp(
	struct math_reader *reader,
	struct math_node *call,
	struct math_node **out)
{
	struct math_node *other;
	int low_none;
	int high_none;
	int error;

	/* Which bounds are none. */
	low_none = 0;
	if (call->children[0]->kind == MATH_NONE)
		low_none = 1;
	high_none = 0;
	if (call->children[2]->kind == MATH_NONE)
		high_none = 1;
	*out = call;
	if (!low_none && !high_none)
		return 0;
	if (low_none && high_none) {
		*out = call->children[1];
		return 0;
	}

	/* The function that does the same with the one bound. */
	error = math_new(reader->arena, MATH_CALL, &other);
	if (error != 0)
		return error;
	if (low_none) {
		other->name = "min";
		error = math_append(reader->arena, other, call->children[1], 0);
		if (error != 0)
			return error;
		error = math_append(reader->arena, other, call->children[2], 0);
	} else {
		other->name = "max";
		error = math_append(reader->arena, other, call->children[0], 0);
		if (error != 0)
			return error;
		error = math_append(reader->arena, other, call->children[1], 0);
	}
	if (error != 0)
		return error;

	/* Succeeded: min() or max(). */
	*out = other;
	return 0;
}

/* Works out a function of known values as a value's math is; *out stays NULL when it is not one value. */
static int
math_fold(
	struct math_reader *reader,
	size_t start,
	struct math_node **out)
{
	struct css_token *folded;
	struct math_node *value;
	size_t folded_count;
	int calculated;
	int error;

	/* The tokens of the function, folded. */
	folded = NULL;
	folded_count = 0U;
	error = css_math_fold_constants(reader->arena, reader->tokens + start, reader->at - start, &folded, &folded_count);
	if (error != 0)
		return error;

	/* A value is written as a calc() the folding made; anything else is left. */
	if (folded_count == 0U || !folded[0].synthesized || folded[0].type != CSS_TOKEN_FUNCTION)
		return 0;
	calculated = css_ident_equal(&folded[0], "calc");
	if (!calculated)
		return 0;
	error = math_read(reader->arena, folded, folded_count, &value);
	if (error == EINVAL)
		return 0;
	if (error != 0)
		return error;

	/* Succeeded: one value, or nothing. */
	if (value->kind == MATH_LEAF)
		*out = value;
	return 0;
}

/* Writes the whole of a function: calc() around it unless it is a function that stands alone. */
static int
math_write_top(
	const struct math_node *root,
	struct wb_units *out)
{
	size_t functions;
	size_t index;
	int equal;
	int alone;
	int error;

	/* Whether the root is a function that stands by itself. */
	alone = 0;
	functions = sizeof(math_functions) / sizeof(math_functions[0]);
	if (root->kind == MATH_CALL) {
		for (index = 0; index < functions; index++) {
			equal = strcmp(root->name, math_functions[index].name);
			if (equal == 0)
				alone = math_functions[index].alone;
		}
	}
	if (alone) {
		error = math_write(root, 0, 0, out);
		if (error != 0)
			return error;
		return 0;
	}

	/* Anything else is inside calc(). */
	error = math_write_ascii("calc(", out);
	if (error != 0)
		return error;
	error = math_write(root, 0, 0, out);
	if (error != 0)
		return error;
	error = math_write_ascii(")", out);
	if (error != 0)
		return error;

	/* Succeeded: the function is written. */
	return 0;
}

/*
 * Writes a node; operand nonzero puts an operation in parentheses, and inside
 * nonzero says it is within a function's arguments.
 */
static int
math_write(
	const struct math_node *node,
	int operand,
	int inside,
	struct wb_units *out)
{
	const char *separator;
	size_t index;
	int error;

	/* A value, a none and a function. */
	if (node->kind == MATH_LEAF) {
		error = math_write_leaf(node->value, node->unit, inside, out);
		if (error != 0)
			return error;
		return 0;
	}
	if (node->kind == MATH_NONE) {
		error = math_write_ascii("none", out);
		if (error != 0)
			return error;
		return 0;
	}
	if (node->kind == MATH_CALL) {
		error = math_write_ascii(node->name, out);
		if (error == 0)
			error = math_write_ascii("(", out);
		if (error == 0 && node->strategy != NULL) {
			error = math_write_ascii(node->strategy, out);
			if (error == 0)
				error = math_write_ascii(", ", out);
		}
		for (index = 0; error == 0 && index < node->count; index++) {
			if (index != 0U)
				error = math_write_ascii(", ", out);
			if (error == 0)
				error = math_write(node->children[index], 0, 1, out);
		}
		if (error == 0)
			error = math_write_ascii(")", out);
		if (error != 0)
			return error;
		return 0;
	}

	/* An operation inside another is in parentheses. */
	if (operand) {
		error = math_write_ascii("(", out);
		if (error != 0)
			return error;
	}
	if (node->kind == MATH_SUM) {
		error = math_write_sum(node, inside, out);
		if (error != 0)
			return error;
	} else {
		separator = " * ";
		if (node->kind == MATH_QUOTIENT)
			separator = " / ";
		for (index = 0; index < node->count; index++) {
			if (index != 0U) {
				error = math_write_ascii(separator, out);
				if (error != 0)
					return error;
			}
			error = math_write(node->children[index], 1, inside, out);
			if (error != 0)
				return error;
		}
	}
	if (operand) {
		error = math_write_ascii(")", out);
		if (error != 0)
			return error;
	}

	/* Succeeded: the operation is written. */
	return 0;
}

/* Writes the terms of a sum with their operators. */
static int
math_write_sum(
	const struct math_node *sum,
	int inside,
	struct wb_units *out)
{
	const struct math_node *term;
	size_t index;
	int below;
	int error;

	/* The first term as it is; each other with + or -. */
	for (index = 0; index < sum->count; index++) {
		term = sum->children[index];
		below = 0;
		if (index != 0U && term->kind == MATH_LEAF && term->value < 0.0)
			below = 1;

		/* A negative value after the first is subtracted as its opposite. */
		if (below) {
			error = math_write_ascii(" - ", out);
			if (error == 0)
				error = math_write_leaf(-term->value, term->unit, inside, out);
			if (error != 0)
				return error;
			continue;
		}
		error = 0;
		if (index != 0U && sum->negative[index])
			error = math_write_ascii(" - ", out);
		else if (index != 0U)
			error = math_write_ascii(" + ", out);
		else if (sum->negative[index])
			error = math_write_ascii("-1 * ", out);
		if (error == 0)
			error = math_write(term, 1, inside, out);
		if (error != 0)
			return error;
	}

	/* Succeeded: the sum is written. */
	return 0;
}

/*
 * Writes a number and its unit; a number that is not finite is a constant
 * times one of the unit.  A negative zero keeps its sign within a function's
 * arguments (inside), where it tells one result from another (1 / sign(-0em)).
 */
static int
math_write_leaf(
	double value,
	const char *unit,
	int inside,
	struct wb_units *out)
{
	char text[32];
	int finite;
	int not_number;
	int minus;
	int error;

	/* The number: the constants, and a zero, without its sign outside a function. */
	finite = isfinite(value);
	not_number = isnan(value);
	minus = signbit(value);
	if (not_number)
		strcpy(text, "NaN");
	else if (!finite && value < 0.0)
		strcpy(text, "-infinity");
	else if (!finite)
		strcpy(text, "infinity");
	else if (value == 0.0 && inside && minus)
		strcpy(text, "-0");
	else if (value == 0.0)
		strcpy(text, "0");
	else
		snprintf(text, sizeof(text), "%.6g", value);
	error = math_write_ascii(text, out);
	if (error != 0)
		return error;

	/* The unit. */
	if (!finite && unit[0] != '\0') {
		error = math_write_ascii(" * 1", out);
		if (error != 0)
			return error;
	}
	error = math_write_ascii(unit, out);
	if (error != 0)
		return error;

	/* Succeeded: the number is written. */
	return 0;
}

/* Appends ASCII text. */
static int
math_write_ascii(
	const char *text,
	struct wb_units *out)
{
	size_t index;
	uint16_t unit;
	int error;

	/* One unit at a time. */
	for (index = 0; text[index] != '\0'; index++) {
		unit = (uint16_t)(unsigned char)text[index];
		error = wb_units_append(out, &unit, 1U);
		if (error != 0)
			return error;
	}

	/* Succeeded: the text is appended. */
	return 0;
}
