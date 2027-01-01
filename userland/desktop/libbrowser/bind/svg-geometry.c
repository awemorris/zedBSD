/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The geometry members of SVG elements (SVG 2): getBBox, getCTM and
 * getScreenCTM, the elements an SVG element is in (ownerSVGElement,
 * viewportElement, nearestViewportElement, farthestViewportElement), and the
 * svg element's getElementById, createSVGRect and createSVGLength.  The place
 * of an element comes from the host (bind_host.node_svg_matrix), which reads
 * it from the layout of the svg that shows it; the matrices are SVGMatrix
 * objects of the script group "svg-values" (bind/surface-js/svg-values.js),
 * whose natives are at the end of this file.
 */

#include "bind/internal.h"
#include "bind/svg-reflect.h"
#include "bind/surface.h"

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The longest text an SVGAngle is parsed from; a longer one is invalid. */
#define SVG_ANGLE_TEXT_MAX 64U

/* The units of an SVGAngle as the specification numbers them. */
#define SVG_ANGLE_UNSPECIFIED 1
#define SVG_ANGLE_DEG 2
#define SVG_ANGLE_RAD 3
#define SVG_ANGLE_GRAD 4

/* The local names of the SVG elements whose interfaces inherit SVGGraphicsElement. */
static const char *const svg_graphics_names[] = {
	"a", "circle", "defs", "ellipse", "foreignObject", "g", "image", "line", "path", "polygon", "polyline",
	"rect", "svg", "switch", "symbol", "text", "textPath", "tspan", "use", NULL
};

static int svg_geometry_element(struct vm_realm *realm, vm_value this_value, int graphics, struct dom_element **element);
static int svg_geometry_root(struct vm_realm *realm, vm_value this_value, struct dom_element **element);
static int svg_geometry_is(const struct dom_element *element, const char *name);
static int svg_geometry_matrix(struct vm_realm *realm, vm_value this_value, int screen, vm_value *result);
static int svg_geometry_ask(struct dom_element *element, double near[6], double screen[6], double box[4]);
static int svg_geometry_wrap(struct vm_realm *realm, const struct dom_node *node, vm_value *result);
static int svg_geometry_viewport_name(const struct dom_element *element, int foreign);
static int svg_values_number(const vm_value *args, unsigned count, unsigned index, double *number);
static int svg_values_fround(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int svg_values_sin(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int svg_values_cos(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int svg_values_tan(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int svg_values_atan2(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int svg_values_svg_root(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int svg_values_float_text(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int svg_values_angle_number(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int svg_values_angle_unit(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int svg_values_angle(struct vm_realm *realm, vm_value given, double *number, int *unit);

/* The natives of the group "svg-values" besides the common ones.  Constant for the life of the program. */
const struct bind_group_native bind_svg_values_natives[] = {
	{ "fround", 1, svg_values_fround },
	{ "sin", 1, svg_values_sin },
	{ "cos", 1, svg_values_cos },
	{ "tan", 1, svg_values_tan },
	{ "atan2", 2, svg_values_atan2 },
	{ "svgRoot", 1, svg_values_svg_root },
	{ "floatText", 1, svg_values_float_text },
	{ "angleNumber", 1, svg_values_angle_number },
	{ "angleUnit", 1, svg_values_angle_unit },
	{ "attributeText", 1, bind_svg_list_text },
	{ "transformRead", 1, bind_svg_transforms_read },
	{ "pointsRead", 1, bind_svg_points_read },
	{ "attributeWrite", 2, bind_svg_list_write },
	{ NULL, 0, NULL }
};

/* The getter of SVGGraphicsElement's transform, an SVGAnimatedTransformList of the transform attribute. */
int
bind_svg_graphics_transform_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct svg_reflect_request request;
	struct svg_reflect *state;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A graphics element. */
	element = NULL;
	error = svg_geometry_element(realm, this_value, 1, &element);
	if (error != 0)
		return error;

	/* Its record of the attribute, as a list of transforms. */
	request.attribute = "transform";
	request.keywords = NULL;
	request.fallback = 0;
	request.fallback_unit = 0;
	request.percentage = 0;
	request.kind = SVG_REFLECT_TRANSFORMS;
	state = NULL;
	error = bind_svg_reflect_state(element, &request, realm, &state);
	if (error != 0)
		return error;

	/* Succeeded: the same object every time. */
	*result = vm_value_cell(state->animated);
	return 0;
}

/* The getter of SVGGraphicsElement's requiredExtensions, an SVGStringList. */
int
bind_svg_graphics_extensions_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A graphics element. */
	element = NULL;
	error = svg_geometry_element(realm, this_value, 1, &element);
	if (error != 0)
		return error;

	/* Its list of the attribute. */
	error = bind_svg_reflect_strings_of(element, "requiredExtensions", realm, result);
	if (error != 0)
		return error;

	/* Succeeded: the same object every time. */
	return 0;
}

/* The getter of SVGGraphicsElement's systemLanguage, an SVGStringList. */
int
bind_svg_graphics_language_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A graphics element. */
	element = NULL;
	error = svg_geometry_element(realm, this_value, 1, &element);
	if (error != 0)
		return error;

	/* Its list of the attribute. */
	error = bind_svg_reflect_strings_of(element, "systemLanguage", realm, result);
	if (error != 0)
		return error;

	/* Succeeded: the same object every time. */
	return 0;
}

/* ownerSVGElement: the nearest svg element around an SVG element, or null. */
int
bind_svg_owner_element_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	const struct dom_node *up;
	const struct dom_element *around;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* An SVG element. */
	error = svg_geometry_element(realm, this_value, 0, &element);
	if (error != 0)
		return error;

	/* The elements around it, nearest first. */
	around = NULL;
	for (up = element->node.parent; up != NULL && up->type == DOM_ELEMENT; up = up->parent) {
		around = (const struct dom_element *)up;
		if (around->ns == DOM_NS_SVG && svg_geometry_is(around, "svg"))
			break;
		around = NULL;
	}

	/* Succeeded: the svg element, or null. */
	error = svg_geometry_wrap(realm, around == NULL ? NULL : &around->node, result);
	return error;
}

/* viewportElement: the nearest element around an SVG element that sets its viewport, or null. */
int
bind_svg_viewport_element_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	const struct dom_node *up;
	const struct dom_element *around;
	int error;
	int viewport;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* An SVG element. */
	error = svg_geometry_element(realm, this_value, 0, &element);
	if (error != 0)
		return error;

	/* The nearest svg, image or symbol around it. */
	around = NULL;
	for (up = element->node.parent; up != NULL && up->type == DOM_ELEMENT; up = up->parent) {
		around = (const struct dom_element *)up;
		viewport = svg_geometry_viewport_name(around, 0);
		if (viewport)
			break;
		around = NULL;
	}

	/* Succeeded: the element, or null. */
	error = svg_geometry_wrap(realm, around == NULL ? NULL : &around->node, result);
	return error;
}

/* nearestViewportElement: the nearest element around a graphics element that makes a viewport, or null. */
int
bind_svg_nearest_viewport_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	const struct dom_node *up;
	const struct dom_element *around;
	int error;
	int viewport;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A graphics element. */
	error = svg_geometry_element(realm, this_value, 1, &element);
	if (error != 0)
		return error;

	/* The first viewport element around it. */
	around = NULL;
	for (up = element->node.parent; up != NULL && up->type == DOM_ELEMENT; up = up->parent) {
		around = (const struct dom_element *)up;
		viewport = svg_geometry_viewport_name(around, 1);
		if (viewport)
			break;
		around = NULL;
	}

	/* Succeeded: the element, or null. */
	error = svg_geometry_wrap(realm, around == NULL ? NULL : &around->node, result);
	return error;
}

/* farthestViewportElement: the outermost element around a graphics element that makes a viewport, or null. */
int
bind_svg_farthest_viewport_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	const struct dom_node *up;
	const struct dom_element *around;
	const struct dom_element *farthest;
	int error;
	int viewport;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A graphics element. */
	error = svg_geometry_element(realm, this_value, 1, &element);
	if (error != 0)
		return error;

	/* The last viewport element on the way up. */
	farthest = NULL;
	for (up = element->node.parent; up != NULL && up->type == DOM_ELEMENT; up = up->parent) {
		around = (const struct dom_element *)up;
		viewport = svg_geometry_viewport_name(around, 1);
		if (viewport)
			farthest = around;
	}

	/* Succeeded: the element, or null. */
	error = svg_geometry_wrap(realm, farthest == NULL ? NULL : &farthest->node, result);
	return error;
}

/* getBBox(): a new SVGRect of the element's bounding box in its own user space (zero when it has none). */
int
bind_svg_get_bbox(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_object *rect;
	double near[6];
	double screen[6];
	double box[4];
	double parts[4];
	size_t mark;
	int known;
	int index;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The options are taken and not used: the box is the geometry's alone. */
	error = svg_geometry_element(realm, this_value, 1, &element);
	if (error != 0)
		return error;

	/* The receiver lives while the layout is brought up to date. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &this_value);
	known = svg_geometry_ask(element, near, screen, box);
	for (index = 0; index < 4; index++)
		parts[index] = known ? (double)(float)box[index] : 0.0;

	/* A rectangle of its own, which a script may write. */
	error = bind_svg_reflect_detached(element, SVG_REFLECT_RECT, parts, realm, &rect);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the new rectangle. */
	*result = vm_value_cell(rect);
	return vm_pin_return(realm->heap, mark, 0);
}

/* getCTM(): the element's space to its nearest viewport's, as a new SVGMatrix. */
int
bind_svg_get_ctm(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	error = svg_geometry_matrix(realm, this_value, 0, result);
	return error;
}

/* getScreenCTM(): the element's space to the client coordinates of its document, as a new SVGMatrix. */
int
bind_svg_get_screen_ctm(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	error = svg_geometry_matrix(realm, this_value, 1, result);
	return error;
}

/* getElementById(id): the first element inside the svg element with the id, or null. */
int
bind_svg_get_element_by_id(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	const struct dom_element *found;
	const struct dom_node *node;
	const struct dom_node *root;
	struct vm_string *wanted;
	struct vm_string *value;
	struct dom_element *first;
	size_t mark;
	int several;
	int told;
	int equal;
	int error;

	/* An svg element. */
	error = svg_geometry_root(realm, this_value, &element);
	if (error != 0)
		return error;
	if (count < 1U) {
		error = vm_throw_type_error(realm,
		    "Failed to execute 'getElementById' on 'SVGSVGElement': 1 argument required, but only 0 present.");
		return error;
	}

	/* The id, whose conversion may run a page's script. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &this_value);
	error = bind_to_string(realm, args[0], &wanted);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* The elements inside the svg element, in tree order. */
	root = &element->node;
	told = dom_lookup_id_below(root, wanted, 0, wanted->length, &first, &several);
	found = first;
	node = told ? NULL : root->first_child;
	while (node != NULL && found == NULL) {
		if (node->type == DOM_ELEMENT) {
			value = dom_attribute_ascii((const struct dom_element *)node, "id");
			equal = value != NULL && vm_string_equal(value, wanted);
			if (equal) {
				found = (const struct dom_element *)node;
				break;
			}
		}
		if (node->first_child != NULL) {
			node = node->first_child;
			continue;
		}
		while (node != root && node->next == NULL)
			node = node->parent;
		node = node == root ? NULL : node->next;
	}

	/* Succeeded: the element, or null. */
	error = svg_geometry_wrap(realm, found == NULL ? NULL : &found->node, result);
	return vm_pin_return(realm->heap, mark, error);
}

/* createSVGRect(): a new SVGRect of zero. */
int
bind_svg_create_rect(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	static const double parts[4] = { 0, 0, 0, 0 };
	struct dom_element *element;
	struct vm_object *rect;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* An svg element. */
	error = svg_geometry_root(realm, this_value, &element);
	if (error != 0)
		return error;
	error = bind_svg_reflect_detached(element, SVG_REFLECT_RECT, parts, realm, &rect);
	if (error != 0)
		return error;

	/* Succeeded: the new rectangle. */
	*result = vm_value_cell(rect);
	return 0;
}

/* createSVGLength(): a new SVGLength of zero user units. */
int
bind_svg_create_length(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	static const double parts[1] = { 0 };
	struct dom_element *element;
	struct vm_object *length;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* An svg element. */
	error = svg_geometry_root(realm, this_value, &element);
	if (error != 0)
		return error;
	error = bind_svg_reflect_detached(element, SVG_REFLECT_LENGTH, parts, realm, &length);
	if (error != 0)
		return error;

	/* Succeeded: the new length. */
	*result = vm_value_cell(length);
	return 0;
}

/* Finds the SVG element a member is used on (a graphics element when graphics), throwing a TypeError otherwise. */
static int
svg_geometry_element(
	struct vm_realm *realm,
	vm_value this_value,
	int graphics,
	struct dom_element **element)
{
	struct dom_node *node;
	struct dom_element *found;
	unsigned index;
	int same;
	int error;

	/* The node, which must be an SVG element. */
	node = NULL;
	error = bind_this_node(realm, this_value, &node);
	if (error != 0)
		return error;
	if (node->type != DOM_ELEMENT) {
		error = bind_throw_illegal(realm);
		return error;
	}
	found = (struct dom_element *)node;
	if (found->ns != DOM_NS_SVG) {
		error = bind_throw_illegal(realm);
		return error;
	}

	/* A member of SVGGraphicsElement wants one of its subtypes. */
	if (graphics) {
		same = 0;
		for (index = 0; !same && svg_graphics_names[index] != NULL; index++)
			same = svg_geometry_is(found, svg_graphics_names[index]);
		if (!same) {
			error = bind_throw_illegal(realm);
			return error;
		}
	}

	/* Succeeded: the element. */
	*element = found;
	return 0;
}

/* Finds the svg element a member of SVGSVGElement is used on. */
static int
svg_geometry_root(
	struct vm_realm *realm,
	vm_value this_value,
	struct dom_element **element)
{
	int same;
	int error;

	error = svg_geometry_element(realm, this_value, 0, element);
	if (error != 0)
		return error;
	same = svg_geometry_is(*element, "svg");
	if (!same) {
		error = bind_throw_illegal(realm);
		return error;
	}

	/* Succeeded: an svg element. */
	return 0;
}

/* Tells whether an element's local name is name. */
static int
svg_geometry_is(
	const struct dom_element *element,
	const char *name)
{
	int same;

	same = vm_string_equal_ascii(element->local_name, name);
	return same;
}

/* Gives the matrix of getCTM (screen 0) or getScreenCTM (screen 1): the identity for an element in no shown svg. */
static int
svg_geometry_matrix(
	struct vm_realm *realm,
	vm_value this_value,
	int screen,
	vm_value *result)
{
	struct dom_element *element;
	struct bind_window *window;
	double near[6];
	double whole[6];
	double box[4];
	double matrix[6];
	double scroll_x;
	double scroll_y;
	vm_value numbers[6];
	size_t mark;
	int known;
	int index;
	int error;

	error = svg_geometry_element(realm, this_value, 1, &element);
	if (error != 0)
		return error;

	/* The receiver lives while the layout is brought up to date. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &this_value);
	known = svg_geometry_ask(element, near, whole, box);

	/* The identity, else the matrix asked for; the screen's is from the viewport, so the scroll is taken off. */
	for (index = 0; index < 6; index++)
		matrix[index] = index == 0 || index == 3 ? 1.0 : 0.0;
	if (known && !screen) {
		memcpy(matrix, near, sizeof(matrix));
	} else if (known) {
		memcpy(matrix, whole, sizeof(matrix));
		window = element->node.document->view;
		scroll_x = 0.0;
		scroll_y = 0.0;
		bind_window_scroll(window, &scroll_x, &scroll_y);
		matrix[4] -= scroll_x;
		matrix[5] -= scroll_y;
	}

	/* The group makes the SVGMatrix of the numbers. */
	for (index = 0; index < 6; index++)
		numbers[index] = vm_value_number(matrix[index]);
	error = bind_surface_group_call(realm, "SVGMatrix", "makeMatrix", numbers, 6U, result);
	return vm_pin_return(realm->heap, mark, error);
}

/* Asks the host where an element is; 0 for one that is not in a shown svg of a document with a window. */
static int
svg_geometry_ask(
	struct dom_element *element,
	double near[6],
	double screen[6],
	double box[4])
{
	struct bind_window *window;
	struct dom_document *document;
	int connected;
	int found;

	/* Only a connected element of a document that has a window and a host that lays it out. */
	document = element->node.document;
	window = document->view;
	if (window == NULL || window->detached || window->host.node_svg_matrix == NULL)
		return 0;
	connected = dom_is_inclusive_ancestor(&document->node, &element->node);
	if (!connected)
		return 0;
	found = window->host.node_svg_matrix(window->host.context, &element->node, near, screen, box);

	/* Succeeded: whether it is in one. */
	return found;
}

/* Gives a node's wrapper, or null for none. */
static int
svg_geometry_wrap(
	struct vm_realm *realm,
	const struct dom_node *node,
	vm_value *result)
{
	struct bind_window *window;
	int error;

	/* The window of the node's document; a factory's document whose window is gone uses the running one. */
	window = node != NULL ? bind_document_window(node->document) : NULL;
	if (window == NULL)
		window = bind_window_of(realm);
	if (window == NULL)
		return EINVAL;
	error = bind_wrap_or_null(window, (struct dom_node *)node, result);
	return error;
}

/* Tells whether an element makes a viewport: svg, image and symbol, and foreignObject when foreign. */
static int
svg_geometry_viewport_name(
	const struct dom_element *element,
	int foreign)
{
	int same;

	if (element->ns != DOM_NS_SVG)
		return 0;
	same = svg_geometry_is(element, "svg") || svg_geometry_is(element, "image") || svg_geometry_is(element, "symbol");
	if (!same && foreign)
		same = svg_geometry_is(element, "foreignObject");
	return same;
}

/* Reads a number the script gave a native (it passes numbers it has converted). */
static int
svg_values_number(
	const vm_value *args,
	unsigned count,
	unsigned index,
	double *number)
{
	if (index >= count || !vm_value_is_number(args[index]))
		return EINVAL;
	*number = vm_value_as_number(args[index]);
	return 0;
}

/* fround(x): x rounded to a float, as Math.fround rounds it. */
static int
svg_values_fround(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	double number;
	int error;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);

	error = svg_values_number(args, count, 0U, &number);
	if (error != 0)
		return error;

	/* Succeeded: the float nearest it. */
	*result = vm_value_number((double)(float)number);
	return 0;
}

/* sin(x), as Math.sin computes it. */
static int
svg_values_sin(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	double number;
	int error;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);

	error = svg_values_number(args, count, 0U, &number);
	if (error != 0)
		return error;

	/* Succeeded: the sine. */
	*result = vm_value_number(sin(number));
	return 0;
}

/* cos(x), as Math.cos computes it. */
static int
svg_values_cos(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	double number;
	int error;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);

	error = svg_values_number(args, count, 0U, &number);
	if (error != 0)
		return error;

	/* Succeeded: the cosine. */
	*result = vm_value_number(cos(number));
	return 0;
}

/* tan(x), as Math.tan computes it. */
static int
svg_values_tan(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	double number;
	int error;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);

	error = svg_values_number(args, count, 0U, &number);
	if (error != 0)
		return error;

	/* Succeeded: the tangent. */
	*result = vm_value_number(tan(number));
	return 0;
}

/* atan2(y, x), as Math.atan2 computes it. */
static int
svg_values_atan2(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	double y;
	double x;
	int error;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);

	error = svg_values_number(args, count, 0U, &y);
	if (error != 0)
		return error;
	error = svg_values_number(args, count, 1U, &x);
	if (error != 0)
		return error;

	/* Succeeded: the angle. */
	*result = vm_value_number(atan2(y, x));
	return 0;
}

/* svgRoot(value): whether a value is an svg element of the SVG namespace (the brand of SVGSVGElement). */
static int
svg_values_svg_root(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	const struct dom_element *element;
	int root;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);

	node = count > 0U ? bind_node_of(args[0]) : NULL;
	root = 0;
	if (node != NULL && node->type == DOM_ELEMENT) {
		element = (const struct dom_element *)node;
		root = element->ns == DOM_NS_SVG && svg_geometry_is(element, "svg");
	}

	/* Succeeded: whether it is one. */
	*result = vm_value_boolean(root);
	return 0;
}

/* floatText(x): the shortest text that reads back as the float x. */
static int
svg_values_float_text(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	char text[64];
	struct vm_string *string;
	double number;
	int error;

	UNUSED_PARAMETER(this_value);

	error = svg_values_number(args, count, 0U, &number);
	if (error != 0)
		return error;
	error = bind_svg_reflect_format(number, text, sizeof(text));
	if (error != 0)
		return error;
	string = vm_string_from_utf8(realm->heap, text, strlen(text));
	if (string == NULL)
		return ENOMEM;

	/* Succeeded: the text. */
	*result = vm_value_cell(string);
	return 0;
}

/* angleNumber(text): the number of an SVG angle's text, or NaN when it is not one. */
static int
svg_values_angle_number(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	double number;
	int unit;
	int error;

	UNUSED_PARAMETER(this_value);

	error = svg_values_angle(realm, js_argument(args, count, 0), &number, &unit);
	if (error != 0)
		return error;

	/* Succeeded: the number (NaN for a text that is not an angle). */
	*result = vm_value_number(number);
	return 0;
}

/* angleUnit(text): the unit type of an SVG angle's text (0 when it is not one). */
static int
svg_values_angle_unit(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	double number;
	int unit;
	int error;

	UNUSED_PARAMETER(this_value);

	error = svg_values_angle(realm, js_argument(args, count, 0), &number, &unit);
	if (error != 0)
		return error;

	/* Succeeded: the unit type. */
	*result = vm_value_int32(unit);
	return 0;
}

/*
 * Parses an SVG angle: a number with no unit or deg, rad or grad, white space
 * around it; empty is zero with no unit.  number is NaN and unit 0 for any
 * other text.
 */
static int
svg_values_angle(
	struct vm_realm *realm,
	vm_value given,
	double *number,
	int *unit)
{
	struct vm_string *string;
	struct wb_buffer buffer;
	const char *at;
	const char *digits;
	char text[SVG_ANGLE_TEXT_MAX];
	char *end;
	size_t length;
	double value;
	int same;
	int error;

	*number = NAN;
	*unit = 0;

	/* The text in bytes, which the script has converted to a string. */
	error = bind_to_string(realm, given, &string);
	if (error != 0)
		return error;
	wb_buffer_init(&buffer);
	error = vm_string_to_utf8(string, &buffer);
	if (error != 0) {
		wb_buffer_release(&buffer);
		return error;
	}
	length = buffer.length;
	if (length >= sizeof(text)) {
		wb_buffer_release(&buffer);
		return 0;
	}
	memcpy(text, buffer.data, length);
	text[length] = '\0';
	wb_buffer_release(&buffer);

	/* The white space around it goes. */
	at = text;
	while (*at == ' ' || *at == '\t' || *at == '\n' || *at == '\r' || *at == '\f')
		at++;
	while (length > (size_t)(at - text) && strchr(" \t\n\r\f", text[length - 1]) != NULL) {
		length--;
		text[length] = '\0';
	}
	if (*at == '\0') {
		*number = 0.0;
		*unit = SVG_ANGLE_UNSPECIFIED;
		return 0;
	}

	/* A decimal number: no hexadecimal, infinity or NaN, which strtod would take. */
	digits = at;
	if (*digits == '+' || *digits == '-')
		digits++;
	if (*digits == '.')
		digits++;
	if (*digits < '0' || *digits > '9')
		return 0;
	if (digits[0] == '0' && (digits[1] == 'x' || digits[1] == 'X'))
		return 0;
	value = strtod(at, &end);
	if (!isfinite(value))
		return 0;

	/* Its unit. */
	same = strcmp(end, "");
	if (same == 0) {
		*unit = SVG_ANGLE_UNSPECIFIED;
	} else if (strcmp(end, "deg") == 0) {
		*unit = SVG_ANGLE_DEG;
	} else if (strcmp(end, "rad") == 0) {
		*unit = SVG_ANGLE_RAD;
	} else if (strcmp(end, "grad") == 0) {
		*unit = SVG_ANGLE_GRAD;
	} else {
		return 0;
	}
	*number = (double)(float)value;

	/* Succeeded: the number and its unit. */
	return 0;
}
