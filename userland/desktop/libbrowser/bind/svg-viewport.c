/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What a relative SVG length is a part of, when a script asks for it in user
 * units (SVG 2 §8.9, CSS Values 3 §5.1.1).
 *
 * A percentage is of the viewport the element is in: the viewBox of the
 * nearest svg element around it (one of a width and a height above 0), or else
 * that element's size.  The outermost svg element's size is its content box,
 * and its own attributes are of that box, not of its viewBox, which is the
 * coordinates of what is inside it.  em is the element's font size, ex half of
 * it and rem the root element's.
 *
 * The style is the cascade's, so that the page is not laid out for it; it is
 * laid out only for the content box of an outermost svg element.  An element
 * that is not in a document has nothing to measure against (a
 * NotSupportedError, as other browsers throw); a document no window shows, or
 * an outermost svg element that has no box, gives sizes of 0.
 */

#include "bind/internal.h"
#include "bind/svg-reflect.h"
#include "svg/svg-values.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The most svg elements one inside another whose sizes are worked out. */
#define SVG_VIEWPORT_DEPTH	32U

static int svg_viewport_percentage(struct bind_window *window, struct dom_element *element, const char *attribute, double *size);
static int svg_viewport_size(struct bind_window *window, struct dom_element *svg, unsigned depth, double *width, double *height);
static int svg_viewport_side(struct bind_window *window, struct dom_element *svg, const char *attribute, enum svg_axis axis, double parent_width, double parent_height, double *size);
static int svg_viewport_root_font(struct bind_window *window, struct dom_element *element, double *size);
static int svg_viewport_text(const struct dom_element *element, const char *attribute, char **out);
static struct dom_element *svg_viewport_around(const struct dom_element *element);
static int svg_viewport_outermost(const struct dom_element *element);
static int svg_viewport_is(const struct dom_element *element, const char *local_name);

/* The attributes whose percentages are of the viewport's width, and those of its height; any other is of its diagonal. */
static const char *const svg_viewport_across[] = { "x", "width", "x1", "x2", "cx", "fx", "rx", "refX", "markerWidth", "dx", NULL };
static const char *const svg_viewport_down[] = { "y", "height", "y1", "y2", "cy", "fy", "ry", "refY", "markerHeight", "dy", NULL };

/*
 * Gives how many user units one of a relative unit is for an element's
 * attribute: one percent of the viewport, one em, ex or rem.
 *
 * Errors: a NotSupportedError thrown for an element that is not in a
 * document; ENOTSUP for a basis that is not worked out here; ENOMEM.
 */
int
bind_svg_length_basis(
	struct vm_realm *realm,
	struct dom_element *element,
	const char *attribute,
	int basis,
	double *size)
{
	struct bind_window *window;
	int connected;
	int error;

	/* Outside a document there is nothing to measure against. */
	*size = 0;
	connected = dom_is_connected(&element->node);
	if (!connected) {
		error = bind_throw_dom(realm, "NotSupportedError", "A relative length has nothing to be measured against here.");
		return error;
	}

	/* The window of the element's document, or the caller's for a document none shows. */
	window = bind_window_of(realm);
	if (element->node.document->view != NULL)
		window = element->node.document->view;

	/* The size the unit is a part of. */
	switch (basis) {
	case SVG_LENGTH_BASIS_VIEWPORT:
		error = svg_viewport_percentage(window, element, attribute, size);
		break;
	case SVG_LENGTH_BASIS_FONT:
		error = bind_computed_font_size(window, element, size);
		break;
	case SVG_LENGTH_BASIS_HALF_FONT:
		error = bind_computed_font_size(window, element, size);
		*size /= 2.0;
		break;
	case SVG_LENGTH_BASIS_ROOT_FONT:
		error = svg_viewport_root_font(window, element, size);
		break;
	default:
		error = ENOTSUP;
		break;
	}
	if (error != 0)
		return error;

	/* Succeeded: the size of one of the unit. */
	return 0;
}

/* Gives one percent of the side of the viewport an attribute's percentages are of. */
static int
svg_viewport_percentage(
	struct bind_window *window,
	struct dom_element *element,
	const char *attribute,
	double *size)
{
	struct dom_element *viewport;
	struct dom_element *outer;
	struct dom_element *around;
	double width;
	double height;
	double side;
	unsigned index;
	int outermost;
	int own;
	int rendered;
	int same;
	int error;

	/* The outermost svg element's attributes are of itself; any other element is in the nearest svg element around it. */
	*size = 0;
	own = svg_viewport_outermost(element);
	viewport = own ? element : svg_viewport_around(element);
	if (viewport == NULL)
		return 0;

	/* The outermost svg element around the viewport, which must have a box. */
	outer = viewport;
	for (outermost = svg_viewport_outermost(outer); !outermost; outermost = svg_viewport_outermost(outer)) {
		/* The next svg element out; none leaves the elements outside any viewport. */
		around = svg_viewport_around(outer);
		if (around == NULL)
			return 0;
		outer = around;
	}
	error = bind_computed_rendered(window, outer, &rendered);
	if (error != 0 || !rendered)
		return error;

	/* The size the percentage is of: its content box for the outermost svg element's own, else the viewport's. */
	width = 0;
	height = 0;
	if (own) {
		bind_geometry_content_size(window, element, &width, &height);
	} else {
		error = svg_viewport_size(window, viewport, 0, &width, &height);
		if (error != 0)
			return error;
	}

	/* The diagonal unless the attribute is one that goes across or down. */
	side = sqrt((width * width + height * height) / 2.0);
	for (index = 0; svg_viewport_across[index] != NULL; index++) {
		same = strcmp(attribute, svg_viewport_across[index]);
		if (same == 0)
			side = width;
	}
	for (index = 0; svg_viewport_down[index] != NULL; index++) {
		same = strcmp(attribute, svg_viewport_down[index]);
		if (same == 0)
			side = height;
	}

	/* Succeeded: one percent of the side. */
	*size = side / 100.0;
	return 0;
}

/* Gives the size, in user units, of the viewport an svg element makes for what is inside it. */
static int
svg_viewport_size(
	struct bind_window *window,
	struct dom_element *svg,
	unsigned depth,
	double *width,
	double *height)
{
	struct dom_element *around;
	struct vec_rect view_box;
	double parent_width;
	double parent_height;
	char *text;
	int outermost;
	int parsed;
	int error;

	/* Nothing past the depth bound. */
	*width = 0;
	*height = 0;
	if (depth >= SVG_VIEWPORT_DEPTH)
		return 0;

	/* A valid viewBox with a width and a height gives the size without the layout. */
	text = NULL;
	error = svg_viewport_text(svg, "viewBox", &text);
	if (error != 0)
		return error;
	parsed = EINVAL;
	if (text != NULL)
		parsed = svg_parse_view_box(text, &view_box);
	free(text);
	if (parsed == 0 && view_box.right > view_box.left && view_box.bottom > view_box.top) {
		*width = (double)view_box.right - (double)view_box.left;
		*height = (double)view_box.bottom - (double)view_box.top;
		return 0;
	}

	/* The outermost svg element's size is its content box as the page is laid out. */
	outermost = svg_viewport_outermost(svg);
	if (outermost) {
		bind_geometry_content_size(window, svg, width, height);
		return 0;
	}

	/* A nested one's is its width and height in the viewport around it. */
	around = svg_viewport_around(svg);
	if (around == NULL)
		return 0;
	parent_width = 0;
	parent_height = 0;
	error = svg_viewport_size(window, around, depth + 1U, &parent_width, &parent_height);
	if (error != 0)
		return error;
	error = svg_viewport_side(window, svg, "width", SVG_AXIS_X, parent_width, parent_height, width);
	if (error != 0)
		return error;
	error = svg_viewport_side(window, svg, "height", SVG_AXIS_Y, parent_width, parent_height, height);
	if (error != 0)
		return error;

	/* Succeeded: the size. */
	return 0;
}

/* Gives the width or height of a nested svg element: the attribute's length, or all of the viewport around it. */
static int
svg_viewport_side(
	struct bind_window *window,
	struct dom_element *svg,
	const char *attribute,
	enum svg_axis axis,
	double parent_width,
	double parent_height,
	double *size)
{
	struct svg_context context;
	struct svg_length length;
	double font;
	double root_font;
	float resolved;
	char *text;
	int parsed;
	int error;

	/* The attribute's length, 100% when it is missing, not valid or negative. */
	text = NULL;
	error = svg_viewport_text(svg, attribute, &text);
	if (error != 0)
		return error;
	parsed = EINVAL;
	if (text != NULL)
		parsed = svg_parse_length(text, &length);
	free(text);
	if (parsed != 0 || length.value < 0.0f) {
		length.value = 100.0f;
		length.unit = SVG_UNIT_PERCENT;
	}

	/* The fonts its units may be of. */
	font = 0;
	error = bind_computed_font_size(window, svg, &font);
	if (error != 0)
		return error;
	root_font = 0;
	error = svg_viewport_root_font(window, svg, &root_font);
	if (error != 0)
		return error;

	/* The length in the viewport around the element. */
	context.viewport_width = (float)parent_width;
	context.viewport_height = (float)parent_height;
	context.font_size = (float)font;
	context.root_font_size = (float)root_font;
	resolved = svg_length_resolve(&length, axis, &context);
	*size = resolved;

	/* Succeeded: the side. */
	return 0;
}

/* Gives the font size of the root element of an element's document. */
static int
svg_viewport_root_font(
	struct bind_window *window,
	struct dom_element *element,
	double *size)
{
	struct dom_node *root;
	int error;

	/* The document's element. */
	*size = 0;
	for (root = element->node.document->node.first_child; root != NULL; root = root->next) {
		if (root->type == DOM_ELEMENT)
			break;
	}
	if (root == NULL)
		return 0;

	/* Its font size. */
	error = bind_computed_font_size(window, (struct dom_element *)root, size);
	if (error != 0)
		return error;

	/* Succeeded: the root's font size. */
	return 0;
}

/* Copies an attribute's value as bytes; NULL when it is missing or not ASCII. */
static int
svg_viewport_text(
	const struct dom_element *element,
	const char *attribute,
	char **out)
{
	const struct vm_string *value;
	char *bytes;
	size_t index;
	uint16_t unit;

	/* A missing attribute. */
	*out = NULL;
	value = dom_attribute_ascii(element, attribute);
	if (value == NULL)
		return 0;

	/* The bytes and the end of the string. */
	bytes = malloc((size_t)value->length + 1U);
	if (bytes == NULL)
		return ENOMEM;
	for (index = 0; index < value->length; index++) {
		/* A value outside ASCII is no length and no viewBox. */
		unit = vm_string_at(value, index);
		if (unit == 0 || unit > 127U) {
			free(bytes);
			return 0;
		}

		bytes[index] = (char)unit;
	}

	/* Succeeded: the value. */
	bytes[value->length] = '\0';
	*out = bytes;
	return 0;
}

/* Gives the nearest svg element around an element of an svg's content, or NULL. */
static struct dom_element *
svg_viewport_around(
	const struct dom_element *element)
{
	struct dom_node *node;
	struct dom_element *around;
	int svg;
	int foreign;

	/* Each SVG parent; what is inside a foreignObject is not in the svg element's viewport. */
	for (node = element->node.parent; node != NULL && node->type == DOM_ELEMENT; node = node->parent) {
		around = (struct dom_element *)node;
		foreign = svg_viewport_is(around, "foreignObject");
		if (around->ns != DOM_NS_SVG || foreign)
			break;

		/* The viewport's element. */
		svg = svg_viewport_is(around, "svg");
		if (svg)
			return around;
	}

	/* None. */
	return NULL;
}

/* Tells whether an element is an svg element that no SVG content is around: one in HTML, or in a foreignObject. */
static int
svg_viewport_outermost(
	const struct dom_element *element)
{
	const struct dom_element *parent;
	int svg;
	int foreign;

	/* An svg element. */
	svg = svg_viewport_is(element, "svg");
	if (!svg)
		return 0;

	/* Whose parent is not SVG content. */
	if (element->node.parent == NULL || element->node.parent->type != DOM_ELEMENT)
		return 1;
	parent = (const struct dom_element *)element->node.parent;
	foreign = svg_viewport_is(parent, "foreignObject");
	if (parent->ns != DOM_NS_SVG || foreign)
		return 1;

	/* Succeeded: it is nested. */
	return 0;
}

/* Tells whether an element is the SVG element of a name. */
static int
svg_viewport_is(
	const struct dom_element *element,
	const char *local_name)
{
	int same;

	/* Of the namespace and of the name. */
	if (element->ns != DOM_NS_SVG)
		return 0;
	same = vm_string_equal_ascii(element->local_name, local_name);
	return same;
}
