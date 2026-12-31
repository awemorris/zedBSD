/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * SVG lengths: the SVGAnimatedLength and SVGLength objects of the elements'
 * length attributes, and the length attributes of the rect, use and image
 * elements.  The records they hold are svg-reflect.c's.
 *
 * A length is read from its content attribute each time and written back to
 * it, in the unit the attribute has (a function, which has none, is written
 * over with a number).  A length in a unit SVGLength does not name (rem, vw, calc() and the
 * like) has the unit type 0.  A length in a relative unit (a percentage, em,
 * ex or rem) is worked out in user units when it is asked for
 * (svg-viewport.c); the other relative units and calc() and var() are not,
 * and their value is 0.
 */

#include "bind/internal.h"
#include "bind/svg-measure.h"
#include "bind/svg-reflect.h"

#include <errno.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The last unit of SVGLength. */
#define SVG_LENGTH_UNIT_LAST		10

/* The places of Q (which is absolute) and rem in the units SVGLength does not name, and the code of a value that is a function. */
#define SVG_LENGTH_UNIT_Q		(SVG_LENGTH_UNIT_LAST + 1)
#define SVG_LENGTH_UNIT_REM		(SVG_LENGTH_UNIT_LAST + 2)
#define SVG_LENGTH_UNIT_FUNCTION	(-1)

/* What svg_length_read and svg_length_write are asked for. */
#define SVG_LENGTH_UNIT			0
#define SVG_LENGTH_VALUE		1
#define SVG_LENGTH_SPECIFIED		2
#define SVG_LENGTH_STRING		3

static int svg_rect_x_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int svg_rect_y_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int svg_rect_width_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int svg_rect_height_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int svg_rect_rx_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int svg_rect_ry_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int svg_use_x_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int svg_use_y_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int svg_use_width_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int svg_use_height_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int svg_image_x_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int svg_image_y_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int svg_image_width_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int svg_image_height_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int svg_base_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int svg_animation_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int svg_unit_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int svg_value_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int svg_specified_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int svg_string_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int svg_value_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int svg_specified_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int svg_string_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int svg_convert_units(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int svg_new_value(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);

/* The lengths of a rect, which live as long as the program. */
static const struct bind_attribute svg_rect_attributes[] = {
	{ "x", svg_rect_x_get, NULL },
	{ "y", svg_rect_y_get, NULL },
	{ "width", svg_rect_width_get, NULL },
	{ "height", svg_rect_height_get, NULL },
	{ "rx", svg_rect_rx_get, NULL },
	{ "ry", svg_rect_ry_get, NULL },
	{ NULL, NULL, NULL }
};

/* The lengths of a use element, which svg-text.c's interface lists. */
const struct bind_attribute bind_svg_use_attributes[] = {
	{ "x", svg_use_x_get, NULL },
	{ "y", svg_use_y_get, NULL },
	{ "width", svg_use_width_get, NULL },
	{ "height", svg_use_height_get, NULL },
	{ NULL, NULL, NULL }
};

/* The lengths of an image element, which svg-text.c's interface lists. */
const struct bind_attribute bind_svg_image_attributes[] = {
	{ "x", svg_image_x_get, NULL },
	{ "y", svg_image_y_get, NULL },
	{ "width", svg_image_width_get, NULL },
	{ "height", svg_image_height_get, NULL },
	{ "preserveAspectRatio", bind_svg_image_aspect_get, NULL },
	{ NULL, NULL, NULL }
};

/* The two lengths of an SVGAnimatedLength. */
static const struct bind_attribute svg_animated_attributes[] = {
	{ "baseVal", svg_base_get, NULL },
	{ "animVal", svg_animation_get, NULL },
	{ NULL, NULL, NULL }
};

/* The parts of an SVGLength. */
static const struct bind_attribute svg_length_attributes[] = {
	{ "unitType", svg_unit_get, NULL },
	{ "value", svg_value_get, svg_value_set },
	{ "valueInSpecifiedUnits", svg_specified_get, svg_specified_set },
	{ "valueAsString", svg_string_get, svg_string_set },
	{ NULL, NULL, NULL }
};

/* The operations of an SVGLength. */
static const struct bind_operation svg_length_operations[] = {
	{ "convertToSpecifiedUnits", 1, svg_convert_units },
	{ "newValueSpecifiedUnits", 2, svg_new_value },
	{ NULL, 0, NULL }
};

/* The unit numbers of SVGLength. */
static const struct bind_constant svg_length_constants[] = {
	{ "SVG_LENGTHTYPE_UNKNOWN", 0 },
	{ "SVG_LENGTHTYPE_NUMBER", 1 },
	{ "SVG_LENGTHTYPE_PERCENTAGE", 2 },
	{ "SVG_LENGTHTYPE_EMS", 3 },
	{ "SVG_LENGTHTYPE_EXS", 4 },
	{ "SVG_LENGTHTYPE_PX", 5 },
	{ "SVG_LENGTHTYPE_CM", 6 },
	{ "SVG_LENGTHTYPE_MM", 7 },
	{ "SVG_LENGTHTYPE_IN", 8 },
	{ "SVG_LENGTHTYPE_PT", 9 },
	{ "SVG_LENGTHTYPE_PC", 10 },
	{ NULL, 0 }
};

/*
 * The suffix each unit is written with, by its number: SVGLength's ten, then
 * the other length units of CSS, which SVGLength gives the unit type 0
 * (SVG_LENGTH_UNIT_Q is the first of them), and NULL.
 */
static const char *const svg_length_suffixes[] = {
	NULL, "", "%", "em", "ex", "px", "cm", "mm", "in", "pt", "pc",
	"q", "rem", "ch", "cap", "ic", "lh", "rex", "rch", "rcap", "ric", "rlh",
	"vw", "vh", "vi", "vb", "vmin", "vmax",
	"svw", "svh", "svi", "svb", "svmin", "svmax",
	"lvw", "lvh", "lvi", "lvb", "lvmin", "lvmax",
	"dvw", "dvh", "dvi", "dvb", "dvmin", "dvmax",
	"cqw", "cqh", "cqi", "cqb", "cqmin", "cqmax",
	NULL
};

/* The attribute of every shape (svg-measure.c). */
static const struct bind_attribute svg_geometry_attributes[] = {
	{ "pathLength", bind_svg_path_length_get, NULL },
	{ NULL, NULL, NULL }
};

/* The measuring of every shape's path (svg-measure.c). */
static const struct bind_operation svg_geometry_operations[] = {
	{ "getTotalLength", 0, bind_svg_get_total_length },
	{ "getPointAtLength", 1, bind_svg_get_point_at_length },
	{ "isPointInFill", 0, bind_svg_is_point_in_fill },
	{ "isPointInStroke", 0, bind_svg_is_point_in_stroke },
	{ NULL, 0, NULL }
};

/* SVGGeometryElement, between SVGGraphicsElement and the shapes. */
const struct bind_interface bind_svg_geometry_element_interface = {
	"SVGGeometryElement", BIND_SVG_GRAPHICS_ELEMENT, 0, NULL, svg_geometry_attributes, svg_geometry_operations, NULL
};

/* SVGRectElement, with its lengths. */
const struct bind_interface bind_svg_rect_element_interface = {
	"SVGRectElement", BIND_SVG_GEOMETRY_ELEMENT, 0, NULL, svg_rect_attributes, NULL, NULL
};

/* SVGAnimatedLength, which only the elements make. */
const struct bind_interface bind_svg_animated_length_interface = {
	"SVGAnimatedLength", BIND_NO_PARENT, 0, NULL, svg_animated_attributes, NULL, NULL
};

/* SVGLength. */
const struct bind_interface bind_svg_length_interface = {
	"SVGLength", BIND_NO_PARENT, 0, NULL, svg_length_attributes, svg_length_operations, svg_length_constants
};

static int svg_shape_get(struct vm_realm *realm, vm_value receiver, const char *element_name, const char *attribute, vm_value *result);
static int svg_length_this(struct vm_realm *realm, vm_value receiver, int animated, struct svg_reflect **out, struct vm_object **object);
static int svg_length_read(struct vm_realm *realm, vm_value receiver, int mode, vm_value *result);
static int svg_length_write(struct vm_realm *realm, vm_value receiver, vm_value argument, int mode, vm_value *result);
static int svg_length_current(const struct svg_reflect *state, double *number, int *unit);
static int svg_length_parse(const struct vm_string *text, double *number, int *unit);
static int svg_length_format(double number, int unit, char *text, size_t capacity);
static int svg_length_factor(struct vm_realm *realm, int detached, struct dom_element *element, const char *attribute, int unit, double *factor);
static int svg_length_publish(struct svg_reflect *state, double number, int unit);
static double svg_length_in_unit(double user, double factor);
static int svg_length_is_function(const char *text);
static int svg_length_function_text(struct vm_realm *realm, const struct svg_reflect *state, vm_value *result);
static int svg_length_unit_argument(struct vm_realm *realm, vm_value value, int *unit);
static int svg_length_float_argument(struct vm_realm *realm, vm_value value, double *number);

/*
 * Gives a length attribute of an element in user units, and whether the
 * element has it.  A missing attribute, and one that is not a length, is not
 * present.  A unit that cannot be worked out, such as a relative one of an
 * element outside a document, gives 0.
 */
int
bind_svg_length_pixels(
	struct vm_realm *realm,
	struct dom_element *element,
	const char *attribute,
	double *value,
	int *present)
{
	struct vm_string *text;
	double number;
	double factor;
	int connected;
	int detached;
	int unit;
	int error;

	/* Nothing until the attribute gives a length. */
	*value = 0;
	*present = 0;

	/* The number and the unit the attribute has now. */
	text = dom_attribute_ascii(element, attribute);
	number = 0;
	unit = 1;
	error = svg_length_parse(text, &number, &unit);
	if (error == EINVAL)
		return 0;
	if (error != 0)
		return error;
	*present = 1;

	/* Outside a document a relative unit is a part of nothing: it is not asked for. */
	connected = dom_is_connected(&element->node);
	detached = !connected;

	/* One of the unit in user units. */
	factor = 0;
	error = svg_length_factor(realm, detached, element, attribute, unit, &factor);
	if (error == ENOTSUP)
		return 0;
	if (error != 0)
		return error;

	/* Succeeded: a float, as an SVGLength's value is. */
	*value = (float)(number * factor);
	return 0;
}

/* Gives the SVGAnimatedLength of a length attribute of an element of one local name. */
static int
svg_shape_get(
	struct vm_realm *realm,
	vm_value receiver,
	const char *element_name,
	const char *attribute,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_element *element;
	struct svg_reflect_request request;
	struct svg_reflect *state;
	int same;
	int error;

	/* The receiver must be a node. */
	node = NULL;
	error = bind_this_node(realm, receiver, &node);
	if (error != 0)
		return error;
	if (node->type != DOM_ELEMENT) {
		error = bind_throw_illegal(realm);
		return error;
	}

	/* An SVG element of the exact name. */
	element = (struct dom_element *)node;
	same = vm_string_equal_ascii(element->local_name, element_name);
	if (element->ns != DOM_NS_SVG || !same) {
		error = bind_throw_illegal(realm);
		return error;
	}

	/* A missing length is 0. */
	request.attribute = attribute;
	request.keywords = NULL;
	request.fallback = 0;
	request.fallback_unit = 1;
	request.percentage = 0;
	request.kind = SVG_REFLECT_LENGTH;
	state = NULL;
	error = bind_svg_reflect_state(element, &request, realm, &state);
	if (error != 0)
		return error;

	/* Succeeded: the same object every time. */
	*result = vm_value_cell(state->animated);
	return 0;
}

/* The getter of the x of a rect element. */
static int
svg_rect_x_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element's x. */
	error = svg_shape_get(realm, receiver, "rect", "x", result);
	if (error != 0)
		return error;

	/* Succeeded: its SVGAnimatedLength. */
	return 0;
}

/* The getter of the y of a rect element. */
static int
svg_rect_y_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element's y. */
	error = svg_shape_get(realm, receiver, "rect", "y", result);
	if (error != 0)
		return error;

	/* Succeeded: its SVGAnimatedLength. */
	return 0;
}

/* The getter of the width of a rect element. */
static int
svg_rect_width_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element's width. */
	error = svg_shape_get(realm, receiver, "rect", "width", result);
	if (error != 0)
		return error;

	/* Succeeded: its SVGAnimatedLength. */
	return 0;
}

/* The getter of the height of a rect element. */
static int
svg_rect_height_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element's height. */
	error = svg_shape_get(realm, receiver, "rect", "height", result);
	if (error != 0)
		return error;

	/* Succeeded: its SVGAnimatedLength. */
	return 0;
}

/* The getter of the rx of a rect element. */
static int
svg_rect_rx_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element's rx. */
	error = svg_shape_get(realm, receiver, "rect", "rx", result);
	if (error != 0)
		return error;

	/* Succeeded: its SVGAnimatedLength. */
	return 0;
}

/* The getter of the ry of a rect element. */
static int
svg_rect_ry_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element's ry. */
	error = svg_shape_get(realm, receiver, "rect", "ry", result);
	if (error != 0)
		return error;

	/* Succeeded: its SVGAnimatedLength. */
	return 0;
}

/* The getter of the x of a use element. */
static int
svg_use_x_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element's x. */
	error = svg_shape_get(realm, receiver, "use", "x", result);
	if (error != 0)
		return error;

	/* Succeeded: its SVGAnimatedLength. */
	return 0;
}

/* The getter of the y of a use element. */
static int
svg_use_y_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element's y. */
	error = svg_shape_get(realm, receiver, "use", "y", result);
	if (error != 0)
		return error;

	/* Succeeded: its SVGAnimatedLength. */
	return 0;
}

/* The getter of the width of a use element. */
static int
svg_use_width_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element's width. */
	error = svg_shape_get(realm, receiver, "use", "width", result);
	if (error != 0)
		return error;

	/* Succeeded: its SVGAnimatedLength. */
	return 0;
}

/* The getter of the height of a use element. */
static int
svg_use_height_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element's height. */
	error = svg_shape_get(realm, receiver, "use", "height", result);
	if (error != 0)
		return error;

	/* Succeeded: its SVGAnimatedLength. */
	return 0;
}

/* The getter of the x of an image element. */
static int
svg_image_x_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element's x. */
	error = svg_shape_get(realm, receiver, "image", "x", result);
	if (error != 0)
		return error;

	/* Succeeded: its SVGAnimatedLength. */
	return 0;
}

/* The getter of the y of an image element. */
static int
svg_image_y_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element's y. */
	error = svg_shape_get(realm, receiver, "image", "y", result);
	if (error != 0)
		return error;

	/* Succeeded: its SVGAnimatedLength. */
	return 0;
}

/* The getter of the width of an image element. */
static int
svg_image_width_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element's width. */
	error = svg_shape_get(realm, receiver, "image", "width", result);
	if (error != 0)
		return error;

	/* Succeeded: its SVGAnimatedLength. */
	return 0;
}

/* The getter of the height of an image element. */
static int
svg_image_height_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element's height. */
	error = svg_shape_get(realm, receiver, "image", "height", result);
	if (error != 0)
		return error;

	/* Succeeded: its SVGAnimatedLength. */
	return 0;
}

/* baseVal of an SVGAnimatedLength: the writable length. */
static int
svg_base_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct svg_reflect *state;
	struct vm_object *object;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A genuine SVGAnimatedLength. */
	state = NULL;
	object = NULL;
	error = svg_length_this(realm, receiver, 1, &state, &object);
	if (error != 0)
		return error;

	/* Succeeded: the same object every time. */
	*result = vm_value_cell(state->base);
	return 0;
}

/* animVal of an SVGAnimatedLength: the read-only length. */
static int
svg_animation_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct svg_reflect *state;
	struct vm_object *object;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A genuine SVGAnimatedLength. */
	state = NULL;
	object = NULL;
	error = svg_length_this(realm, receiver, 1, &state, &object);
	if (error != 0)
		return error;

	/* Succeeded: an object of its own, which cannot be written. */
	*result = vm_value_cell(state->animation);
	return 0;
}

/* unitType: the unit the attribute is written in. */
static int
svg_unit_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Reads the unit. */
	error = svg_length_read(realm, receiver, SVG_LENGTH_UNIT, result);
	if (error != 0)
		return error;

	/* Succeeded: read from the current attribute. */
	return 0;
}

/* value: the length in user units (0 for a relative unit or a function). */
static int
svg_value_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Reads the length in user units. */
	error = svg_length_read(realm, receiver, SVG_LENGTH_VALUE, result);
	if (error != 0)
		return error;

	/* Succeeded: read from the current attribute. */
	return 0;
}

/* valueInSpecifiedUnits: the number as written. */
static int
svg_specified_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Reads the number of the unit. */
	error = svg_length_read(realm, receiver, SVG_LENGTH_SPECIFIED, result);
	if (error != 0)
		return error;

	/* Succeeded: read from the current attribute. */
	return 0;
}

/* valueAsString: the number with its unit. */
static int
svg_string_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Serializes the length. */
	error = svg_length_read(realm, receiver, SVG_LENGTH_STRING, result);
	if (error != 0)
		return error;

	/* Succeeded: read from the current attribute. */
	return 0;
}

/* Sets value: a number of user units, written in the unit the attribute has. */
static int
svg_value_set(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	/* Converts the value and writes the attribute. */
	error = svg_length_write(realm, receiver, js_argument(args, count, 0), SVG_LENGTH_VALUE, result);
	if (error != 0)
		return error;

	/* Succeeded: the attribute holds the value. */
	return 0;
}

/* Sets valueInSpecifiedUnits: the number, keeping the attribute's unit. */
static int
svg_specified_set(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	/* Converts the value and writes the attribute. */
	error = svg_length_write(realm, receiver, js_argument(args, count, 0), SVG_LENGTH_SPECIFIED, result);
	if (error != 0)
		return error;

	/* Succeeded: the attribute holds the value. */
	return 0;
}

/* Sets valueAsString: a length written out. */
static int
svg_string_set(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	/* Converts the value and writes the attribute. */
	error = svg_length_write(realm, receiver, js_argument(args, count, 0), SVG_LENGTH_STRING, result);
	if (error != 0)
		return error;

	/* Succeeded: the attribute holds the value. */
	return 0;
}

/* convertToSpecifiedUnits: rewrites the length in another unit, keeping its size. */
static int
svg_convert_units(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct svg_reflect *state;
	struct vm_object *object;
	struct vm_cell *root;
	double number;
	double from;
	double to;
	int current;
	int readonly;
	int unit;
	int error;

	/* A genuine SVGLength, and the one argument it takes. */
	*result = VM_VALUE_UNDEFINED;
	state = NULL;
	object = NULL;
	error = svg_length_this(realm, receiver, 0, &state, &object);
	if (error != 0)
		return error;
	if (count < 1U) {
		error = vm_throw_type_error(realm, "convertToSpecifiedUnits takes 1 argument.");
		return error;
	}

	/* Records whether this wrapper is the read-only animVal before conversion can collect. */
	readonly = 0;
	if (vm_same_object_at(object, state->animation))
		readonly = 1;

	/* The unit, whose conversion may run a page's script, which the record lives through. */
	root = &state->cell;
	error = vm_heap_add_root(realm->heap, &root);
	if (error != 0)
		return error;

	unit = 0;
	number = 0;
	current = 1;
	error = svg_length_unit_argument(realm, args[0], &unit);
	if (error == 0 && readonly)
		error = bind_throw_dom(realm, "NoModificationAllowedError", "The animated SVG length is read-only.");
	if (error == 0 && (unit < 1 || unit > SVG_LENGTH_UNIT_LAST))
		error = bind_throw_dom(realm, "NotSupportedError", "The SVG length unit is not one that can be set.");

	/* The length as it is now, and the size of one of each unit: a relative one must be one that is worked out. */
	if (error == 0)
		error = svg_length_current(state, &number, &current);
	from = 0;
	to = 0;
	if (error == 0)
		error = svg_length_factor(realm, state->detached, state->owner, state->attribute, current, &from);
	if (error == 0)
		error = svg_length_factor(realm, state->detached, state->owner, state->attribute, unit, &to);
	if (error == ENOTSUP && state->detached)
		error = bind_throw_dom(realm, "NotSupportedError",
		    "Failed to execute 'convertToSpecifiedUnits' on 'SVGLength': Could not resolve relative length.");
	else if (error == ENOTSUP)
		error = bind_throw_dom(realm, "NotSupportedError", "The SVG length cannot be converted.");

	/* The same size in the new unit. */
	if (error == 0 && current != unit)
		number = svg_length_in_unit(number * from, to);

	if (error == 0)
		error = svg_length_publish(state, number, unit);

	vm_heap_remove_root(realm->heap, &root);
	if (error != 0)
		return error;

	/* Succeeded: the attribute is written in the unit. */
	return 0;
}

/* newValueSpecifiedUnits: writes a number of a unit. */
static int
svg_new_value(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct svg_reflect *state;
	struct vm_object *object;
	struct vm_cell *root;
	double number;
	int readonly;
	int unit;
	int error;

	/* A genuine SVGLength, and the two arguments it takes. */
	*result = VM_VALUE_UNDEFINED;
	state = NULL;
	object = NULL;
	error = svg_length_this(realm, receiver, 0, &state, &object);
	if (error != 0)
		return error;
	if (count < 2U) {
		error = vm_throw_type_error(realm, "newValueSpecifiedUnits takes 2 arguments.");
		return error;
	}

	/* Records whether this wrapper is the read-only animVal before conversion can collect. */
	readonly = 0;
	if (vm_same_object_at(object, state->animation))
		readonly = 1;

	/* The conversions, which may run a page's script, which the record lives through. */
	root = &state->cell;
	error = vm_heap_add_root(realm->heap, &root);
	if (error != 0)
		return error;

	unit = 0;
	number = 0;
	error = svg_length_unit_argument(realm, args[0], &unit);
	if (error == 0)
		error = svg_length_float_argument(realm, args[1], &number);
	if (error == 0 && readonly)
		error = bind_throw_dom(realm, "NoModificationAllowedError", "The animated SVG length is read-only.");
	if (error == 0 && (unit < 1 || unit > SVG_LENGTH_UNIT_LAST))
		error = bind_throw_dom(realm, "NotSupportedError", "The SVG length unit is not one that can be set.");
	if (error == 0)
		error = svg_length_publish(state, number, unit);

	vm_heap_remove_root(realm->heap, &root);
	if (error != 0)
		return error;

	/* Succeeded: the attribute holds the length. */
	return 0;
}

/* The record of a length wrapper: the SVGAnimatedLength (animated) or one of its two SVGLengths. */
static int
svg_length_this(
	struct vm_realm *realm,
	vm_value receiver,
	int animated,
	struct svg_reflect **out,
	struct vm_object **object)
{
	struct svg_reflect *state;
	struct vm_object *wrapper;
	int belongs;
	int error;

	/* A wrapper of a record. */
	state = NULL;
	wrapper = NULL;
	error = bind_svg_reflect_this(realm, receiver, &state, &wrapper);
	if (error != 0)
		return error;

	/* A length's wrapper of the role asked for. */
	belongs = 0;
	if (animated) {
		if (vm_same_object_at(wrapper, state->animated))
			belongs = 1;
	} else {
		if (vm_same_object_at(wrapper, state->base) || vm_same_object_at(wrapper, state->animation))
			belongs = 1;
	}

	if (state->kind != SVG_REFLECT_LENGTH || !belongs) {
		error = bind_throw_illegal(realm);
		return error;
	}

	/* Succeeded: the record and the wrapper. */
	*out = state;
	*object = vm_object_now(wrapper);
	return 0;
}

/* Reads one part of the length the attribute holds now. */
static int
svg_length_read(
	struct vm_realm *realm,
	vm_value receiver,
	int mode,
	vm_value *result)
{
	struct svg_reflect *state;
	struct vm_object *object;
	struct vm_cell *root;
	struct vm_string *string;
	char text[64];
	double number;
	double factor;
	int unit;
	int error;

	/* A genuine SVGLength. */
	state = NULL;
	object = NULL;
	error = svg_length_this(realm, receiver, 0, &state, &object);
	if (error != 0)
		return error;

	/* The record lives while the string is allocated. */
	root = &state->cell;
	error = vm_heap_add_root(realm->heap, &root);
	if (error != 0)
		return error;

	/* A relative unit is worked out now; a unit that is not, or a function, has the value 0 (a detached length throws). */
	error = svg_length_current(state, &number, &unit);
	if (error == 0 && mode == SVG_LENGTH_VALUE) {
		factor = 0;
		error = svg_length_factor(realm, state->detached, state->owner, state->attribute, unit, &factor);
		if (error == ENOTSUP && state->detached) {
			error = bind_throw_dom(realm, "NotSupportedError",
			    "Failed to read the 'value' property from 'SVGLength': Could not resolve relative length.");
		} else if (error == ENOTSUP) {
			error = 0;
			factor = 0;
		}

		/* A WebIDL float. */
		number = (float)(number * factor);
	}

	/* The part asked for. */
	if (error == 0) {
		if (mode == SVG_LENGTH_UNIT) {
			/* A unit SVGLength does not name, and a function, are of the unknown type. */
			if (unit < 1 || unit > SVG_LENGTH_UNIT_LAST)
				unit = 0;
			*result = vm_value_int32(unit);
		} else if (mode == SVG_LENGTH_STRING && unit == SVG_LENGTH_UNIT_FUNCTION) {
			error = svg_length_function_text(realm, state, result);
		} else if (mode == SVG_LENGTH_STRING) {
			error = svg_length_format(number, unit, text, sizeof(text));
			if (error == 0) {
				string = vm_string_from_utf8(realm->heap, text, strlen(text));
				if (string == NULL)
					error = ENOMEM;
				else
					*result = vm_value_cell(string);
			}
		} else {
			*result = vm_value_number(number);
		}
	}

	vm_heap_remove_root(realm->heap, &root);
	if (error != 0)
		return error;

	/* Succeeded: the part of the current length. */
	return 0;
}

/* Converts a setter's value and writes the length. */
static int
svg_length_write(
	struct vm_realm *realm,
	vm_value receiver,
	vm_value argument,
	int mode,
	vm_value *result)
{
	struct svg_reflect *state;
	struct vm_object *object;
	struct vm_cell *root;
	struct vm_string *string;
	double number;
	double previous;
	double factor;
	int readonly;
	int unit;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &argument);

	/* A genuine SVGLength. */
	state = NULL;
	object = NULL;
	error = svg_length_this(realm, receiver, 0, &state, &object);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Records whether this wrapper is the read-only animVal before conversion can collect. */
	readonly = 0;
	if (vm_same_object_at(object, state->animation))
		readonly = 1;

	/* The record lives while a page's script converts the value. */
	root = &state->cell;
	error = vm_heap_add_root(realm->heap, &root);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* A string is parsed after it is converted; a number is a WebIDL float. */
	number = 0;
	unit = 1;
	string = NULL;
	if (mode == SVG_LENGTH_STRING)
		error = bind_to_string(realm, argument, &string);
	else
		error = svg_length_float_argument(realm, argument, &number);

	/* The animVal length is read-only. */
	if (error == 0 && readonly)
		error = bind_throw_dom(realm, "NoModificationAllowedError", "The animated SVG length is read-only.");

	/* A string is one number with its unit; a function is not written this way. */
	if (error == 0 && mode == SVG_LENGTH_STRING) {
		error = svg_length_parse(string, &number, &unit);
		if (error == 0 && unit == SVG_LENGTH_UNIT_FUNCTION)
			error = EINVAL;
		if (error == EINVAL)
			error = bind_throw_dom(realm, "SyntaxError", "Invalid scalar SVG length.");
	}

	/* value and valueInSpecifiedUnits keep the unit the attribute has after the conversion; a function has none to keep. */
	if (error == 0 && mode != SVG_LENGTH_STRING) {
		previous = 0;
		error = svg_length_current(state, &previous, &unit);
		if (unit == SVG_LENGTH_UNIT_FUNCTION)
			unit = 1;
	}

	/* value is in user units, so it is written as that many of the unit, which must be one that is worked out. */
	if (error == 0 && mode == SVG_LENGTH_VALUE) {
		factor = 0;
		error = svg_length_factor(realm, state->detached, state->owner, state->attribute, unit, &factor);
		if (error == ENOTSUP && state->detached)
			error = bind_throw_dom(realm, "NotSupportedError",
			    "Failed to set the 'value' property on 'SVGLength': Could not resolve relative length.");
		else if (error == ENOTSUP)
			error = bind_throw_dom(realm, "NotSupportedError", "A relative length has nothing to be measured against here.");
		if (error == 0)
			number = svg_length_in_unit(number, factor);
	}

	if (error == 0)
		error = svg_length_publish(state, number, unit);

	vm_heap_remove_root(realm->heap, &root);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: every handle of the record reads the new attribute. */
	*result = VM_VALUE_UNDEFINED;
	return vm_pin_return(realm->heap, mark, 0);
}

/* Gives the number and unit of the attribute; the record's missing value when it is missing or not a length. */
static int
svg_length_current(
	const struct svg_reflect *state,
	double *number,
	int *unit)
{
	struct vm_string *attribute;
	int error;

	/* A detached length holds its own number and unit. */
	if (state->detached) {
		*number = state->own[0];
		*unit = state->own_unit;
		return 0;
	}

	/* Parses the attribute the element has now. */
	attribute = dom_attribute_ascii(state->owner, state->attribute);
	error = svg_length_parse(attribute, number, unit);
	if (error == EINVAL) {
		*number = state->fallback;
		*unit = state->fallback_unit;
		return 0;
	}

	if (error != 0)
		return error;

	/* Succeeded: the length. */
	return 0;
}

/*
 * Tells whether a text starts with a name, without regard to the case of the
 * text's ASCII letters.  name is in lower case.
 */
static int
svg_length_starts(
	const char *text,
	const char *name)
{
	size_t index;
	char byte;

	/* Each byte of the name; the end of the text is never one of them. */
	for (index = 0; name[index] != '\0'; index++) {
		byte = text[index];
		if (byte >= 'A' && byte <= 'Z')
			byte = (char)(byte - 'A' + 'a');
		if (byte != name[index])
			return 0;
	}

	/* Succeeded: the text starts with the name. */
	return 1;
}

/* Tells whether a value, its leading white space passed, is written as a calc() or a var(). */
static int
svg_length_is_function(
	const char *text)
{
	const char *open;
	const char *space;
	size_t length;
	size_t after;
	int starts;

	/* Its name and its opening bracket, without regard to the case. */
	starts = svg_length_starts(text, "calc(");
	if (starts) {
		open = text + 5;
	} else {
		starts = svg_length_starts(text, "var(");
		if (!starts)
			return 0;
		open = text + 4;
	}

	/* The last character that is not white space closes it. */
	length = strlen(open);
	for (after = length; after > 0; after--) {
		/* Stops at the first one from the end that is not white space. */
		space = strchr(" \t\r\n\f", open[after - 1]);
		if (space == NULL)
			break;
	}
	if (after == 0 || open[after - 1] != ')')
		return 0;

	/* Succeeded: it is a function. */
	return 1;
}

/* Gives a function's text as the attribute has it, without the white space around it. */
static int
svg_length_function_text(
	struct vm_realm *realm,
	const struct svg_reflect *state,
	vm_value *result)
{
	const struct vm_string *attribute;
	struct vm_string *string;
	const char *space;
	char *bytes;
	size_t first;
	size_t last;
	size_t index;

	/* The attribute, which was read as a function: it is ASCII. */
	attribute = dom_attribute_ascii(state->owner, state->attribute);
	if (attribute == NULL)
		return EINVAL;
	bytes = malloc((size_t)attribute->length + 1U);
	if (bytes == NULL)
		return ENOMEM;

	/* Its bytes. */
	for (index = 0; index < attribute->length; index++)
		bytes[index] = (char)vm_string_at(attribute, index);
	bytes[attribute->length] = '\0';

	/* The part between the white space. */
	first = strspn(bytes, " \t\r\n\f");
	for (last = attribute->length; last > first; last--) {
		/* Stops at the last one that is not white space. */
		space = strchr(" \t\r\n\f", bytes[last - 1]);
		if (space == NULL)
			break;
	}

	/* The string of that part. */
	string = vm_string_from_utf8(realm->heap, bytes + first, last - first);
	free(bytes);
	if (string == NULL)
		return ENOMEM;

	/* Succeeded: the function's text. */
	*result = vm_value_cell(string);
	return 0;
}

/* Parses the bounded scalar profile with an explicit decimal grammar before using the host converter. */
static int
svg_length_parse(
	const struct vm_string *text,
	double *number,
	int *unit)
{
	char *bytes;
	char *end;
	char *tail;
	size_t index;
	size_t length;
	uint16_t character;
	unsigned digits;
	unsigned exponent_digits;
	int candidate;
	int function;
	int error;

	/* Missing attributes and strings without a complete numeric token use the caller's initial value. */
	if (text == NULL || text->length == 0)
		return EINVAL;

	/* The ASCII copy needs one terminator byte in addition to the native input units. */
	length = text->length;
	if (length == SIZE_MAX)
		return ENOMEM;

	/* Allocate C storage only after its complete byte length is proven representable. */
	bytes = malloc(length + 1U);
	if (bytes == NULL)
		return ENOMEM;

	/* Packed VM strings supply actual UTF16 units; non-ASCII tokens cannot name this scalar grammar. */
	error = 0;
	for (index = 0; index < length; index++) {
		character = vm_string_at(text, index);
		if (character == 0 || character > 127U) {
			error = EINVAL;
			break;
		}

		/* Preserve the validated native ASCII unit without transcoding or callbacks. */
		bytes[index] = (char)character;
	}

	/* ASCII-only input can now be scanned without VM allocation or callbacks. */
	if (error != 0) {
		free(bytes);
		return error;
	}

	/* Skip only leading CSS whitespace before the scalar numeric token. */
	bytes[length] = 0;
	end = bytes;
	while (*end == ' ' ||
	       *end == '\t' ||
	       *end == '\r' ||
	       *end == '\n' ||
	       *end == '\f')
		end++;

	/* A calc() or var() is a length whose number is not known here. */
	function = svg_length_is_function(end);
	if (function) {
		free(bytes);
		*number = 0;
		*unit = SVG_LENGTH_UNIT_FUNCTION;
		return 0;
	}

	/* A leading sign belongs to the numeric token rather than its unit suffix. */
	if (*end == '+' || *end == '-')
		end++;

	/* A decimal token requires a digit on at least one side of its optional decimal point. */
	digits = 0;
	while (*end >= '0' && *end <= '9') {
		digits++;
		end++;
	}

	/* Fractional digits may supply the token's first or remaining decimal digits; a point needs one after it. */
	if (*end == '.') {
		end++;
		if (*end < '0' || *end > '9')
			digits = 0;
		else
			digits++;

		/* Consume all fractional digits before deciding whether an exponent follows. */
		while (*end >= '0' && *end <= '9')
			end++;
	}

	/* An exponent is numeric only when its optional sign is followed by at least one digit. */
	if ((*end == 'e' || *end == 'E') &&
	    (end[1] == '+' ||
	     end[1] == '-' ||
	     (end[1] >= '0' && end[1] <= '9'))) {
		end++;

		/* The exponent sign is optional and cannot substitute for a real digit. */
		if (*end == '+' || *end == '-')
			end++;

		/* Count the complete exponent digit sequence before accepting the exponent. */
		exponent_digits = 0;
		while (*end >= '0' && *end <= '9') {
			exponent_digits++;
			end++;
		}

		/* A dangling exponent invalidates the whole numeric token. */
		if (exponent_digits == 0)
			digits = 0;
	}

	/* Host strtod cannot admit hexadecimal, infinity, junk or a unit separated from its number. */
	*number = strtod(bytes, &tail);
	if (digits == 0 || tail != end) {
		free(bytes);
		return EINVAL;
	}

	/* A number too large for a float is the largest float of its sign. */
	if (*number > FLT_MAX)
		*number = FLT_MAX;
	if (*number < -FLT_MAX)
		*number = -FLT_MAX;

	/* Trailing CSS whitespace is permitted after the exact native unit token. */
	tail = bytes + length;
	while (tail > end &&
	       (tail[-1] == ' ' ||
	        tail[-1] == '\t' ||
	        tail[-1] == '\r' ||
	        tail[-1] == '\n' ||
	        tail[-1] == '\f'))
		tail--;
	*tail = 0;

	/* CSS unit spelling is case-insensitive while its native numeric identity remains fixed. */
	for (tail = end;
	     *tail != 0;
	     tail++) {
		/* Fold ASCII unit spelling without applying a locale-dependent conversion. */
		if (*tail >= 'A' && *tail <= 'Z')
			*tail += 'a' - 'A';
	}

	/* Match one exact recognized unit rather than accepting a partial suffix. */
	*unit = 0;
	for (candidate = 1; svg_length_suffixes[candidate] != NULL; candidate++) {
		error = strcmp(end, svg_length_suffixes[candidate]);
		if (error == 0) {
			*unit = candidate;
			break;
		}
	}

	/* Free checked C storage before exposing the completed native scalar. */
	free(bytes);
	if (*unit == 0)
		return EINVAL;

	/* Preserve the accepted finite WebIDL float value rather than extra host double precision. */
	*number = (float)*number;

	/* Succeeded: only a complete finite scalar token and recognized unit were accepted. */
	return 0;
}

/* Serializes one finite scalar with its actual canonical specified-unit suffix. */
static int
svg_length_format(
	double number,
	int unit,
	char *text,
	size_t capacity)
{
	char scalar[32];
	int length;
	int last;
	int error;

	/* A private unit outside this supported profile cannot index the serialization table (a function has no suffix). */
	last = (int)(sizeof(svg_length_suffixes) / sizeof(svg_length_suffixes[0])) - 2;
	if (unit < 1 || unit > last)
		return EINVAL;

	/* The number as the shortest float text. */
	error = bind_svg_reflect_format(number, scalar, sizeof(scalar));
	if (error != 0)
		return error;

	/* Format the complete canonical scalar and suffix into the caller's bounded buffer. */
	length = snprintf(text, capacity, "%s%s", scalar, svg_length_suffixes[unit]);
	if (length < 0 || (size_t)length >= capacity)
		return EOVERFLOW;

	/* Succeeded: the complete serialized scalar fits the caller's storage. */
	return 0;
}

/*
 * Gives how many user units one of a unit is for an element's attribute:
 * the absolute units' own size at 96 CSS pixels per inch, or what a relative
 * one is a part of.  ENOTSUP for a unit that is not worked out, for a
 * function and for a relative unit of a detached length, which has no
 * element; a relative unit of an element outside a document throws.
 */
static int
svg_length_factor(
	struct vm_realm *realm,
	int detached,
	struct dom_element *element,
	const char *attribute,
	int unit,
	double *factor)
{
	int basis;
	int error;

	/* Each absolute length has its conversion factor; the relative ones name their basis. */
	switch (unit) {
	case 1:
	case 5:
		*factor = 1;
		return 0;
	case 2:
		basis = SVG_LENGTH_BASIS_VIEWPORT;
		break;
	case 3:
		basis = SVG_LENGTH_BASIS_FONT;
		break;
	case 4:
		basis = SVG_LENGTH_BASIS_HALF_FONT;
		break;
	case 6:
		*factor = 96.0 / 2.54;
		return 0;
	case 7:
		*factor = 96.0 / 25.4;
		return 0;
	case 8:
		*factor = 96;
		return 0;
	case 9:
		*factor = 96.0 / 72.0;
		return 0;
	case 10:
		*factor = 16;
		return 0;
	case SVG_LENGTH_UNIT_Q:
		*factor = 96.0 / 101.6;
		return 0;
	case SVG_LENGTH_UNIT_REM:
		basis = SVG_LENGTH_BASIS_ROOT_FONT;
		break;
	case SVG_LENGTH_UNIT_FUNCTION:
		return ENOTSUP;
	default:
		basis = SVG_LENGTH_BASIS_UNKNOWN;
		break;
	}

	/* A detached length is measured against no element: a relative unit is not worked out. */
	if (detached)
		return ENOTSUP;

	/* The size the relative unit is a part of now. */
	error = bind_svg_length_basis(realm, element, attribute, basis, factor);
	if (error != 0)
		return error;

	/* Succeeded: one of the unit in user units. */
	return 0;
}

/*
 * Gives how many of a unit a length in user units is, as a float: 0 for a
 * unit of no size (a viewport of none), and no more than a float holds.
 */
static double
svg_length_in_unit(
	double user,
	double factor)
{
	double number;

	/* Nothing is any number of a unit of no size. */
	if (factor <= 0.0)
		return 0.0;

	/* Bounded by the float range. */
	number = user / factor;
	if (number > FLT_MAX)
		number = FLT_MAX;
	if (number < -FLT_MAX)
		number = -FLT_MAX;

	/* Succeeded: the WebIDL float. */
	return (float)number;
}

/* Writes a number of a unit to the attribute. */
static int
svg_length_publish(
	struct svg_reflect *state,
	double number,
	int unit)
{
	char text[64];
	int error;

	/* A detached length keeps the number and the unit itself. */
	if (state->detached) {
		state->own[0] = number;
		state->own_unit = unit;
		return 0;
	}

	/* Serializes the length. */
	error = svg_length_format(number, unit, text, sizeof(text));
	if (error != 0)
		return error;

	/* Writes it to the element. */
	error = bind_svg_reflect_write(state, text);
	if (error != 0)
		return error;

	/* Succeeded: the attribute holds the length. */
	return 0;
}

/* Converts an argument to an SVGLength unit number (an unsigned short). */
static int
svg_length_unit_argument(
	struct vm_realm *realm,
	vm_value value,
	int *unit)
{
	double number;
	double whole;
	int finite;
	int error;

	/* The conversion to a number, which may run a page's script. */
	number = 0;
	error = vm_to_number(realm, value, &number);
	if (error != 0)
		return error;

	/* An unsigned short: not finite is 0, else the whole part modulo 65536. */
	*unit = 0;
	finite = isfinite(number);
	if (finite) {
		whole = fmod(trunc(number), 65536.0);
		if (whole < 0)
			whole += 65536.0;
		*unit = (int)whole;
	}

	/* Succeeded: the unit number. */
	return 0;
}

/* Converts an argument to a WebIDL float: finite and within a float, or a TypeError. */
static int
svg_length_float_argument(
	struct vm_realm *realm,
	vm_value value,
	double *number)
{
	double converted;
	int finite;
	int error;

	/* The conversion to a number, which may run a page's script. */
	converted = 0;
	error = vm_to_number(realm, value, &converted);
	if (error != 0)
		return error;

	/* What a float cannot hold is refused. */
	finite = isfinite(converted);
	if (!finite || converted > FLT_MAX || converted < -FLT_MAX) {
		error = vm_throw_type_error(realm, "SVG length requires a finite float.");
		return error;
	}

	/* Succeeded: the float. */
	*number = (float)converted;
	return 0;
}
