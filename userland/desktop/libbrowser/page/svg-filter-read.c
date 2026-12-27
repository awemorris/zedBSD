/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A <filter> element applied to a picture (svg-filter-read.h).  The filter's
 * children are the primitives, done in order: feGaussianBlur, feOffset,
 * feFlood, feMerge, feComposite, feColorMatrix, feDropShadow, feBlend and
 * feComponentTransfer; another primitive passes its input on.  Each takes its
 * inputs by name (in, in2) from the SourceGraphic, its alpha and the results
 * before it, works in linearRGB or sRGB as color-interpolation-filters says
 * (an attribute or a style attribute; a style sheet's is not read), and is
 * cut to its subregion when one is written.  Lengths are in user units, or
 * shares of the element's box (primitiveUnits="objectBoundingBox").
 * https://drafts.fxtf.org/filter-effects-1/
 */

#include "page/svg-filter-read.h"

#include "svg/svg-values.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The most results a filter may name; one with more is not applied. */
#define FILTER_RESULTS_MAX	32

/* The longest value of a color-interpolation-filters style declaration read. */
#define FILTER_STYLE_WORD	32

/* The primitives, in the order of their names in filter_kind_names. */
enum filter_kind {
	FILTER_BLUR,
	FILTER_OFFSET,
	FILTER_FLOOD,
	FILTER_MERGE,
	FILTER_COMPOSITE,
	FILTER_BLEND,
	FILTER_COLOR_MATRIX,
	FILTER_TRANSFER,
	FILTER_SHADOW,
	FILTER_OTHER
};

/* The types of feColorMatrix, in the order of their names in filter_matrix_names. */
enum filter_matrix_type {
	FILTER_MATRIX,
	FILTER_SATURATE,
	FILTER_HUE_ROTATE,
	FILTER_LUMINANCE_TO_ALPHA
};

/* What a primitive left: its name (NULL for none), its pixels and the space they are in. */
struct filter_result {
	const struct vm_string *name;
	struct svg_filter_image image;
	int linear;
};

/* A filter being applied: the request, the SourceGraphic, the results so far and the sizes of a length. */
struct filter_reader {
	const struct svg_filter_request *request;
	const struct svg_filter_image *source;
	struct filter_result results[FILTER_RESULTS_MAX];
	int count;
	/* Lengths in primitive units are shares of the box (1: userSpaceOnUse's user units). */
	int boxed;
	float unit_x;
	float unit_y;
};

static const char *const filter_kind_names[] = {
	"feGaussianBlur", "feOffset", "feFlood", "feMerge", "feComposite", "feBlend",
	"feColorMatrix", "feComponentTransfer", "feDropShadow"
};

static const char *const filter_matrix_names[] = {
	"matrix", "saturate", "hueRotate", "luminanceToAlpha"
};

static const struct vm_string *filter_attribute(const struct dom_element *element, const char *name);
static int filter_string_is(const struct vm_string *string, const char *word);
static int filter_string_folds_to(const struct vm_string *string, const char *word);
static int filter_word(const struct vm_string *value, const char *const *words, int count, int fallback);
static const char *filter_text(const struct dom_element *element, const char *name, struct wb_buffer *buffer);
static float filter_number(const struct dom_element *element, const char *name, float fallback);
static size_t filter_numbers(const struct dom_element *element, const char *name, float *values, size_t capacity);
static int filter_is_primitive(const struct dom_element *element);
static int filter_is_linear(const struct dom_element *element);
static int filter_style_interpolation(const struct dom_element *element, char *word, size_t capacity);
static int filter_is_space(char letter);
static int filter_input(struct filter_reader *reader, const struct vm_string *name, int linear, struct svg_filter_image *copy);
static int filter_result_named(const struct filter_reader *reader, const struct vm_string *name);
static void filter_shift(const struct filter_reader *reader, float dx, float dy, float *shift_x, float *shift_y);
static void filter_deviation(const struct filter_reader *reader, const struct dom_element *primitive, float fallback, float *sigma_x, float *sigma_y);
static int filter_subregion(const struct filter_reader *reader, const struct dom_element *primitive, int box[4]);
static float filter_coordinate(const struct filter_reader *reader, const struct dom_element *primitive, const char *name, int across, int extent, float fallback);
static void filter_flood_color(const struct filter_reader *reader, const struct dom_element *primitive, int linear, float color[4]);
static int filter_primitive(struct filter_reader *reader, const struct dom_element *primitive, int linear, struct svg_filter_image *out, int *out_linear);
static int filter_one(struct filter_reader *reader, const struct dom_element *primitive, int kind, int linear, struct svg_filter_image *image);
static int filter_merge(struct filter_reader *reader, const struct dom_element *primitive, int linear, struct svg_filter_image *out);
static int filter_two(struct filter_reader *reader, const struct dom_element *primitive, int kind, int linear, struct svg_filter_image *out);
static void filter_color_matrix(const struct dom_element *primitive, struct svg_filter_image *image);
static int filter_component_transfer(const struct dom_element *primitive, struct svg_filter_image *image);
static void filter_transfer_read(const struct dom_element *element, struct svg_filter_transfer *function);

/* Applies a <filter>'s primitives to a picture. */
int
page_svg_filter_apply(
	const struct svg_filter_request *request,
	struct svg_filter_image *picture)
{
	struct filter_reader *reader;
	const struct dom_node *child;
	const struct dom_element *primitive;
	const struct vm_string *units;
	struct filter_result *result;
	unsigned long size;
	int box[4];
	int linear;
	int out_linear;
	int cut;
	int given_up;
	int primitive_found;
	int boxed;
	int index;
	int error;

	/* The reader of the filter's primitives. */
	reader = calloc(1U, sizeof(*reader));
	if (reader == NULL)
		return ENOMEM;

	/* It reads the request's filter over the picture, in user units at first. */
	reader->request = request;
	reader->source = picture;
	reader->boxed = 0;
	reader->unit_x = 1.0f;
	reader->unit_y = 1.0f;

	/* Units of the box make a length of 1 its width or height. */
	units = filter_attribute(request->filter, "primitiveUnits");
	boxed = 0;
	if (units != NULL)
		boxed = filter_string_is(units, "objectBoundingBox");

	/* The box's width and height are the units then. */
	if (boxed) {
		reader->boxed = 1;
		reader->unit_x = request->box[2];
		reader->unit_y = request->box[3];
	}

	/* Each primitive in turn, its result kept under its name. */
	error = 0;
	given_up = 0;
	size = (unsigned long)picture->width * (unsigned long)picture->height;
	for (child = request->filter->node.first_child; child != NULL; child = child->next) {
		/* Only the primitives do anything. */
		if (child->type != DOM_ELEMENT)
			continue;

		/* A primitive is an element of the SVG namespace named fe... */
		primitive = (const struct dom_element *)child;
		primitive_found = filter_is_primitive(primitive);
		if (!primitive_found)
			continue;

		/* A filter past its share of results or pixels is not applied. */
		if (reader->count >= FILTER_RESULTS_MAX || size > request->pixels_max || *request->pixels > request->pixels_max - size) {
			given_up = 1;
			break;
		}
		*request->pixels += size;

		/* The primitive's result. */
		result = &reader->results[reader->count];
		linear = filter_is_linear(primitive);
		out_linear = linear;
		error = filter_primitive(reader, primitive, linear, &result->image, &out_linear);
		if (error == ENOBUFS) {
			/* A merge past the share of pixels: the filter is not applied. */
			error = 0;
			given_up = 1;
			break;
		}

		/* Any other failure ends the filter. */
		if (error != 0)
			break;

		/* Cut to its subregion and kept under its name. */
		cut = filter_subregion(reader, primitive, box);
		if (cut)
			svg_filter_crop(&result->image, box);

		/* Its space and its name. */
		result->linear = out_linear;
		result->name = filter_attribute(primitive, "result");
		reader->count++;
	}

	/* The last result is the filter's, in sRGB; none is transparent. */
	if (error == 0 && !given_up) {
		if (reader->count == 0) {
			memset(picture->pixels, 0, (size_t)size * 4U * sizeof(float));
		} else {
			/* A result in linear light goes back to sRGB. */
			result = &reader->results[reader->count - 1];
			if (result->linear)
				svg_filter_to_srgb(&result->image);

			/* It is the picture now. */
			memcpy(picture->pixels, result->image.pixels, (size_t)size * 4U * sizeof(float));
		}
	}

	/* The results go. */
	for (index = 0; index < reader->count; index++)
		svg_filter_image_free(&reader->results[index].image);

	/* The reader goes. */
	free(reader);

	/* Reports what failed. */
	if (error != 0)
		return error;

	/* Succeeded: the picture is the filter's result. */
	return 0;
}

/* The value of an attribute of an element that has no namespace (NULL for none). */
static const struct vm_string *
filter_attribute(
	const struct dom_element *element,
	const char *name)
{
	size_t index;
	int same;

	/* Attributes of no namespace are the ones named alone. */
	for (index = 0; index < element->attribute_count; index++) {
		if (element->attributes[index].ns != DOM_NS_NONE)
			continue;

		/* Its name against the one asked for. */
		same = filter_string_is(element->attributes[index].name, name);
		if (same)
			return element->attributes[index].value;
	}

	/* Succeeded: it has none. */
	return NULL;
}

/* Tells whether a string is a word. */
static int
filter_string_is(
	const struct vm_string *string,
	const char *word)
{
	size_t length;
	size_t index;
	uint16_t unit;

	/* A word of another length is another word. */
	length = strlen(word);
	if (string->length != length)
		return 0;

	/* Each code unit against the word's character. */
	for (index = 0; index < length; index++) {
		unit = vm_string_at(string, index);
		if (unit != (uint16_t)(unsigned char)word[index])
			return 0;
	}

	/* Succeeded: the same word. */
	return 1;
}

/* Tells whether a string is a word of lower case letters, without regard to the string's ASCII case. */
static int
filter_string_folds_to(
	const struct vm_string *string,
	const char *word)
{
	size_t length;
	size_t index;
	uint16_t unit;

	/* A word of another length is another word. */
	length = strlen(word);
	if (string->length != length)
		return 0;

	/* Each code unit, folded to lower case, against the word's character. */
	for (index = 0; index < length; index++) {
		unit = vm_string_at(string, index);
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit - 'A' + 'a');

		/* Another character is another word. */
		if (unit != (uint16_t)(unsigned char)word[index])
			return 0;
	}

	/* Succeeded: the same word. */
	return 1;
}

/* Which of the words a value is (its index), the fallback for none of them or no value. */
static int
filter_word(
	const struct vm_string *value,
	const char *const *words,
	int count,
	int fallback)
{
	int index;
	int same;

	/* No value takes the default. */
	if (value == NULL)
		return fallback;

	/* The first word it is. */
	for (index = 0; index < count; index++) {
		same = filter_string_is(value, words[index]);
		if (same)
			return index;
	}

	/* Succeeded: none of them. */
	return fallback;
}

/* An attribute's value as UTF-8 in the buffer (NULL for none). */
static const char *
filter_text(
	const struct dom_element *element,
	const char *name,
	struct wb_buffer *buffer)
{
	const struct vm_string *value;
	const char *text;
	int error;

	/* The attribute's value, converted. */
	value = filter_attribute(element, name);
	if (value == NULL)
		return NULL;

	/* The string's characters. */
	error = vm_string_to_utf8(value, buffer);
	if (error != 0)
		return NULL;

	/* The buffer's text. */
	text = wb_buffer_string(buffer);

	/* Succeeded: the text. */
	return text;
}

/* An attribute's number, or the fallback for none or one that is not a number. */
static float
filter_number(
	const struct dom_element *element,
	const char *name,
	float fallback)
{
	struct wb_buffer buffer;
	const char *text;
	float value;
	int error;

	/* The text read as a number. */
	value = fallback;
	wb_buffer_init(&buffer);
	text = filter_text(element, name, &buffer);
	if (text != NULL) {
		error = svg_parse_number(text, &value);
		if (error != 0)
			value = fallback;
	}

	/* The text goes. */
	wb_buffer_release(&buffer);

	/* Succeeded: the number. */
	return value;
}

/* An attribute's list of numbers (0 for none or a malformed one; the first capacity of a longer one). */
static size_t
filter_numbers(
	const struct dom_element *element,
	const char *name,
	float *values,
	size_t capacity)
{
	struct wb_buffer buffer;
	const char *text;
	size_t count;
	int error;

	/* The text read as a list. */
	count = 0U;
	wb_buffer_init(&buffer);
	text = filter_text(element, name, &buffer);
	if (text != NULL) {
		error = svg_parse_numbers(text, values, capacity, &count);
		if (error != 0 && error != ENOBUFS)
			count = 0U;
	}

	/* The text goes. */
	wb_buffer_release(&buffer);

	/* Succeeded: how many there are. */
	return count;
}

/* Tells whether a child of a <filter> is a primitive (not a part of one, such as a merge node or a light). */
static int
filter_is_primitive(
	const struct dom_element *element)
{
	static const char *const parts[] = {
		"feMergeNode", "feFuncR", "feFuncG", "feFuncB", "feFuncA", "feDistantLight", "fePointLight", "feSpotLight"
	};
	uint16_t first;
	uint16_t second;
	int part;

	/* An SVG element named fe... */
	if (element->ns != DOM_NS_SVG || element->local_name->length < 3U)
		return 0;

	/* The first two letters of its name. */
	first = vm_string_at(element->local_name, 0U);
	second = vm_string_at(element->local_name, 1U);
	if (first != 'f' || second != 'e')
		return 0;

	/* The parts of a primitive are not primitives. */
	part = filter_word(element->local_name, parts, (int)(sizeof(parts) / sizeof(parts[0])), -1);
	if (part >= 0)
		return 0;

	/* Succeeded: a primitive. */
	return 1;
}

/*
 * Tells whether a primitive works in linearRGB: color-interpolation-filters
 * of the element or the nearest ancestor that sets one (the style attribute
 * before the attribute), linearRGB when none does.
 */
static int
filter_is_linear(
	const struct dom_element *element)
{
	const struct dom_node *node;
	const struct dom_element *current;
	const struct vm_string *value;
	char word[FILTER_STYLE_WORD];
	int styled;
	int different;
	int same;

	/* The element, then its ancestors. */
	for (node = &element->node; node != NULL && node->type == DOM_ELEMENT; node = node->parent) {
		current = (const struct dom_element *)node;

		/* The style attribute's declaration wins: sRGB, another, or the parent's. */
		styled = filter_style_interpolation(current, word, sizeof(word));
		if (styled) {
			different = strcmp(word, "srgb");
			if (different == 0)
				return 0;

			/* Any other value but inherit is linearRGB. */
			different = strcmp(word, "inherit");
			if (different != 0)
				return 1;

			/* inherit asks the parent. */
			continue;
		}

		/* Else the attribute, read the same way. */
		value = filter_attribute(current, "color-interpolation-filters");
		if (value == NULL)
			continue;

		/* sRGB. */
		same = filter_string_folds_to(value, "srgb");
		if (same)
			return 0;

		/* Any other value but inherit is linearRGB. */
		same = filter_string_folds_to(value, "inherit");
		if (!same)
			return 1;
	}

	/* Succeeded: the default. */
	return 1;
}

/*
 * The value of color-interpolation-filters in an element's style attribute,
 * in lower case in word; 0 when there is none.  The last declaration counts.
 */
static int
filter_style_interpolation(
	const struct dom_element *element,
	char *word,
	size_t capacity)
{
	static const char property[] = "color-interpolation-filters";
	struct wb_buffer buffer;
	const char *text;
	const char *at;
	const char *end;
	const char *colon;
	const char *name_end;
	const char *value;
	size_t length;
	size_t index;
	size_t wanted;
	char letter;
	int found;
	int space;

	/* The attribute's text. */
	found = 0;
	wanted = sizeof(property) - 1U;
	wb_buffer_init(&buffer);
	text = filter_text(element, "style", &buffer);

	/* Each declaration, to the next semicolon. */
	for (at = text; at != NULL && *at != '\0'; at = end) {
		end = strchr(at, ';');
		if (end == NULL)
			end = at + strlen(at);

		/* Its colon, and the semicolon passed. */
		colon = memchr(at, ':', (size_t)(end - at));
		name_end = colon;
		if (*end == ';')
			end++;

		/* One with no colon declares nothing. */
		if (colon == NULL)
			continue;

		/* Its name, without the white space around it. */
		for (; at < colon; at++) {
			space = filter_is_space(*at);
			if (!space)
				break;
		}

		/* And after it. */
		for (; name_end > at; name_end--) {
			space = filter_is_space(name_end[-1]);
			if (!space)
				break;
		}

		/* Another property's declaration is passed over. */
		if ((size_t)(name_end - at) != wanted)
			continue;

		/* The name without regard to ASCII case. */
		for (index = 0U; index < wanted; index++) {
			letter = at[index];
			if (letter >= 'A' && letter <= 'Z')
				letter = (char)(letter - 'A' + 'a');

			/* Another letter is another property. */
			if (letter != property[index])
				break;
		}

		/* Another property's declaration. */
		if (index != wanted)
			continue;

		/* Its value's first word, after the white space. */
		for (value = colon + 1; *value != '\0'; value++) {
			space = filter_is_space(*value);
			if (!space)
				break;
		}

		/* The word in lower case, up to white space, an !important or the declaration's end. */
		for (length = 0U; length + 1U < capacity; length++) {
			letter = value[length];
			if (letter == '\0' || letter == ';' || letter == '!')
				break;

			/* The word ends at white space. */
			space = filter_is_space(letter);
			if (space)
				break;

			/* Kept in lower case. */
			if (letter >= 'A' && letter <= 'Z')
				letter = (char)(letter - 'A' + 'a');

			/* The character. */
			word[length] = letter;
		}

		/* The word ends here. */
		word[length] = '\0';
		found = 1;
	}

	/* The text goes. */
	wb_buffer_release(&buffer);

	/* Succeeded: whether it declares one. */
	return found;
}

/* Tells whether a character is CSS white space. */
static int
filter_is_space(
	char letter)
{
	/* A space, a tab or a line break. */
	if (letter == ' ' || letter == '\t' || letter == '\n' || letter == '\r' || letter == '\f')
		return 1;

	/* Succeeded: it is not. */
	return 0;
}

/*
 * A copy of the input a name says, in the space wanted: SourceGraphic,
 * SourceAlpha or a result's name; the last result (the SourceGraphic with
 * none) for no name or one that names nothing.
 */
static int
filter_input(
	struct filter_reader *reader,
	const struct vm_string *name,
	int linear,
	struct svg_filter_image *copy)
{
	const struct svg_filter_image *from;
	size_t size;
	size_t index;
	int from_linear;
	int alpha_only;
	int graphic;
	int alpha;
	int entry;
	int error;

	/* The default: the last result, or the source. */
	from = reader->source;
	from_linear = 0;
	alpha_only = 0;
	if (reader->count > 0) {
		from = &reader->results[reader->count - 1].image;
		from_linear = reader->results[reader->count - 1].linear;
	}

	/* The source and its alpha by their names, or the result of the name. */
	if (name != NULL) {
		graphic = filter_string_is(name, "SourceGraphic");
		alpha = filter_string_is(name, "SourceAlpha");
		entry = filter_result_named(reader, name);
		if (graphic || alpha) {
			from = reader->source;
			from_linear = 0;
			alpha_only = alpha;
		} else if (entry >= 0) {
			from = &reader->results[entry].image;
			from_linear = reader->results[entry].linear;
		}
	}

	/* The copy. */
	error = svg_filter_image_make(copy, reader->source->width, reader->source->height);
	if (error != 0)
		return error;

	/* Every pixel of it. */
	size = (size_t)copy->width * (size_t)copy->height;
	memcpy(copy->pixels, from->pixels, size * 4U * sizeof(float));

	/* SourceAlpha is the source's coverage alone, its colors black. */
	if (alpha_only) {
		for (index = 0U; index < size; index++) {
			copy->pixels[index * 4U] = 0.0f;
			copy->pixels[index * 4U + 1U] = 0.0f;
			copy->pixels[index * 4U + 2U] = 0.0f;
		}

		/* SourceAlpha has no colors to move between spaces. */
		return 0;
	}

	/* The colors into the space the primitive works in. */
	if (linear && !from_linear) {
		svg_filter_to_linear(copy);
	} else if (!linear && from_linear) {
		svg_filter_to_srgb(copy);
	}

	/* Succeeded: the input. */
	return 0;
}

/* Which result has a name, the latest first; -1 for none. */
static int
filter_result_named(
	const struct filter_reader *reader,
	const struct vm_string *name)
{
	const struct vm_string *named;
	size_t at;
	int entry;

	/* Each result from the last one back. */
	for (entry = reader->count - 1; entry >= 0; entry--) {
		named = reader->results[entry].name;
		if (named == NULL || named->length != name->length)
			continue;

		/* The names are compared unit by unit. */
		for (at = 0U; at < name->length; at++) {
			if (vm_string_at(named, at) != vm_string_at(name, at))
				break;
		}

		/* Every unit the same. */
		if (at == name->length)
			return entry;
	}

	/* Succeeded: no result has it. */
	return -1;
}

/* An offset in primitive units, in the picture's pixels. */
static void
filter_shift(
	const struct filter_reader *reader,
	float dx,
	float dy,
	float *shift_x,
	float *shift_y)
{
	const float *matrix;

	/* The linear part of the matrix, the offset's translation left out. */
	matrix = reader->request->matrix;
	dx *= reader->unit_x;
	dy *= reader->unit_y;
	*shift_x = matrix[0] * dx + matrix[2] * dy;
	*shift_y = matrix[1] * dx + matrix[3] * dy;
}

/* A primitive's stdDeviation (one number, or one for each axis) in pixels; none that is negative. */
static void
filter_deviation(
	const struct filter_reader *reader,
	const struct dom_element *primitive,
	float fallback,
	float *sigma_x,
	float *sigma_y)
{
	const float *matrix;
	float values[2];
	size_t count;

	/* The one or two numbers, one standing for both. */
	count = filter_numbers(primitive, "stdDeviation", values, 2U);
	if (count == 0U) {
		values[0] = fallback;
		values[1] = fallback;
	} else if (count == 1U) {
		values[1] = values[0];
	}

	/* A negative deviation turns the blur off. */
	if (values[0] < 0.0f || values[1] < 0.0f) {
		values[0] = 0.0f;
		values[1] = 0.0f;
	}

	/* Scaled by the length of the matrix's axes. */
	matrix = reader->request->matrix;
	*sigma_x = values[0] * reader->unit_x * hypotf(matrix[0], matrix[1]);
	*sigma_y = values[1] * reader->unit_y * hypotf(matrix[2], matrix[3]);
}

/*
 * The pixels of a primitive's subregion (left, top, right, bottom), from the
 * x, y, width and height written on it, the filter region's for the others;
 * 0 when none is written (the whole picture).
 */
static int
filter_subregion(
	const struct filter_reader *reader,
	const struct dom_element *primitive,
	int box[4])
{
	const struct vm_string *written_x;
	const struct vm_string *written_y;
	const struct vm_string *written_width;
	const struct vm_string *written_height;
	const float *matrix;
	const float *region;
	float x;
	float y;
	float width;
	float height;
	float corner_x;
	float corner_y;
	float low_x;
	float low_y;
	float high_x;
	float high_y;
	float mapped_x;
	float mapped_y;
	int corner;

	/* A primitive with none of the four takes the region. */
	written_x = filter_attribute(primitive, "x");
	written_y = filter_attribute(primitive, "y");
	written_width = filter_attribute(primitive, "width");
	written_height = filter_attribute(primitive, "height");
	if (written_x == NULL && written_y == NULL && written_width == NULL && written_height == NULL)
		return 0;

	/* The four, the region's for those not written. */
	region = reader->request->region;
	x = filter_coordinate(reader, primitive, "x", 1, 0, region[0]);
	y = filter_coordinate(reader, primitive, "y", 0, 0, region[1]);
	width = filter_coordinate(reader, primitive, "width", 1, 1, region[2]);
	height = filter_coordinate(reader, primitive, "height", 0, 1, region[3]);

	/* An empty one keeps nothing. */
	box[0] = 0;
	box[1] = 0;
	box[2] = 0;
	box[3] = 0;
	if (!(width > 0.0f) || !(height > 0.0f))
		return 1;

	/* Each corner into pixels, kept at the extremes. */
	matrix = reader->request->matrix;
	low_x = INFINITY;
	low_y = INFINITY;
	high_x = -INFINITY;
	high_y = -INFINITY;
	for (corner = 0; corner < 4; corner++) {
		corner_x = x;
		if ((corner & 1) != 0)
			corner_x += width;

		/* Its y. */
		corner_y = y;
		if ((corner & 2) != 0)
			corner_y += height;

		/* The corner in pixels, kept at the extremes. */
		mapped_x = matrix[0] * corner_x + matrix[2] * corner_y + matrix[4];
		mapped_y = matrix[1] * corner_x + matrix[3] * corner_y + matrix[5];

		low_x = fminf(low_x, mapped_x);
		low_y = fminf(low_y, mapped_y);
		high_x = fmaxf(high_x, mapped_x);
		high_y = fmaxf(high_y, mapped_y);
	}

	/* A subregion too far off to count in pixels is not applied. */
	if (!(high_x - low_x < 1e7f) || !(high_y - low_y < 1e7f) || !(fabsf(low_x) < 1e7f) || !(fabsf(low_y) < 1e7f))
		return 0;

	/* The pixels they span. */
	box[0] = (int)floorf(low_x + 0.001f);
	box[1] = (int)floorf(low_y + 0.001f);
	box[2] = (int)ceilf(high_x - 0.001f);
	box[3] = (int)ceilf(high_y - 0.001f);

	/* Succeeded: the subregion. */
	return 1;
}

/*
 * One of a subregion's x, y, width or height in user units: a share of the
 * box under boxed units, a length of the viewport else; the fallback for none
 * or one that is not a length.
 */
static float
filter_coordinate(
	const struct filter_reader *reader,
	const struct dom_element *primitive,
	const char *name,
	int across,
	int extent,
	float fallback)
{
	const struct svg_filter_request *request;
	struct wb_buffer buffer;
	struct svg_length length;
	struct svg_context context;
	enum svg_axis axis;
	const char *text;
	float value;
	float share;
	float origin;
	float size;
	int error;

	/* The attribute's length. */
	request = reader->request;
	value = fallback;
	wb_buffer_init(&buffer);
	text = filter_text(primitive, name, &buffer);
	error = EINVAL;
	if (text != NULL)
		error = svg_parse_length(text, &length);

	/* The text goes. */
	wb_buffer_release(&buffer);
	if (error != 0)
		return value;

	/* The box's side and corner the value is measured by. */
	axis = SVG_AXIS_Y;
	origin = request->box[1];
	size = request->box[3];
	if (across) {
		axis = SVG_AXIS_X;
		origin = request->box[0];
		size = request->box[2];
	}

	/* A share of the box, or a length of the viewport. */
	if (reader->boxed) {
		share = length.value;
		if (length.unit == SVG_UNIT_PERCENT)
			share /= 100.0f;

		/* That share of the box's side. */
		value = share * size;

		/* A position is measured from the box's corner, a size is not. */
		if (!extent)
			value += origin;
	} else {
		context.viewport_width = request->view_width;
		context.viewport_height = request->view_height;
		context.font_size = 16.0f;
		context.root_font_size = 16.0f;
		value = svg_length_resolve(&length, axis, &context);
	}

	/* Succeeded: the coordinate. */
	return value;
}

/* A primitive's flood color and opacity as straight r, g, b, a, in linearRGB when asked. */
static void
filter_flood_color(
	const struct filter_reader *reader,
	const struct dom_element *primitive,
	int linear,
	float color[4])
{
	uint32_t argb;
	float opacity;
	int channel;

	/* The color and opacity of the primitive's style. */
	argb = 0xff000000U;
	opacity = 1.0f;
	reader->request->flood(reader->request->context, primitive, &argb, &opacity);
	color[0] = (float)((argb >> 16) & 0xffU) / 255.0f;
	color[1] = (float)((argb >> 8) & 0xffU) / 255.0f;
	color[2] = (float)(argb & 0xffU) / 255.0f;
	color[3] = (float)(argb >> 24) / 255.0f * opacity;

	/* The color in the space the primitive works in. */
	if (linear) {
		for (channel = 0; channel < 3; channel++)
			color[channel] = svg_filter_linear_of(color[channel]);
	}
}

/*
 * Makes a primitive's result (the whole picture's size) into out; out_linear
 * is the space it is in (sRGB for a flood, which is given in it).
 */
static int
filter_primitive(
	struct filter_reader *reader,
	const struct dom_element *primitive,
	int linear,
	struct svg_filter_image *out,
	int *out_linear)
{
	struct svg_filter_image input;
	const struct vm_string *named;
	float color[4];
	float shift_x;
	float shift_y;
	int whole[4];
	int kind;
	int error;

	/* Which primitive it is. */
	kind = filter_word(primitive->local_name, filter_kind_names, FILTER_OTHER, FILTER_OTHER);

	/* A flood takes no input and is in sRGB as given. */
	if (kind == FILTER_FLOOD) {
		error = svg_filter_image_make(out, reader->source->width, reader->source->height);
		if (error != 0)
			return error;

		/* The whole picture in the color. */
		filter_flood_color(reader, primitive, 0, color);
		whole[0] = 0;
		whole[1] = 0;
		whole[2] = out->width;
		whole[3] = out->height;
		svg_filter_flood(out, color, whole);
		*out_linear = 0;
		return 0;
	}

	/* feMerge takes the inputs of its nodes. */
	if (kind == FILTER_MERGE) {
		error = filter_merge(reader, primitive, linear, out);
		return error;
	}

	/* feComposite and feBlend take two inputs. */
	if (kind == FILTER_COMPOSITE || kind == FILTER_BLEND) {
		error = filter_two(reader, primitive, kind, linear, out);
		return error;
	}

	/* The rest change their one input, which becomes the result. */
	named = filter_attribute(primitive, "in");
	error = filter_input(reader, named, linear, &input);
	if (error != 0)
		return error;

	/* feOffset moves it onto a picture of its own. */
	if (kind == FILTER_OFFSET) {
		error = svg_filter_image_make(out, input.width, input.height);
		if (error == 0) {
			shift_x = filter_number(primitive, "dx", 0.0f);
			shift_y = filter_number(primitive, "dy", 0.0f);
			filter_shift(reader, shift_x, shift_y, &shift_x, &shift_y);
			svg_filter_offset(&input, shift_x, shift_y, out);
		}

		/* The input goes. */
		svg_filter_image_free(&input);
		return error;
	}

	/* The others work in place. */
	error = filter_one(reader, primitive, kind, linear, &input);
	if (error != 0) {
		svg_filter_image_free(&input);
		return error;
	}

	/* Succeeded: the changed input is the result. */
	*out = input;
	return 0;
}

/* Changes a primitive's one input in place; an unknown primitive leaves it as it is. */
static int
filter_one(
	struct filter_reader *reader,
	const struct dom_element *primitive,
	int kind,
	int linear,
	struct svg_filter_image *image)
{
	float color[4];
	float sigma_x;
	float sigma_y;
	float shift_x;
	float shift_y;
	int error;

	/* What each primitive does. */
	error = 0;
	switch (kind) {
	case FILTER_BLUR:
		filter_deviation(reader, primitive, 0.0f, &sigma_x, &sigma_y);
		error = svg_filter_blur(image, sigma_x, sigma_y);
		break;
	case FILTER_SHADOW:
		filter_deviation(reader, primitive, 2.0f, &sigma_x, &sigma_y);
		shift_x = filter_number(primitive, "dx", 2.0f);
		shift_y = filter_number(primitive, "dy", 2.0f);
		filter_shift(reader, shift_x, shift_y, &shift_x, &shift_y);
		filter_flood_color(reader, primitive, linear, color);
		error = svg_filter_shadow(image, color, sigma_x, sigma_y, shift_x, shift_y);
		break;
	case FILTER_COLOR_MATRIX:
		filter_color_matrix(primitive, image);
		break;
	case FILTER_TRANSFER:
		error = filter_component_transfer(primitive, image);
		break;
	default:
		break;
	}

	/* Reports what failed. */
	if (error != 0)
		return error;

	/* Succeeded: the input is changed. */
	return 0;
}

/* feMerge: the inputs of its merge nodes, each over the ones before; ENOBUFS when they are past the share of pixels. */
static int
filter_merge(
	struct filter_reader *reader,
	const struct dom_element *primitive,
	int linear,
	struct svg_filter_image *out)
{
	const struct dom_node *child;
	const struct dom_element *node;
	const struct vm_string *named;
	struct svg_filter_image input;
	unsigned long size;
	int same;
	int error;

	/* A transparent picture to merge onto. */
	error = svg_filter_image_make(out, reader->source->width, reader->source->height);
	if (error != 0)
		return error;

	/* Each feMergeNode's input, over the ones before. */
	size = (unsigned long)out->width * (unsigned long)out->height;
	for (child = primitive->node.first_child; child != NULL; child = child->next) {
		if (child->type != DOM_ELEMENT)
			continue;

		/* Only the merge nodes. */
		node = (const struct dom_element *)child;
		same = filter_string_is(node->local_name, "feMergeNode");
		if (!same)
			continue;

		/* Each node is another picture's work, counted as one. */
		if (*reader->request->pixels > reader->request->pixels_max - size) {
			svg_filter_image_free(out);
			return ENOBUFS;
		}
		*reader->request->pixels += size;

		/* The node's input. */
		named = filter_attribute(node, "in");
		error = filter_input(reader, named, linear, &input);
		if (error != 0) {
			svg_filter_image_free(out);
			return error;
		}

		/* Over the ones before. */
		svg_filter_over(out, &input);
		svg_filter_image_free(&input);
	}

	/* Succeeded: the merged picture. */
	return 0;
}

/* feComposite and feBlend: in put together with in2. */
static int
filter_two(
	struct filter_reader *reader,
	const struct dom_element *primitive,
	int kind,
	int linear,
	struct svg_filter_image *out)
{
	/* The operators and modes, in the order of their enums. */
	static const char *const operators[] = { "over", "in", "out", "atop", "xor", "lighter", "arithmetic" };
	static const char *const modes[] = { "normal", "multiply", "screen", "darken", "lighten" };
	struct svg_filter_image first;
	struct svg_filter_image second;
	const struct vm_string *named;
	int operation;
	int mode;
	float k[4];
	int error;

	/* The two inputs and a picture for the result. */
	named = filter_attribute(primitive, "in");
	error = filter_input(reader, named, linear, &first);
	if (error != 0)
		return error;

	/* The second input. */
	named = filter_attribute(primitive, "in2");
	error = filter_input(reader, named, linear, &second);
	if (error != 0) {
		svg_filter_image_free(&first);
		return error;
	}

	/* The picture they make. */
	error = svg_filter_image_make(out, first.width, first.height);
	if (error != 0) {
		svg_filter_image_free(&first);
		svg_filter_image_free(&second);
		return error;
	}

	/* The operator or the mode, "over" and "normal" for one not known. */
	if (kind == FILTER_COMPOSITE) {
		named = filter_attribute(primitive, "operator");
		operation = filter_word(named, operators, (int)(sizeof(operators) / sizeof(operators[0])), SVG_FILTER_OVER);
		k[0] = filter_number(primitive, "k1", 0.0f);
		k[1] = filter_number(primitive, "k2", 0.0f);
		k[2] = filter_number(primitive, "k3", 0.0f);
		k[3] = filter_number(primitive, "k4", 0.0f);
		svg_filter_composite(&first, &second, (enum svg_filter_composite_kind)operation, k, out);
	} else {
		named = filter_attribute(primitive, "mode");
		mode = filter_word(named, modes, (int)(sizeof(modes) / sizeof(modes[0])), SVG_FILTER_NORMAL);
		svg_filter_blend(&first, &second, (enum svg_filter_blend_kind)mode, out);
	}

	/* The inputs go. */
	svg_filter_image_free(&first);
	svg_filter_image_free(&second);

	/* Succeeded: the two together. */
	return 0;
}

/* feColorMatrix: matrix, saturate, hueRotate or luminanceToAlpha. */
static void
filter_color_matrix(
	const struct dom_element *primitive,
	struct svg_filter_image *image)
{
	struct css_filter function;
	const struct vm_string *named;
	float values[20];
	float rows[4][5];
	size_t count;
	int type;
	int row;
	int column;

	/* The type, matrix by default. */
	named = filter_attribute(primitive, "type");
	type = filter_word(named, filter_matrix_names, (int)(sizeof(filter_matrix_names) / sizeof(filter_matrix_names[0])), FILTER_MATRIX);

	/* saturate and hueRotate are the CSS functions', of one number (an angle in degrees). */
	memset(&function, 0, sizeof(function));
	if (type == FILTER_SATURATE || type == FILTER_HUE_ROTATE) {
		function.kind = CSS_FILTER_HUE_ROTATE;
		function.amount = filter_number(primitive, "values", 0.0f);
		if (type == FILTER_SATURATE) {
			function.kind = CSS_FILTER_SATURATE;
			function.amount = filter_number(primitive, "values", 1.0f);
		}

		/* Applied as the CSS function. */
		svg_filter_function(image, &function);
		return;
	}

	/* The identity, the luminance into the alpha, or the twenty numbers. */
	memset(rows, 0, sizeof(rows));
	if (type == FILTER_LUMINANCE_TO_ALPHA) {
		rows[3][0] = 0.2125f;
		rows[3][1] = 0.7154f;
		rows[3][2] = 0.0721f;
	} else {
		for (row = 0; row < 4; row++)
			rows[row][row] = 1.0f;

		/* Twenty numbers replace the identity; another count leaves it. */
		count = filter_numbers(primitive, "values", values, 20U);
		if (count == 20U) {
			for (row = 0; row < 4; row++) {
				for (column = 0; column < 5; column++)
					rows[row][column] = values[5 * row + column];
			}
		}
	}

	/* The matrix on every pixel. */
	svg_filter_matrix(image, rows);
}

/* feComponentTransfer: each channel's function from its feFunc child (the last one's), the identity with none. */
static int
filter_component_transfer(
	const struct dom_element *primitive,
	struct svg_filter_image *image)
{
	static const char *const names[4] = { "feFuncR", "feFuncG", "feFuncB", "feFuncA" };
	struct svg_filter_transfer *functions;
	const struct dom_node *child;
	const struct dom_element *element;
	int channel;

	/* The four identities. */
	functions = calloc(4U, sizeof(*functions));
	if (functions == NULL)
		return ENOMEM;

	/* The last feFunc of each channel is its function. */
	for (child = primitive->node.first_child; child != NULL; child = child->next) {
		if (child->type != DOM_ELEMENT)
			continue;

		/* A feFunc child for a channel. */
		element = (const struct dom_element *)child;
		channel = filter_word(element->local_name, names, 4, -1);
		if (channel >= 0)
			filter_transfer_read(element, &functions[channel]);
	}

	/* The four functions on every pixel. */
	svg_filter_transfer_channels(image, functions);
	free(functions);

	/* Succeeded: the channels are mapped. */
	return 0;
}

/* Reads one channel's transfer function. */
static void
filter_transfer_read(
	const struct dom_element *element,
	struct svg_filter_transfer *function)
{
	/* The types, in the order of their enum. */
	static const char *const types[] = { "identity", "table", "discrete", "linear", "gamma" };
	const struct vm_string *named;

	/* The type by name, the identity for one not known. */
	named = filter_attribute(element, "type");
	function->kind = (enum svg_filter_transfer_kind)filter_word(named, types, (int)(sizeof(types) / sizeof(types[0])), SVG_FILTER_IDENTITY);

	/* Its numbers, each with its default. */
	function->count = (int)filter_numbers(element, "tableValues", function->values, SVG_FILTER_TABLE_MAX);
	function->slope = filter_number(element, "slope", 1.0f);
	function->intercept = filter_number(element, "intercept", 0.0f);
	function->amplitude = filter_number(element, "amplitude", 1.0f);
	function->exponent = filter_number(element, "exponent", 1.0f);
	function->offset = filter_number(element, "offset", 0.0f);
}
