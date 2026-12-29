/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The CSS values a canvas's 2D context reads from strings a script gives
 * it, parsed outside any style sheet: the color of fillStyle and
 * strokeStyle, the font of the font attribute, the lengths of
 * letterSpacing and wordSpacing, and the functions of the filter
 * attribute.
 */

#include "css/internal.h"

#include <errno.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* The room of the families' text: the rest of the reading leaves 64 bytes for the style, the weight and the size. */
#define CANVAS_FAMILIES_TEXT	(CSS_CANVAS_FONT_TEXT - 64U)

/* A keyword of the font shorthand and what it stands for. */
struct canvas_keyword {
	const char *name;
	int value;
};

/* The keywords of the font's size, in pixels at the default size of 16. */
static const struct canvas_keyword canvas_font_sizes[] = {
	{ "xx-small", 9 },
	{ "x-small", 10 },
	{ "small", 13 },
	{ "medium", 16 },
	{ "large", 18 },
	{ "x-large", 24 },
	{ "xx-large", 32 },
	{ "xxx-large", 48 },
	{ NULL, 0 }
};

/* The keywords before the size that set the weight (a number is one too); bolder and lighter go from the normal weight. */
static const struct canvas_keyword canvas_font_weights[] = {
	{ "bold", 700 },
	{ "bolder", 700 },
	{ "lighter", 100 },
	{ NULL, 0 }
};

/* The keywords before the size that set nothing a canvas uses. */
static const char *const canvas_font_ignored[] = {
	"normal", "small-caps", "ultra-condensed", "extra-condensed", "condensed", "semi-condensed", "semi-expanded", "expanded", "extra-expanded", "ultra-expanded", NULL
};

/*
 * The units of a length and how many pixels one of each is, 0 for those
 * that depend on a font, a line or a viewport.  The first ones are in the
 * order of css_canvas_unit.  The table is constant.
 */
static const struct { const char *name; double pixels; } canvas_units[] = {
	{ "px", 1.0 },
	{ "pt", 4.0 / 3.0 },
	{ "pc", 16.0 },
	{ "in", 96.0 },
	{ "cm", 96.0 / 2.54 },
	{ "mm", 96.0 / 25.4 },
	{ "q", 96.0 / 101.6 },
	{ "em", 0.0 },
	{ "rem", 0.0 },
	{ "ex", 0.0 },
	{ "rex", 0.0 },
	{ "ch", 0.0 },
	{ "rch", 0.0 },
	{ "ic", 0.0 },
	{ "ric", 0.0 },
	{ "cap", 0.0 },
	{ "rcap", 0.0 },
	{ "lh", 0.0 },
	{ "rlh", 0.0 },
	{ "vw", 0.0 },
	{ "vh", 0.0 },
	{ "vi", 0.0 },
	{ "vb", 0.0 },
	{ "vmin", 0.0 },
	{ "vmax", 0.0 },
	{ "svw", 0.0 },
	{ "svh", 0.0 },
	{ "svi", 0.0 },
	{ "svb", 0.0 },
	{ "svmin", 0.0 },
	{ "svmax", 0.0 },
	{ "lvw", 0.0 },
	{ "lvh", 0.0 },
	{ "lvi", 0.0 },
	{ "lvb", 0.0 },
	{ "lvmin", 0.0 },
	{ "lvmax", 0.0 },
	{ "dvw", 0.0 },
	{ "dvh", 0.0 },
	{ "dvi", 0.0 },
	{ "dvb", 0.0 },
	{ "dvmin", 0.0 },
	{ "dvmax", 0.0 },
	{ "cqw", 0.0 },
	{ "cqh", 0.0 },
	{ "cqi", 0.0 },
	{ "cqb", 0.0 },
	{ "cqmin", 0.0 },
	{ "cqmax", 0.0 },
	{ NULL, 0.0 }
};

static int canvas_text_is(const struct css_token *token, const char *name);
static int canvas_token_is(const struct css_token *token, const char *name);
static const struct canvas_keyword *canvas_keyword_find(const struct css_token *token, const struct canvas_keyword *table);
static int canvas_font_size(const struct css_token *token, float relative, float root, float *size, int *keyword);
static void canvas_font_family_add(struct css_canvas_font *font, const uint16_t *units, size_t length, int quoted, int *faced, char *text, size_t *used);
static void canvas_text_append(char *text, size_t *used, const char *more, size_t length);
static int canvas_name_plain(const uint16_t *units, size_t length);
static int canvas_name_is(const uint16_t *units, size_t length, const char *word);
static float canvas_filter_pixels(const struct css_value *value, float em, float rem);
static float canvas_filter_number(double number);

/*
 * Parses a color a script gave a canvas (a named color, transparent,
 * currentcolor, #rgb, #rgba, #rrggbb, #rrggbbaa, rgb(), rgba(), hsl() or
 * hsla()), with white space allowed around it.
 *
 * Returns 0 with *color as 0xAARRGGBB (straight alpha) and *current 0, or
 * 0 with *current 1 for currentcolor (*color is then not set), EINVAL for
 * text that is not a color, or ENOMEM.
 */
int
css_canvas_color(
	const uint16_t *units,
	size_t length,
	uint32_t *color,
	int *current)
{
	struct wb_arena arena;
	struct css_token *tokens;
	struct css_token *extended;
	size_t count;
	size_t open;
	size_t index;
	uint32_t parsed;
	int error;

	/* The text as tokens, without the end that every list has. */
	*current = 0;
	wb_arena_init(&arena, 0);
	error = css_tokenize(&arena, units, length, &tokens, &count);
	if (error != 0) {
		wb_arena_release(&arena);
		return error;
	}
	if (count > 0 && tokens[count - 1U].type == CSS_TOKEN_EOF)
		count--;

	/* Counts unclosed function and parenthesis openings so EOF closes them as CSS Syntax specifies. */
	open = 0U;
	for (index = 0U; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_FUNCTION || tokens[index].type == CSS_TOKEN_OPEN_PAREN) {
			open++;
		} else if (tokens[index].type == CSS_TOKEN_CLOSE_PAREN && open > 0U) {
			open--;
		}
	}

	/* Appends closing parentheses for any functions or groups left open at the end of input. */
	if (open > 0U) {
		if (open > ((size_t)-1) - count || count + open > ((size_t)-1) / sizeof(*extended)) {
			wb_arena_release(&arena);
			return ENOMEM;
		}
		extended = wb_arena_alloc(&arena, (count + open) * sizeof(*extended));
		if (extended == NULL) {
			wb_arena_release(&arena);
			return ENOMEM;
		}
		if (count > 0U)
			memcpy(extended, tokens, count * sizeof(*extended));
		memset(extended + count, 0, open * sizeof(*extended));
		for (index = 0U; index < open; index++)
			extended[count + index].type = CSS_TOKEN_CLOSE_PAREN;
		tokens = extended;
		count += open;
	}

	/* The tokens are one color or nothing. */
	error = css_parse_color(tokens, count, &parsed);
	wb_arena_release(&arena);
	if (error != 0)
		return EINVAL;

	/* currentcolor is the style's color, which only the caller knows. */
	if (parsed == CSS_CURRENT_COLOR) {
		*current = 1;
		return 0;
	}

	/* Succeeded: the color. */
	*color = parsed;
	return 0;
}

/*
 * Parses what a script gave a canvas's letterSpacing or wordSpacing: one
 * dimension of a length unit and nothing around it but comments.  A
 * number too large for a float is kept as the largest one.
 *
 * Returns 0 with the length, EINVAL for text that is not one, or ENOMEM.
 */
int
css_canvas_length(
	const uint16_t *units,
	size_t length,
	struct css_canvas_length *out)
{
	struct wb_arena arena;
	struct css_token *tokens;
	size_t count;
	size_t index;
	double number;
	int error;

	/* The text as tokens, without the end that every list has. */
	wb_arena_init(&arena, 0);
	error = css_tokenize(&arena, units, length, &tokens, &count);
	if (error != 0) {
		wb_arena_release(&arena);
		return error;
	}
	if (count > 0 && tokens[count - 1U].type == CSS_TOKEN_EOF)
		count--;

	/* The tokens are one finite dimension. */
	error = EINVAL;
	if (count != 1U || tokens[0].type != CSS_TOKEN_DIMENSION || !isfinite(tokens[0].number))
		goto done;

	/* Its unit among the names. */
	for (index = 0; canvas_units[index].name != NULL; index++) {
		if (canvas_text_is(&tokens[0], canvas_units[index].name))
			break;
	}
	if (canvas_units[index].name == NULL)
		goto done;

	/* The number as a float; a negative zero is zero. */
	number = tokens[0].number;
	if (number > (double)FLT_MAX)
		number = (double)FLT_MAX;
	else if (number < -(double)FLT_MAX)
		number = -(double)FLT_MAX;
	else if (number == 0.0)
		number = 0.0;
	out->value = (float)number;
	out->unit = (int)index;
	error = 0;

done:
	wb_arena_release(&arena);
	return error;
}

/*
 * Parses what a script gave a canvas's filter attribute: none, or a list
 * of filter functions as the CSS filter property takes them, with white
 * space allowed around it.  The lengths are made pixels (em and rem are
 * what they stand for), as the cascade makes them: a blur() and a
 * drop-shadow's third length are kept as written, hue-rotate's angle is in
 * degrees and the other amounts are numbers.  currentcolor stays
 * CSS_CURRENT_COLOR.  A reference to an SVG filter is kept as a function
 * without its URL, as the string the parse made belongs to the heap, which
 * nothing of a canvas's state would keep alive.
 *
 * Returns 0 with the functions (none for none), EINVAL for text that is not
 * a filter, or ENOMEM.
 */
int
css_canvas_filter(
	struct vm_heap *heap,
	const uint16_t *units,
	size_t length,
	float em,
	float rem,
	struct css_filter filters[CSS_FILTERS],
	int *count)
{
	struct wb_arena arena;
	struct css_parse parse;
	struct css_token *tokens;
	struct css_value value;
	const struct css_declared_filter *declared;
	struct css_filter *made;
	size_t total;
	size_t first;
	size_t index;
	int error;

	/* The text as tokens, without the end that every list has. */
	wb_arena_init(&arena, 0);
	error = css_tokenize(&arena, units, length, &tokens, &total);
	if (error != 0) {
		wb_arena_release(&arena);
		return error;
	}
	if (total > 0 && tokens[total - 1U].type == CSS_TOKEN_EOF)
		total--;

	/* The white space around the list is no part of it, and a text with nothing else is not a filter. */
	first = 0;
	while (first < total && tokens[first].type == CSS_TOKEN_WHITESPACE)
		first++;
	while (total > first && tokens[total - 1U].type == CSS_TOKEN_WHITESPACE)
		total--;

	/* Nothing but white space or comments is no filter. */
	error = EINVAL;
	if (first == total)
		goto done;

	/* The functions, read as the filter property reads them. */
	parse.heap = heap;
	parse.arena = &arena;
	parse.quirks = 0;
	memset(&value, 0, sizeof(value));
	error = css_parse_filters(&parse, tokens + first, total - first, &value);
	if (error != 0)
		goto done;

	/* Each function in canvas pixels; the URL of a reference stays NULL. */
	for (index = 0; index < value.filters->count; index++) {
		declared = &value.filters->filters[index];
		made = &filters[index];
		memset(made, 0, sizeof(*made));
		made->kind = declared->kind;
		made->amount = canvas_filter_number(declared->amount.number);

		/* blur()'s argument is a length, not a plain number. */
		if (declared->kind == CSS_FILTER_BLUR)
			made->amount = canvas_filter_pixels(&declared->amount, em, rem);

		/* drop-shadow() has lengths and a color in place of an amount. */
		if (declared->kind == CSS_FILTER_DROP_SHADOW) {
			made->dx = canvas_filter_pixels(&declared->shadow.lengths[0], em, rem);
			made->dy = canvas_filter_pixels(&declared->shadow.lengths[1], em, rem);
			made->blur = canvas_filter_pixels(&declared->shadow.lengths[2], em, rem);
			made->color = declared->shadow.color;
		}
	}
	*count = (int)value.filters->count;
	error = 0;

done:
	wb_arena_release(&arena);
	return error;
}

/* The name of a unit css_canvas_length gave. */
const char *
css_canvas_unit_name(
	int unit)
{
	return canvas_units[unit].name;
}

/* How many pixels one of an absolute unit is, 0 for a unit that is not absolute. */
double
css_canvas_unit_pixels(
	int unit)
{
	return canvas_units[unit].pixels;
}

/* Tells whether a token's text (an identifier, or a dimension's unit) spells a name, ASCII letters folded to lower case. */
static int
canvas_text_is(
	const struct css_token *token,
	const char *name)
{
	size_t index;
	uint16_t unit;

	/* Each unit against the name's character. */
	for (index = 0; index < token->length; index++) {
		unit = token->text[index];
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit - 'A' + 'a');
		if (name[index] == '\0' || unit != (uint16_t)(unsigned char)name[index])
			return 0;
	}
	return name[token->length] == '\0';
}

/* Tells whether a token is an identifier that spells a name. */
static int
canvas_token_is(
	const struct css_token *token,
	const char *name)
{
	return token->type == CSS_TOKEN_IDENT && canvas_text_is(token, name);
}

/* Finds the entry of a keyword table an identifier token names, or NULL. */
static const struct canvas_keyword *
canvas_keyword_find(
	const struct css_token *token,
	const struct canvas_keyword *table)
{
	size_t index;

	for (index = 0; table[index].name != NULL; index++) {
		if (canvas_token_is(token, table[index].name))
			return &table[index];
	}
	return NULL;
}

/*
 * Reads a font size token: a length (em and ex of the relative size, rem
 * of the root's), a percentage of the relative size, 0, or a keyword
 * (*keyword is then set, since the monospace family scales the keyword
 * sizes).  Returns EINVAL for anything else, and for a negative size.
 */
static int
canvas_font_size(
	const struct css_token *token,
	float relative,
	float root,
	float *size,
	int *keyword)
{
	const struct canvas_keyword *found;
	size_t index;
	double pixels;

	/* A keyword, or the relative sizes. */
	*keyword = 0;
	if (token->type == CSS_TOKEN_IDENT) {
		found = canvas_keyword_find(token, canvas_font_sizes);
		if (found != NULL) {
			*size = (float)found->value;
			*keyword = 1;
			return 0;
		}
		if (canvas_token_is(token, "smaller")) {
			*size = relative / 1.2f;
			return 0;
		}
		if (canvas_token_is(token, "larger")) {
			*size = relative * 1.2f;
			return 0;
		}
		return EINVAL;
	}

	/* A percentage of the relative size. */
	if (token->type == CSS_TOKEN_PERCENTAGE) {
		if (token->number < 0.0)
			return EINVAL;
		*size = (float)((double)relative * token->number / 100.0);
		return 0;
	}

	/* A number is a size only as 0. */
	if (token->type == CSS_TOKEN_NUMBER) {
		if (token->number != 0.0)
			return EINVAL;
		*size = 0.0f;
		return 0;
	}
	if (token->type != CSS_TOKEN_DIMENSION || token->number < 0.0 || !isfinite(token->number))
		return EINVAL;

	/* The units of the font itself. */
	if (canvas_text_is(token, "em")) {
		*size = (float)((double)relative * token->number);
		return 0;
	}
	if (canvas_text_is(token, "ex") || canvas_text_is(token, "ch")) {
		*size = (float)((double)relative * token->number * (double)CSS_FONT_EX_RATIO);
		return 0;
	}
	if (canvas_text_is(token, "rem")) {
		*size = (float)((double)root * token->number);
		return 0;
	}
	if (canvas_text_is(token, "rex") || canvas_text_is(token, "rch")) {
		*size = (float)((double)root * token->number * (double)CSS_FONT_EX_RATIO);
		return 0;
	}
	if (canvas_text_is(token, "cap")) {
		*size = (float)((double)relative * token->number * (double)CSS_FONT_CAP_RATIO);
		return 0;
	}
	if (canvas_text_is(token, "rcap")) {
		*size = (float)((double)root * token->number * (double)CSS_FONT_CAP_RATIO);
		return 0;
	}

	/* The absolute units. */
	for (index = 0; canvas_units[index].name != NULL; index++) {
		if (canvas_units[index].pixels > 0.0 && canvas_text_is(token, canvas_units[index].name)) {
			pixels = canvas_units[index].pixels * token->number;
			*size = (float)pixels;
			return 0;
		}
	}
	return EINVAL;
}

/*
 * Parses what a script gave a canvas's font attribute, the font
 * shorthand: [italic | oblique [angle]] [small-caps] [weight] [stretch] size
 * [/ line-height] family[, family...], with white space allowed around it.
 * The line height and the stretch a canvas does not use are read and
 * dropped (small-caps is kept in the reading but not drawn with).  relative is what an em of the size stands for (the canvas's
 * own font size), root what a rem stands for.
 *
 * Returns 0 with the font, or EINVAL for text that is not a font, or
 * ENOMEM.
 */
int
css_canvas_font(
	const uint16_t *units,
	size_t length,
	float relative,
	float root,
	struct css_canvas_font *font)
{
	struct wb_arena arena;
	struct css_token *tokens;
	struct css_canvas_font made;
	const struct canvas_keyword *weight;
	const struct css_token *token;
	size_t count;
	size_t index;
	size_t used;
	size_t taken;
	size_t item;
	size_t name_length;
	uint16_t name[CSS_CANVAS_FAMILY_UNITS * 2U];
	char prefix[48];
	char families[CANVAS_FAMILIES_TEXT];
	char text[CSS_CANVAS_FONT_TEXT];
	float size;
	float degrees;
	int keyword;
	int quoted;
	int faced;
	int pieces;
	int ignored;
	int small_caps;
	int error;

	/* The text as tokens, without the end that every list has. */
	small_caps = 0;
	wb_arena_init(&arena, 0);
	error = css_tokenize(&arena, units, length, &tokens, &count);
	if (error != 0) {
		wb_arena_release(&arena);
		return error;
	}
	if (count > 0 && tokens[count - 1U].type == CSS_TOKEN_EOF)
		count--;

	/* The words before the size: style, variant, weight and stretch, in any order. */
	memset(&made, 0, sizeof(made));
	made.weight = 400;
	index = 0;
	error = EINVAL;
	for (;;) {
		while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
			index++;
		if (index >= count)
			goto done;
		token = &tokens[index];
		if (canvas_token_is(token, "italic") || canvas_token_is(token, "oblique")) {
			made.italic = 1;
			index++;

			/* oblique may have its angle after it, which slants the text only when it leans forward. */
			if (canvas_token_is(token, "oblique") && css_font_oblique_angle(tokens + index, count - index, &taken, &degrees) == 0) {
				made.italic = degrees > 0.0f;
				index += taken;
			}
			continue;
		}
		weight = canvas_keyword_find(token, canvas_font_weights);
		if (weight != NULL) {
			made.weight = weight->value;
			index++;
			continue;
		}
		if (token->type == CSS_TOKEN_NUMBER && token->number >= 1.0 && token->number <= 1000.0) {
			made.weight = (int)(token->number + 0.5);
			index++;
			continue;
		}
		ignored = 0;
		for (item = 0; canvas_font_ignored[item] != NULL; item++) {
			if (canvas_token_is(token, canvas_font_ignored[item]))
				ignored = 1;
		}
		if (canvas_token_is(token, "small-caps"))
			small_caps = 1;
		if (!ignored)
			break;
		index++;
	}

	/* The size, and a line height after a slash that is read past. */
	if (canvas_font_size(&tokens[index], relative, root, &size, &keyword) != 0)
		goto done;
	index++;
	while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
		index++;
	if (index < count && tokens[index].type == CSS_TOKEN_DELIM && tokens[index].delim == '/') {
		index++;
		while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
			index++;
		if (index >= count)
			goto done;
		if (tokens[index].type != CSS_TOKEN_NUMBER && tokens[index].type != CSS_TOKEN_DIMENSION && tokens[index].type != CSS_TOKEN_PERCENTAGE && !canvas_token_is(&tokens[index], "normal"))
			goto done;
		index++;
		while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
			index++;
	}
	if (index >= count)
		goto done;

	/* The reading's start: the style, the weight and the size; the families follow. */
	used = 0;
	prefix[0] = '\0';
	if (made.italic)
		strcat(prefix, "italic ");
	if (small_caps)
		strcat(prefix, "small-caps ");
	if (made.weight == 700)
		strcat(prefix, "bold ");
	else if (made.weight != 400)
		snprintf(prefix + strlen(prefix), sizeof(prefix) - strlen(prefix), "%d ", made.weight);
	made.size = size;
	families[0] = '\0';

	/* The families: names between commas, each an identifier run or one string. */
	pieces = 0;
	name_length = 0;
	quoted = 0;
	faced = 0;
	for (;;) {
		if (index >= count || tokens[index].type == CSS_TOKEN_COMMA) {
			/* A name ends: it must have some. */
			while (name_length > 0 && name[name_length - 1U] == ' ')
				name_length--;
			if (name_length == 0)
				goto done;

			/* Rejects unquoted single-identifier CSS-wide keywords and default as family names. */
			if (!quoted && pieces == 1) {
				if (canvas_name_is(name, name_length, "initial") ||
				    canvas_name_is(name, name_length, "inherit") ||
				    canvas_name_is(name, name_length, "unset") ||
				    canvas_name_is(name, name_length, "revert") ||
				    canvas_name_is(name, name_length, "revert-layer") ||
				    canvas_name_is(name, name_length, "default"))
					goto done;
			}
			canvas_font_family_add(&made, name, name_length, quoted, &faced, families, &used);
			name_length = 0;
			quoted = 0;
			pieces = 0;
			if (index >= count)
				break;
			index++;
			continue;
		}
		token = &tokens[index];
		if (token->type == CSS_TOKEN_STRING) {
			/* A string stands alone between its commas. */
			if (pieces != 0)
				goto done;
			quoted = 1;
		} else if (token->type == CSS_TOKEN_IDENT) {
			if (quoted)
				goto done;
			if (name_length != 0 && name_length < sizeof(name) / sizeof(name[0]))
				name[name_length++] = ' ';
		} else if (token->type != CSS_TOKEN_WHITESPACE) {
			goto done;
		}
		if (token->type == CSS_TOKEN_STRING || token->type == CSS_TOKEN_IDENT) {
			for (item = 0; item < token->length && name_length < sizeof(name) / sizeof(name[0]); item++)
				name[name_length++] = token->text[item];
			pieces++;
		}
		index++;
	}

	/* A keyword size follows the smaller default of the monospace family alone. */
	if (keyword && made.family_count == 1U && (made.family_generics & 1U) != 0 && canvas_name_is(made.family[0], made.family_length[0], "monospace"))
		made.size = made.size * 13.0f / 16.0f;

	/* The font's reading: its prefix, its size and its families. */
	if (made.size < 100000.0f && made.size == (float)(int)made.size)
		snprintf(text, sizeof(text), "%s%dpx %s", prefix, (int)made.size, families);
	else
		snprintf(text, sizeof(text), "%s%gpx %s", prefix, (double)made.size, families);
	memcpy(made.text, text, sizeof(made.text));
	*font = made;
	error = 0;

done:
	wb_arena_release(&arena);
	return error;
}

/*
 * Adds a family name to the font: its units (cut to the length that is
 * kept) as a name to look for, and its reading to the text of the
 * families (separated by ", ", quoted when it is not a plain identifier
 * run).  The first name the system has a face for (*faced tells whether
 * there was one) sets whether the font is monospace; names past the most
 * kept, or past the room of the text, are read but not kept.
 */
static void
canvas_font_family_add(
	struct css_canvas_font *font,
	const uint16_t *units,
	size_t length,
	int quoted,
	int *faced,
	char *text,
	size_t *used)
{
	char one[8];
	size_t index;
	size_t kept;
	uint32_t code;
	int keyword;
	int plain;
	int face;

	/* The first family the system has a face for decides the face the text is set in. */
	if (!*faced) {
		face = css_family_face(units, length);
		if (face >= 0) {
			font->monospace = face == CSS_FAMILY_MONOSPACE;
			*faced = 1;
		}
	}

	/* The most that are kept. */
	if (font->family_count >= CSS_CANVAS_FAMILIES)
		return;
	kept = length;
	if (kept > CSS_CANVAS_FAMILY_UNITS)
		kept = CSS_CANVAS_FAMILY_UNITS;
	for (index = 0; index < kept; index++)
		font->family[font->family_count][index] = units[index];
	font->family_length[font->family_count] = kept;
	keyword = canvas_name_is(units, length, "serif") || canvas_name_is(units, length, "sans-serif") || canvas_name_is(units, length, "monospace") ||
	    canvas_name_is(units, length, "cursive") || canvas_name_is(units, length, "fantasy") || canvas_name_is(units, length, "system-ui");
	if (keyword && !quoted)
		font->family_generics |= 1U << font->family_count;
	font->family_count++;

	/* The separator, and a name that is not a plain run (a space, a quote, a name a generic family has) between quotes. */
	if (*used != 0U)
		canvas_text_append(text, used, ", ", 2U);
	plain = canvas_name_plain(units, length);
	if (quoted && keyword)
		plain = 0;
	if (!plain)
		canvas_text_append(text, used, "\"", 1U);
	for (index = 0; index < length; index++) {
		code = units[index];
		if (code >= 0xd800U && code < 0xdc00U && index + 1U < length && units[index + 1U] >= 0xdc00U && units[index + 1U] < 0xe000U) {
			code = 0x10000U + ((code - 0xd800U) << 10) + (units[index + 1U] - 0xdc00U);
			index++;
		}
		/* A generic family's keyword reads in small letters. */
		if (keyword && !quoted && code >= 'A' && code <= 'Z')
			code += 0x20U;
		if (code == '"' || code == '\\') {
			one[0] = '\\';
			one[1] = (char)code;
			canvas_text_append(text, used, one, 2U);
		} else if (code < 0x80U) {
			one[0] = (char)code;
			canvas_text_append(text, used, one, 1U);
		} else if (code < 0x800U) {
			one[0] = (char)(0xc0U | (code >> 6));
			one[1] = (char)(0x80U | (code & 0x3fU));
			canvas_text_append(text, used, one, 2U);
		} else if (code < 0x10000U) {
			one[0] = (char)(0xe0U | (code >> 12));
			one[1] = (char)(0x80U | ((code >> 6) & 0x3fU));
			one[2] = (char)(0x80U | (code & 0x3fU));
			canvas_text_append(text, used, one, 3U);
		} else {
			one[0] = (char)(0xf0U | (code >> 18));
			one[1] = (char)(0x80U | ((code >> 12) & 0x3fU));
			one[2] = (char)(0x80U | ((code >> 6) & 0x3fU));
			one[3] = (char)(0x80U | (code & 0x3fU));
			canvas_text_append(text, used, one, 4U);
		}
	}
	if (!plain)
		canvas_text_append(text, used, "\"", 1U);
}

/* Appends to the families' text while it has room (it keeps its end NUL). */
static void
canvas_text_append(
	char *text,
	size_t *used,
	const char *more,
	size_t length)
{
	/* What does not fit is dropped whole. */
	if (*used + length + 1U > CANVAS_FAMILIES_TEXT)
		return;
	memcpy(text + *used, more, length);
	*used += length;
	text[*used] = '\0';
}

/* Tells whether a family name is a run of letters, digits, hyphens and underscores (or non-ASCII) that does not start with a digit or a hyphen and a digit: a CSS identifier. */
static int
canvas_name_plain(
	const uint16_t *units,
	size_t length)
{
	size_t index;
	uint16_t unit;

	/* An identifier does not start with a digit, nor with a hyphen and a digit. */
	if (length == 0U)
		return 0;
	if (units[0] >= '0' && units[0] <= '9')
		return 0;
	if (units[0] == '-' && (length == 1U || (units[1] >= '0' && units[1] <= '9') || units[1] == '-'))
		return 0;

	/* Every unit a name character (a space between words is not one). */
	for (index = 0; index < length; index++) {
		unit = units[index];
		if (unit >= 0x80U)
			continue;
		if ((unit >= 'a' && unit <= 'z') || (unit >= 'A' && unit <= 'Z') || (unit >= '0' && unit <= '9') || unit == '-' || unit == '_')
			continue;
		return 0;
	}
	return 1;
}

/* Tells whether a family name spells a lowercase ASCII word, in any ASCII case. */
static int
canvas_name_is(
	const uint16_t *units,
	size_t length,
	const char *word)
{
	size_t index;
	uint16_t unit;

	for (index = 0; index < length; index++) {
		unit = units[index];
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit + 0x20U);
		if (word[index] == '\0' || unit != (uint16_t)(unsigned char)word[index])
			return 0;
	}
	return word[length] == '\0';
}

/*
 * The pixels a declared length of a filter stands for: an absolute unit by
 * this file's table of units, em and rem by the sizes given, ex as half an
 * em; a viewport or a container unit, and any other, stands for none.
 */
static float
canvas_filter_pixels(
	const struct css_value *value,
	float em,
	float rem)
{
	double unit;
	float pixels;

	/* How many pixels one of the unit stands for. */
	switch (value->unit) {
	case CSS_DUNIT_PX:
		unit = canvas_units[CSS_CANVAS_UNIT_PX].pixels;
		break;
	case CSS_DUNIT_PT:
		unit = canvas_units[CSS_CANVAS_UNIT_PT].pixels;
		break;
	case CSS_DUNIT_PC:
		unit = canvas_units[CSS_CANVAS_UNIT_PC].pixels;
		break;
	case CSS_DUNIT_IN:
		unit = canvas_units[CSS_CANVAS_UNIT_IN].pixels;
		break;
	case CSS_DUNIT_CM:
		unit = canvas_units[CSS_CANVAS_UNIT_CM].pixels;
		break;
	case CSS_DUNIT_MM:
		unit = canvas_units[CSS_CANVAS_UNIT_MM].pixels;
		break;
	case CSS_DUNIT_Q:
		unit = canvas_units[CSS_CANVAS_UNIT_Q].pixels;
		break;
	case CSS_DUNIT_EM:
	case CSS_DUNIT_IC:
		unit = (double)em;
		break;
	case CSS_DUNIT_REM:
	case CSS_DUNIT_RIC:
		unit = (double)rem;
		break;
	case CSS_DUNIT_EX:
	case CSS_DUNIT_CH:
		unit = (double)em * (double)CSS_FONT_EX_RATIO;
		break;
	case CSS_DUNIT_REX:
	case CSS_DUNIT_RCH:
		unit = (double)rem * (double)CSS_FONT_EX_RATIO;
		break;
	case CSS_DUNIT_CAP:
		unit = (double)em * (double)CSS_FONT_CAP_RATIO;
		break;
	case CSS_DUNIT_RCAP:
		unit = (double)rem * (double)CSS_FONT_CAP_RATIO;
		break;
	default:
		unit = 0.0;
		break;
	}

	/* The length in pixels. */
	pixels = canvas_filter_number(unit * (double)value->number);
	return pixels;
}

/* A number of a filter as a float: what does not fit is the largest one, and one that is not a number (0 of an endless unit) is 0. */
static float
canvas_filter_number(
	double number)
{
	/* The state keeps no number that is not one. */
	if (isnan(number))
		return 0.0f;

	/* One too large either way is the largest a float holds. */
	if (number > (double)FLT_MAX)
		return FLT_MAX;
	if (number < -(double)FLT_MAX)
		return -FLT_MAX;

	/* Succeeded: the number fits. */
	return (float)number;
}
