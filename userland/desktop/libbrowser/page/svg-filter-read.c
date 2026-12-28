/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A <filter> element applied to a picture (svg-filter-read.h).  The filter's
 * children are the primitives, read in order into a program's steps
 * (svg-filter-program.h), which is then run on the picture: feGaussianBlur, feOffset,
 * feFlood, feMerge, feComposite, feColorMatrix, feDropShadow, feBlend and
 * feComponentTransfer; another primitive passes its input on.  Each takes its
 * inputs by name (in, in2) from the SourceGraphic, its alpha and the results
 * before it, works in linearRGB or sRGB as color-interpolation-filters says
 * (an attribute or a style attribute; a style sheet's is not read), and is
 * cut to its subregion when one is written.  Lengths are in user units, or
 * shares of the element's box (primitiveUnits="objectBoundingBox").
 * https://drafts.fxtf.org/filter-effects-1/
 *
 * page_svg_filter_lookup() makes the program of the <filter> an HTML box's
 * filter: url() names, for the display list (paint/list.c).
 */

#include "page/svg-filter-read.h"

#include "bind/internal.h"
#include "page/page.h"
#include "svg/svg-values.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The most results a filter may name; one with more is not applied. */
#define FILTER_RESULTS_MAX	32

/* The longest value of a color-interpolation-filters style declaration read. */
#define FILTER_STYLE_WORD	32

/* The deepest a <filter> named by an HTML box may stand, its ancestors styled from the document's element down. */
#define FILTER_ANCESTORS_MAX	256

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

/* What a primitive left: its name (NULL for none) and the step that made it. */
struct filter_result {
	const struct vm_string *name;
	int step;
};

/* A filter being read: the request, the results so far, the sizes of a length and the program's steps and table values. */
struct filter_reader {
	const struct svg_filter_request *request;
	struct filter_result results[FILTER_RESULTS_MAX];
	int count;
	/* Lengths in primitive units are shares of the box (1: userSpaceOnUse's user units). */
	int boxed;
	float unit_x;
	float unit_y;
	/* The steps and the table values so far, and how many there are of each. */
	struct wb_buffer steps;
	struct wb_buffer values;
	int step_count;
	int value_count;
	/* How far the steps so far read from a pixel, along x and along y. */
	float reach[2];
	/* Nonzero when the filter asks for more steps than a program has. */
	int too_long;
};

/* The styles of the <filter> a box's url() names: the engine (NULL when the filter's document has none), the filter's own style and two to work in. */
struct filter_box_styles {
	struct css_engine *css;
	struct css_style filter;
	struct css_style scratch[2];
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
static int filter_input(const struct filter_reader *reader, const struct vm_string *name);
static int filter_result_named(const struct filter_reader *reader, const struct vm_string *name);
static void filter_shift(const struct filter_reader *reader, float dx, float dy, float *shift_x, float *shift_y);
static void filter_deviation(const struct filter_reader *reader, const struct dom_element *primitive, float fallback, float *sigma_x, float *sigma_y);
static void filter_span(const struct filter_reader *reader, float x, float y, float width, float height, float low[2], float high[2]);
static int filter_subregion(const struct filter_reader *reader, const struct dom_element *primitive, int box[4]);
static float filter_coordinate(const struct filter_reader *reader, const struct dom_element *primitive, const char *name, int across, int extent, float fallback);
static void filter_flood_color(const struct filter_reader *reader, const struct dom_element *primitive, int linear, float color[4]);
static int filter_step_add(struct filter_reader *reader, const struct svg_filter_step *step);
static int filter_primitive(struct filter_reader *reader, const struct dom_element *primitive, int linear, struct svg_filter_step *step);
static int filter_one(struct filter_reader *reader, const struct dom_element *primitive, int kind, int linear, struct svg_filter_step *step);
static int filter_merge(struct filter_reader *reader, const struct dom_element *primitive, int linear, struct svg_filter_step *step);
static void filter_two(const struct filter_reader *reader, const struct dom_element *primitive, int kind, int linear, struct svg_filter_step *step);
static void filter_color_matrix(const struct dom_element *primitive, struct svg_filter_step *step);
static int filter_component_transfer(struct filter_reader *reader, const struct dom_element *primitive, struct svg_filter_step *step);
static int filter_transfer_read(struct filter_reader *reader, const struct dom_element *element, struct svg_filter_step_transfer *function);
static const struct dom_element *filter_box_target(const struct dom_element *element, const struct vm_string *url);
static struct css_engine *filter_box_engine(struct page *page, const struct dom_element *filter);
static int filter_box_style(struct filter_box_styles *styles, const struct dom_element *filter, int *hidden);
static void filter_box_flood(void *context, const struct dom_element *primitive, uint32_t *color, float *opacity);

/* Applies a <filter>'s primitives to a picture. */
int
page_svg_filter_apply(
	const struct svg_filter_request *request,
	struct svg_filter_image *picture)
{
	struct svg_filter_program *program;
	unsigned long size;
	int given_up;
	int index;
	int error;

	/* The primitives, made ready to run. */
	error = page_svg_filter_compile(request, &program);
	if (error != 0)
		return error;

	/* Each step makes a picture: a filter past its share of results or pixels is not applied. */
	size = (unsigned long)picture->width * (unsigned long)picture->height;
	given_up = program->refused;
	for (index = 0; index < program->step_count; index++) {
		if (size > request->pixels_max || *request->pixels > request->pixels_max - size) {
			given_up = 1;
			break;
		}
		*request->pixels += size;
	}

	/* The program on the picture, its lengths from the picture's corner. */
	if (!given_up)
		error = svg_filter_program_run(program, picture, 0, 0);
	free(program);

	/* Reports what failed. */
	if (error != 0)
		return error;

	/* Succeeded: the picture is the filter's result. */
	return 0;
}

/* Reads a <filter>'s primitives into the steps of a program. */
int
page_svg_filter_compile(
	const struct svg_filter_request *request,
	struct svg_filter_program **program)
{
	struct filter_reader *reader;
	struct svg_filter_program header;
	struct svg_filter_step step;
	const struct dom_node *child;
	const struct dom_element *primitive;
	const struct vm_string *units;
	struct filter_result *result;
	float low[2];
	float high[2];
	int linear;
	int primitive_found;
	int boxed;
	int side;
	int error;

	/* The reader of the filter's primitives. */
	*program = NULL;
	reader = calloc(1U, sizeof(*reader));
	if (reader == NULL)
		return ENOMEM;

	/* It reads the request's filter, in user units at first. */
	reader->request = request;
	reader->boxed = 0;
	reader->unit_x = 1.0f;
	reader->unit_y = 1.0f;
	wb_buffer_init(&reader->steps);
	wb_buffer_init(&reader->values);
	memset(&header, 0, sizeof(header));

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
	for (child = request->filter->node.first_child; child != NULL; child = child->next) {
		/* Only the primitives do anything. */
		if (child->type != DOM_ELEMENT)
			continue;

		/* A primitive is an element of the SVG namespace named fe... */
		primitive = (const struct dom_element *)child;
		primitive_found = filter_is_primitive(primitive);
		if (!primitive_found)
			continue;

		/* A filter past its share of results is not applied. */
		if (reader->count >= FILTER_RESULTS_MAX) {
			header.refused = 1;
			break;
		}

		/* The primitive's steps, the last one cut to its subregion. */
		linear = filter_is_linear(primitive);
		error = filter_primitive(reader, primitive, linear, &step);
		if (error != 0)
			break;
		step.cropped = filter_subregion(reader, primitive, step.box);
		error = filter_step_add(reader, &step);
		if (error != 0)
			break;

		/* Its result under its name. */
		result = &reader->results[reader->count];
		result->name = filter_attribute(primitive, "result");
		result->step = reader->step_count - 1;
		reader->count++;
	}

	/* A filter of too many steps (a merge of very many nodes) is not applied either. */
	if (reader->too_long)
		header.refused = 1;

	/* The filter region in pixels, and how far the steps read. */
	filter_span(reader, request->region[0], request->region[1], request->region[2], request->region[3], low, high);
	header.region[0] = low[0];
	header.region[1] = low[1];
	header.region[2] = high[0] - low[0];
	header.region[3] = high[1] - low[1];
	for (side = 0; side < 4; side++)
		header.reach[side] = reader->reach[side & 1];
	header.scale[0] = 1.0f;
	header.scale[1] = 1.0f;

	/* The program's block. */
	header.step_count = reader->step_count;
	header.value_count = reader->value_count;
	if (error == 0) {
		*program = svg_filter_program_make(&header, (const struct svg_filter_step *)reader->steps.data,
		    (const float *)reader->values.data);
		if (*program == NULL)
			error = ENOMEM;
	}

	/* The reader goes. */
	wb_buffer_release(&reader->steps);
	wb_buffer_release(&reader->values);
	free(reader);

	/* Reports what failed. */
	if (error != 0)
		return error;

	/* Succeeded: the program. */
	return 0;
}

/*
 * The program of the <filter> a box's filter: url() names (layout_filter_lookup,
 * layout/layout.h; context is the struct page).  The box is its border box's
 * reference box and view its border box's size, both in layout pixels before
 * the scales it is painted under; the program's lengths are in pixels of the
 * painting, scaled by scale_x and scale_y, from the border box's top left.
 * NULL (a box drawn as if the url were not there) for a url that names no
 * <filter> that is shown and has a primitive and a region.  The caller gives
 * the program back with free().  Returns 0 or ENOMEM.
 */
int
page_svg_filter_lookup(
	void *context,
	const struct dom_element *element,
	const struct vm_string *url,
	const float box[4],
	const float view[2],
	float zoom,
	float scale_x,
	float scale_y,
	struct svg_filter_program **program)
{
	struct svg_filter_request request;
	struct svg_filter_program *compiled;
	struct filter_box_styles *styles;
	const struct dom_element *filter;
	float font_size;
	float zoom_eff;
	int hidden;
	int index;
	int error;

	/* The <filter> of that id in the element's document. */
	*program = NULL;
	filter = filter_box_target(element, url);
	if (filter == NULL)
		return 0;

	/* Its document's style engine, and room for its styles. */
	styles = calloc(1U, sizeof(*styles));
	if (styles == NULL)
		return ENOMEM;
	styles->css = filter_box_engine(context, filter);

	/* A <filter> under display: none, or with it itself, filters nothing; its em is of its own font size. */
	font_size = 16.0f;
	hidden = 0;
	if (styles->css != NULL) {
		error = filter_box_style(styles, filter, &hidden);
		if (error == ENOMEM) {
			free(styles);
			return ENOMEM;
		}
		if (error != 0) {
			styles->css = NULL;
		} else {
			zoom_eff = styles->filter.zoom_eff > 0.0f ? styles->filter.zoom_eff : 1.0f;
			if (styles->filter.font_size > 0.0f)
				font_size = styles->filter.font_size / zoom_eff;
		}
	}
	if (hidden) {
		free(styles);
		return 0;
	}

	/* The box's user units are CSS pixels, zoomed; the picture's pixels are those scaled. */
	if (!(zoom > 0.0f))
		zoom = 1.0f;
	memset(&request, 0, sizeof(request));
	request.filter = filter;
	request.matrix[0] = zoom * scale_x;
	request.matrix[3] = zoom * scale_y;
	for (index = 0; index < 4; index++)
		request.box[index] = box[index] / zoom;
	request.view_width = view[0] / zoom;
	request.view_height = view[1] / zoom;
	request.flood = filter_box_flood;
	request.context = styles;
	page_svg_filter_region(filter, request.box, font_size, request.view_width, request.view_height, request.region);

	/* An empty region leaves the box as it is (so does a filter with no primitive, below). */
	if (!(request.region[2] > 0.0f) || !(request.region[3] > 0.0f)) {
		free(styles);
		return 0;
	}

	/* The primitives, made ready to run. */
	error = page_svg_filter_compile(&request, &compiled);
	free(styles);
	if (error != 0)
		return error;

	/* One that is not applied, or has no primitive, leaves the box as it is. */
	if (compiled->refused || compiled->step_count == 0) {
		free(compiled);
		return 0;
	}

	/* The region cuts every step, the picture it is run on being larger. */
	svg_filter_program_cut_region(compiled);

	/* Succeeded: the program. */
	*program = compiled;
	return 0;
}

/* The <filter> a url() names, seen from an element: the first element of its id in the element's tree (NULL for none). */
static const struct dom_element *
filter_box_target(
	const struct dom_element *element,
	const struct vm_string *url)
{
	char reference[SVG_REF_MAX];
	const struct dom_node *top;
	const struct dom_element *filter;
	struct dom_element *found;
	int is_filter;
	int missing;

	/* The id the url's fragment names. */
	svg_ref_from_atom(reference, element->node.document, url);

	/* The tree the element is in. */
	top = &element->node;
	while (top->parent != NULL)
		top = top->parent;

	/* The document's table of ids answers for the document's own tree. */
	missing = 1;
	if (top == &element->node.document->node)
		missing = dom_document_first_id(element->node.document, reference, &found);
	if (missing)
		filter = svg_find_id(top, reference, 0);
	else
		filter = found;

	/* Only an SVG <filter> is one. */
	if (filter == NULL || filter->ns != DOM_NS_SVG)
		return NULL;
	is_filter = filter_string_is(filter->local_name, "filter");
	if (!is_filter)
		return NULL;

	/* Succeeded: the <filter>. */
	return filter;
}

/* The style engine of the document a <filter> is in (NULL for none). */
static struct css_engine *
filter_box_engine(
	struct page *page,
	const struct dom_element *filter)
{
	struct css_engine *css;

	/* The page's own document is styled by the page's engine, another's by its window's. */
	css = NULL;
	if (page != NULL && filter->node.document == page->document)
		css = page->css;
	else if (filter->node.document != NULL)
		css = bind_style_context_current(filter->node.document->view);

	/* Succeeded: the engine. */
	return css;
}

/*
 * Computes a <filter>'s style, from the document's element down, into
 * styles->filter; hidden is set when it or an ancestor of it is not shown.
 * The styles the engine keeps are left as they are.  Returns 0, ENOENT for a
 * filter deeper than the limit, or an error of the engine's.
 */
static int
filter_box_style(
	struct filter_box_styles *styles,
	const struct dom_element *filter,
	int *hidden)
{
	struct dom_element *chain[FILTER_ANCESTORS_MAX];
	const struct dom_node *up;
	const struct css_style *parent;
	int count;
	int index;
	int turn;
	int error;

	/* The elements from the filter up, the nearest first. */
	count = 0;
	for (up = &filter->node; up != NULL && up->type == DOM_ELEMENT; up = up->parent) {
		if (count >= FILTER_ANCESTORS_MAX)
			return ENOENT;
		chain[count] = (struct dom_element *)up;
		count++;
	}

	/* Each one's style from the top down, two styles taking turns so that a parent's is not overwritten. */
	parent = NULL;
	turn = 0;
	for (index = count - 1; index >= 0; index--) {
		error = css_engine_compute(styles->css, chain[index], parent, &styles->scratch[turn]);
		if (error != 0)
			return error;
		parent = &styles->scratch[turn];
		if (parent->display == CSS_DISPLAY_NONE)
			*hidden = 1;
		turn ^= 1;
	}

	/* The filter's own is kept for its primitives. */
	if (parent != NULL)
		memcpy(&styles->filter, parent, sizeof(styles->filter));

	/* Succeeded: the style. */
	return 0;
}

/* A primitive's flood color and opacity from its computed style (context is the struct filter_box_styles); left as given with none. */
static void
filter_box_flood(
	void *context,
	const struct dom_element *primitive,
	uint32_t *color,
	float *opacity)
{
	struct filter_box_styles *styles;
	int error;

	/* Without a style engine the flood stays black. */
	styles = context;
	if (styles->css == NULL)
		return;

	/* Its style under the filter's. */
	error = css_engine_compute(styles->css, (struct dom_element *)primitive, &styles->filter, &styles->scratch[0]);
	if (error != 0)
		return;
	*color = styles->scratch[0].flood_color;
	*opacity = styles->scratch[0].flood_opacity;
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
	const struct vm_string *declarations;
	int found;
	int space;
	int error;

	/* The declarations the element has, which may stand apart from its style attribute. */
	found = 0;
	wanted = sizeof(property) - 1U;
	wb_buffer_init(&buffer);
	text = NULL;
	declarations = dom_element_style_text(element);
	if (declarations != NULL) {
		error = vm_string_to_utf8(declarations, &buffer);
		if (error == 0)
			text = wb_buffer_string(&buffer);
	}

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
 * The input a name says: SourceGraphic, SourceAlpha or a result's step; the
 * last result (the SourceGraphic with none) for no name or one that names
 * nothing.
 */
static int
filter_input(
	const struct filter_reader *reader,
	const struct vm_string *name)
{
	int graphic;
	int alpha;
	int entry;

	/* The source and its alpha by their names, then the result of the name. */
	if (name != NULL) {
		graphic = filter_string_is(name, "SourceGraphic");
		if (graphic)
			return SVG_FILTER_SOURCE_GRAPHIC;
		alpha = filter_string_is(name, "SourceAlpha");
		if (alpha)
			return SVG_FILTER_SOURCE_ALPHA;
		entry = filter_result_named(reader, name);
		if (entry >= 0)
			return reader->results[entry].step;
	}

	/* The default: the last result, or the source. */
	if (reader->count > 0)
		return reader->results[reader->count - 1].step;

	/* Succeeded: the source. */
	return SVG_FILTER_SOURCE_GRAPHIC;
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

/* The pixels the corners of a box of user space span (x low, y low and x high, y high). */
static void
filter_span(
	const struct filter_reader *reader,
	float x,
	float y,
	float width,
	float height,
	float low[2],
	float high[2])
{
	const float *matrix;
	float corner_x;
	float corner_y;
	float mapped_x;
	float mapped_y;
	int corner;

	/* Each corner into pixels, kept at the extremes. */
	matrix = reader->request->matrix;
	low[0] = INFINITY;
	low[1] = INFINITY;
	high[0] = -INFINITY;
	high[1] = -INFINITY;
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
		low[0] = fminf(low[0], mapped_x);
		low[1] = fminf(low[1], mapped_y);
		high[0] = fmaxf(high[0], mapped_x);
		high[1] = fmaxf(high[1], mapped_y);
	}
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
	const float *region;
	float x;
	float y;
	float width;
	float height;
	float low[2];
	float high[2];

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

	/* The corners of it in pixels. */
	filter_span(reader, x, y, width, height, low, high);

	/* A subregion too far off to count in pixels is not applied. */
	if (!(high[0] - low[0] < 1e7f) || !(high[1] - low[1] < 1e7f) || !(fabsf(low[0]) < 1e7f) || !(fabsf(low[1]) < 1e7f))
		return 0;

	/* The pixels they span. */
	box[0] = (int)floorf(low[0] + 0.001f);
	box[1] = (int)floorf(low[1] + 0.001f);
	box[2] = (int)ceilf(high[0] - 0.001f);
	box[3] = (int)ceilf(high[1] - 0.001f);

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

/* Adds a step to the program being read. */
static int
filter_step_add(
	struct filter_reader *reader,
	const struct svg_filter_step *step)
{
	int error;

	/* Past the most steps, only that there were more is kept. */
	if (reader->step_count >= SVG_FILTER_STEPS_MAX) {
		reader->too_long = 1;
		return 0;
	}

	/* Its bytes after the ones before. */
	error = wb_buffer_append(&reader->steps, step, sizeof(*step));
	if (error != 0)
		return error;
	reader->step_count++;

	/* Succeeded: the step is added. */
	return 0;
}

/*
 * Makes the last step of a primitive into step, adding the ones it needs
 * before it; a flood is given in sRGB and leaves it.
 */
static int
filter_primitive(
	struct filter_reader *reader,
	const struct dom_element *primitive,
	int linear,
	struct svg_filter_step *step)
{
	const struct vm_string *named;
	float shift_x;
	float shift_y;
	int kind;
	int error;

	/* Which primitive it is. */
	kind = filter_word(primitive->local_name, filter_kind_names, FILTER_OTHER, FILTER_OTHER);
	memset(step, 0, sizeof(*step));
	step->linear = linear;

	/* A flood takes no input and is in sRGB as given. */
	if (kind == FILTER_FLOOD) {
		step->kind = SVG_FILTER_STEP_FLOOD;
		step->linear = 0;
		filter_flood_color(reader, primitive, 0, step->color);
		return 0;
	}

	/* feMerge takes the inputs of its nodes. */
	if (kind == FILTER_MERGE) {
		error = filter_merge(reader, primitive, linear, step);
		return error;
	}

	/* feComposite and feBlend take two inputs. */
	if (kind == FILTER_COMPOSITE || kind == FILTER_BLEND) {
		filter_two(reader, primitive, kind, linear, step);
		return 0;
	}

	/* The rest change their one input. */
	named = filter_attribute(primitive, "in");
	step->in = filter_input(reader, named);

	/* feOffset moves it. */
	if (kind == FILTER_OFFSET) {
		step->kind = SVG_FILTER_STEP_OFFSET;
		shift_x = filter_number(primitive, "dx", 0.0f);
		shift_y = filter_number(primitive, "dy", 0.0f);
		filter_shift(reader, shift_x, shift_y, &step->shift[0], &step->shift[1]);
		reader->reach[0] += fabsf(step->shift[0]);
		reader->reach[1] += fabsf(step->shift[1]);
		return 0;
	}

	/* The others work on it in place. */
	error = filter_one(reader, primitive, kind, linear, step);
	return error;
}

/* The step of a primitive that changes its one input in place; an unknown primitive passes it on. */
static int
filter_one(
	struct filter_reader *reader,
	const struct dom_element *primitive,
	int kind,
	int linear,
	struct svg_filter_step *step)
{
	float shift_x;
	float shift_y;
	int error;

	/* What each primitive does. */
	error = 0;
	step->kind = SVG_FILTER_STEP_COPY;
	switch (kind) {
	case FILTER_BLUR:
		step->kind = SVG_FILTER_STEP_BLUR;
		filter_deviation(reader, primitive, 0.0f, &step->sigma[0], &step->sigma[1]);
		break;
	case FILTER_SHADOW:
		step->kind = SVG_FILTER_STEP_SHADOW;
		filter_deviation(reader, primitive, 2.0f, &step->sigma[0], &step->sigma[1]);
		shift_x = filter_number(primitive, "dx", 2.0f);
		shift_y = filter_number(primitive, "dy", 2.0f);
		filter_shift(reader, shift_x, shift_y, &step->shift[0], &step->shift[1]);
		filter_flood_color(reader, primitive, linear, step->color);
		break;
	case FILTER_COLOR_MATRIX:
		filter_color_matrix(primitive, step);
		break;
	case FILTER_TRANSFER:
		error = filter_component_transfer(reader, primitive, step);
		break;
	default:
		break;
	}

	/* A blur and a shadow read three deviations away, a shadow moved too. */
	reader->reach[0] += 3.0f * step->sigma[0] + fabsf(step->shift[0]);
	reader->reach[1] += 3.0f * step->sigma[1] + fabsf(step->shift[1]);

	/* Reports what failed. */
	if (error != 0)
		return error;

	/* Succeeded: the step. */
	return 0;
}

/*
 * feMerge: a transparent picture, then the inputs of its merge nodes each
 * over the ones before; the last of these steps is left in step.
 */
static int
filter_merge(
	struct filter_reader *reader,
	const struct dom_element *primitive,
	int linear,
	struct svg_filter_step *step)
{
	const struct dom_node *child;
	const struct dom_element *node;
	const struct vm_string *named;
	int same;
	int error;

	/* A transparent picture to merge onto. */
	step->kind = SVG_FILTER_STEP_CLEAR;

	/* Each feMergeNode's input, over the ones before. */
	for (child = primitive->node.first_child; child != NULL; child = child->next) {
		if (child->type != DOM_ELEMENT)
			continue;

		/* Only the merge nodes. */
		node = (const struct dom_element *)child;
		same = filter_string_is(node->local_name, "feMergeNode");
		if (!same)
			continue;

		/* The step before goes in, and this node's goes over it. */
		error = filter_step_add(reader, step);
		if (error != 0)
			return error;
		memset(step, 0, sizeof(*step));
		step->kind = SVG_FILTER_STEP_OVER;
		step->linear = linear;
		step->in = reader->step_count - 1;
		named = filter_attribute(node, "in");
		step->in2 = filter_input(reader, named);
	}

	/* Succeeded: the last step of the merge. */
	return 0;
}

/* feComposite and feBlend: in put together with in2. */
static void
filter_two(
	const struct filter_reader *reader,
	const struct dom_element *primitive,
	int kind,
	int linear,
	struct svg_filter_step *step)
{
	/* The operators and modes, in the order of their enums. */
	static const char *const operators[] = { "over", "in", "out", "atop", "xor", "lighter", "arithmetic" };
	static const char *const modes[] = { "normal", "multiply", "screen", "darken", "lighten" };
	const struct vm_string *named;

	/* The two inputs. */
	named = filter_attribute(primitive, "in");
	step->in = filter_input(reader, named);
	named = filter_attribute(primitive, "in2");
	step->in2 = filter_input(reader, named);
	step->linear = linear;

	/* The operator or the mode, "over" and "normal" for one not known. */
	if (kind == FILTER_COMPOSITE) {
		step->kind = SVG_FILTER_STEP_COMPOSITE;
		named = filter_attribute(primitive, "operator");
		step->operation = filter_word(named, operators, (int)(sizeof(operators) / sizeof(operators[0])), SVG_FILTER_OVER);
		step->k[0] = filter_number(primitive, "k1", 0.0f);
		step->k[1] = filter_number(primitive, "k2", 0.0f);
		step->k[2] = filter_number(primitive, "k3", 0.0f);
		step->k[3] = filter_number(primitive, "k4", 0.0f);
	} else {
		step->kind = SVG_FILTER_STEP_BLEND;
		named = filter_attribute(primitive, "mode");
		step->operation = filter_word(named, modes, (int)(sizeof(modes) / sizeof(modes[0])), SVG_FILTER_NORMAL);
	}
}

/* feColorMatrix: matrix, saturate, hueRotate or luminanceToAlpha. */
static void
filter_color_matrix(
	const struct dom_element *primitive,
	struct svg_filter_step *step)
{
	const struct vm_string *named;
	float values[20];
	size_t count;
	int type;
	int row;
	int column;

	/* The type, matrix by default. */
	named = filter_attribute(primitive, "type");
	type = filter_word(named, filter_matrix_names, (int)(sizeof(filter_matrix_names) / sizeof(filter_matrix_names[0])), FILTER_MATRIX);

	/* saturate and hueRotate are the CSS functions', of one number (an angle in degrees). */
	if (type == FILTER_SATURATE || type == FILTER_HUE_ROTATE) {
		step->kind = SVG_FILTER_STEP_FUNCTION;
		step->operation = CSS_FILTER_HUE_ROTATE;
		step->amount = filter_number(primitive, "values", 0.0f);
		if (type == FILTER_SATURATE) {
			step->operation = CSS_FILTER_SATURATE;
			step->amount = filter_number(primitive, "values", 1.0f);
		}
		return;
	}

	/* The identity, the luminance into the alpha, or the twenty numbers. */
	step->kind = SVG_FILTER_STEP_MATRIX;
	if (type == FILTER_LUMINANCE_TO_ALPHA) {
		step->matrix[3][0] = 0.2125f;
		step->matrix[3][1] = 0.7154f;
		step->matrix[3][2] = 0.0721f;
		return;
	}
	for (row = 0; row < 4; row++)
		step->matrix[row][row] = 1.0f;

	/* Twenty numbers replace the identity; another count leaves it. */
	count = filter_numbers(primitive, "values", values, 20U);
	if (count != 20U)
		return;
	for (row = 0; row < 4; row++) {
		for (column = 0; column < 5; column++)
			step->matrix[row][column] = values[5 * row + column];
	}
}

/* feComponentTransfer: each channel's function from its feFunc child (the last one's), the identity with none. */
static int
filter_component_transfer(
	struct filter_reader *reader,
	const struct dom_element *primitive,
	struct svg_filter_step *step)
{
	static const char *const names[4] = { "feFuncR", "feFuncG", "feFuncB", "feFuncA" };
	const struct dom_node *child;
	const struct dom_element *element;
	int channel;
	int error;

	/* The four identities, and the last feFunc of each channel. */
	step->kind = SVG_FILTER_STEP_TRANSFER;
	for (child = primitive->node.first_child; child != NULL; child = child->next) {
		if (child->type != DOM_ELEMENT)
			continue;

		/* A feFunc child for a channel. */
		element = (const struct dom_element *)child;
		channel = filter_word(element->local_name, names, 4, -1);
		if (channel < 0)
			continue;
		error = filter_transfer_read(reader, element, &step->transfer[channel]);
		if (error != 0)
			return error;
	}

	/* Succeeded: the functions are read. */
	return 0;
}

/* Reads one channel's transfer function, its table's values after the program's others. */
static int
filter_transfer_read(
	struct filter_reader *reader,
	const struct dom_element *element,
	struct svg_filter_step_transfer *function)
{
	/* The types, in the order of their enum. */
	static const char *const types[] = { "identity", "table", "discrete", "linear", "gamma" };
	float values[SVG_FILTER_TABLE_MAX];
	const struct vm_string *named;
	size_t count;
	int error;

	/* The type by name, the identity for one not known. */
	named = filter_attribute(element, "type");
	function->kind = filter_word(named, types, (int)(sizeof(types) / sizeof(types[0])), SVG_FILTER_IDENTITY);

	/* Its numbers, each with its default. */
	count = filter_numbers(element, "tableValues", values, SVG_FILTER_TABLE_MAX);
	function->slope = filter_number(element, "slope", 1.0f);
	function->intercept = filter_number(element, "intercept", 0.0f);
	function->amplitude = filter_number(element, "amplitude", 1.0f);
	function->exponent = filter_number(element, "exponent", 1.0f);
	function->offset = filter_number(element, "offset", 0.0f);

	/* The table's values. */
	function->first = reader->value_count;
	function->count = (int)count;
	if (count == 0U)
		return 0;
	error = wb_buffer_append(&reader->values, values, count * sizeof(values[0]));
	if (error != 0)
		return error;
	reader->value_count += (int)count;

	/* Succeeded: the function. */
	return 0;
}
