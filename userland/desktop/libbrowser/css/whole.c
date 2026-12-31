/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text of the shorthands an element's style keeps as one declaration
 * (background, mask, transition and font): the value each of their
 * longhands has in it, and the value the longhands' values make together,
 * both as other browsers write them.
 */

#include "css/css.h"
#include "css/internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The longhands of each shorthand, in the order their values are kept. */
static const char *const whole_background_names[] = {
	"background-image", "background-position-x", "background-position-y", "background-size", "background-repeat",
	"background-attachment", "background-origin", "background-clip", "background-color", NULL
};
static const char *const whole_mask_names[] = {
	"mask-image", "-webkit-mask-position-x", "-webkit-mask-position-y", "mask-size", "mask-repeat", "mask-origin",
	"mask-clip", "mask-composite", "mask-mode", NULL
};
static const char *const whole_background_position_names[] = { "background-position-x", "background-position-y", NULL };
static const char *const whole_mask_position_names[] = { "-webkit-mask-position-x", "-webkit-mask-position-y", NULL };
static const char *const whole_transition_names[] = {
	"transition-property", "transition-duration", "transition-timing-function", "transition-delay",
	"transition-behavior", NULL
};
static const char *const whole_font_names[] = {
	"font-style", "font-variant-caps", "font-weight", "font-stretch", "font-size", "line-height", "font-family",
	"font-variant-ligatures", "font-variant-numeric", "font-variant-east-asian", "font-variant-alternates",
	"font-variant-position", "font-variant-emoji", "font-feature-settings", "font-variation-settings",
	"font-language-override", "font-optical-sizing", "font-kerning", "font-size-adjust", NULL
};

/* What a layer's longhand is when the layer does not say it (the background's when every layer must read by itself). */
static const char *const whole_background_absent[] = {
	"none", "0%", "0%", "auto", "repeat", "scroll", "padding-box", "border-box", "transparent"
};
static const char *const whole_mask_absent[] = {
	"none", "0%", "0%", "auto", "repeat", "border-box", "border-box", "add", "match-source"
};
static const char *const whole_position_absent[] = { "0%", "0%" };
static const char *const whole_transition_absent[] = { "all", "0s", "ease", "0s", "normal" };
static const char *const whole_font_absent[] = {
	"normal", "normal", "normal", "normal", "", "normal", "", "normal", "normal", "normal", "normal", "normal",
	"normal", "normal", "normal", "normal", "auto", "auto", "none"
};

/* The places of the longhands of a background and a mask in their lists (the last two differ). */
enum {
	WHOLE_IMAGE,
	WHOLE_X,
	WHOLE_Y,
	WHOLE_SIZE,
	WHOLE_REPEAT,
	WHOLE_ATTACHMENT,
	WHOLE_BACKGROUND_ORIGIN,
	WHOLE_BACKGROUND_CLIP,
	WHOLE_COLOR
};
enum {
	WHOLE_MASK_ORIGIN = 5,
	WHOLE_MASK_CLIP,
	WHOLE_MASK_COMPOSITE,
	WHOLE_MASK_MODE
};

/* The places of the longhands of a transition. */
enum {
	WHOLE_PROPERTY,
	WHOLE_DURATION,
	WHOLE_TIMING,
	WHOLE_DELAY,
	WHOLE_BEHAVIOR
};

/* The places of the longhands of a font that its value says. */
enum {
	WHOLE_STYLE,
	WHOLE_CAPS,
	WHOLE_WEIGHT,
	WHOLE_STRETCH,
	WHOLE_FONT_SIZE,
	WHOLE_LINE_HEIGHT,
	WHOLE_FAMILY,
	WHOLE_FONT_SAID
};

/* The words that say one longhand of a layer (NULL-ended lists). */
static const char *const whole_repeats[] = { "repeat", "no-repeat", "space", "round", "repeat-x", "repeat-y", NULL };
static const char *const whole_attachments[] = { "scroll", "fixed", "local", NULL };

/* The longhands of border-image, in the order it writes them, and what each is when nothing says it. */
static const char *const whole_border_image_names[] = {
	"border-image-source", "border-image-slice", "border-image-width", "border-image-outset", "border-image-repeat", NULL
};
static const char *const whole_border_image_absent[] = { "none", "100%", "1", "0", "stretch", NULL };
static const char *const whole_tiles[] = { "stretch", "repeat", "round", "space", NULL };
static const char *const whole_fill[] = { "fill", NULL };
static const char *const whole_none[] = { "none", NULL };

enum {
	WHOLE_BI_SOURCE,
	WHOLE_BI_SLICE,
	WHOLE_BI_WIDTH,
	WHOLE_BI_OUTSET,
	WHOLE_BI_REPEAT,
	WHOLE_BI_COUNT
};
static const char *const whole_edges[] = { "left", "right", "top", "bottom", "center", NULL };
static const char *const whole_sizes[] = { "auto", "contain", "cover", NULL };
static const char *const whole_boxes[] = {
	"border-box", "padding-box", "content-box", "text", "border-area", "margin-box", "fill-box", "stroke-box",
	"view-box", "no-clip", NULL
};
static const char *const whole_composites[] = { "add", "subtract", "intersect", "exclude", NULL };
static const char *const whole_modes[] = { "alpha", "luminance", "match-source", NULL };
static const char *const whole_maths[] = { "calc", "-webkit-calc", "min", "max", "clamp", NULL };
static const char *const whole_images[] = {
	"url", "linear-gradient", "radial-gradient", "conic-gradient", "repeating-linear-gradient",
	"repeating-radial-gradient", "repeating-conic-gradient", "-webkit-linear-gradient", "-webkit-radial-gradient",
	"-webkit-repeating-linear-gradient", "-webkit-repeating-radial-gradient", "-webkit-gradient", "image-set",
	"-webkit-image-set", "cross-fade", "-webkit-cross-fade", "element", "paint", NULL
};
static const char *const whole_colors[] = {
	"rgb", "rgba", "hsl", "hsla", "hwb", "lab", "lch", "oklab", "oklch", "color", "color-mix", "light-dark", "contrast-color", NULL
};
static const char *const whole_easings[] = {
	"ease", "linear", "ease-in", "ease-out", "ease-in-out", "step-start", "step-end", NULL
};
static const char *const whole_easing_functions[] = { "cubic-bezier", "steps", "linear", NULL };
static const char *const whole_behaviors[] = { "normal", "allow-discrete", NULL };
static const char *const whole_styles[] = { "italic", "oblique", NULL };
static const char *const whole_weights[] = { "bold", "bolder", "lighter", NULL };
static const char *const whole_font_sizes[] = {
	"xx-small", "x-small", "small", "medium", "large", "x-large", "xx-large", "xxx-large", "larger", "smaller", NULL
};
static const char *const whole_stretches[] = {
	"ultra-condensed", "extra-condensed", "condensed", "semi-condensed", "semi-expanded", "expanded",
	"extra-expanded", "ultra-expanded", NULL
};
static const char *const whole_wide[] = { "inherit", "initial", "unset", "revert", "revert-layer", NULL };
static const char *const whole_dynamic[] = { "var", "env", "attr", "if", NULL };

static int whole_border_image(const uint16_t *units, const struct css_token *tokens, size_t count, struct wb_units *parts, int *known);
static int whole_tidy_sides(const struct wb_units *value, int repeat, struct wb_units *out);
static int whole_same_words(const struct wb_units *value, const size_t *starts, const size_t *ends, size_t one, size_t other);
static int whole_join_border_image(const struct css_whole *whole, struct wb_units *out);
static int whole_say(struct wb_units *out, size_t base, const struct wb_units *item);

/* Appends ASCII text to a unit buffer. */
static int
whole_put(
	struct wb_units *out,
	const char *text)
{
	uint16_t unit;
	int error;

	error = 0;
	while (*text != '\0' && error == 0) {
		unit = (uint16_t)(unsigned char)*text++;
		error = wb_units_append(out, &unit, 1U);
	}
	return error;
}

/* Tells whether a token is one of the words of a list (an identifier, or a function's name). */
static int
whole_named(
	const struct css_token *token,
	const char *const *words)
{
	size_t index;

	for (index = 0; words[index] != NULL; index++) {
		if (css_ident_equal(token, words[index]))
			return 1;
	}
	return 0;
}

/* Tells whether a token is an identifier of a list. */
static int
whole_word(
	const struct css_token *token,
	const char *const *words)
{
	return token->type == CSS_TOKEN_IDENT && whole_named(token, words);
}

/* Tells whether a token is a number of any kind, or starts a calculation of one. */
static int
whole_number(
	const struct css_token *token)
{
	if (token->type == CSS_TOKEN_FUNCTION)
		return whole_named(token, whole_maths);
	return token->type == CSS_TOKEN_NUMBER || token->type == CSS_TOKEN_PERCENTAGE || token->type == CSS_TOKEN_DIMENSION;
}

/* Tells whether a token is a time. */
static int
whole_time(
	const struct css_token *token)
{
	if (token->type == CSS_TOKEN_FUNCTION)
		return whole_named(token, whole_maths);
	return token->type == CSS_TOKEN_DIMENSION && (css_ident_equal(token, "s") || css_ident_equal(token, "ms"));
}

/* Measures a component's tokens: one, or a function or a block with what it holds. */
static size_t
whole_component(
	const struct css_token *tokens,
	size_t count)
{
	size_t index;
	size_t depth;

	depth = 0;
	for (index = 0; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_FUNCTION || tokens[index].type == CSS_TOKEN_OPEN_PAREN)
			depth++;
		else if (tokens[index].type == CSS_TOKEN_CLOSE_PAREN && depth != 0)
			depth--;
		if (depth == 0)
			return index + 1U;
	}
	return count;
}

/* Appends the text of some tokens to a longhand's value in a layer, after a space when it has one. */
static int
whole_take(
	struct wb_units *part,
	const uint16_t *units,
	const struct css_token *tokens,
	size_t count)
{
	int error;

	error = 0;
	if (part->length != 0)
		error = whole_put(part, " ");
	if (error == 0)
		error = wb_units_append(part, units + tokens[0].source_start,
		    tokens[count - 1U].source_end - tokens[0].source_start);
	return error;
}

/* Tells whether a longhand's text is a word. */
static int
whole_is(
	const struct wb_units *part,
	const char *word)
{
	size_t index;

	if (part->length != strlen(word))
		return 0;
	for (index = 0; index < part->length; index++) {
		if (part->data[index] != (uint16_t)(unsigned char)word[index])
			return 0;
	}
	return 1;
}

/* Puts a word in place of a longhand's text. */
static int
whole_set_word(
	struct wb_units *part,
	const char *word)
{
	part->length = 0;
	return whole_put(part, word);
}

/* Writes a layer's size as other browsers do: a length alone with auto for its height, and auto twice once. */
static int
whole_tidy_size(
	struct wb_units *part)
{
	size_t index;
	size_t depth;

	if (whole_is(part, "auto auto"))
		return whole_set_word(part, "auto");
	if (part->length == 0 || whole_is(part, "auto") || whole_is(part, "cover") || whole_is(part, "contain") ||
	    whole_is(part, "initial"))
		return 0;

	/* One component has no space outside its functions. */
	depth = 0;
	for (index = 0; index < part->length; index++) {
		if (part->data[index] == '(')
			depth++;
		else if (part->data[index] == ')' && depth != 0)
			depth--;
		else if (part->data[index] == ' ' && depth == 0)
			return 0;
	}
	return whole_put(part, " auto");
}

/* Writes a layer's repeat as other browsers do: two words as one when one says both. */
static int
whole_tidy_repeat(
	struct wb_units *part)
{
	static const char *const pairs[][2] = {
		{ "repeat no-repeat", "repeat-x" }, { "no-repeat repeat", "repeat-y" }, { "repeat repeat", "repeat" },
		{ "no-repeat no-repeat", "no-repeat" }, { "space space", "space" }, { "round round", "round" }
	};
	size_t index;

	for (index = 0; index < sizeof(pairs) / sizeof(pairs[0]); index++) {
		if (whole_is(part, pairs[index][0]))
			return whole_set_word(part, pairs[index][1]);
	}
	return 0;
}

/*
 * Reads one layer of a background or a mask into its longhands' texts, but
 * for its position and with nothing for what it does not say.  Returns
 * false for a component it does not know.
 */
static int
whole_layer(
	const uint16_t *units,
	const struct css_token *tokens,
	size_t count,
	int mask,
	struct wb_units *parts,
	int *error)
{
	const struct css_token *token;
	size_t index;
	size_t used;
	size_t sizes;
	size_t boxes;
	size_t repeats;
	size_t part;
	int after_slash;

	/* Each component in turn. */
	*error = 0;
	sizes = 0;
	boxes = 0;
	repeats = 0;
	after_slash = 0;
	for (index = 0; index < count && *error == 0; index += used) {
		token = &tokens[index];
		used = whole_component(token, count - index);

		/* White space only separates them. */
		if (token->type == CSS_TOKEN_WHITESPACE)
			continue;

		/* A slash comes before the size. */
		if (token->type == CSS_TOKEN_DELIM && token->delim == '/') {
			after_slash = 1;
			continue;
		}

		/* The size, one or two parts right after the slash. */
		if (after_slash && sizes < 2U && (whole_number(token) || whole_word(token, whole_sizes))) {
			sizes++;
			*error = whole_take(&parts[WHOLE_SIZE], units, token, used);
			continue;
		}
		after_slash = 0;

		/* The position, which is read by itself. */
		if (whole_number(token) || whole_word(token, whole_edges))
			continue;

		/* What a word or a function says. */
		if (whole_word(token, whole_repeats)) {
			part = WHOLE_REPEAT;
			repeats++;
		} else if (!mask && whole_word(token, whole_attachments)) {
			part = WHOLE_ATTACHMENT;
		} else if (mask && whole_word(token, whole_composites)) {
			part = WHOLE_MASK_COMPOSITE;
		} else if (mask && whole_word(token, whole_modes)) {
			part = WHOLE_MASK_MODE;
		} else if (whole_word(token, whole_boxes)) {
			/* The first box is the origin and, unless another follows, the clip; those only a clip has are its. */
			part = mask ? WHOLE_MASK_CLIP : WHOLE_BACKGROUND_CLIP;
			if (parts[part - 1U].length == 0 && !css_ident_equal(token, "text") && !css_ident_equal(token, "border-area") &&
			    !css_ident_equal(token, "no-clip")) {
				part--;
				boxes = part;
			} else {
				boxes = 0;
			}

			/* Refuses a third box. */
			if (parts[part].length != 0)
				return 0;
		} else if (token->type == CSS_TOKEN_URL || css_ident_equal(token, "none") ||
		    (token->type == CSS_TOKEN_FUNCTION && whole_named(token, whole_images))) {
			part = WHOLE_IMAGE;
		} else {
			/* A mask has no color, and a function that makes neither an image nor a color can be a part of the position. */
			part = WHOLE_COLOR;
			if (mask || (token->type == CSS_TOKEN_FUNCTION && !whole_named(token, whole_colors)))
				return 0;
		}

		/* Refuses what is said twice, but for the two words of a repeat. */
		if (parts[part].length != 0 && (part != WHOLE_REPEAT || repeats > 2U))
			return 0;
		*error = whole_take(&parts[part], units, token, used);
	}

	/* Leaves a text that could not grow to the caller. */
	if (*error != 0)
		return 1;

	/* A box alone is the clip as well. */
	if (boxes != 0 && parts[boxes + 1U].length == 0)
		*error = wb_units_append(&parts[boxes + 1U], parts[boxes].data, parts[boxes].length);

	/* Both in the shortest form. */
	if (*error == 0)
		*error = whole_tidy_size(&parts[WHOLE_SIZE]);
	if (*error == 0)
		*error = whole_tidy_repeat(&parts[WHOLE_REPEAT]);

	/* Succeeded: every component is one of the layer's. */
	return 1;
}

/* Reads one transition into its longhands' texts, with nothing for what it does not say. */
static int
whole_transition(
	const uint16_t *units,
	const struct css_token *tokens,
	size_t count,
	struct wb_units *parts,
	int *error)
{
	const struct css_token *token;
	size_t index;
	size_t used;
	size_t part;

	*error = 0;
	for (index = 0; index < count && *error == 0; index += used) {
		token = &tokens[index];
		used = whole_component(token, count - index);
		if (token->type == CSS_TOKEN_WHITESPACE)
			continue;
		if (whole_time(token))
			part = parts[WHOLE_DURATION].length == 0 && token->number >= 0 ? WHOLE_DURATION : WHOLE_DELAY;
		else if (whole_word(token, whole_easings) || (token->type == CSS_TOKEN_FUNCTION && whole_named(token, whole_easing_functions)))
			part = WHOLE_TIMING;
		else if (whole_word(token, whole_behaviors))
			part = WHOLE_BEHAVIOR;
		else if (token->type == CSS_TOKEN_IDENT)
			part = WHOLE_PROPERTY;
		else
			return 0;
		if (parts[part].length != 0)
			return 0;
		*error = whole_take(&parts[part], units, token, used);
	}
	return 1;
}

/*
 * Tells whether a component before the family of a font is its weight: a
 * word, a number (0 is a size), or a calculation without a length or a
 * percentage.
 */
static int
whole_weight(
	const struct css_token *tokens,
	size_t used)
{
	size_t index;

	/* A number that a weight can be. */
	if (tokens[0].type == CSS_TOKEN_NUMBER)
		return tokens[0].number >= 1;

	/* Anything but a calculation is a weight when it is one of the words. */
	if (tokens[0].type != CSS_TOKEN_FUNCTION)
		return whole_word(&tokens[0], whole_weights);

	/* A calculation with a length or a percentage makes a size. */
	for (index = 1; index < used; index++) {
		if (tokens[index].type == CSS_TOKEN_DIMENSION || tokens[index].type == CSS_TOKEN_PERCENTAGE)
			return 0;
	}

	/* The calculation is of a number. */
	return 1;
}

/*
 * Reads a font into its longhands' texts: the words before its size, the
 * size, the line height after a slash, and the families as they are.
 * Returns false for a font it does not know.
 */
static int
whole_font(
	const uint16_t *units,
	const struct css_token *tokens,
	size_t count,
	struct wb_units *parts,
	int *error)
{
	const struct css_token *token;
	size_t index;
	size_t used;
	size_t part;

	/* The words before the size. */
	*error = 0;
	part = WHOLE_FAMILY;
	for (index = 0; index < count && *error == 0; index += used) {
		token = &tokens[index];
		used = whole_component(token, count - index);

		/* The word normal says nothing. */
		if (token->type == CSS_TOKEN_WHITESPACE || css_ident_equal(token, "normal"))
			continue;

		/* The longhand it is for; anything else is the size. */
		if (whole_word(token, whole_styles))
			part = WHOLE_STYLE;
		else if (css_ident_equal(token, "small-caps"))
			part = WHOLE_CAPS;
		else if (whole_weight(token, used))
			part = WHOLE_WEIGHT;
		else if (whole_word(token, whole_stretches))
			part = WHOLE_STRETCH;
		else if (part == WHOLE_STYLE && token->type == CSS_TOKEN_DIMENSION && css_ident_equal(token, "deg"))
			part = WHOLE_CAPS;
		else
			break;

		/* An angle after oblique is the style's too; nothing else is said twice. */
		if (token->type == CSS_TOKEN_DIMENSION)
			part = WHOLE_STYLE;
		else if (parts[part].length != 0)
			return 0;
		*error = whole_take(&parts[part], units, token, used);
	}

	/* Leaves a text that could not grow to the caller. */
	if (*error != 0)
		return 1;

	/* Refuses a font without a size. */
	if (index >= count)
		return 0;

	/* Refuses a word that is no size, which would be a system font's name or a family's. */
	token = &tokens[index];
	if (token->type != CSS_TOKEN_NUMBER && token->type != CSS_TOKEN_PERCENTAGE && token->type != CSS_TOKEN_DIMENSION &&
	    token->type != CSS_TOKEN_FUNCTION && !whole_word(token, whole_font_sizes))
		return 0;

	/* The size. */
	used = whole_component(token, count - index);
	*error = whole_take(&parts[WHOLE_FONT_SIZE], units, token, used);
	index += used;
	while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
		index++;

	/* The line height after a slash. */
	if (*error == 0 && index < count && tokens[index].type == CSS_TOKEN_DELIM && tokens[index].delim == '/') {
		index++;
		while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
			index++;

		/* Refuses a slash with nothing after it. */
		if (index >= count)
			return 0;
		used = whole_component(&tokens[index], count - index);
		*error = whole_take(&parts[WHOLE_LINE_HEIGHT], units, &tokens[index], used);
		index += used;
		while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
			index++;
	}

	/* Refuses families with anything but names, which leaves no word before the size among them. */
	if (index >= count)
		return 0;
	for (part = index; part < count; part++) {
		if (tokens[part].type != CSS_TOKEN_IDENT && tokens[part].type != CSS_TOKEN_STRING &&
		    tokens[part].type != CSS_TOKEN_COMMA && tokens[part].type != CSS_TOKEN_WHITESPACE)
			return 0;
	}

	/* The families. */
	if (*error == 0)
		*error = whole_take(&parts[WHOLE_FAMILY], units, &tokens[index], count - index);

	/* Succeeded: every word is one of the font's. */
	return 1;
}

/* Finds where the layer from an index on ends: at the comma outside its functions, or at the end. */
static size_t
whole_layer_end(
	const struct css_token *tokens,
	size_t index,
	size_t count)
{
	while (index < count && tokens[index].type != CSS_TOKEN_COMMA)
		index += whole_component(&tokens[index], count - index);
	return index;
}

/* Makes the values of a shorthand's longhands empty, with nothing the caller must release yet. */
void
css_whole_init(
	struct css_whole *whole)
{
	size_t index;

	memset(whole, 0, sizeof(*whole));
	for (index = 0; index < CSS_WHOLE_MAX; index++)
		wb_units_init(&whole->parts[index]);
}

/* Releases the values of a shorthand's longhands. */
void
css_whole_release(
	struct css_whole *whole)
{
	size_t index;

	for (index = 0; index < CSS_WHOLE_MAX; index++)
		wb_units_release(&whole->parts[index]);
}

/*
 * Reads the value of a shorthand kept as one declaration into the values
 * of its longhands.  *found is 0 for another property, for a value made at
 * run time and for one it does not know.  A longhand no layer of a
 * background says is initial in every layer; with plain, it is written as
 * the word that is, which a list of several layers can hold.
 */
int
css_whole_split(
	const struct vm_string *shorthand,
	const struct vm_string *value,
	int plain,
	struct css_whole *whole,
	int *found)
{
	struct wb_units layer[CSS_WHOLE_MAX];
	struct wb_units text;
	struct wb_arena arena;
	struct css_token *tokens;
	const char *absent;
	size_t count;
	size_t index;
	size_t first;
	size_t end;
	size_t part;
	int placed;
	int known;
	int error;

	/* The shorthand's longhands. */
	*found = 0;
	if (vm_string_equal_ascii(shorthand, "background")) {
		whole->names = whole_background_names;
		whole->absent = whole_background_absent;
		whole->kind = CSS_WHOLE_BACKGROUND;
	} else if (vm_string_equal_ascii(shorthand, "mask")) {
		whole->names = whole_mask_names;
		whole->absent = whole_mask_absent;
		whole->kind = CSS_WHOLE_MASK;
	} else if (vm_string_equal_ascii(shorthand, "transition")) {
		whole->names = whole_transition_names;
		whole->absent = whole_transition_absent;
		whole->kind = CSS_WHOLE_TRANSITION;
	} else if (vm_string_equal_ascii(shorthand, "font")) {
		whole->names = whole_font_names;
		whole->absent = whole_font_absent;
		whole->kind = CSS_WHOLE_FONT;
	} else if (vm_string_equal_ascii(shorthand, "border-image")) {
		whole->names = whole_border_image_names;
		whole->absent = whole_border_image_absent;
		whole->kind = CSS_WHOLE_BORDER_IMAGE;
	} else if (vm_string_equal_ascii(shorthand, "background-position") || vm_string_equal_ascii(shorthand, "mask-position")) {
		whole->names = vm_string_equal_ascii(shorthand, "mask-position") ? whole_mask_position_names : whole_background_position_names;
		whole->absent = whole_position_absent;
		whole->kind = CSS_WHOLE_POSITION;
	} else {
		return 0;
	}
	for (whole->count = 0; whole->names[whole->count] != NULL; whole->count++)
		continue;

	/* The value's tokens, without white space around them. */
	for (part = 0; part < CSS_WHOLE_MAX; part++)
		wb_units_init(&layer[part]);
	wb_units_init(&text);
	wb_arena_init(&arena, 0);
	error = vm_string_append_units(value, &text);
	if (error == 0)
		error = css_tokenize(&arena, text.data, text.length, &tokens, &count);
	if (error != 0)
		goto done;
	while (count > 0 && (tokens[count - 1U].type == CSS_TOKEN_EOF || tokens[count - 1U].type == CSS_TOKEN_WHITESPACE))
		count--;
	first = 0;
	while (first < count && tokens[first].type == CSS_TOKEN_WHITESPACE)
		first++;
	if (first == count)
		goto done;

	/* A CSS-wide keyword is every longhand's. */
	if (count - first == 1U && whole_word(&tokens[first], whole_wide)) {
		for (part = 0; part < whole->count && error == 0; part++)
			error = whole_take(&whole->parts[part], text.data, &tokens[first], 1U);
		whole->wide = 1;
		*found = error == 0;
		goto done;
	}

	/* A value with a substitution function is known only when it is replaced. */
	for (index = first; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_FUNCTION && whole_named(&tokens[index], whole_dynamic))
			goto done;
	}

	/* border-image has one layer and parts told apart by their kind. */
	if (whole->kind == CSS_WHOLE_BORDER_IMAGE) {
		known = 0;
		error = whole_border_image(text.data, tokens + first, count - first, whole->parts, &known);
		whole->layers = 1;
		*found = error == 0 && known;
		goto done;
	}

	/* The positions, which have a reader of their own. */
	if (whole->kind == CSS_WHOLE_POSITION) {
		error = css_position_axes(text.data, tokens + first, count - first, 0, "", &whole->parts[0], &whole->parts[1], &known);
		for (; first < count; first = whole_layer_end(tokens, first, count) + 1U)
			whole->layers++;
		*found = error == 0 && known;
		goto done;
	}
	if (whole->kind == CSS_WHOLE_BACKGROUND || whole->kind == CSS_WHOLE_MASK) {
		absent = whole->kind == CSS_WHOLE_MASK || plain ? "0%" : "initial";
		placed = 0;
		for (index = first; index < count; index += whole_component(&tokens[index], count - index)) {
			if (tokens[index].type == CSS_TOKEN_COMMA || whole_number(&tokens[index]) || whole_word(&tokens[index], whole_edges))
				placed = 1;
		}
		known = 1;
		if (placed) {
			error = css_position_axes(text.data, tokens + first, count - first, 1, absent, &whole->parts[WHOLE_X],
			    &whole->parts[WHOLE_Y], &known);
		} else {
			/* One layer that says no position. */
			error = whole_put(&whole->parts[WHOLE_X], absent);
			if (error == 0)
				error = whole_put(&whole->parts[WHOLE_Y], absent);
		}
		if (error != 0 || !known)
			goto done;
	}

	/* Each layer's values, joined to the ones before with a comma. */
	for (;;) {
		end = whole->kind == CSS_WHOLE_FONT ? count : whole_layer_end(tokens, first, count);
		for (part = 0; part < whole->count; part++)
			layer[part].length = 0;
		if (whole->kind == CSS_WHOLE_FONT)
			known = whole_font(text.data, tokens + first, end - first, layer, &error);
		else if (whole->kind == CSS_WHOLE_TRANSITION)
			known = whole_transition(text.data, tokens + first, end - first, layer, &error);
		else
			known = whole_layer(text.data, tokens + first, end - first, whole->kind == CSS_WHOLE_MASK, layer, &error);
		if (error != 0 || !known)
			goto done;
		for (part = 0; part < whole->count && error == 0; part++) {
			/* The position is there already, and the color is the last layer's alone. */
			if ((whole->kind == CSS_WHOLE_BACKGROUND || whole->kind == CSS_WHOLE_MASK) && (part == WHOLE_X || part == WHOLE_Y))
				continue;
			if (whole->kind == CSS_WHOLE_BACKGROUND && part == WHOLE_COLOR && end < count) {
				if (layer[part].length != 0)
					goto done;
				continue;
			}
			absent = whole->absent[part];
			if (!plain && (whole->kind == CSS_WHOLE_BACKGROUND || (whole->kind == CSS_WHOLE_MASK && part == WHOLE_IMAGE)))
				absent = "initial";
			if (whole->layers != 0 && !(whole->kind == CSS_WHOLE_BACKGROUND && part == WHOLE_COLOR))
				error = whole_put(&whole->parts[part], ", ");
			if (error == 0 && layer[part].length != 0)
				error = wb_units_append(&whole->parts[part], layer[part].data, layer[part].length);
			else if (error == 0)
				error = whole_put(&whole->parts[part], absent);
		}
		whole->layers++;
		if (error != 0 || end >= count)
			break;
		first = end + 1U;
	}
	*found = error == 0;

done:
	for (part = 0; part < CSS_WHOLE_MAX; part++)
		wb_units_release(&layer[part]);
	wb_arena_release(&arena);
	wb_units_release(&text);
	return error;
}

/*
 * Cuts the value of border-image into its five longhands' words: an image (or none), the slice with its width and
 * outset after slashes, and the repeat, in any order.  A part nothing says is its initial value.  *known is 0 for a
 * word that is none of them.
 */
static int
whole_border_image(
	const uint16_t *units,
	const struct css_token *tokens,
	size_t count,
	struct wb_units *parts,
	int *known)
{
	const struct css_token *token;
	struct wb_units tidy;
	size_t index;
	size_t length;
	size_t part;
	int after;
	int slashes;
	int error;

	*known = 0;
	after = WHOLE_BI_SLICE;
	slashes = 0;
	error = 0;
	for (index = 0; index < count && error == 0; index += length) {
		token = &tokens[index];
		length = 1U;
		if (token->type == CSS_TOKEN_WHITESPACE)
			continue;
		length = whole_component(token, count - index);
		if (token->type == CSS_TOKEN_DELIM && token->delim == '/') {
			/* The width follows the first slash and the outset the second. */
			slashes++;
			if (slashes > 2)
				return 0;
			after = slashes == 1 ? WHOLE_BI_WIDTH : WHOLE_BI_OUTSET;
			continue;
		}
		if (whole_word(token, whole_tiles)) {
			part = WHOLE_BI_REPEAT;
			after = WHOLE_BI_SLICE;
		} else if (token->type == CSS_TOKEN_URL || whole_word(token, whole_none) ||
		    (token->type == CSS_TOKEN_FUNCTION && whole_named(token, whole_images))) {
			part = WHOLE_BI_SOURCE;
			after = WHOLE_BI_SLICE;
		} else if (whole_word(token, whole_fill)) {
			part = WHOLE_BI_SLICE;
		} else if (whole_number(token) || (token->type == CSS_TOKEN_IDENT && css_ident_equal(token, "auto"))) {
			part = (size_t)after;
		} else {
			return 0;
		}
		error = whole_take(&parts[part], units, token, length);
	}
	if (error != 0)
		return error;

	/* The parts not said, and each said one as the longhand writes it. */
	for (part = 0; part < WHOLE_BI_COUNT && error == 0; part++) {
		if (parts[part].length == 0) {
			error = whole_put(&parts[part], whole_border_image_absent[part]);
			continue;
		}
		if (part == WHOLE_BI_SOURCE)
			continue;
		wb_units_init(&tidy);
		error = whole_tidy_sides(&parts[part], part == WHOLE_BI_REPEAT, &tidy);
		if (error == 0) {
			parts[part].length = 0;
			error = wb_units_append(&parts[part], tidy.data, tidy.length);
		}
		wb_units_release(&tidy);
	}
	*known = error == 0;
	return error;
}

/*
 * Writes the words of a part of border-image shortest: fill last, two repeat keywords that are the same once, and four
 * sides as margin writes them.  A value this does not understand is written as it is.
 */
static int
whole_tidy_sides(
	const struct wb_units *value,
	int repeat,
	struct wb_units *out)
{
	struct wb_arena arena;
	struct css_token *tokens;
	size_t starts[6];
	size_t ends[6];
	size_t count;
	size_t index;
	size_t length;
	size_t sides;
	size_t at;
	int fill;
	int error;

	wb_arena_init(&arena, 0);
	error = css_tokenize(&arena, value->data, value->length, &tokens, &count);
	if (error != 0)
		goto done;
	while (count > 0 && (tokens[count - 1U].type == CSS_TOKEN_EOF || tokens[count - 1U].type == CSS_TOKEN_WHITESPACE))
		count--;

	/* The words, fill apart. */
	sides = 0;
	fill = 0;
	for (index = 0; index < count; index += length) {
		length = 1U;
		if (tokens[index].type == CSS_TOKEN_WHITESPACE)
			continue;
		length = whole_component(&tokens[index], count - index);
		if (whole_word(&tokens[index], whole_fill)) {
			fill++;
			continue;
		}
		if (sides == 4U || tokens[index].type == CSS_TOKEN_COMMA ||
		    (tokens[index].type == CSS_TOKEN_FUNCTION && whole_named(&tokens[index], whole_dynamic)))
			break;
		starts[sides] = tokens[index].source_start;
		ends[sides] = tokens[index + length - 1U].source_end;
		sides++;
	}
	if (index < count || sides == 0 || fill > 1 || (repeat && sides > 2U)) {
		error = wb_units_append(out, value->data, value->length);
		goto done;
	}

	/* A side that is the one it would copy is left out. */
	if (sides == 4U && whole_same_words(value, starts, ends, 3, 1))
		sides = 3U;
	if (sides == 3U && whole_same_words(value, starts, ends, 2, 0))
		sides = 2U;
	if (sides == 2U && whole_same_words(value, starts, ends, 1, 0))
		sides = 1U;
	for (at = 0; at < sides && error == 0; at++) {
		if (at != 0)
			error = whole_put(out, " ");
		if (error == 0)
			error = wb_units_append(out, value->data + starts[at], ends[at] - starts[at]);
	}
	if (error == 0 && fill != 0)
		error = whole_put(out, " fill");

done:
	wb_arena_release(&arena);
	return error;
}

/* Tells whether two words of a value are written the same. */
static int
whole_same_words(
	const struct wb_units *value,
	const size_t *starts,
	const size_t *ends,
	size_t one,
	size_t other)
{
	size_t length;

	length = ends[one] - starts[one];
	return length == ends[other] - starts[other] &&
	    memcmp(value->data + starts[one], value->data + starts[other], length * sizeof(uint16_t)) == 0;
}

/* Writes border-image from its longhands' words, leaving out the initial ones (all of them is none). */
static int
whole_join_border_image(
	const struct css_whole *whole,
	struct wb_units *out)
{
	int said[WHOLE_BI_COUNT];
	size_t base;
	size_t part;
	int error;

	for (part = 0; part < WHOLE_BI_COUNT; part++)
		said[part] = !whole_is(&whole->parts[part], whole_border_image_absent[part]);
	base = out->length;
	error = 0;
	if (said[WHOLE_BI_SOURCE])
		error = whole_say(out, base, &whole->parts[WHOLE_BI_SOURCE]);

	/* The slice goes with a width or an outset, which follow it after slashes. */
	if (error == 0 && (said[WHOLE_BI_SLICE] || said[WHOLE_BI_WIDTH] || said[WHOLE_BI_OUTSET]))
		error = whole_say(out, base, &whole->parts[WHOLE_BI_SLICE]);
	if (error == 0 && (said[WHOLE_BI_WIDTH] || said[WHOLE_BI_OUTSET]))
		error = whole_put(out, " /");
	if (error == 0 && said[WHOLE_BI_WIDTH])
		error = whole_say(out, base, &whole->parts[WHOLE_BI_WIDTH]);
	if (error == 0 && said[WHOLE_BI_OUTSET]) {
		error = whole_put(out, " /");
		if (error == 0)
			error = whole_say(out, base, &whole->parts[WHOLE_BI_OUTSET]);
	}
	if (error == 0 && said[WHOLE_BI_REPEAT])
		error = whole_say(out, base, &whole->parts[WHOLE_BI_REPEAT]);
	if (error == 0 && out->length == base)
		error = whole_put(out, "none");
	return error;
}

/*
 * Writes a longhand of border-image as it is written shortest (css_whole_split writes the shorthand's parts the same
 * way); *handled is 0 for another property.
 */
int
css_border_image_tidy(
	const struct vm_string *name,
	const struct vm_string *value,
	struct wb_units *out,
	int *handled)
{
	struct wb_units source;
	int repeat;
	int error;

	*handled = 0;
	repeat = vm_string_equal_ascii(name, "border-image-repeat");
	if (!repeat && !vm_string_equal_ascii(name, "border-image-slice") &&
	    !vm_string_equal_ascii(name, "border-image-width") && !vm_string_equal_ascii(name, "border-image-outset"))
		return 0;
	wb_units_init(&source);
	error = vm_string_append_units(value, &source);
	if (error == 0)
		error = whole_tidy_sides(&source, repeat, out);
	wb_units_release(&source);
	*handled = error == 0;
	return error;
}

/* Where each layer of a longhand's value starts and ends in its text. */
struct whole_layers {
	size_t *starts;
	size_t *ends;
	size_t count;
};

/* Cuts a longhand's value into its layers at the commas outside its functions. */
static int
whole_cut(
	struct wb_arena *arena,
	const struct wb_units *part,
	struct whole_layers *layers)
{
	struct css_token *tokens;
	size_t count;
	size_t first;
	size_t end;
	size_t last;
	int error;

	/* Without a comma it is one layer, as a longhand's text has no white space around it. */
	layers->count = 0;
	for (first = 0; first < part->length && part->data[first] != ','; first++)
		continue;
	if (first == part->length && part->length != 0) {
		layers->starts = wb_arena_alloc(arena, 2U * sizeof(*layers->starts));
		if (layers->starts == NULL)
			return ENOMEM;
		layers->ends = layers->starts + 1;
		layers->starts[0] = 0;
		layers->ends[0] = part->length;
		layers->count = 1U;
		return 0;
	}

	/* Each layer up to its comma. */
	error = css_tokenize(arena, part->data, part->length, &tokens, &count);
	if (error != 0)
		return error;
	while (count > 0 && tokens[count - 1U].type == CSS_TOKEN_EOF)
		count--;
	layers->starts = wb_arena_alloc(arena, (count + 1U) * sizeof(*layers->starts));
	layers->ends = wb_arena_alloc(arena, (count + 1U) * sizeof(*layers->ends));
	if (layers->starts == NULL || layers->ends == NULL)
		return ENOMEM;
	for (first = 0; first < count; first = end + 1U) {
		end = whole_layer_end(tokens, first, count);
		while (first < end && tokens[first].type == CSS_TOKEN_WHITESPACE)
			first++;
		last = end;
		while (last > first && tokens[last - 1U].type == CSS_TOKEN_WHITESPACE)
			last--;
		if (first == last)
			return EINVAL;
		layers->starts[layers->count] = tokens[first].source_start;
		layers->ends[layers->count] = tokens[last - 1U].source_end;
		layers->count++;
	}
	return 0;
}

/* Tells whether two texts are the same. */
static int
whole_same(
	const struct wb_units *one,
	const struct wb_units *other)
{
	return one->length == other->length && memcmp(one->data, other->data, one->length * sizeof(uint16_t)) == 0;
}

/*
 * Puts a value in place of what the shorthand says of a longhand, or of
 * the two parts of its position.  *known is 0, with nothing changed, when
 * the shorthand cannot say it: a CSS-wide keyword or a value made at run
 * time on either side, another number of layers, or another property.
 * *changed is 0 when the shorthand says that very value already.
 */
int
css_whole_set(
	struct css_whole *whole,
	const struct vm_string *longhand,
	const struct vm_string *value,
	int *known,
	int *changed)
{
	struct wb_arena arena;
	struct wb_units text;
	struct wb_units made;
	struct wb_units item;
	struct wb_units other;
	struct whole_layers layers;
	struct css_token *tokens;
	size_t count;
	size_t index;
	size_t part;
	size_t x;
	int position;
	int single;
	int error;

	/* The longhand. */
	*known = 0;
	*changed = 0;
	if (whole->wide)
		return 0;
	for (part = 0; part < whole->count; part++) {
		if (vm_string_equal_ascii(longhand, whole->names[part]))
			break;
	}
	position = (whole->kind == CSS_WHOLE_BACKGROUND && vm_string_equal_ascii(longhand, "background-position")) ||
	    (whole->kind == CSS_WHOLE_MASK && vm_string_equal_ascii(longhand, "mask-position"));
	if (part == whole->count && !position)
		return 0;

	/* The value's text, which must say it as it is. */
	wb_units_init(&text);
	wb_units_init(&made);
	wb_units_init(&item);
	wb_units_init(&other);
	wb_arena_init(&arena, 0);
	error = vm_string_append_units(value, &text);
	if (error == 0)
		error = css_tokenize(&arena, text.data, text.length, &tokens, &count);
	for (index = 0; error == 0 && index < count; index++) {
		if (whole_word(&tokens[index], whole_wide) ||
		    (tokens[index].type == CSS_TOKEN_FUNCTION && whole_named(&tokens[index], whole_dynamic)))
			goto done;
	}
	if (error != 0)
		goto done;

	/* As many layers as the shorthand has (a font's longhands and the color have none). */
	single = whole->kind == CSS_WHOLE_FONT || (whole->kind == CSS_WHOLE_BACKGROUND && part == WHOLE_COLOR);
	if (!single) {
		error = whole_cut(&arena, &text, &layers);
		if (error == EINVAL)
			error = 0;
		else if (error == 0 && layers.count == whole->layers)
			*known = 1;
		if (error != 0 || !*known)
			goto done;
	}

	/* Both parts of the position. */
	if (position) {
		while (count > 0 && (tokens[count - 1U].type == CSS_TOKEN_EOF || tokens[count - 1U].type == CSS_TOKEN_WHITESPACE))
			count--;
		error = css_position_axes(text.data, tokens, count, 0, "", &made, &other, known);
		if (error != 0 || !*known)
			goto done;

		/* They stay when they are the ones there. */
		x = WHOLE_X;
		if (whole_same(&whole->parts[x], &made) && whole_same(&whole->parts[x + 1U], &other))
			goto done;
		*changed = 1;
		whole->parts[x].length = 0;
		whole->parts[x + 1U].length = 0;
		error = wb_units_append(&whole->parts[x], made.data, made.length);
		if (error == 0)
			error = wb_units_append(&whole->parts[x + 1U], other.data, other.length);
		goto done;
	}

	/* The value as the shorthand writes it. */
	if (single) {
		error = wb_units_append(&made, text.data, text.length);
		*known = 1;
	}
	for (index = 0; !single && index < layers.count && error == 0; index++) {
		item.length = 0;
		error = wb_units_append(&item, text.data + layers.starts[index], layers.ends[index] - layers.starts[index]);
		if (error == 0 && (whole->kind == CSS_WHOLE_BACKGROUND || whole->kind == CSS_WHOLE_MASK) && part == WHOLE_SIZE)
			error = whole_tidy_size(&item);
		if (error == 0 && (whole->kind == CSS_WHOLE_BACKGROUND || whole->kind == CSS_WHOLE_MASK) && part == WHOLE_REPEAT)
			error = whole_tidy_repeat(&item);
		if (error == 0 && index != 0)
			error = whole_put(&made, ", ");
		if (error == 0)
			error = wb_units_append(&made, item.data, item.length);
	}

	/* It takes the place of the one there, unless they are the same. */
	if (error == 0 && !whole_same(&whole->parts[part], &made)) {
		*changed = 1;
		whole->parts[part].length = 0;
		error = wb_units_append(&whole->parts[part], made.data, made.length);
	}

done:
	wb_arena_release(&arena);
	wb_units_release(&other);
	wb_units_release(&item);
	wb_units_release(&made);
	wb_units_release(&text);
	return error;
}

/* Appends a component of a layer, after a space unless it is the layer's first. */
static int
whole_say(
	struct wb_units *out,
	size_t base,
	const struct wb_units *item)
{
	int error;

	error = 0;
	if (out->length != base)
		error = whole_put(out, " ");
	if (error == 0)
		error = wb_units_append(out, item->data, item->length);
	return error;
}

/* Appends a word of a layer, after a space unless it is the layer's first. */
static int
whole_say_word(
	struct wb_units *out,
	size_t base,
	const char *word)
{
	int error;

	error = 0;
	if (out->length != base)
		error = whole_put(out, " ");
	if (error == 0)
		error = whole_put(out, word);
	return error;
}

/* Writes one layer of a background or a mask from its longhands' texts. */
static int
whole_join_layer(
	const struct css_whole *whole,
	struct wb_units *item,
	int last,
	struct wb_units *out)
{
	struct wb_units *origin;
	struct wb_units *clip;
	size_t base;
	size_t part;
	int mask;
	int placed;
	int sized;
	int error;

	/* The image. */
	base = out->length;
	mask = whole->kind == CSS_WHOLE_MASK;
	error = 0;
	if (!whole_is(&item[WHOLE_IMAGE], "initial") && !(mask && whole_is(&item[WHOLE_IMAGE], "none")))
		error = whole_say(out, base, &item[WHOLE_IMAGE]);

	/* The position, which the size needs. */
	if (mask) {
		placed = !whole_is(&item[WHOLE_X], "0%") || !whole_is(&item[WHOLE_Y], "0%");
		sized = !whole_is(&item[WHOLE_SIZE], "auto");
	} else {
		placed = !whole_is(&item[WHOLE_X], "initial") || !whole_is(&item[WHOLE_Y], "initial");
		sized = !whole_is(&item[WHOLE_SIZE], "initial");
	}
	for (part = WHOLE_X; part <= WHOLE_Y && error == 0 && (placed || sized); part++) {
		if (whole_is(&item[part], "initial"))
			error = whole_say_word(out, base, "0%");
		else
			error = whole_say(out, base, &item[part]);
	}
	if (error == 0 && sized)
		error = whole_say_word(out, base, "/");
	if (error == 0 && sized)
		error = whole_say(out, base, &item[WHOLE_SIZE]);

	/* The repeat, and a background's attachment. */
	if (error == 0 && !whole_is(&item[WHOLE_REPEAT], mask ? "repeat" : "initial"))
		error = whole_say(out, base, &item[WHOLE_REPEAT]);
	if (error == 0 && !mask && !whole_is(&item[WHOLE_ATTACHMENT], "initial"))
		error = whole_say(out, base, &item[WHOLE_ATTACHMENT]);

	/* The boxes: one alone would be both, so an origin that is not said is written before a clip that could be one. */
	origin = &item[mask ? WHOLE_MASK_ORIGIN : WHOLE_BACKGROUND_ORIGIN];
	clip = &item[mask ? WHOLE_MASK_CLIP : WHOLE_BACKGROUND_CLIP];
	if (error == 0 && mask) {
		if (whole_is(origin, "border-box") && whole_is(clip, "no-clip")) {
			error = whole_say(out, base, clip);
		} else if (!whole_is(origin, "border-box") || !whole_is(clip, "border-box")) {
			error = whole_say(out, base, origin);
			if (error == 0 && (origin->length != clip->length ||
			    memcmp(origin->data, clip->data, origin->length * sizeof(uint16_t)) != 0))
				error = whole_say(out, base, clip);
		}
	} else if (error == 0 && (!whole_is(origin, "initial") || !whole_is(clip, "initial"))) {
		if (!whole_is(origin, "initial"))
			error = whole_say(out, base, origin);
		else if (!whole_is(clip, "text") && !whole_is(clip, "border-area"))
			error = whole_say_word(out, base, "padding-box");
		if (error == 0 && whole_is(clip, "initial"))
			error = whole_say_word(out, base, "border-box");
		else if (error == 0)
			error = whole_say(out, base, clip);
	}

	/* A mask's operator and mode, or the color of a background's last layer. */
	if (error == 0 && mask && !whole_is(&item[WHOLE_MASK_COMPOSITE], "add"))
		error = whole_say(out, base, &item[WHOLE_MASK_COMPOSITE]);
	if (error == 0 && mask && !whole_is(&item[WHOLE_MASK_MODE], "match-source"))
		error = whole_say(out, base, &item[WHOLE_MASK_MODE]);
	if (error == 0 && !mask && last && !whole_is(&item[WHOLE_COLOR], "initial"))
		error = whole_say(out, base, &item[WHOLE_COLOR]);

	/* A layer that says nothing has no image. */
	if (error == 0 && out->length == base)
		error = whole_put(out, "none");
	return error;
}

/* Writes one transition from its longhands' texts: the property, the duration (a delay alone would be read as it), the timing, the delay and the behavior. */
static int
whole_join_transition(
	struct wb_units *item,
	struct wb_units *out)
{
	size_t base;
	int delayed;
	int error;

	base = out->length;
	error = 0;
	delayed = !whole_is(&item[WHOLE_DELAY], "0s");
	if (!whole_is(&item[WHOLE_PROPERTY], "all"))
		error = whole_say(out, base, &item[WHOLE_PROPERTY]);
	if (error == 0 && (delayed || !whole_is(&item[WHOLE_DURATION], "0s")))
		error = whole_say(out, base, &item[WHOLE_DURATION]);
	if (error == 0 && !whole_is(&item[WHOLE_TIMING], "ease"))
		error = whole_say(out, base, &item[WHOLE_TIMING]);
	if (error == 0 && delayed)
		error = whole_say(out, base, &item[WHOLE_DELAY]);
	if (error == 0 && !whole_is(&item[WHOLE_BEHAVIOR], "normal"))
		error = whole_say(out, base, &item[WHOLE_BEHAVIOR]);
	if (error == 0 && out->length == base)
		error = whole_put(out, "all");
	return error;
}

/* Writes a font from its longhands' values: the words that are not normal, the size, the line height and the families. */
static int
whole_join_font(
	const struct css_whole *whole,
	struct wb_units *out)
{
	size_t base;
	size_t part;
	int error;

	/* The words before the size. */
	base = out->length;
	error = 0;
	for (part = WHOLE_STYLE; part < WHOLE_FONT_SIZE && error == 0; part++) {
		if (!whole_is(&whole->parts[part], "normal"))
			error = whole_say(out, base, &whole->parts[part]);
	}

	/* The size, which is a length when it is 0. */
	if (error == 0 && whole_is(&whole->parts[WHOLE_FONT_SIZE], "0"))
		error = whole_say_word(out, base, "0px");
	else if (error == 0)
		error = whole_say(out, base, &whole->parts[WHOLE_FONT_SIZE]);

	/* The line height after a slash, and the families. */
	if (error == 0 && !whole_is(&whole->parts[WHOLE_LINE_HEIGHT], "normal")) {
		error = whole_say_word(out, base, "/");
		if (error == 0)
			error = whole_say(out, base, &whole->parts[WHOLE_LINE_HEIGHT]);
	}
	if (error == 0)
		error = whole_say(out, base, &whole->parts[WHOLE_FAMILY]);

	/* Reports a text that could not grow. */
	if (error != 0)
		return error;

	/* Succeeded: the font is in the text. */
	return 0;
}

/*
 * Appends the value the values of a shorthand's longhands make together (as
 * css_whole_split reads them, not plain).  *known is 0, with nothing
 * appended, when their layers do not agree.
 */
int
css_whole_join(
	const struct css_whole *whole,
	struct wb_units *out,
	int *known)
{
	struct whole_layers layers[CSS_WHOLE_MAX];
	struct wb_units item[CSS_WHOLE_MAX];
	struct wb_arena arena;
	size_t base;
	size_t index;
	size_t part;
	int single;
	int error;

	/* A CSS-wide keyword of all of them, and a font, which has no layers. */
	*known = 1;
	base = out->length;
	if (whole->wide)
		return wb_units_append(out, whole->parts[0].data, whole->parts[0].length);
	if (whole->kind == CSS_WHOLE_FONT) {
		for (part = WHOLE_FONT_SAID; part < whole->count; part++) {
			if (!whole_is(&whole->parts[part], whole_font_absent[part])) {
				*known = 0;
				return 0;
			}
		}
		return whole_join_font(whole, out);
	}

	if (whole->kind == CSS_WHOLE_BORDER_IMAGE)
		return whole_join_border_image(whole, out);

	/* The layers of each (a value of one layer is that layer). */
	for (part = 0; part < CSS_WHOLE_MAX; part++)
		wb_units_init(&item[part]);
	wb_arena_init(&arena, 0);
	error = 0;
	for (part = 0; part < whole->count && error == 0 && whole->layers != 1U; part++) {
		if (whole->kind == CSS_WHOLE_BACKGROUND && part == WHOLE_COLOR)
			continue;
		error = whole_cut(&arena, &whole->parts[part], &layers[part]);
		if (error == 0 && layers[part].count != whole->layers)
			error = EINVAL;
	}

	/* Each layer, after a comma for the ones before. */
	for (index = 0; index < whole->layers && error == 0; index++) {
		for (part = 0; part < whole->count && error == 0; part++) {
			item[part].length = 0;
			single = whole->layers == 1U || (whole->kind == CSS_WHOLE_BACKGROUND && part == WHOLE_COLOR);
			if (single)
				error = wb_units_append(&item[part], whole->parts[part].data, whole->parts[part].length);
			else
				error = wb_units_append(&item[part], whole->parts[part].data + layers[part].starts[index],
				    layers[part].ends[index] - layers[part].starts[index]);
		}
		if (error == 0 && index != 0)
			error = whole_put(out, ", ");
		if (error != 0)
			break;
		if (whole->kind == CSS_WHOLE_TRANSITION) {
			error = whole_join_transition(item, out);
		} else if (whole->kind == CSS_WHOLE_POSITION) {
			/* Both parts, or the one word they both are when nothing is said. */
			error = whole_say(out, out->length, &item[0]);
			if (error == 0 && (!whole_is(&item[0], "initial") || !whole_is(&item[1], "initial"))) {
				error = whole_put(out, " ");
				if (error == 0)
					error = whole_say(out, out->length, &item[1]);
			}
		} else {
			error = whole_join_layer(whole, item, index + 1U == whole->layers, out);
		}
	}
	if (error == EINVAL) {
		*known = 0;
		out->length = base;
		error = 0;
	}
	for (part = 0; part < CSS_WHOLE_MAX; part++)
		wb_units_release(&item[part]);
	wb_arena_release(&arena);
	return error;
}

/*
 * Appends the value both parts of a background's or a mask's position make
 * together, and tells the smaller shorthand's name that takes it (NULL for
 * another shorthand).
 */
int
css_whole_position(
	const struct css_whole *whole,
	struct wb_units *out,
	const char **name)
{
	struct css_whole position;
	int known;
	int error;

	*name = NULL;
	if (whole->kind != CSS_WHOLE_BACKGROUND && whole->kind != CSS_WHOLE_MASK)
		return 0;
	*name = whole->kind == CSS_WHOLE_MASK ? "mask-position" : "background-position";

	/* The two parts alone are a position of as many layers (their texts stay the shorthand's). */
	memset(&position, 0, sizeof(position));
	position.kind = CSS_WHOLE_POSITION;
	position.count = 2U;
	position.layers = whole->layers;
	position.wide = whole->wide;
	position.parts[0] = whole->parts[WHOLE_X];
	position.parts[1] = whole->parts[WHOLE_Y];
	error = css_whole_join(&position, out, &known);
	if (error == 0 && !known)
		*name = NULL;
	return error;
}

/*
 * Writes the value of background-size or mask-size as other browsers do:
 * each layer's length alone with auto for its height, and auto twice once.
 * *handled is 0, with nothing written, for a CSS-wide keyword, a value made
 * at run time and one that is not a list of layers.
 */
int
css_whole_size(
	const struct vm_string *value,
	struct wb_units *out,
	int *handled)
{
	struct wb_arena arena;
	struct wb_units text;
	struct wb_units item;
	struct whole_layers layers;
	struct css_token *tokens;
	size_t count;
	size_t index;
	int error;

	/* The value's text, which must say it as it is. */
	*handled = 0;
	wb_units_init(&text);
	wb_units_init(&item);
	wb_arena_init(&arena, 0);
	error = vm_string_append_units(value, &text);
	if (error == 0)
		error = css_tokenize(&arena, text.data, text.length, &tokens, &count);
	for (index = 0; error == 0 && index < count; index++) {
		if (whole_word(&tokens[index], whole_wide) ||
		    (tokens[index].type == CSS_TOKEN_FUNCTION && whole_named(&tokens[index], whole_dynamic)))
			goto done;
	}
	if (error == 0)
		error = whole_cut(&arena, &text, &layers);
	if (error == EINVAL) {
		error = 0;
		goto done;
	}

	/* Each layer's size, after a comma but for the first. */
	for (index = 0; error == 0 && index < layers.count; index++) {
		item.length = 0;
		error = wb_units_append(&item, text.data + layers.starts[index], layers.ends[index] - layers.starts[index]);
		if (error == 0)
			error = whole_tidy_size(&item);
		if (error == 0 && index != 0)
			error = whole_put(out, ", ");
		if (error == 0)
			error = wb_units_append(out, item.data, item.length);
	}
	*handled = error == 0 && layers.count != 0;

done:
	wb_arena_release(&arena);
	wb_units_release(&item);
	wb_units_release(&text);
	return error;
}
