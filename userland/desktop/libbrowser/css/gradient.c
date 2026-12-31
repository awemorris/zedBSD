/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The parsing of the gradient functions: linear-gradient(), radial-gradient()
 * and conic-gradient(), and their repeating-* forms
 * (https://drafts.csswg.org/css-images-3/#gradients and
 * https://drafts.csswg.org/css-images-4/#gradients).  A gradient is an
 * optional first argument that sets its geometry (a direction, a shape with a
 * size and a center, or a rotation with a center) and a list of color stops
 * with transition hints between them.  The -webkit- forms of the linear and
 * radial ones keep the older grammar other browsers still read: a linear
 * one names the side or corner it starts from and measures its angle from the
 * right counterclockwise, and a radial one has its center, then its shape and
 * size, as arguments of their own; their stops have no transition hints.
 * -webkit-gradient(linear, ...), older still, runs between two points and
 * has its stops as from(), color-stop() and to(); it is made into the
 * linear gradient that paints the same.  -webkit-cross-fade() of two
 * gradients (or of such cross-fades) is a gradient too, which paints the two
 * mixed.
 */

#include "css/internal.h"

#include <errno.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* The most words in the first argument of a radial or conic gradient: a shape, a size, "at" and a position. */
#define GRADIENT_WORDS	12

/* The farthest a position or a length of a gradient is held to when it is read, in pixels: the largest computed length. */
#define GRADIENT_PIXELS_MAX	33554432.0f

/*
 * One component of a gradient's argument: the tokens of one word (a keyword,
 * a number or a dimension) or of one math function, in the parse's tokens.
 */
struct gradient_word {
	const struct css_token *tokens;
	size_t count;
};

/* One gradient function: what its name stands for. */
struct gradient_name {
	const char *name;
	int kind;
	unsigned repeating;
	unsigned legacy;
};

/*
 * The gradient functions, looked up by name.
 *
 * It is a constant table: the order does not matter, and every name stands for one kind of gradient
 * and for whether its stops repeat.
 */
static const struct gradient_name gradient_names[] = {
	{ "linear-gradient", CSS_GRADIENT_LINEAR, 0, 0 },
	{ "repeating-linear-gradient", CSS_GRADIENT_LINEAR, 1, 0 },
	{ "radial-gradient", CSS_GRADIENT_RADIAL, 0, 0 },
	{ "repeating-radial-gradient", CSS_GRADIENT_RADIAL, 1, 0 },
	{ "conic-gradient", CSS_GRADIENT_CONIC, 0, 0 },
	{ "repeating-conic-gradient", CSS_GRADIENT_CONIC, 1, 0 },
	{ "-webkit-linear-gradient", CSS_GRADIENT_LINEAR, 0, 1 },
	{ "-webkit-repeating-linear-gradient", CSS_GRADIENT_LINEAR, 1, 1 },
	{ "-webkit-radial-gradient", CSS_GRADIENT_RADIAL, 0, 1 },
	{ "-webkit-repeating-radial-gradient", CSS_GRADIENT_RADIAL, 1, 1 },
	{ "-webkit-gradient", CSS_GRADIENT_LINEAR, 0, 1 },
	{ NULL, 0, 0, 0 }
};

static const struct gradient_name *gradient_name_of(const struct css_token *token);
static int gradient_parse(struct css_parse *parse, const struct css_token *tokens, size_t count, unsigned fades, const struct css_gradient **gradient);
static int gradient_cross_fade(struct css_parse *parse, const struct css_token *tokens, size_t count, unsigned fades, const struct css_gradient **gradient);
static size_t gradient_component(const struct css_token *tokens, size_t count);
static void gradient_trim(const struct css_token *tokens, size_t *start, size_t *end);
static int gradient_angle(const struct css_token *token, float *degrees);
static int gradient_angle_or_zero(const struct css_token *token, float *degrees);
static int gradient_word_angle(const struct gradient_word *word, float *degrees);
static int gradient_side(const struct css_token *token, unsigned *side);
static int gradient_direction(const struct css_token *tokens, size_t count, struct css_gradient *made);
static int gradient_words(const struct css_token *tokens, size_t count, struct gradient_word *words, size_t *found);
static int gradient_length(struct css_parse *parse, const struct gradient_word *word, struct css_gradient_length *length);
static int gradient_negative(const struct gradient_word *word);
static int gradient_percentage(const struct gradient_word *word);
static int gradient_keyword(const struct css_token *token);
static int gradient_extent_keyword(const struct css_token *token, unsigned *extent);
static void gradient_edge(int keyword, struct css_gradient_length *place);
static int gradient_offset(struct css_parse *parse, int keyword, const struct css_gradient_length *length, struct css_gradient_length *place);
static int gradient_from_end(struct css_parse *parse, const struct css_value *declared, struct css_gradient_length *place);
static int gradient_center(struct css_parse *parse, const struct gradient_word *words, size_t count, struct css_gradient_length *at);
static int gradient_radial(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_gradient *made);
static int gradient_conic(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_gradient *made);
static int gradient_math(const struct css_token *token);
static int gradient_declared(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_value **declared);
static float gradient_resolve(const struct css_gradient *gradient, const struct css_length *length, float whole);
static int gradient_conic_calc_sum(const struct css_token *tokens, size_t count, size_t *index, double *value, int *is_angle);
static int gradient_conic_calc_prod(const struct css_token *tokens, size_t count, size_t *index, double *value, int *is_angle);
static int gradient_conic_calc_atom(const struct css_token *tokens, size_t count, size_t *index, double *value, int *is_angle);
static int gradient_conic_calc(const struct css_token *tokens, size_t count, float *degrees);
static int gradient_position(struct css_parse *parse, const struct css_token *tokens, size_t count, int kind, struct css_gradient_stop *stop);
static int gradient_entry(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_gradient *made);
static unsigned gradient_opposite(unsigned side);
static int gradient_legacy_direction(const struct css_token *tokens, size_t count, struct css_gradient *made);
static int gradient_legacy_shape(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_gradient *made);
static int gradient_legacy_radial(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_gradient *made, int *first);
static int gradient_geometry(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_gradient *made);
static int gradient_points(const struct css_token *tokens, size_t count, struct css_gradient *made);
static int gradient_point(const struct css_token *tokens, size_t count, struct css_gradient_length *place);
static float gradient_number(const struct css_token *token);
static int gradient_points_stop(const struct css_token *tokens, size_t count, struct css_gradient *made);
static int gradient_points_line(const struct css_gradient_length *from, const struct css_gradient_length *to, struct css_gradient *made);
static void gradient_method_write(int space, int hue, int usual, char *text, size_t size);
static int gradient_default_space(const struct css_gradient *gradient);
static void gradient_stop_channels(const struct css_gradient_stop *stop, double channels[4]);
static int gradient_stops_legacy(const struct css_token *tokens, size_t count);
static int gradient_values_dynamic(const struct css_token *tokens, size_t count);
static size_t gradient_first_comma(const struct css_token *tokens, size_t count);
static int gradient_tidy_function(const struct wb_units *source, const struct css_token *tokens, size_t count, int kind, size_t *copied, struct wb_units *out, int *rewritten);
static int gradient_tidy_geometry(const struct wb_units *source, const struct css_token *tokens, size_t first, size_t last, int drop_ellipse, struct wb_units *out);
static int gradient_ellipse_redundant(const struct css_token *tokens, size_t first, size_t last);
static int gradient_append_ascii(struct wb_units *out, const char *text);

/*
 * Tells whether a token is the function token of one of the gradient functions.
 */
int
css_gradient_function(
	const struct css_token *token)
{
	const struct gradient_name *found;

	/* Only a function token has one of the names. */
	if (token->type != CSS_TOKEN_FUNCTION)
		return 0;
	found = gradient_name_of(token);
	if (found == NULL)
		return 0;

	/* Succeeded: it is one of them. */
	return 1;
}

/*
 * Tells whether the tokens of an image start as a gradient does: a gradient
 * function, or a cross-fade whose first argument is one (through as many
 * cross-fades as there are).
 */
int
css_gradient_image(
	const struct css_token *tokens,
	size_t count)
{
	size_t index;
	int named;
	int found;

	/* Goes in through the first argument of each cross-fade. */
	index = 0;
	while (index < count) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE && index > 0) {
			index++;
			continue;
		}
		if (tokens[index].type != CSS_TOKEN_FUNCTION)
			return 0;

		/* Any other function ends the way in: a gradient's or not. */
		named = css_ident_equal(&tokens[index], "-webkit-cross-fade");
		if (!named) {
			found = css_gradient_function(&tokens[index]);
			return found;
		}
		index++;
	}

	/* A cross-fade with nothing in it is no gradient. */
	return 0;
}

/*
 * Parses the tokens of a gradient function: the function token through its
 * closing parenthesis.
 */
int
css_gradient_parse(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	const struct css_gradient **gradient)
{
	int error;

	/* Read as one that stands in no cross-fade. */
	error = gradient_parse(parse, tokens, count, 0, gradient);
	if (error != 0)
		return error;

	/* Succeeded: the gradient. */
	return 0;
}

/*
 * Copies a gradient's color stops without its transition hints.
 */
unsigned
css_gradient_color_stops(
	const struct css_gradient *gradient,
	struct css_gradient *stripped)
{
	unsigned index;

	/* The geometry as it is, and no entries yet. */
	*stripped = *gradient;
	stripped->count = 0;

	/* Each entry that is a color stop. */
	for (index = 0; index < gradient->count; index++) {
		if (gradient->stops[index].hint != 0)
			continue;
		stripped->stops[stripped->count] = gradient->stops[index];
		stripped->count++;
	}

	/* Succeeded: the number of color stops. */
	return stripped->count;
}

/*
 * The computed length of a position or a length of a gradient that kept one:
 * its value is beside what holds the unit and the offset.
 */
struct css_length
css_gradient_held_length(
	float value,
	const union css_gradient_held *held)
{
	struct css_length length;

	/* The three fields of a computed length. */
	length.value = value;
	length.unit = held->computed.unit;
	length.offset = held->computed.offset;

	/* Succeeded: the length. */
	return length;
}

/*
 * Where a stop is along a gradient line of so many pixels, in pixels, for a
 * stop whose position is a computed length (CSS_GRADIENT_AT_LENGTH).
 */
float
css_gradient_stop_at(
	const struct css_gradient *gradient,
	const struct css_gradient_stop *stop,
	float line)
{
	struct css_length length;
	float pixels;

	/* The length against the line. */
	length = css_gradient_held_length(stop->position, &stop->held);
	pixels = gradient_resolve(gradient, &length, line);

	/* Succeeded: the place in pixels. */
	return pixels;
}

/*
 * A length of a radial or conic gradient's geometry in the pixels of its
 * bitmap, against a whole of so many of them (the width or the height).
 */
float
css_gradient_length_at(
	const struct css_gradient *gradient,
	const struct css_gradient_length *length,
	float whole)
{
	struct css_length computed;
	float pixels;

	/* A computed length is measured and scaled when it is read; the others are a sum already in the bitmap's pixels. */
	if (length->kept != 0) {
		computed = css_gradient_held_length(length->percent, &length->held);
		pixels = gradient_resolve(gradient, &computed, whole);
	} else {
		pixels = length->percent * whole / 100.0f + length->pixels;
	}

	/* Succeeded: the pixels. */
	return pixels;
}

/*
 * The colors between each two adjacent stops of a gradient (without hints) mixed in its space when that is not sRGB:
 * CSS_GRADIENT_RAMP colors from one stop to the next for each pair, in the arena.
 */
int
css_gradient_ramp(
	const struct css_gradient *gradient,
	struct wb_arena *arena,
	const uint32_t **ramp)
{
	struct css_color mixed;
	double from[4];
	double to[4];
	double out[4];
	uint32_t *colors;
	unsigned pair;
	unsigned step;
	int space;

	/* sRGB mixes the 8-bit channels as they are drawn, and one stop has nothing between. */
	*ramp = NULL;
	space = css_gradient_space(gradient);
	if (space == CSS_COLOR_SPACE_SRGB || gradient->count < 2U)
		return 0;
	colors = wb_arena_alloc(arena, (size_t)(gradient->count - 1U) * CSS_GRADIENT_RAMP * sizeof(uint32_t));
	if (colors == NULL)
		return ENOMEM;

	/* Each pair of stops: the colors from the first to the second. */
	memset(&mixed, 0, sizeof(mixed));
	for (pair = 0; pair + 1U < gradient->count; pair++) {
		gradient_stop_channels(&gradient->stops[pair], from);
		gradient_stop_channels(&gradient->stops[pair + 1U], to);
		for (step = 0; step < CSS_GRADIENT_RAMP; step++) {
			css_color_interpolate(space, gradient->hue, from, to, (double)step / (double)(CSS_GRADIENT_RAMP - 1U), out);
			memcpy(mixed.c, out, sizeof(mixed.c));
			mixed.alpha = out[3];
			colors[(size_t)pair * CSS_GRADIENT_RAMP + step] = css_color_pack(&mixed);
		}
	}

	/* Succeeded: the ramp. */
	*ramp = colors;
	return 0;
}

/*
 * Gives the space a gradient's colors mix in: the written one, or the default its stops give it.
 */
int
css_gradient_space(
	const struct css_gradient *gradient)
{
	int usual;

	/* A written space is the one. */
	if (gradient->method != 0)
		return gradient->space;
	usual = gradient_default_space(gradient);

	/* Succeeded: the default of the stops. */
	return usual;
}

/* Writes a gradient's color interpolation method; empty when it is the default of its stops. */
void
css_gradient_method_text(
	const struct css_gradient *gradient,
	char *text,
	size_t size)
{
	int space;
	int usual;

	/* The default of the stops is left out, written or not. */
	space = css_gradient_space(gradient);
	usual = gradient_default_space(gradient);
	gradient_method_write(space, gradient->hue, usual, text, size);
}

/*
 * Writes the gradients of a declared value as they are serialized: the geometry, then the color interpolation method
 * when it is not the default one its stops give it, and no "ellipse" when two sizes say it.  *handled is 0 when the value
 * has nothing to rewrite, or a var() or the like, and stays as written.
 */
int
css_gradient_tidy(
	const struct vm_string *value,
	struct wb_units *out,
	int *handled)
{
	const struct gradient_name *name;
	struct wb_units source;
	struct wb_arena arena;
	struct css_token *tokens;
	size_t count;
	size_t index;
	size_t copied;
	size_t length;
	int dynamic;
	int rewritten;
	int error;

	/* The value's text and its tokens. */
	*handled = 0;
	wb_units_init(&source);
	wb_arena_init(&arena, 0);
	error = vm_string_append_units(value, &source);
	if (error != 0)
		goto done;
	error = css_tokenize(&arena, source.data, source.length, &tokens, &count);
	if (error != 0)
		goto done;
	while (count > 0 && (tokens[count - 1U].type == CSS_TOKEN_EOF || tokens[count - 1U].type == CSS_TOKEN_WHITESPACE))
		count--;

	/* A value that takes a variable is worked out later, so it is left as written. */
	dynamic = gradient_values_dynamic(tokens, count);
	if (dynamic)
		goto done;

	/* Each standard gradient function, wherever it stands (a cross-fade, an image-set, a layer of a list). */
	copied = 0;
	rewritten = 0;
	for (index = 0; index < count; index++) {
		/* Only a function token of one of the gradients, the -webkit- forms keeping their own grammar. */
		if (tokens[index].type != CSS_TOKEN_FUNCTION)
			continue;
		name = gradient_name_of(&tokens[index]);
		if (name == NULL || name->legacy != 0)
			continue;

		/* The function, through its closing parenthesis, rewritten when it needs to be. */
		length = gradient_component(tokens + index, count - index);
		error = gradient_tidy_function(&source, tokens + index, length, name->kind, &copied, out, &rewritten);
		if (error != 0)
			goto done;
		index += length - 1U;
	}

	/* What follows the last change, when there was one. */
	if (rewritten) {
		error = wb_units_append(out, source.data + copied, source.length - copied);
		if (error != 0)
			goto done;
		*handled = 1;
	}

done:
	wb_arena_release(&arena);
	wb_units_release(&source);
	return error;
}

/* Parses a gradient function, or a cross-fade of two, that stands inside so many cross-fades. */
static int
gradient_parse(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	unsigned fades,
	const struct css_gradient **gradient)
{
	const struct gradient_name *name;
	struct css_gradient *made;
	size_t start;
	size_t index;
	size_t end;
	size_t span;
	int depth;
	int first;
	int faded;
	int error;

	/* The function with its closing parenthesis. */
	if (count < 3U || tokens[0].type != CSS_TOKEN_FUNCTION || tokens[count - 1U].type != CSS_TOKEN_CLOSE_PAREN)
		return EINVAL;

	/* A cross-fade has a grammar of its own. */
	faded = css_ident_equal(&tokens[0], "-webkit-cross-fade");
	if (faded) {
		error = gradient_cross_fade(parse, tokens + 1U, count - 2U, fades, gradient);
		return error;
	}
	name = gradient_name_of(&tokens[0]);
	if (name == NULL)
		return EINVAL;

	/* The gradient, to the parse's arena. */
	made = wb_arena_alloc(parse->arena, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	memset(made, 0, sizeof(*made));
	made->kind = name->kind;
	made->repeating = name->repeating;
	made->legacy = name->legacy;

	/* The form with two points has a grammar of its own. */
	if (css_ident_equal(&tokens[0], "-webkit-gradient")) {
		error = gradient_points(tokens + 1U, count - 2U, made);
		if (error == 0)
			*gradient = made;
		return error;
	}

	/* A linear gradient points to the bottom unless told otherwise. */
	if (made->kind == CSS_GRADIENT_LINEAR)
		made->angle = 180.0f;

	/* A radial gradient is an ellipse that reaches the farthest corner, and a radial or conic one is centered. */
	if (made->kind == CSS_GRADIENT_RADIAL) {
		made->extent[0] = CSS_GRADIENT_FARTHEST_CORNER;
		made->extent[1] = CSS_GRADIENT_FARTHEST_CORNER;
	}
	if (made->kind != CSS_GRADIENT_LINEAR) {
		made->at[0].percent = 50.0f;
		made->at[1].percent = 50.0f;
	}

	/* Each argument, up to a comma outside any nested function. */
	first = 1;
	start = 1;
	depth = 0;
	end = count - 1U;
	for (index = 1; index <= end; index++) {
		if (index < end) {
			if (tokens[index].type == CSS_TOKEN_FUNCTION || tokens[index].type == CSS_TOKEN_OPEN_PAREN)
				depth++;
			if (tokens[index].type == CSS_TOKEN_CLOSE_PAREN)
				depth--;
			if (tokens[index].type != CSS_TOKEN_COMMA || depth != 0)
				continue;
		}

		/* An empty argument is not one. */
		span = index - start;
		if (span == 0)
			return EINVAL;

		/* The first argument sets the geometry when it is one that does (a -webkit- radial gradient's first two can). */
		if (first) {
			error = EINVAL;
			if (made->legacy && made->kind == CSS_GRADIENT_RADIAL) {
				error = gradient_legacy_radial(parse, tokens + start, span, made, &first);
			} else {
				first = 0;
				if (made->legacy && made->kind == CSS_GRADIENT_LINEAR)
					error = gradient_legacy_direction(tokens + start, span, made);
				if (!made->legacy)
					error = gradient_geometry(parse, tokens + start, span, made);
			}
			if (error == ENOMEM)
				return error;
			if (error == 0) {
				start = index + 1U;
				continue;
			}
		}

		/* Any other argument is a color stop or a transition hint. */
		error = gradient_entry(parse, tokens + start, span, made);
		if (error != 0)
			return error;
		start = index + 1U;
	}

	/* A gradient has a color stop, and its list does not end with a hint. */
	if (made->count < 1U)
		return EINVAL;
	if (made->stops[made->count - 1U].hint != 0)
		return EINVAL;

	/* A -webkit- gradient has no hints at all. */
	for (index = 0; made->legacy && index < made->count; index++) {
		if (made->stops[index].hint != 0)
			return EINVAL;
	}

	/* Succeeded: the gradient. */
	*gradient = made;
	return 0;
}

/*
 * Reads the arguments of -webkit-cross-fade() of two gradients (between its parentheses), which stands inside so many
 * cross-fades: the gradient, a comma, the gradient, a comma and the second's share.
 */
static int
gradient_cross_fade(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	unsigned fades,
	const struct css_gradient **gradient)
{
	const struct css_gradient *parts[2];
	struct css_gradient *made;
	double share;
	size_t start;
	size_t index;
	size_t first;
	size_t last;
	size_t component;
	int depth;
	int found;
	int error;
	unsigned part;

	/* A cross-fade too deep is refused, so that no page makes the reading go deeper than that. */
	if (fades >= CSS_GRADIENT_FADES)
		return EINVAL;

	/* Two gradients, each before a comma outside any nested function. */
	start = 0;
	for (part = 0; part < 2U; part++) {
		depth = 0;
		for (index = start; index < count; index++) {
			if (tokens[index].type == CSS_TOKEN_FUNCTION || tokens[index].type == CSS_TOKEN_OPEN_PAREN)
				depth++;
			if (tokens[index].type == CSS_TOKEN_CLOSE_PAREN)
				depth--;
			if (tokens[index].type == CSS_TOKEN_COMMA && depth == 0)
				break;
		}
		if (index >= count)
			return EINVAL;

		/* The argument without the whitespace around it, which is one function and nothing else. */
		last = index - start;
		gradient_trim(tokens + start, &first, &last);
		if (first == last)
			return EINVAL;
		found = css_gradient_image(tokens + start + first, last - first);
		if (!found)
			return EINVAL;
		component = gradient_component(tokens + start + first, last - first);
		if (component != last - first)
			return EINVAL;
		error = gradient_parse(parse, tokens + start + first, last - first, fades + 1U, &parts[part]);
		if (error != 0)
			return error;
		start = index + 1U;
	}

	/* The share of the second one. */
	error = css_cross_fade_share(tokens + start, count - start, &share);
	if (error != 0)
		return error;

	/* The cross-fade, to the parse's arena. */
	made = wb_arena_alloc(parse->arena, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	memset(made, 0, sizeof(*made));
	made->kind = CSS_GRADIENT_CROSS_FADE;
	made->fade_from = parts[0];
	made->fade_to = parts[1];
	made->fade_share = (float)share;

	/* One deeper than the deeper of its two. */
	made->fade_depth = parts[0]->fade_depth + 1U;
	if (parts[1]->fade_depth >= made->fade_depth)
		made->fade_depth = parts[1]->fade_depth + 1U;

	/* Succeeded: the cross-fade. */
	*gradient = made;
	return 0;
}

/*
 * Reads the first argument of a standard gradient: its geometry, and its color interpolation method before or after
 * it, either of them alone; EINVAL when it is not one.
 */
static int
gradient_geometry(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_gradient *made)
{
	size_t first;
	size_t last;
	size_t index;
	size_t after;
	size_t from;
	size_t to;
	int space;
	int hue;
	int method;
	int depth;
	int error;

	/* The method starts at "in", the first word or one that ends the argument. */
	gradient_trim(tokens, &first, &count);
	last = count;
	space = CSS_COLOR_SPACE_SRGB;
	hue = CSS_HUE_SHORTER;
	method = 0;
	from = first;
	to = last;
	depth = 0;
	for (index = first; index < last; index++) {
		/* Only a word outside any function or parenthesis can be the method's "in". */
		if (tokens[index].type == CSS_TOKEN_FUNCTION || tokens[index].type == CSS_TOKEN_OPEN_PAREN)
			depth++;
		if (tokens[index].type == CSS_TOKEN_CLOSE_PAREN && depth > 0)
			depth--;
		if (depth != 0 || tokens[index].type != CSS_TOKEN_IDENT || !css_ident_equal(&tokens[index], "in"))
			continue;
		after = index;
		error = css_color_method(tokens, last, &after, &space, &hue);
		if (error != 0)
			return error;
		method = 1;
		if (index == first) {
			from = after;
		} else {
			while (after < last && tokens[after].type == CSS_TOKEN_WHITESPACE)
				after++;
			if (after != last)
				return EINVAL;
			to = index;
		}
		break;
	}

	/* The geometry of the gradient's kind, when there is one besides the method. */
	while (from < to && tokens[from].type == CSS_TOKEN_WHITESPACE)
		from++;
	if (from < to) {
		error = EINVAL;
		if (made->kind == CSS_GRADIENT_LINEAR)
			error = gradient_direction(tokens + from, to - from, made);
		if (made->kind == CSS_GRADIENT_RADIAL)
			error = gradient_radial(parse, tokens + from, to - from, made);
		if (made->kind == CSS_GRADIENT_CONIC)
			error = gradient_conic(parse, tokens + from, to - from, made);
		if (error != 0)
			return error;
	} else if (index >= last) {
		return EINVAL;
	}

	/* Succeeded: the method, when one is given. */
	made->space = space;
	made->hue = hue;
	made->method = method;
	return 0;
}

/* Looks a function token up in the table of gradient functions; NULL when it names none. */
static const struct gradient_name *
gradient_name_of(
	const struct css_token *token)
{
	size_t index;

	/* Compares the token's name with each. */
	for (index = 0; gradient_names[index].name != NULL; index++) {
		if (css_ident_equal(token, gradient_names[index].name))
			return &gradient_names[index];
	}

	/* None of them. */
	return NULL;
}

/* Measures a component: one token, or a function to its closing parenthesis. */
static size_t
gradient_component(
	const struct css_token *tokens,
	size_t count)
{
	size_t index;
	int depth;

	/* A plain token is one. */
	if (tokens[0].type != CSS_TOKEN_FUNCTION && tokens[0].type != CSS_TOKEN_OPEN_PAREN)
		return 1;

	/* To the parenthesis that closes it. */
	depth = 0;
	for (index = 0; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_FUNCTION || tokens[index].type == CSS_TOKEN_OPEN_PAREN)
			depth++;
		if (tokens[index].type == CSS_TOKEN_CLOSE_PAREN)
			depth--;
		if (depth == 0)
			return index + 1U;
	}
	return count;
}

/* Narrows a span of tokens to the part between its leading and trailing whitespace: it starts at start and ends before end. */
static void
gradient_trim(
	const struct css_token *tokens,
	size_t *start,
	size_t *end)
{
	size_t first;
	size_t last;

	/* The first token that is not whitespace, and the end after the last. */
	first = 0;
	last = *end;
	while (first < last && tokens[first].type == CSS_TOKEN_WHITESPACE)
		first++;
	while (last > first && tokens[last - 1U].type == CSS_TOKEN_WHITESPACE)
		last--;

	/* Succeeded: the part. */
	*start = first;
	*end = last;
}

/* Reads an angle (a number with deg, grad, rad or turn) in degrees. */
static int
gradient_angle(
	const struct css_token *token,
	float *degrees)
{
	int error;

	/* Only a dimension. */
	if (token->type != CSS_TOKEN_DIMENSION)
		return EINVAL;

	/* An angle's unit, its number held finite. */
	error = css_parse_angle_component(token, 1U, degrees, NULL);
	if (error != 0)
		return error;

	/* Succeeded: the degrees. */
	return 0;
}

/* Reads an angle, or the unitless zero that the grammar allows in its place. */
static int
gradient_angle_or_zero(
	const struct css_token *token,
	float *degrees)
{
	/* The unitless zero. */
	if (token->type == CSS_TOKEN_NUMBER && token->number == 0) {
		*degrees = 0.0f;
		return 0;
	}

	/* An angle with its unit. */
	return gradient_angle(token, degrees);
}

/* Reads the angle one word says: an angle, the unitless zero, or a math function of angles. */
static int
gradient_word_angle(
	const struct gradient_word *word,
	float *degrees)
{
	int math;
	int error;

	/* One token. */
	if (word->count == 1U) {
		error = gradient_angle_or_zero(word->tokens, degrees);
		if (error != 0)
			return error;

		/* Succeeded: the degrees the token says. */
		return 0;
	}

	/* Otherwise a math function. */
	math = gradient_math(word->tokens);
	if (!math)
		return EINVAL;
	error = css_parse_angle_component(word->tokens, word->count, degrees, NULL);
	if (error != 0)
		return error;

	/* Succeeded: the degrees of the math function. */
	return 0;
}

/* Reads a side keyword. */
static int
gradient_side(
	const struct css_token *token,
	unsigned *side)
{
	/* Only an identifier. */
	if (token->type != CSS_TOKEN_IDENT)
		return EINVAL;
	if (css_ident_equal(token, "top")) {
		*side = CSS_GRADIENT_TOP;
		return 0;
	}
	if (css_ident_equal(token, "right")) {
		*side = CSS_GRADIENT_RIGHT;
		return 0;
	}
	if (css_ident_equal(token, "bottom")) {
		*side = CSS_GRADIENT_BOTTOM;
		return 0;
	}
	if (css_ident_equal(token, "left")) {
		*side = CSS_GRADIENT_LEFT;
		return 0;
	}
	return EINVAL;
}

/* Reads the first argument of a linear gradient as a direction: an angle, or "to" and one or two sides; EINVAL when it is not one. */
static int
gradient_direction(
	const struct css_token *tokens,
	size_t count,
	struct css_gradient *made)
{
	struct gradient_word angle;
	unsigned first;
	unsigned second;
	size_t index;
	float degrees;
	int error;

	/* Whitespace around it is not part of it. */
	gradient_trim(tokens, &index, &count);
	if (index >= count)
		return EINVAL;

	/* An angle alone (a token or a math function), or the unitless zero. */
	angle.tokens = &tokens[index];
	angle.count = gradient_component(tokens + index, count - index);
	if (angle.count == count - index) {
		error = gradient_word_angle(&angle, &degrees);
		if (error != 0)
			return error;
		made->angle = degrees;
		made->corner = 0;
		return 0;
	}

	/* "to" and a side, or two sides of different axes. */
	if (tokens[index].type != CSS_TOKEN_IDENT || !css_ident_equal(&tokens[index], "to"))
		return EINVAL;
	index++;
	while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
		index++;
	if (index >= count)
		return EINVAL;
	error = gradient_side(&tokens[index], &first);
	if (error != 0)
		return error;
	index++;
	second = 0;
	while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
		index++;
	if (index < count) {
		error = gradient_side(&tokens[index], &second);
		if (error != 0)
			return error;
		index++;
		if (((first | second) & (CSS_GRADIENT_TOP | CSS_GRADIENT_BOTTOM)) == (first | second))
			return EINVAL;
		if (((first | second) & (CSS_GRADIENT_LEFT | CSS_GRADIENT_RIGHT)) == (first | second))
			return EINVAL;
		while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
			index++;
		if (index < count)
			return EINVAL;
	}

	/* The sides it names. */
	made->corner = first | second;
	made->angle = 0.0f;
	return 0;
}

/* Gives the side across from a side. */
static unsigned
gradient_opposite(
	unsigned side)
{
	/* Each side's opposite. */
	if (side == CSS_GRADIENT_TOP)
		return CSS_GRADIENT_BOTTOM;
	if (side == CSS_GRADIENT_BOTTOM)
		return CSS_GRADIENT_TOP;
	if (side == CSS_GRADIENT_LEFT)
		return CSS_GRADIENT_RIGHT;
	return CSS_GRADIENT_LEFT;
}

/*
 * Reads the first argument of a -webkit- linear gradient: an angle from the
 * right counterclockwise (0deg points right, as 90deg of the standard
 * form), or the side or corner it starts from without "to" (left runs to the
 * right); EINVAL when it is not one.
 */
static int
gradient_legacy_direction(
	const struct css_token *tokens,
	size_t count,
	struct css_gradient *made)
{
	struct gradient_word words[GRADIENT_WORDS];
	unsigned first;
	unsigned second;
	size_t found;
	float degrees;
	int error;

	/* One or two words. */
	error = gradient_words(tokens, count, words, &found);
	if (error != 0)
		return error;
	if (found == 0 || found > 2U)
		return EINVAL;

	/* An angle alone, or the unitless zero, turned to the standard form's. */
	if (found == 1U) {
		error = gradient_word_angle(&words[0], &degrees);
		if (error == 0) {
			made->angle = 90.0f - degrees;
			made->corner = 0;
			made->legacy_flags |= CSS_GRADIENT_LEGACY_ANGLE;
			return 0;
		}
	}

	/* A side, or two sides of different axes in either order. */
	error = gradient_side(words[0].tokens, &first);
	if (error != 0)
		return error;
	second = 0;
	if (found == 2U) {
		error = gradient_side(words[1].tokens, &second);
		if (error != 0)
			return error;
		if (((first | second) & (CSS_GRADIENT_TOP | CSS_GRADIENT_BOTTOM)) == (first | second))
			return EINVAL;
		if (((first | second) & (CSS_GRADIENT_LEFT | CSS_GRADIENT_RIGHT)) == (first | second))
			return EINVAL;
		second = gradient_opposite(second);
	}

	/* Succeeded: it runs to the sides across from the ones it names. */
	made->corner = gradient_opposite(first) | second;
	made->angle = 0.0f;
	return 0;
}

/*
 * Reads the shape and size of a -webkit- radial gradient: a shape, a size
 * keyword (contain is closest-side and cover farthest-corner), or both in
 * either order; or the two radii of an ellipse.  EINVAL for any other.
 */
static int
gradient_legacy_shape(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_gradient *made)
{
	struct gradient_word words[GRADIENT_WORDS];
	struct css_gradient_length radii[2];
	unsigned extent;
	size_t found;
	size_t index;
	int shape;
	int sized;
	int negative;
	int error;

	/* One or two words. */
	error = gradient_words(tokens, count, words, &found);
	if (error != 0)
		return error;
	if (found == 0 || found > 2U)
		return EINVAL;

	/* Two lengths: the radii of an ellipse, neither negative. */
	error = EINVAL;
	if (found == 2U) {
		error = gradient_length(parse, &words[0], &radii[0]);
		if (error == 0)
			error = gradient_length(parse, &words[1], &radii[1]);
	}
	if (error == ENOMEM)
		return error;
	if (error == 0) {
		/* Neither radius is negative (a calculation's is held at zero when it is computed). */
		for (index = 0; index < 2U; index++) {
			if (radii[index].percent < 0.0f || radii[index].pixels < 0.0f || radii[index].ems < 0.0f)
				return EINVAL;
			negative = gradient_negative(&words[index]);
			if (negative)
				return EINVAL;
		}
		made->circle = 0;
		made->extent[0] = CSS_GRADIENT_EXTENT_NONE;
		made->extent[1] = CSS_GRADIENT_EXTENT_NONE;
		made->radius[0] = radii[0];
		made->radius[1] = radii[1];
		made->legacy_flags |= CSS_GRADIENT_LEGACY_SHAPE;
		return 0;
	}

	/* A shape and a size keyword, each at most once. */
	shape = 0;
	sized = 0;
	extent = CSS_GRADIENT_FARTHEST_CORNER;
	for (index = 0; index < found; index++) {
		if (shape == 0 && words[index].tokens->type == CSS_TOKEN_IDENT && css_ident_equal(words[index].tokens, "circle")) {
			shape = 1;
			continue;
		}
		if (shape == 0 && words[index].tokens->type == CSS_TOKEN_IDENT && css_ident_equal(words[index].tokens, "ellipse")) {
			shape = 2;
			continue;
		}
		if (sized || words[index].tokens->type != CSS_TOKEN_IDENT)
			return EINVAL;
		sized = 1;
		made->legacy_flags |= CSS_GRADIENT_LEGACY_EXPLICIT_SIZE;
		if (css_ident_equal(words[index].tokens, "contain")) {
			extent = CSS_GRADIENT_CLOSEST_SIDE;
			made->legacy_flags |= CSS_GRADIENT_LEGACY_CONTAIN;
			continue;
		}
		if (css_ident_equal(words[index].tokens, "cover")) {
			extent = CSS_GRADIENT_FARTHEST_CORNER;
			made->legacy_flags |= CSS_GRADIENT_LEGACY_COVER;
			continue;
		}
		error = gradient_extent_keyword(words[index].tokens, &extent);
		if (error != 0)
			return error;
	}

	/* Succeeded: an ellipse unless it names a circle, which has one radius. */
	made->circle = 0;
	if (shape == 1)
		made->circle = 1;
	made->extent[0] = extent;
	made->extent[1] = extent;
	if (made->circle != 0)
		made->extent[1] = CSS_GRADIENT_EXTENT_NONE;
	made->legacy_flags |= CSS_GRADIENT_LEGACY_SHAPE;
	return 0;
}

/*
 * Reads a geometry argument of a -webkit- radial gradient: the first may be
 * its center (a position of one or two words), and then the one after it,
 * or else the first, its shape and size.  first is 1 at the first argument,
 * 2 after a center, and 0 once no more geometry can follow.
 */
static int
gradient_legacy_radial(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_gradient *made,
	int *first)
{
	struct gradient_word words[GRADIENT_WORDS];
	struct css_gradient_length place[2];
	size_t found;
	int error;

	/* The center, only as the first argument. */
	if (*first == 1) {
		error = gradient_words(tokens, count, words, &found);
		if (error == 0 && (found == 1U || found == 2U)) {
			error = gradient_center(parse, words, found, place);
			if (error == ENOMEM)
				return error;
			if (error == 0) {
				size_t windex;

				made->at[0] = place[0];
				made->at[1] = place[1];
				made->legacy_flags |= CSS_GRADIENT_LEGACY_POS;
				for (windex = 0; windex < found; windex++) {
					if (words[windex].tokens->type == CSS_TOKEN_IDENT &&
					    css_ident_equal(words[windex].tokens, "left"))
						made->legacy_flags |= CSS_GRADIENT_LEGACY_POS_X_PCT;
					if (words[windex].tokens->type == CSS_TOKEN_IDENT &&
					    css_ident_equal(words[windex].tokens, "top"))
						made->legacy_flags |= CSS_GRADIENT_LEGACY_POS_Y_PCT;
					if (words[windex].tokens->type == CSS_TOKEN_PERCENTAGE) {
						if (windex == 0U)
							made->legacy_flags |= CSS_GRADIENT_LEGACY_POS_X_PCT;
						else
							made->legacy_flags |= CSS_GRADIENT_LEGACY_POS_Y_PCT;
					}
				}
				*first = 2;
				return 0;
			}
		}
	}

	/* The shape and size, after which only stops follow. */
	*first = 0;
	return gradient_legacy_shape(parse, tokens, count, made);
}

/*
 * Collects the words of an argument: its tokens separated by whitespace, a
 * math function being one word.  EINVAL for another function or too many.
 */
static int
gradient_words(
	const struct css_token *tokens,
	size_t count,
	struct gradient_word *words,
	size_t *found)
{
	size_t index;
	size_t start;
	size_t span;
	int math;

	/* Whitespace around the argument is not part of it. */
	gradient_trim(tokens, &start, &count);
	*found = 0;

	/* Each token that is not whitespace, or math function, is a word of its own. */
	index = start;
	while (index < count) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE) {
			index++;
			continue;
		}

		/* A function or a parenthesis is only a math function. */
		span = gradient_component(tokens + index, count - index);
		if (tokens[index].type == CSS_TOKEN_FUNCTION || tokens[index].type == CSS_TOKEN_OPEN_PAREN) {
			math = gradient_math(&tokens[index]);
			if (!math)
				return EINVAL;
		}
		if (*found >= GRADIENT_WORDS)
			return EINVAL;
		words[*found].tokens = &tokens[index];
		words[*found].count = span;
		(*found)++;
		index += span;
	}

	/* Succeeded: the words. */
	return 0;
}

/*
 * Reads a length of a gradient's geometry: zero, a percentage, pixels or ems
 * as they are written, or a math function or another unit as a declared
 * calculation the cascade computes.
 */
static int
gradient_length(
	struct css_parse *parse,
	const struct gradient_word *word,
	struct css_gradient_length *length)
{
	const struct css_token *token;
	struct css_value *declared;
	struct css_calc *calc;
	int math;
	int error;

	/* A fresh length. */
	memset(length, 0, sizeof(*length));

	/* Zero, a percentage, or a length in pixels or ems. */
	token = word->tokens;
	if (word->count == 1U) {
		if (token->type == CSS_TOKEN_NUMBER && token->number == 0)
			return 0;
		if (token->type == CSS_TOKEN_PERCENTAGE) {
			length->percent = (float)token->number;
			return 0;
		}
		if (token->type == CSS_TOKEN_DIMENSION && css_ident_equal(token, "px")) {
			length->pixels = (float)token->number;
			return 0;
		}
		if (token->type == CSS_TOKEN_DIMENSION && css_ident_equal(token, "em")) {
			length->ems = (float)token->number;
			return 0;
		}
		if (token->type != CSS_TOKEN_DIMENSION)
			return EINVAL;
	} else {
		math = gradient_math(token);
		if (!math)
			return EINVAL;
	}

	/* Another unit or a math function. */
	error = gradient_declared(parse, token, word->count, &declared);
	if (error != 0)
		return error;

	/* A dimension of another unit is a sum of one term, so that every declared length is a calculation. */
	if (declared->unit != CSS_DUNIT_CALC) {
		calc = wb_arena_alloc(parse->arena, sizeof(*calc));
		if (calc == NULL)
			return ENOMEM;
		memset(calc, 0, sizeof(*calc));
		calc->operation = CSS_CALC_SUM;
		calc->count = 1;
		error = css_calc_unit(token, &calc->sums[0]);
		if (error != 0)
			return error;
		declared->number = 0;
		declared->unit = CSS_DUNIT_CALC;
		declared->calc = calc;
	}

	/* Succeeded: a length to compute. */
	length->kept = 1;
	length->held.declared = declared;
	return 0;
}

/* Tells whether a word is one negative dimension: a radius may not be written negative. */
static int
gradient_negative(
	const struct gradient_word *word)
{
	/* Only a single dimension; a calculation's result is held when it is computed. */
	if (word->count != 1U)
		return 0;
	if (word->tokens->type != CSS_TOKEN_DIMENSION)
		return 0;
	if (word->tokens->number >= 0)
		return 0;

	/* It is negative. */
	return 1;
}

/* Tells whether a percentage is written anywhere in a word, inside a math function or alone. */
static int
gradient_percentage(
	const struct gradient_word *word)
{
	size_t index;

	/* Each token of the word. */
	for (index = 0; index < word->count; index++) {
		if (word->tokens[index].type == CSS_TOKEN_PERCENTAGE)
			return 1;
	}

	/* None. */
	return 0;
}

/* Reads a position keyword as its letter (l, r, t, b, or c for center); 0 when the token is not one. */
static int
gradient_keyword(
	const struct css_token *token)
{
	/* Only an identifier. */
	if (token->type != CSS_TOKEN_IDENT)
		return 0;
	if (css_ident_equal(token, "left"))
		return 'l';
	if (css_ident_equal(token, "right"))
		return 'r';
	if (css_ident_equal(token, "top"))
		return 't';
	if (css_ident_equal(token, "bottom"))
		return 'b';
	if (css_ident_equal(token, "center"))
		return 'c';
	return 0;
}

/* Reads a radial gradient's size keyword. */
static int
gradient_extent_keyword(
	const struct css_token *token,
	unsigned *extent)
{
	/* Only an identifier. */
	if (token->type != CSS_TOKEN_IDENT)
		return EINVAL;
	if (css_ident_equal(token, "closest-side")) {
		*extent = CSS_GRADIENT_CLOSEST_SIDE;
		return 0;
	}
	if (css_ident_equal(token, "closest-corner")) {
		*extent = CSS_GRADIENT_CLOSEST_CORNER;
		return 0;
	}
	if (css_ident_equal(token, "farthest-side")) {
		*extent = CSS_GRADIENT_FARTHEST_SIDE;
		return 0;
	}
	if (css_ident_equal(token, "farthest-corner")) {
		*extent = CSS_GRADIENT_FARTHEST_CORNER;
		return 0;
	}
	return EINVAL;
}

/* Places a position keyword with no offset: its edge, or the middle for center. */
static void
gradient_edge(
	int keyword,
	struct css_gradient_length *place)
{
	/* The start edges are at 0%, the end edges at 100%, the center at 50%. */
	memset(place, 0, sizeof(*place));
	if (keyword == 'r' || keyword == 'b')
		place->percent = 100.0f;
	if (keyword == 'c')
		place->percent = 50.0f;
}

/*
 * Places an edge keyword with an offset: from the start edge (left or top) the
 * offset is the length itself, from the end edge (right or bottom) it is the
 * length back from 100%.
 */
static int
gradient_offset(
	struct css_parse *parse,
	int keyword,
	const struct css_gradient_length *length,
	struct css_gradient_length *place)
{
	int error;

	/* The start edges. */
	if (keyword == 'l' || keyword == 't') {
		*place = *length;
		return 0;
	}

	/* The end edges: a calculation is turned into 100% less itself. */
	memset(place, 0, sizeof(*place));
	if (length->kept != 0) {
		error = gradient_from_end(parse, length->held.declared, place);
		if (error != 0)
			return error;

		/* Succeeded: the calculation from the start. */
		return 0;
	}
	place->percent = 100.0f - length->percent;
	place->pixels = -length->pixels;
	place->ems = -length->ems;

	/* Succeeded: the place from the start. */
	return 0;
}

/*
 * Makes the declared calculation 100% less a declared one: a plain sum is
 * negated term by term, and a min(), max() or clamp() is nested in a sum
 * with the factor -1.
 */
static int
gradient_from_end(
	struct css_parse *parse,
	const struct css_value *declared,
	struct css_gradient_length *place)
{
	const struct css_calc *source;
	struct css_calc *calc;
	struct css_calc_sum *sum;
	struct css_value *made;
	int plain;

	/* A fresh calculation of one sum. */
	calc = wb_arena_alloc(parse->arena, sizeof(*calc));
	if (calc == NULL)
		return ENOMEM;
	memset(calc, 0, sizeof(*calc));
	calc->operation = CSS_CALC_SUM;
	calc->count = 1;
	sum = &calc->sums[0];

	/* A sum with no calculation nested in it is negated term by term. */
	source = declared->calc;
	plain = 0;
	if (source->operation == CSS_CALC_SUM && source->count == 1U && source->sums[0].nested == NULL)
		plain = 1;
	if (plain) {
		*sum = source->sums[0];
		sum->px = -sum->px;
		sum->percent = 100.0f - sum->percent;
		sum->em = -sum->em;
		sum->ex = -sum->ex;
		sum->ch = -sum->ch;
		sum->cap = -sum->cap;
		sum->ic = -sum->ic;
		sum->rem = -sum->rem;
		sum->rex = -sum->rex;
		sum->rcap = -sum->rcap;
		sum->rch = -sum->rch;
		sum->ric = -sum->ric;
		sum->lh = -sum->lh;
		sum->rlh = -sum->rlh;
		sum->vw = -sum->vw;
		sum->vh = -sum->vh;
		sum->vi = -sum->vi;
		sum->vb = -sum->vb;
		sum->vmin = -sum->vmin;
		sum->vmax = -sum->vmax;
		sum->cqw = -sum->cqw;
		sum->cqh = -sum->cqh;
		sum->cqi = -sum->cqi;
		sum->cqb = -sum->cqb;
		sum->cqmin = -sum->cqmin;
		sum->cqmax = -sum->cqmax;
	} else {
		sum->percent = 100.0f;
		sum->nested = source;
		sum->nested_factor = -1.0f;
	}
	sum->has_percent = 1;

	/* The value the gradient keeps. */
	made = wb_arena_alloc(parse->arena, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	*made = *declared;
	made->calc = calc;

	/* Succeeded: a length to compute. */
	place->kept = 1;
	place->held.declared = made;
	return 0;
}

/*
 * Reads a <position> (CSS Values 3 section 7.3: one, two or four words) into
 * the place on the horizontal and the vertical axis; EINVAL for any other.
 */
static int
gradient_center(
	struct css_parse *parse,
	const struct gradient_word *words,
	size_t count,
	struct css_gradient_length *at)
{
	struct css_gradient_length length_a;
	struct css_gradient_length length_b;
	int keyword_a;
	int keyword_b;
	int horizontal_a;
	int vertical_a;
	int horizontal_b;
	int vertical_b;
	int error;

	/* The center on both axes unless the words say otherwise. */
	memset(at, 0, 2U * sizeof(*at));
	at[0].percent = 50.0f;
	at[1].percent = 50.0f;

	/* One word: a keyword for one axis (the other stays centered), or a length for the horizontal axis. */
	if (count == 1U) {
		keyword_a = gradient_keyword(words[0].tokens);
		if (keyword_a == 'l' || keyword_a == 'r') {
			gradient_edge(keyword_a, &at[0]);
			return 0;
		}
		if (keyword_a == 't' || keyword_a == 'b') {
			gradient_edge(keyword_a, &at[1]);
			return 0;
		}
		if (keyword_a == 'c')
			return 0;
		error = gradient_length(parse, &words[0], &at[0]);
		if (error != 0)
			return error;

		/* Succeeded: a length alone is the horizontal coordinate. */
		return 0;
	}

	/* Two words: two keywords in either order, or the horizontal word and then the vertical one. */
	if (count == 2U) {
		keyword_a = gradient_keyword(words[0].tokens);
		keyword_b = gradient_keyword(words[1].tokens);

		/* Which axis each keyword can be on: left and right are horizontal, top and bottom are vertical, center is either. */
		horizontal_a = keyword_a == 'l' || keyword_a == 'r' || keyword_a == 'c';
		vertical_a = keyword_a == 't' || keyword_a == 'b' || keyword_a == 'c';
		horizontal_b = keyword_b == 'l' || keyword_b == 'r' || keyword_b == 'c';
		vertical_b = keyword_b == 't' || keyword_b == 'b' || keyword_b == 'c';

		/* Two keywords: the first is the horizontal one when the two fit that way, otherwise they swap. */
		if (keyword_a != 0 && keyword_b != 0) {
			if (horizontal_a && vertical_b) {
				gradient_edge(keyword_a, &at[0]);
				gradient_edge(keyword_b, &at[1]);
				return 0;
			}
			if (vertical_a && horizontal_b) {
				gradient_edge(keyword_b, &at[0]);
				gradient_edge(keyword_a, &at[1]);
				return 0;
			}
			return EINVAL;
		}

		/* The horizontal word: left, center, right or a length. */
		if (keyword_a != 0) {
			if (!horizontal_a)
				return EINVAL;
			gradient_edge(keyword_a, &at[0]);
		} else {
			error = gradient_length(parse, &words[0], &at[0]);
			if (error != 0)
				return error;
		}

		/* The vertical word: top, center, bottom or a length. */
		if (keyword_b != 0) {
			if (!vertical_b)
				return EINVAL;
			gradient_edge(keyword_b, &at[1]);
		} else {
			error = gradient_length(parse, &words[1], &at[1]);
			if (error != 0)
				return error;
		}
		return 0;
	}

	/* Four words: an edge and its offset for each axis, in either order. */
	if (count != 4U)
		return EINVAL;
	keyword_a = gradient_keyword(words[0].tokens);
	keyword_b = gradient_keyword(words[2].tokens);
	error = gradient_length(parse, &words[1], &length_a);
	if (error != 0)
		return error;
	error = gradient_length(parse, &words[3], &length_b);
	if (error != 0)
		return error;

	/* One edge of each axis, in either order; each offset is measured from its edge. */
	if ((keyword_a == 'l' || keyword_a == 'r') && (keyword_b == 't' || keyword_b == 'b')) {
		error = gradient_offset(parse, keyword_a, &length_a, &at[0]);
		if (error != 0)
			return error;
		error = gradient_offset(parse, keyword_b, &length_b, &at[1]);
		if (error != 0)
			return error;

		/* Succeeded: both offsets are placed. */
		return 0;
	}
	if ((keyword_a == 't' || keyword_a == 'b') && (keyword_b == 'l' || keyword_b == 'r')) {
		error = gradient_offset(parse, keyword_b, &length_b, &at[0]);
		if (error != 0)
			return error;
		error = gradient_offset(parse, keyword_a, &length_a, &at[1]);
		if (error != 0)
			return error;

		/* Succeeded: both offsets are placed. */
		return 0;
	}
	return EINVAL;
}

/*
 * Reads the first argument of a radial gradient as its geometry: a shape and a
 * size in either order, then "at" and a position; EINVAL when it is not one.
 */
static int
gradient_radial(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_gradient *made)
{
	struct gradient_word words[GRADIENT_WORDS];
	struct css_gradient_length lengths[2];
	struct css_gradient_length place[2];
	const struct gradient_word *radius;
	unsigned extents[2];
	size_t found;
	size_t head;
	size_t index;
	unsigned extent;
	unsigned extent_count;
	unsigned length_count;
	int shape;
	int negative;
	int percentage;
	int error;

	/* The words of the argument. */
	error = gradient_words(tokens, count, words, &found);
	if (error != 0)
		return error;
	if (found == 0)
		return EINVAL;

	/* The words before "at" are the shape and the size. */
	head = found;
	for (index = 0; index < found; index++) {
		if (words[index].tokens->type == CSS_TOKEN_IDENT && css_ident_equal(words[index].tokens, "at")) {
			head = index;
			break;
		}
	}

	/* Each of them is a shape, a size keyword, or a length. */
	shape = 0;
	extent_count = 0;
	length_count = 0;
	extents[0] = 0;
	extents[1] = 0;
	radius = NULL;
	memset(lengths, 0, sizeof(lengths));
	for (index = 0; index < head; index++) {
		if (words[index].tokens->type == CSS_TOKEN_IDENT && css_ident_equal(words[index].tokens, "circle")) {
			if (shape != 0)
				return EINVAL;
			shape = 1;
			continue;
		}
		if (words[index].tokens->type == CSS_TOKEN_IDENT && css_ident_equal(words[index].tokens, "ellipse")) {
			if (shape != 0)
				return EINVAL;
			shape = 2;
			continue;
		}
		error = gradient_extent_keyword(words[index].tokens, &extent);
		if (error == 0) {
			if (extent_count >= 2U)
				return EINVAL;
			extents[extent_count] = extent;
			extent_count++;
			continue;
		}
		if (length_count >= 2U)
			return EINVAL;
		error = gradient_length(parse, &words[index], &lengths[length_count]);
		if (error != 0)
			return error;
		negative = gradient_negative(&words[index]);
		if (negative)
			return EINVAL;
		radius = &words[index];
		length_count++;
	}

	/* A size is keywords or lengths, not both, and a radius is not negative. */
	if (extent_count > 0 && length_count > 0)
		return EINVAL;
	for (index = 0; index < length_count; index++) {
		if (lengths[index].percent < 0.0f || lengths[index].pixels < 0.0f || lengths[index].ems < 0.0f)
			return EINVAL;
	}

	/* A circle has one size; an ellipse has one or two keywords, or two lengths. */
	if (shape == 1 && (extent_count > 1U || length_count > 1U))
		return EINVAL;
	if (shape == 2 && length_count == 1U)
		return EINVAL;

	/* The shape when it is not named: a circle for one length, otherwise an ellipse. */
	if (shape == 0) {
		shape = 2;
		if (length_count == 1U)
			shape = 1;
	}

	/* A circle's radius is a length: any percentage (bare or inside a calculation) is invalid. */
	if (shape == 1 && length_count == 1U) {
		percentage = gradient_percentage(radius);
		if (percentage)
			return EINVAL;
	}

	/* The center after "at": a position and nothing more. */
	memset(place, 0, sizeof(place));
	place[0].percent = 50.0f;
	place[1].percent = 50.0f;
	if (head < found) {
		error = gradient_center(parse, words + head + 1U, found - head - 1U, place);
		if (error != 0)
			return error;
	}

	/* Succeeded: the geometry. */
	made->circle = shape == 1 ? 1U : 0U;
	if (extent_count > 0) {
		made->extent[0] = extents[0];
		made->extent[1] = extent_count > 1U ? extents[1] : extents[0];
	}
	if (length_count > 0) {
		made->extent[0] = CSS_GRADIENT_EXTENT_NONE;
		made->extent[1] = CSS_GRADIENT_EXTENT_NONE;
		made->radius[0] = lengths[0];
		if (length_count > 1U)
			made->radius[1] = lengths[1];
	}
	if (made->circle != 0)
		made->extent[1] = CSS_GRADIENT_EXTENT_NONE;
	made->at[0] = place[0];
	made->at[1] = place[1];
	return 0;
}

/*
 * Reads the first argument of a conic gradient as its geometry: "from" and an
 * angle, then "at" and a position, each optional; EINVAL when it is not one.
 */
static int
gradient_conic(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_gradient *made)
{
	struct gradient_word words[GRADIENT_WORDS];
	struct css_gradient_length place[2];
	size_t found;
	size_t index;
	float degrees;
	int error;

	/* The words of the argument. */
	error = gradient_words(tokens, count, words, &found);
	if (error != 0)
		return error;
	if (found == 0)
		return EINVAL;

	/* "from" and the rotation. */
	index = 0;
	degrees = 0.0f;
	if (words[0].tokens->type == CSS_TOKEN_IDENT && css_ident_equal(words[0].tokens, "from")) {
		if (found < 2U)
			return EINVAL;
		error = gradient_word_angle(&words[1], &degrees);
		if (error != 0)
			return error;
		index = 2;
	}

	/* "at" and the center. */
	memset(place, 0, sizeof(place));
	place[0].percent = 50.0f;
	place[1].percent = 50.0f;
	if (index < found) {
		if (words[index].tokens->type != CSS_TOKEN_IDENT || !css_ident_equal(words[index].tokens, "at"))
			return EINVAL;
		error = gradient_center(parse, words + index + 1U, found - index - 1U, place);
		if (error != 0)
			return error;
	}

	/* Succeeded: the geometry. */
	made->angle = degrees;
	made->at[0] = place[0];
	made->at[1] = place[1];
	return 0;
}

/* Tells whether a token is the name of a math function a length can be written as. */
static int
gradient_math(
	const struct css_token *token)
{
	/* Only a function token names one. */
	if (token->type != CSS_TOKEN_FUNCTION)
		return 0;
	if (css_ident_equal(token, "calc"))
		return 1;
	if (css_ident_equal(token, "-webkit-calc"))
		return 1;
	if (css_ident_equal(token, "min"))
		return 1;
	if (css_ident_equal(token, "max"))
		return 1;
	if (css_ident_equal(token, "clamp"))
		return 1;

	/* Another function is no length. */
	return 0;
}

/*
 * Keeps a length that pixels, a percentage or ems alone cannot say, a math
 * function or another unit, as a declared value in the parse's arena; the
 * cascade computes it.
 */
static int
gradient_declared(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_value **declared)
{
	struct css_value value;
	struct css_value *made;
	int error;

	/* The value the tokens say. */
	error = css_parse_length_component(parse, tokens, count, &value);
	if (error != 0)
		return error;

	/* A copy that lives as long as the gradient. */
	made = wb_arena_alloc(parse->arena, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	*made = value;

	/* Succeeded: the declared length. */
	*declared = made;
	return 0;
}

/*
 * Gives a length the cascade computed in pixels against a whole of so many
 * pixels of the bitmap, held to the range of a length so that no infinity
 * is computed with.
 */
static float
gradient_resolve(
	const struct css_gradient *gradient,
	const struct css_length *length,
	float whole)
{
	float scale;
	float pixels;

	/* The bitmap's pixels in one pixel of the length. */
	scale = 1.0f;
	if (gradient->scale > 0.0f)
		scale = gradient->scale;

	/* The length against the unscaled whole, then in the bitmap's pixels. */
	pixels = css_length_at(length, whole / scale) * scale;
	if (isnan(pixels))
		return 0.0f;
	if (pixels > GRADIENT_PIXELS_MAX)
		pixels = GRADIENT_PIXELS_MAX;
	if (pixels < -GRADIENT_PIXELS_MAX)
		pixels = -GRADIENT_PIXELS_MAX;

	/* Succeeded: the pixels. */
	return pixels;
}

/*
 * Reads the position of a stop or a hint: for a conic gradient an angle, a
 * percentage or zero; for the others a length or a percentage.
 */
/* Evaluates a conic-gradient calc() atom: angle, percentage (100% = 360deg), number, or parenthesized sum. */
static int
gradient_conic_calc_atom(
	const struct css_token *tokens,
	size_t count,
	size_t *index,
	double *value,
	int *is_angle)
{
	float deg;
	int error;

	while (*index < count && tokens[*index].type == CSS_TOKEN_WHITESPACE)
		(*index)++;
	if (*index >= count)
		return EINVAL;
	if (tokens[*index].type == CSS_TOKEN_OPEN_PAREN ||
	    (tokens[*index].type == CSS_TOKEN_FUNCTION && css_ident_equal(&tokens[*index], "calc"))) {
		(*index)++;
		error = gradient_conic_calc_sum(tokens, count, index, value, is_angle);
		if (error != 0)
			return error;
		while (*index < count && tokens[*index].type == CSS_TOKEN_WHITESPACE)
			(*index)++;
		if (*index >= count || tokens[*index].type != CSS_TOKEN_CLOSE_PAREN)
			return EINVAL;
		(*index)++;
		return 0;
	}
	if (tokens[*index].type == CSS_TOKEN_PERCENTAGE) {
		*value = tokens[*index].number * 3.6;
		*is_angle = 1;
		(*index)++;
		return 0;
	}
	if (tokens[*index].type == CSS_TOKEN_NUMBER) {
		*value = tokens[*index].number;
		*is_angle = 0;
		(*index)++;
		return 0;
	}
	if (gradient_angle(&tokens[*index], &deg) == 0) {
		*value = (double)deg;
		*is_angle = 1;
		(*index)++;
		return 0;
	}
	return EINVAL;
}

/* Evaluates a conic-gradient calc() product (* and /). */
static int
gradient_conic_calc_prod(
	const struct css_token *tokens,
	size_t count,
	size_t *index,
	double *value,
	int *is_angle)
{
	double rhs;
	int rhs_angle;
	uint32_t op;
	int error;

	error = gradient_conic_calc_atom(tokens, count, index, value, is_angle);
	if (error != 0)
		return error;
	for (;;) {
		while (*index < count && tokens[*index].type == CSS_TOKEN_WHITESPACE)
			(*index)++;
		if (*index >= count || tokens[*index].type != CSS_TOKEN_DELIM ||
		    (tokens[*index].delim != '*' && tokens[*index].delim != '/'))
			break;
		op = tokens[*index].delim;
		(*index)++;
		error = gradient_conic_calc_atom(tokens, count, index, &rhs, &rhs_angle);
		if (error != 0)
			return error;
		if (op == '*') {
			if (*is_angle && rhs_angle)
				return EINVAL;
			*value *= rhs;
			*is_angle = *is_angle || rhs_angle;
		} else {
			if (rhs_angle || rhs == 0.0)
				return EINVAL;
			*value /= rhs;
		}
	}
	return 0;
}

/* Evaluates a conic-gradient calc() sum (+ and -). */
static int
gradient_conic_calc_sum(
	const struct css_token *tokens,
	size_t count,
	size_t *index,
	double *value,
	int *is_angle)
{
	double rhs;
	int rhs_angle;
	uint32_t op;
	int error;

	error = gradient_conic_calc_prod(tokens, count, index, value, is_angle);
	if (error != 0)
		return error;
	for (;;) {
		while (*index < count && tokens[*index].type == CSS_TOKEN_WHITESPACE)
			(*index)++;
		if (*index >= count || tokens[*index].type != CSS_TOKEN_DELIM ||
		    (tokens[*index].delim != '+' && tokens[*index].delim != '-'))
			break;
		op = tokens[*index].delim;
		(*index)++;
		error = gradient_conic_calc_prod(tokens, count, index, &rhs, &rhs_angle);
		if (error != 0)
			return error;
		if (*is_angle != rhs_angle)
			return EINVAL;
		if (op == '+')
			*value += rhs;
		else
			*value -= rhs;
	}
	return 0;
}

/* Evaluates a mixed angle-and-percentage calc() expression for a conic-gradient stop in degrees. */
static int
gradient_conic_calc(
	const struct css_token *tokens,
	size_t count,
	float *degrees)
{
	size_t index;
	double value;
	int is_angle;
	int error;

	if (count < 3U || tokens[0].type != CSS_TOKEN_FUNCTION || !css_ident_equal(&tokens[0], "calc") ||
	    tokens[count - 1U].type != CSS_TOKEN_CLOSE_PAREN)
		return EINVAL;
	index = 1U;
	error = gradient_conic_calc_sum(tokens, count - 1U, &index, &value, &is_angle);
	if (error != 0 || !is_angle)
		return EINVAL;
	while (index < count - 1U && tokens[index].type == CSS_TOKEN_WHITESPACE)
		index++;
	if (index != count - 1U || !isfinite(value))
		return EINVAL;
	*degrees = (float)value;
	return 0;
}

static int
gradient_position(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	int kind,
	struct css_gradient_stop *stop)
{
	const struct css_token *token;
	struct css_value *declared;
	float degrees;
	int math;
	int percent;
	int error;

	/* A conic gradient's positions are angles or percentages of the turn. */
	token = tokens;
	if (kind == CSS_GRADIENT_CONIC) {
		if (count != 1U) {
			/* A math function of angles, or of percentages alone. */
			math = gradient_math(token);
			if (!math)
				return EINVAL;
			error = css_parse_angle_component(tokens, count, &degrees, &percent);
			if (error != 0) {
				error = gradient_conic_calc(tokens, count, &degrees);
				if (error != 0)
					return error;
				percent = 0;
			}
			stop->position = degrees;
			stop->unit = CSS_GRADIENT_AT_DEGREES;
			if (percent)
				stop->unit = CSS_GRADIENT_AT_PERCENT;
			return 0;
		}
		if (token->type == CSS_TOKEN_PERCENTAGE) {
			stop->position = (float)token->number;
			stop->unit = CSS_GRADIENT_AT_PERCENT;
			return 0;
		}
		error = gradient_angle_or_zero(token, &degrees);
		if (error != 0)
			return error;
		stop->position = degrees;
		stop->unit = CSS_GRADIENT_AT_DEGREES;
		return 0;
	}

	/* Zero, a percentage, or pixels or ems are kept as they are written. */
	if (count == 1U) {
		if (token->type == CSS_TOKEN_NUMBER && token->number == 0) {
			stop->position = 0.0f;
			stop->unit = CSS_GRADIENT_AT_PX;
			return 0;
		}
		if (token->type == CSS_TOKEN_PERCENTAGE) {
			stop->position = (float)token->number;
			stop->unit = CSS_GRADIENT_AT_PERCENT;
			return 0;
		}
		if (token->type == CSS_TOKEN_DIMENSION && css_ident_equal(token, "px")) {
			stop->position = (float)token->number;
			stop->unit = CSS_GRADIENT_AT_PX;
			return 0;
		}
		if (token->type == CSS_TOKEN_DIMENSION && css_ident_equal(token, "em")) {
			stop->position = (float)token->number;
			stop->unit = CSS_GRADIENT_AT_EM;
			return 0;
		}
	} else {
		math = gradient_math(token);
		if (!math)
			return EINVAL;
	}

	/* Another unit or a math function: the cascade computes it. */
	error = gradient_declared(parse, tokens, count, &declared);
	if (error != 0)
		return error;

	/* Succeeded: a length to compute. */
	stop->held.declared = declared;
	stop->unit = CSS_GRADIENT_AT_LENGTH;
	return 0;
}

/*
 * Reads an argument that is a color stop (a color, then up to two positions;
 * two make two entries of one color) or a transition hint (one position that
 * follows a color stop).
 */
static int
gradient_entry(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_gradient *made)
{
	struct css_gradient_stop stop;
	struct css_gradient_stop second;
	const struct css_spaced_color *spaced;
	size_t index;
	size_t span;
	unsigned positions;
	unsigned added;
	int math;
	int error;

	/* Whitespace around it is not part of it. */
	gradient_trim(tokens, &index, &count);
	if (index >= count)
		return EINVAL;

	/* A color, a token or a function, starts a color stop; anything else must be a hint. */
	memset(&stop, 0, sizeof(stop));
	memset(&second, 0, sizeof(second));
	span = gradient_component(tokens + index, count - index);
	error = css_parse_color_spaced(parse, tokens + index, span, &stop.color, &spaced);
	if (error != 0) {
		/* A hint is one position, a token or a math function, and it comes after a color stop. */
		math = gradient_math(&tokens[index]);
		if ((span != 1U && !math) || index + span != count)
			return EINVAL;
		if (made->count == 0 || made->stops[made->count - 1U].hint != 0)
			return EINVAL;
		error = gradient_position(parse, tokens + index, span, made->kind, &stop);
		if (error != 0)
			return error;
		if (made->count + 1U > CSS_GRADIENT_STOPS)
			return EINVAL;
		stop.hint = 1;
		made->stops[made->count] = stop;
		made->count++;
		return 0;
	}
	index += span;

	/* The space of its own the color is written in; a -webkit- gradient mixes the 8-bit colors as before. */
	if (made->legacy == 0)
		stop.spaced = spaced;

	/* Up to two positions. */
	positions = 0;
	while (index < count) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE) {
			index++;
			continue;
		}
		span = gradient_component(tokens + index, count - index);
		if (positions == 0)
			error = gradient_position(parse, tokens + index, span, made->kind, &stop);
		else if (positions == 1U)
			error = gradient_position(parse, tokens + index, span, made->kind, &second);
		else
			return EINVAL;
		if (error != 0)
			return error;
		positions++;
		index += span;
	}

	/* The entries, kept in order, and no more than the list holds. */
	added = positions == 2U ? 2U : 1U;
	if (made->count + added > CSS_GRADIENT_STOPS)
		return EINVAL;
	made->stops[made->count] = stop;
	made->count++;
	if (positions == 2U) {
		second.color = stop.color;
		second.spaced = stop.spaced;
		made->stops[made->count] = second;
		made->count++;
	}

	/* Succeeded: the stop is added. */
	return 0;
}

/*
 * Reads the arguments of -webkit-gradient(): the word linear, the points
 * its line runs from and to, and its color stops.  A radial one, and a line
 * no linear gradient has in a box of any size, are not read.
 */
static int
gradient_points(
	const struct css_token *tokens,
	size_t count,
	struct css_gradient *made)
{
	struct css_gradient_length place[2][2];
	size_t start;
	size_t end;
	size_t first;
	size_t last;
	unsigned argument;
	int linear;
	int error;

	/* Reads each argument, up to a comma outside any nested function. */
	argument = 0;
	for (start = 0; start <= count; start = end + 1U) {
		/* Finds the comma, or the end. */
		end = start;
		while (end < count && tokens[end].type != CSS_TOKEN_COMMA)
			end += gradient_component(tokens + end, count - end);

		/* Whitespace around it is not part of it, and an empty one is not an argument. */
		last = end - start;
		gradient_trim(tokens + start, &first, &last);
		first += start;
		last += start;
		if (first == last)
			return EINVAL;

		/* The word, the two points, then the stops. */
		if (argument == 0) {
			error = EINVAL;
			linear = css_ident_equal(&tokens[first], "linear");
			if (linear &&
			    last - first == 1U &&
			    tokens[first].type == CSS_TOKEN_IDENT)
				error = 0;
		} else if (argument <= 2U) {
			error = gradient_point(tokens + first, last - first, place[argument - 1U]);
		} else {
			error = gradient_points_stop(tokens + first, last - first, made);
		}

		/* Refuses the function for one argument that cannot be read. */
		if (error != 0)
			return error;

		/* The next argument has the next meaning. */
		argument++;
	}

	/* Refuses a line without both its points. */
	if (argument < 3U)
		return EINVAL;

	/* Without stops there is nothing to see: one transparent stop. */
	if (made->count == 0)
		made->count = 1;

	/* Makes the line between the points, when it can be one of a linear gradient. */
	error = gradient_points_line(place[0], place[1], made);
	if (error != 0)
		return error;

	/* Succeeded: the gradient has its direction and its stops. */
	return 0;
}

/* Reads a point of -webkit-gradient(): left, center, right, a percentage or a number of pixels, then top, center, bottom or another. */
static int
gradient_point(
	const struct css_token *tokens,
	size_t count,
	struct css_gradient_length *place)
{
	struct gradient_word words[GRADIENT_WORDS];
	size_t found;
	size_t axis;
	int keyword;
	int error;

	/* Collects the words, which are two. */
	error = gradient_words(tokens, count, words, &found);
	if (error != 0)
		return error;
	if (found != 2U)
		return EINVAL;

	/* Reads the horizontal word, then the vertical one. */
	for (axis = 0; axis < 2U; axis++) {
		memset(&place[axis], 0, sizeof(place[axis]));

		/* Refuses a keyword of the other axis. */
		keyword = gradient_keyword(words[axis].tokens);
		if (axis == 0 && (keyword == 't' || keyword == 'b'))
			return EINVAL;
		if (axis == 1U && (keyword == 'l' || keyword == 'r'))
			return EINVAL;

		/* A keyword is a place in the box, and a bare number is in pixels. */
		if (keyword != 0) {
			gradient_edge(keyword, &place[axis]);
		} else if (words[axis].tokens->type == CSS_TOKEN_PERCENTAGE) {
			place[axis].percent = gradient_number(words[axis].tokens);
		} else if (words[axis].tokens->type == CSS_TOKEN_NUMBER) {
			place[axis].pixels = gradient_number(words[axis].tokens);
		} else {
			return EINVAL;
		}
	}

	/* Succeeded: both coordinates. */
	return 0;
}

/* Gives a token's number as a float, the largest one for a number past it, so that no infinity is computed with. */
static float
gradient_number(
	const struct css_token *token)
{
	double number;

	/* Holds the number in the range of a float. */
	number = token->number;
	if (number > (double)FLT_MAX)
		number = (double)FLT_MAX;
	if (number < -(double)FLT_MAX)
		number = -(double)FLT_MAX;

	/* Reports the number in range. */
	return (float)number;
}

/*
 * Reads a stop of -webkit-gradient(): from(color), to(color) or
 * color-stop(place, color), the place a number (1 is the end) or a
 * percentage.  It goes after the stops that are not past it, with its place
 * as a percentage.
 */
static int
gradient_points_stop(
	const struct css_token *tokens,
	size_t count,
	struct css_gradient *made)
{
	struct css_gradient_stop stop;
	size_t span;
	size_t index;
	size_t end;
	unsigned at;
	int from;
	int to;
	int between;
	int error;

	/* Refuses anything but one function with its closing parenthesis. */
	span = gradient_component(tokens, count);
	if (span != count ||
	    tokens[0].type != CSS_TOKEN_FUNCTION ||
	    tokens[count - 1U].type != CSS_TOKEN_CLOSE_PAREN)
		return EINVAL;

	/* Finds which of the three it is. */
	from = css_ident_equal(&tokens[0], "from");
	to = css_ident_equal(&tokens[0], "to");
	between = css_ident_equal(&tokens[0], "color-stop");
	if (!from && !to && !between)
		return EINVAL;

	/* The stop is at the start unless the function says otherwise. */
	memset(&stop, 0, sizeof(stop));
	stop.unit = CSS_GRADIENT_AT_PERCENT;
	if (to)
		stop.position = 100.0f;

	/* Skips the whitespace before what is in the parentheses. */
	index = 1;
	while (index < count - 1U && tokens[index].type == CSS_TOKEN_WHITESPACE)
		index++;

	/* A color-stop() has its place first. */
	if (between) {
		/* Reads the place, where 1 is as far as 100%. */
		if (tokens[index].type != CSS_TOKEN_NUMBER && tokens[index].type != CSS_TOKEN_PERCENTAGE)
			return EINVAL;
		stop.position = gradient_number(&tokens[index]);
		if (tokens[index].type == CSS_TOKEN_NUMBER)
			stop.position *= 100.0f;

		/* Skips the whitespace before the comma, which the parenthesis stops at the latest. */
		index++;
		while (tokens[index].type == CSS_TOKEN_WHITESPACE)
			index++;

		/* Refuses a place that no color follows. */
		if (tokens[index].type != CSS_TOKEN_COMMA)
			return EINVAL;

		/* The color is after the comma. */
		index++;
	}

	/* Finds the color between the whitespace around it. */
	end = count - 1U - index;
	tokens += index;
	gradient_trim(tokens, &index, &end);
	if (index >= end)
		return EINVAL;

	/* Reads the color, which cannot be currentcolor. */
	error = css_parse_color(tokens + index, end - index, &stop.color);
	if (error != 0)
		return EINVAL;
	if (stop.color == CSS_CURRENT_COLOR)
		return EINVAL;

	/* Refuses more stops than the list holds. */
	if (made->count >= CSS_GRADIENT_STOPS)
		return EINVAL;

	/* Makes room after the stops that are not past it, so that those at one place stay as they are written. */
	at = made->count;
	while (at > 0 && made->stops[at - 1U].position > stop.position) {
		made->stops[at] = made->stops[at - 1U];
		at--;
	}

	/* Puts the stop in its place. */
	made->stops[at] = stop;
	made->count++;

	/* Succeeded: the stop is in the list. */
	return 0;
}

/*
 * Makes the direction and the places of the stops from the two points: a
 * line along one axis goes to the right or the bottom with the stops where
 * they fall on it, and one from a corner to the corner across is a -webkit-
 * linear gradient's.  Any other line is EINVAL.
 */
static int
gradient_points_line(
	const struct css_gradient_length *from,
	const struct css_gradient_length *to,
	struct css_gradient *made)
{
	struct css_gradient_stop stop;
	double start;
	double length;
	double place;
	unsigned index;
	unsigned other;
	unsigned axis;
	int along[2];
	int corner[2];
	int pixels;

	/* Holds each stop that is off the line at the end it is past.  They are sorted already, by the places they were given. */
	for (index = 0; index < made->count; index++) {
		if (made->stops[index].position < 0.0f)
			made->stops[index].position = 0.0f;
		if (made->stops[index].position > 100.0f)
			made->stops[index].position = 100.0f;
	}

	/* Finds on which axes the points differ, and on which they are at the two edges of the box. */
	for (axis = 0; axis < 2U; axis++) {
		/* The points differ in either part of the coordinate. */
		along[axis] = 0;
		if (from[axis].percent != to[axis].percent)
			along[axis] = 1;
		if (from[axis].pixels != to[axis].pixels)
			along[axis] = 1;

		/* An edge is a percentage alone, and the two are across from each other. */
		corner[axis] = 0;
		if (from[axis].pixels == 0.0f && to[axis].pixels == 0.0f) {
			if (from[axis].percent == 0.0f && to[axis].percent == 100.0f)
				corner[axis] = 1;
			if (from[axis].percent == 100.0f && to[axis].percent == 0.0f)
				corner[axis] = 1;
		}
	}

	/* A line along both axes is one from a corner to the corner across. */
	if (along[0] && along[1]) {
		/* Refuses any other, whose angle would change with the box. */
		if (!corner[0] || !corner[1])
			return EINVAL;

		/* The corner it runs to, with the stops where they are. */
		made->corner = CSS_GRADIENT_RIGHT;
		if (to[0].percent == 0.0f)
			made->corner = CSS_GRADIENT_LEFT;
		if (to[1].percent == 0.0f) {
			made->corner |= CSS_GRADIENT_TOP;
		} else {
			made->corner |= CSS_GRADIENT_BOTTOM;
		}

		/* Succeeded: a line from corner to corner. */
		return 0;
	}

	/* Without a line, everywhere is past the last stop. */
	made->corner = CSS_GRADIENT_BOTTOM;
	if (!along[0] && !along[1]) {
		made->stops[0] = made->stops[made->count - 1U];
		made->count = 1;

		/* Succeeded: the last stop's color alone. */
		return 0;
	}

	/* The axis the line is along. */
	axis = 1;
	if (along[0]) {
		axis = 0;
		made->corner = CSS_GRADIENT_RIGHT;
	}

	/* The two ends are both in pixels or both percentages, and zero is either. */
	pixels = 0;
	if (from[axis].pixels != 0.0f || to[axis].pixels != 0.0f)
		pixels = 1;
	if (pixels && (from[axis].percent != 0.0f || to[axis].percent != 0.0f))
		return EINVAL;

	/* Where the line starts and how far it runs, in more range than the two ends have. */
	if (pixels) {
		start = (double)from[axis].pixels;
		length = (double)to[axis].pixels - start;
	} else {
		start = (double)from[axis].percent;
		length = (double)to[axis].percent - start;
	}

	/* Moves each stop from its place on the line to its place in the box. */
	for (index = 0; index < made->count; index++) {
		place = start + length * (double)made->stops[index].position / 100.0;
		made->stops[index].position = (float)place;
		if (pixels)
			made->stops[index].unit = CSS_GRADIENT_AT_PX;
	}

	/* A line to the left or the top has its stops from the other end. */
	if (length < 0.0) {
		for (index = 0; index < made->count / 2U; index++) {
			other = made->count - 1U - index;
			stop = made->stops[index];
			made->stops[index] = made->stops[other];
			made->stops[other] = stop;
		}
	}

	/* Succeeded: a line along one axis. */
	return 0;
}

/* Writes "in" with a color space and a polar space's hue method, or nothing when the space is the usual one. */
static void
gradient_method_write(
	int space,
	int hue,
	int usual,
	char *text,
	size_t size)
{
	/* Nothing to write into. */
	if (size == 0)
		return;
	text[0] = '\0';

	/* The usual space says nothing, and it never has a hue method of its own. */
	if (space == usual)
		return;

	/* The shorter way round is the default and is not written. */
	if (hue == CSS_HUE_SHORTER || css_color_hue_index(space) < 0)
		snprintf(text, size, "in %s", css_color_space_name(space));
	else
		snprintf(text, size, "in %s %s hue", css_color_space_name(space), css_hue_method_name(hue));
}

/* Gives the default space of a gradient's stops: Oklab when one of them has a space of its own, sRGB when all are legacy. */
static int
gradient_default_space(
	const struct css_gradient *gradient)
{
	unsigned index;

	/* Each color stop. */
	for (index = 0; index < gradient->count; index++) {
		if (gradient->stops[index].hint == 0 && gradient->stops[index].spaced != NULL)
			return CSS_COLOR_SPACE_OKLAB;
	}

	/* Succeeded: legacy colors alone. */
	return CSS_COLOR_SPACE_SRGB;
}

/* Gives a color stop as encoded sRGB channels and an alpha: from the space it was written in when it keeps one, not clipped. */
static void
gradient_stop_channels(
	const struct css_gradient_stop *stop,
	double channels[4])
{
	const struct css_spaced_color *spaced;
	struct css_color color;
	int index;

	/* The 8-bit color is all there is of a legacy one. */
	spaced = stop->spaced;
	if (spaced == NULL || spaced->space < 0) {
		css_color_unpack(stop->color, &color);
		memcpy(channels, color.c, sizeof(color.c));
		channels[3] = color.alpha;
		return;
	}

	/* The components in their space, a missing one zero and the percentages of hsl() and hwb() as fractions. */
	for (index = 0; index < 3; index++) {
		channels[index] = spaced->c[index];
		if (!isfinite(channels[index]))
			channels[index] = 0.0;
		if (index > 0 && (spaced->space == CSS_COLOR_SPACE_HSL || spaced->space == CSS_COLOR_SPACE_HWB))
			channels[index] /= 100.0;
	}
	css_color_to_srgb(spaced->space, channels);
	channels[3] = spaced->alpha;
}

/*
 * Tells whether every color of a stop list is a legacy one (a name, a hex color, rgb(), hsl(), hwb()): one of a space of
 * its own, a color-mix() or a relative color is not.
 */
static int
gradient_stops_legacy(
	const struct css_token *tokens,
	size_t count)
{
	static const char *const spaces[] = { "color", "lab", "lch", "oklab", "oklch", "color-mix" };
	size_t index;
	size_t next;
	size_t at;
	int named;

	/* Each function in the list. */
	for (index = 0; index < count; index++) {
		if (tokens[index].type != CSS_TOKEN_FUNCTION)
			continue;

		/* A function of a color space. */
		for (at = 0; at < sizeof(spaces) / sizeof(spaces[0]); at++) {
			named = css_ident_equal(&tokens[index], spaces[at]);
			if (named)
				return 0;
		}

		/* A relative color, whose first argument is "from". */
		next = index + 1U;
		while (next < count && tokens[next].type == CSS_TOKEN_WHITESPACE)
			next++;
		if (next < count && tokens[next].type == CSS_TOKEN_IDENT) {
			named = css_ident_equal(&tokens[next], "from");
			if (named)
				return 0;
		}
	}

	/* Succeeded: all legacy. */
	return 1;
}

/* Tells whether a value has a var(), env(), attr() or if(), whose result the text does not say. */
static int
gradient_values_dynamic(
	const struct css_token *tokens,
	size_t count)
{
	static const char *const names[] = { "var", "env", "attr", "if" };
	size_t index;
	size_t at;
	int named;

	/* Each function in the value. */
	for (index = 0; index < count; index++) {
		if (tokens[index].type != CSS_TOKEN_FUNCTION)
			continue;
		for (at = 0; at < sizeof(names) / sizeof(names[0]); at++) {
			named = css_ident_equal(&tokens[index], names[at]);
			if (named)
				return 1;
		}
	}

	/* None of them. */
	return 0;
}

/* Finds the first comma outside any nested function or parenthesis; count when there is none. */
static size_t
gradient_first_comma(
	const struct css_token *tokens,
	size_t count)
{
	size_t index;
	int depth;

	/* Each token, counting the depth. */
	depth = 0;
	for (index = 0; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_FUNCTION || tokens[index].type == CSS_TOKEN_OPEN_PAREN)
			depth++;
		if (tokens[index].type == CSS_TOKEN_CLOSE_PAREN)
			depth--;
		if (tokens[index].type == CSS_TOKEN_COMMA && depth == 0)
			return index;
	}

	/* No comma. */
	return count;
}

/*
 * Rewrites the first argument of one gradient function (from its name through its closing parenthesis) when it has a
 * method or an "ellipse" that two sizes make redundant: the text before it is appended and *copied moved past it.
 */
static int
gradient_tidy_function(
	const struct wb_units *source,
	const struct css_token *tokens,
	size_t count,
	int kind,
	size_t *copied,
	struct wb_units *out,
	int *rewritten)
{
	struct wb_units made;
	char text[64];
	size_t comma;
	size_t first;
	size_t last;
	size_t index;
	size_t after;
	size_t from;
	size_t to;
	size_t next;
	size_t length;
	int space;
	int hue;
	int usual;
	int named;
	int method;
	int redundant;
	int legacy;
	int depth;
	int error;

	/* The arguments stand between the function token and the closing parenthesis. */
	if (count < 3U || tokens[count - 1U].type != CSS_TOKEN_CLOSE_PAREN)
		return 0;
	comma = gradient_first_comma(tokens + 1U, count - 2U) + 1U;
	if (comma >= count - 1U)
		return 0;

	/* The first argument without the whitespace around it. */
	first = 1U;
	last = comma;
	while (first < last && tokens[first].type == CSS_TOKEN_WHITESPACE)
		first++;
	while (last > first && tokens[last - 1U].type == CSS_TOKEN_WHITESPACE)
		last--;
	if (first == last)
		return 0;

	/* The method, "in" at the start or after the geometry, and the geometry that is left. */
	method = 0;
	space = CSS_COLOR_SPACE_SRGB;
	hue = CSS_HUE_SHORTER;
	from = first;
	to = last;
	depth = 0;
	for (index = first; index < last; index++) {
		if (tokens[index].type == CSS_TOKEN_FUNCTION || tokens[index].type == CSS_TOKEN_OPEN_PAREN)
			depth++;
		if (tokens[index].type == CSS_TOKEN_CLOSE_PAREN && depth > 0)
			depth--;
		if (depth != 0 || tokens[index].type != CSS_TOKEN_IDENT)
			continue;
		named = css_ident_equal(&tokens[index], "in");
		if (!named)
			continue;
		after = index;
		error = css_color_method(tokens, last, &after, &space, &hue);
		if (error != 0)
			return 0;
		method = 1;
		if (index == first) {
			from = after;
			while (from < last && tokens[from].type == CSS_TOKEN_WHITESPACE)
				from++;
		} else {
			to = index;
			while (to > from && tokens[to - 1U].type == CSS_TOKEN_WHITESPACE)
				to--;
		}
		break;
	}

	/* An "ellipse" of a radial gradient that two sizes already say. */
	redundant = 0;
	if (kind == CSS_GRADIENT_RADIAL)
		redundant = gradient_ellipse_redundant(tokens, from, to);
	if (!method && !redundant)
		return 0;

	/* The geometry, then the method when it is not the space the stops mix in by default. */
	wb_units_init(&made);
	error = gradient_tidy_geometry(source, tokens, from, to, redundant, &made);
	if (error != 0)
		goto done;
	usual = CSS_COLOR_SPACE_SRGB;
	legacy = gradient_stops_legacy(tokens + comma + 1U, count - comma - 2U);
	if (!legacy)
		usual = CSS_COLOR_SPACE_OKLAB;
	text[0] = '\0';
	if (method)
		gradient_method_write(space, hue, usual, text, sizeof(text));
	if (text[0] != '\0') {
		length = made.length;
		if (length != 0)
			error = gradient_append_ascii(&made, " ");
		if (error == 0)
			error = gradient_append_ascii(&made, text);
		if (error != 0)
			goto done;
	}

	/* The text before the argument, the new argument, and past the old one (with its comma when nothing is left of it). */
	error = wb_units_append(out, source->data + *copied, tokens[0].source_end - *copied);
	if (error != 0)
		goto done;
	if (made.length != 0) {
		error = wb_units_append(out, made.data, made.length);
		if (error != 0)
			goto done;
		*copied = tokens[comma].source_start;
	} else {
		next = comma + 1U;
		while (next < count - 1U && tokens[next].type == CSS_TOKEN_WHITESPACE)
			next++;
		*copied = tokens[next].source_start;
	}
	*rewritten = 1;

done:
	wb_units_release(&made);
	return error;
}

/* Writes the words of a gradient's geometry, one space apart, leaving out "ellipse" when drop_ellipse is set. */
static int
gradient_tidy_geometry(
	const struct wb_units *source,
	const struct css_token *tokens,
	size_t first,
	size_t last,
	int drop_ellipse,
	struct wb_units *out)
{
	size_t index;
	size_t length;
	size_t start;
	size_t end;
	int named;
	int error;

	/* Each component, a function being one. */
	for (index = first; index < last; index += length) {
		length = 1U;
		if (tokens[index].type == CSS_TOKEN_WHITESPACE)
			continue;
		length = gradient_component(tokens + index, last - index);
		if (drop_ellipse && tokens[index].type == CSS_TOKEN_IDENT) {
			named = css_ident_equal(&tokens[index], "ellipse");
			if (named)
				continue;
		}

		/* A space between two words. */
		if (out->length != 0) {
			error = gradient_append_ascii(out, " ");
			if (error != 0)
				return error;
		}

		/* The component as it is written. */
		start = tokens[index].source_start;
		end = tokens[index + length - 1U].source_end;
		error = wb_units_append(out, source->data + start, end - start);
		if (error != 0)
			return error;
	}

	/* Succeeded: the geometry. */
	return 0;
}

/* Tells whether a radial gradient's geometry says "ellipse" beside two sizes, which make the word redundant. */
static int
gradient_ellipse_redundant(
	const struct css_token *tokens,
	size_t first,
	size_t last)
{
	size_t index;
	size_t length;
	unsigned sizes;
	int ellipse;
	int named;

	/* The words up to "at": the sizes are those that are not keywords. */
	ellipse = 0;
	sizes = 0;
	for (index = first; index < last; index += length) {
		length = 1U;
		if (tokens[index].type == CSS_TOKEN_WHITESPACE)
			continue;
		length = gradient_component(tokens + index, last - index);
		if (tokens[index].type != CSS_TOKEN_IDENT) {
			sizes++;
			continue;
		}
		named = css_ident_equal(&tokens[index], "at");
		if (named)
			break;
		named = css_ident_equal(&tokens[index], "ellipse");
		if (named)
			ellipse = 1;
	}

	/* Both are needed. */
	if (ellipse && sizes == 2U)
		return 1;

	/* The word is needed. */
	return 0;
}

/* Appends ASCII characters to UTF-16. */
static int
gradient_append_ascii(
	struct wb_units *out,
	const char *text)
{
	uint16_t unit;
	int error;

	/* Each character. */
	for (; *text != '\0'; text++) {
		unit = (unsigned char)*text;
		error = wb_units_append(out, &unit, 1U);
		if (error != 0)
			return error;
	}

	/* Succeeded: the text is appended. */
	return 0;
}
