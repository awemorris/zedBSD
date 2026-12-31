/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The reflection of SVG content attributes: the records an element keeps of
 * the attributes scripts have asked for, the getters of the table's members
 * of the SVG elements, and the members of the SVGAnimated* objects and of the
 * SVGRect, SVGPreserveAspectRatio and SVGTransformList objects they give.
 * Lengths are in svg-length.c, which shares these records.  The members of a
 * transform list are written in the script group "svg-values", which reads
 * the attribute through the natives here.
 *
 * Every value is read from the content attribute when it is asked for and
 * written to it, so the two never differ.  An attribute that is missing or
 * not valid reads as the value the specification gives the attribute when it
 * is not given.
 */

#include "bind/internal.h"
#include "bind/surface.h"
#include "bind/svg-reflect.h"

#include <errno.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The units a length is written in that the defaults use (SVGLength's numbers). */
#define SVG_REFLECT_UNIT_NUMBER		1
#define SVG_REFLECT_UNIT_PERCENTAGE	2

/* A record's surface number when its animated object is one of the binding's interfaces. */
#define SVG_REFLECT_NO_SURFACE		UINT32_MAX

/* How many parents an interface of an SVG element is followed up; the table's chains are far shorter. */
#define SVG_REFLECT_DEPTH		32U

/* The most a serialized rectangle or preserveAspectRatio takes. */
#define SVG_REFLECT_TEXT_MAX		160U

/* The numbers that describe one transform: the type, the count of written arguments and six arguments. */
#define SVG_REFLECT_ENTRY		8U

/* The room for transforms a list starts with. */
#define SVG_REFLECT_ENTRIES		4U

/* The room for numbers a list of points starts with. */
#define SVG_REFLECT_NUMBERS		16U

/* The values of the parts of preserveAspectRatio that are used when it is missing or not valid. */
#define SVG_REFLECT_ALIGN_DEFAULT	6
#define SVG_REFLECT_MEET_DEFAULT	1

/* One attribute whose missing value is not the general one: the interface that declares it (NULL for any), its name, and the value. */
struct svg_reflect_default {
	const char *interface;
	const char *member;
	double number;
	int unit;
};

/* One enumerated attribute: the interface that declares it (NULL for any), its name, its keywords and its value when missing. */
struct svg_reflect_enumerated {
	const char *interface;
	const char *member;
	const char *const *keywords;
	int fallback;
};

static void svg_reflect_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static const struct vm_cell_type *svg_reflect_type(void);
static int svg_reflect_make(struct dom_element *element, const struct svg_reflect_request *request, struct vm_realm *realm, struct svg_reflect **out);
static int svg_reflect_wrappers(struct svg_reflect *state, struct vm_realm *realm);
static int svg_reflect_wrapper(struct svg_reflect *state, struct vm_realm *realm, const char *interface, uint32_t *number, struct vm_object **out);
static int svg_reflect_length_wrapper(struct svg_reflect *state, int interface, struct vm_object **out);
static int svg_reflect_member(struct vm_realm *realm, vm_value this_value, int kind, vm_value *result);
static int svg_reflect_element(struct vm_realm *realm, vm_value this_value, uint32_t number, struct dom_element **element);
static int svg_reflect_named(struct vm_realm *realm, vm_value this_value, const char *name, struct dom_element **element);
static int svg_reflect_script(struct vm_realm *realm, vm_value this_value, struct dom_element **element);
static int svg_reflect_attribute_write(struct vm_realm *realm, struct dom_element *element, const char *name, vm_value value);
static void svg_reflect_missing(const struct surface_interface *entry, const struct surface_member *member, struct svg_reflect_request *request);
static int svg_reflect_keywords(const struct surface_interface *entry, const struct surface_member *member, struct svg_reflect_request *request);
static int svg_reflect_animated_this(struct vm_realm *realm, vm_value this_value, struct svg_reflect **state);
static int svg_reflect_value_this(struct vm_realm *realm, vm_value this_value, int kind, struct svg_reflect **state, int *readonly);
static int svg_reflect_callee_name(const struct vm_realm *realm, const char **name);
static int svg_reflect_animated_value(const struct svg_reflect *state, vm_value *result);
static int svg_reflect_animated_write(struct vm_realm *realm, struct svg_reflect *state, vm_value given);
static int svg_reflect_text(const struct svg_reflect *state, char **out);
static const char *svg_reflect_space(const char *text);
static const char *svg_reflect_scan(const char *text, double *number);
static int svg_reflect_read_number(const struct svg_reflect *state, double *number);
static int svg_reflect_read_integer(const struct svg_reflect *state, int32_t *number);
static int svg_reflect_read_enumeration(const struct svg_reflect *state, int *value);
static int svg_reflect_read_boolean(const struct svg_reflect *state, int *value);
static int svg_reflect_read_rect(const struct svg_reflect *state, double *numbers);
static int svg_reflect_read_aspect(const struct svg_reflect *state, int *align, int *meet);
static const char *svg_reflect_word(const char *text, const char *const *words, int *found);
static int svg_reflect_read_transforms(const struct svg_reflect *state, double **entries, uint32_t *count);
static const char *svg_reflect_transform(const char *text, double *entry);
static int svg_reflect_list(struct vm_realm *realm, struct svg_reflect *state, int readonly, vm_value *result);
static int svg_reflect_list_this(struct vm_realm *realm, vm_value this_value, struct svg_reflect **state);
static int svg_reflect_points_member(struct vm_realm *realm, vm_value this_value, int readonly, vm_value *result);
static int svg_reflect_read_points(const struct svg_reflect *state, double **numbers, uint32_t *count);
static int svg_reflect_numbers(struct vm_realm *realm, const double *numbers, uint32_t length, vm_value *result);
static int svg_reflect_float(struct vm_realm *realm, vm_value given, double *number);
static int svg_reflect_format_rect(const double *numbers, char *text, size_t capacity);

/* The missing values that are not zero; each is what the element's specification says the attribute is when it is not given. */
static const struct svg_reflect_default svg_reflect_defaults[] = {
	{ "SVGSVGElement", "width", 100, SVG_REFLECT_UNIT_PERCENTAGE },
	{ "SVGSVGElement", "height", 100, SVG_REFLECT_UNIT_PERCENTAGE },
	{ "SVGLinearGradientElement", "x1", 0, SVG_REFLECT_UNIT_PERCENTAGE },
	{ "SVGLinearGradientElement", "y1", 0, SVG_REFLECT_UNIT_PERCENTAGE },
	{ "SVGLinearGradientElement", "x2", 100, SVG_REFLECT_UNIT_PERCENTAGE },
	{ "SVGLinearGradientElement", "y2", 0, SVG_REFLECT_UNIT_PERCENTAGE },
	{ "SVGRadialGradientElement", "cx", 50, SVG_REFLECT_UNIT_PERCENTAGE },
	{ "SVGRadialGradientElement", "cy", 50, SVG_REFLECT_UNIT_PERCENTAGE },
	{ "SVGRadialGradientElement", "r", 50, SVG_REFLECT_UNIT_PERCENTAGE },
	{ "SVGRadialGradientElement", "fx", 50, SVG_REFLECT_UNIT_PERCENTAGE },
	{ "SVGRadialGradientElement", "fy", 50, SVG_REFLECT_UNIT_PERCENTAGE },
	{ "SVGRadialGradientElement", "fr", 0, SVG_REFLECT_UNIT_PERCENTAGE },
	{ "SVGMaskElement", "x", -10, SVG_REFLECT_UNIT_PERCENTAGE },
	{ "SVGMaskElement", "y", -10, SVG_REFLECT_UNIT_PERCENTAGE },
	{ "SVGMaskElement", "width", 120, SVG_REFLECT_UNIT_PERCENTAGE },
	{ "SVGMaskElement", "height", 120, SVG_REFLECT_UNIT_PERCENTAGE },
	{ "SVGFilterElement", "x", -10, SVG_REFLECT_UNIT_PERCENTAGE },
	{ "SVGFilterElement", "y", -10, SVG_REFLECT_UNIT_PERCENTAGE },
	{ "SVGFilterElement", "width", 120, SVG_REFLECT_UNIT_PERCENTAGE },
	{ "SVGFilterElement", "height", 120, SVG_REFLECT_UNIT_PERCENTAGE },
	{ "SVGMarkerElement", "markerWidth", 3, SVG_REFLECT_UNIT_NUMBER },
	{ "SVGMarkerElement", "markerHeight", 3, SVG_REFLECT_UNIT_NUMBER },
	{ "SVGFEDropShadowElement", "dx", 2, SVG_REFLECT_UNIT_NUMBER },
	{ "SVGFEDropShadowElement", "dy", 2, SVG_REFLECT_UNIT_NUMBER },
	{ NULL, "surfaceScale", 1, SVG_REFLECT_UNIT_NUMBER },
	{ NULL, "diffuseConstant", 1, SVG_REFLECT_UNIT_NUMBER },
	{ NULL, "specularConstant", 1, SVG_REFLECT_UNIT_NUMBER },
	{ NULL, "specularExponent", 1, SVG_REFLECT_UNIT_NUMBER },
	{ NULL, "slope", 1, SVG_REFLECT_UNIT_NUMBER },
	{ NULL, "amplitude", 1, SVG_REFLECT_UNIT_NUMBER },
	{ NULL, "exponent", 1, SVG_REFLECT_UNIT_NUMBER },
	{ NULL, "divisor", 1, SVG_REFLECT_UNIT_NUMBER },
	{ NULL, "numOctaves", 1, SVG_REFLECT_UNIT_NUMBER },
	{ NULL, NULL, 0, 0 }
};

/* The keywords of the units of a coordinate system; their values count from 1. */
static const char *const svg_reflect_units[] = { "userSpaceOnUse", "objectBoundingBox", NULL };

/* The keywords of a gradient's spreadMethod. */
static const char *const svg_reflect_spread[] = { "pad", "reflect", "repeat", NULL };

/* The keywords of a marker's markerUnits. */
static const char *const svg_reflect_marker_units[] = { "userSpaceOnUse", "strokeWidth", NULL };

/* The keywords of the blend modes of feBlend, in the order of SVG_FEBLEND_MODE_*. */
static const char *const svg_reflect_blend[] = {
	"normal", "multiply", "screen", "darken", "lighten", "overlay", "color-dodge", "color-burn", "hard-light", "soft-light",
	"difference", "exclusion", "hue", "saturation", "color", "luminosity", NULL
};

/* The keywords of the operators of feComposite. */
static const char *const svg_reflect_composite[] = { "over", "in", "out", "atop", "xor", "arithmetic", NULL };

/* The keywords of the operators of feMorphology. */
static const char *const svg_reflect_morphology[] = { "erode", "dilate", NULL };

/* The keywords of the types of feColorMatrix. */
static const char *const svg_reflect_matrix[] = { "matrix", "saturate", "hueRotate", "luminanceToAlpha", NULL };

/* The keywords of the types of a component transfer function. */
static const char *const svg_reflect_transfer[] = { "identity", "table", "discrete", "linear", "gamma", NULL };

/* The keywords of the types of feTurbulence. */
static const char *const svg_reflect_turbulence[] = { "fractalNoise", "turbulence", NULL };

/* The keywords of feTurbulence's stitchTiles. */
static const char *const svg_reflect_stitch[] = { "stitch", "noStitch", NULL };

/* The keywords of feConvolveMatrix's edgeMode. */
static const char *const svg_reflect_edge[] = { "duplicate", "wrap", "none", NULL };

/* The keywords of feDisplacementMap's channel selectors. */
static const char *const svg_reflect_channel[] = { "R", "G", "B", "A", NULL };

/* The enumerated attributes, the particular interface of a name before the general one. */
static const struct svg_reflect_enumerated svg_reflect_enumerations[] = {
	{ NULL, "gradientUnits", svg_reflect_units, 2 },
	{ NULL, "maskUnits", svg_reflect_units, 2 },
	{ NULL, "filterUnits", svg_reflect_units, 2 },
	{ NULL, "patternUnits", svg_reflect_units, 2 },
	{ NULL, "clipPathUnits", svg_reflect_units, 1 },
	{ NULL, "maskContentUnits", svg_reflect_units, 1 },
	{ NULL, "primitiveUnits", svg_reflect_units, 1 },
	{ NULL, "patternContentUnits", svg_reflect_units, 1 },
	{ NULL, "spreadMethod", svg_reflect_spread, 1 },
	{ NULL, "markerUnits", svg_reflect_marker_units, 2 },
	{ NULL, "mode", svg_reflect_blend, 1 },
	{ "SVGFECompositeElement", "operator", svg_reflect_composite, 1 },
	{ "SVGFEMorphologyElement", "operator", svg_reflect_morphology, 1 },
	{ "SVGFEColorMatrixElement", "type", svg_reflect_matrix, 1 },
	{ "SVGComponentTransferFunctionElement", "type", svg_reflect_transfer, 1 },
	{ "SVGFETurbulenceElement", "type", svg_reflect_turbulence, 2 },
	{ NULL, "stitchTiles", svg_reflect_stitch, 2 },
	{ NULL, "edgeMode", svg_reflect_edge, 1 },
	{ NULL, "xChannelSelector", svg_reflect_channel, 4 },
	{ NULL, "yChannelSelector", svg_reflect_channel, 4 },
	{ NULL, NULL, NULL, 0 }
};

/* The keywords of preserveAspectRatio's alignment, in the order of SVG_PRESERVEASPECTRATIO_*. */
static const char *const svg_reflect_alignments[] = {
	"none", "xMinYMin", "xMidYMin", "xMaxYMin", "xMinYMid", "xMidYMid", "xMaxYMid", "xMinYMax", "xMidYMax", "xMaxYMax", NULL
};

/* The keywords of preserveAspectRatio's second part, in the order of SVG_MEETORSLICE_*. */
static const char *const svg_reflect_meet[] = { "meet", "slice", NULL };

/*
 * Gives the element's record of an attribute, making it and its wrappers the
 * first time, so that every later read finds the same objects.  realm is the
 * running one, used for the wrappers only when the element's document has no
 * window of its own.
 */
int
bind_svg_reflect_state(
	struct dom_element *element,
	const struct svg_reflect_request *request,
	struct vm_realm *realm,
	struct svg_reflect **state)
{
	struct svg_reflect *found;
	struct vm_cell *cell;
	int same;
	int error;

	/* A record made before for the same attribute and kind. */
	for (cell = element->svg_reflect;
	     cell != NULL;
	     cell = found->next) {
		found = (struct svg_reflect *)cell;
		if (found->kind != request->kind)
			continue;
		same = strcmp(found->attribute, request->attribute);
		if (same == 0) {
			*state = found;
			return 0;
		}
	}

	/* A new one, published only when all its objects exist. */
	error = svg_reflect_make(element, request, realm, state);
	if (error != 0)
		return error;

	/* Succeeded: the record is the element's. */
	return 0;
}

/*
 * Makes a value of no attribute: a record on no element's list, which only its
 * wrapper keeps.  The element gives the window whose prototype it has.
 */
int
bind_svg_reflect_detached(
	struct dom_element *element,
	int kind,
	const double *parts,
	struct vm_realm *realm,
	struct vm_object **object)
{
	struct vm_heap *heap;
	struct svg_reflect *state;
	struct vm_cell *owner_root;
	struct vm_cell *state_root;
	const struct vm_cell_type *type;
	uint32_t number;
	int index;
	int error;

	/* The element lives while the record and the wrapper are allocated. */
	heap = element->node.document->heap;
	owner_root = &element->node.cell;
	error = vm_heap_add_root(heap, &owner_root);
	if (error != 0)
		return error;

	/* A record of the kind, with every field the tracer reads set. */
	type = svg_reflect_type();
	state = vm_heap_alloc(heap, type, sizeof(*state));
	if (state == NULL) {
		vm_heap_remove_root(heap, &owner_root);
		return ENOMEM;
	}
	memset((char *)state + sizeof(state->cell), 0, sizeof(*state) - sizeof(state->cell));
	state->owner = element;
	state->attribute = "";
	state->kind = kind;
	state->number = SVG_REFLECT_NO_SURFACE;
	state->detached = 1;
	state->own_unit = 1;
	for (index = 0; index < (kind == SVG_REFLECT_RECT ? 4 : 1); index++)
		state->own[index] = parts[index];

	/* The record lives while its wrapper is allocated. */
	state_root = &state->cell;
	error = vm_heap_add_root(heap, &state_root);
	if (error != 0) {
		vm_heap_remove_root(heap, &owner_root);
		return error;
	}

	/* The one object of the value, which is writable. */
	number = 0;
	if (kind == SVG_REFLECT_RECT)
		error = svg_reflect_wrapper(state, realm, "SVGRect", &number, &state->base);
	else
		error = svg_reflect_length_wrapper(state, BIND_SVG_LENGTH, &state->base);
	if (error == 0)
		vm_heap_barrier(heap, &state->cell, state->base);

	vm_heap_remove_root(heap, &state_root);
	vm_heap_remove_root(heap, &owner_root);
	if (error != 0)
		return error;

	/* Succeeded: the wrapper holds the record. */
	*object = state->base;
	return 0;
}

/* Gives the record a wrapper object holds; any other receiver is a TypeError. */
int
bind_svg_reflect_this(
	struct vm_realm *realm,
	vm_value receiver,
	struct svg_reflect **state,
	struct vm_object **object)
{
	struct vm_object *wrapper;
	struct vm_cell *cell;
	const struct vm_cell_type *type;
	int valid;
	int error;

	/* Only an object can be a wrapper. */
	valid = vm_value_is_object(receiver);
	if (!valid) {
		error = bind_throw_illegal(realm);
		return error;
	}

	/* A platform object with a private cell; a page's imitation has neither. */
	wrapper = vm_object_of(receiver);
	valid = vm_value_is_cell(wrapper->internal);
	if (wrapper->kind != VM_KIND_PLATFORM || !valid) {
		error = bind_throw_illegal(realm);
		return error;
	}

	/* The cell must be one of these records, told by its type. */
	cell = vm_value_as_cell(wrapper->internal);
	type = svg_reflect_type();
	if (cell->type != type) {
		error = bind_throw_illegal(realm);
		return error;
	}

	/* Succeeded: the record and the wrapper are found. */
	*state = (struct svg_reflect *)cell;
	*object = wrapper;
	return 0;
}

/*
 * Writes a float as the shortest decimal (of six to nine significant digits)
 * that reads back as the same float, so that 0.1 is written "0.1".
 */
int
bind_svg_reflect_format(
	double number,
	char *text,
	size_t capacity)
{
	float wanted;
	float read;
	int precision;
	int length;

	/* A negative zero is written without its sign. */
	wanted = (float)number;
	if (wanted == 0)
		wanted = 0;

	/* Nine digits always read back, so the loop ends with a text that does. */
	for (precision = 6; precision <= 9; precision++) {
		length = snprintf(text, capacity, "%.*g", precision, (double)wanted);
		if (length < 0 || (size_t)length >= capacity)
			return EOVERFLOW;
		read = (float)strtod(text, NULL);
		if (read == wanted)
			break;
	}

	/* Succeeded: the text of the float. */
	return 0;
}

/* Writes text to the record's content attribute through the DOM's ordinary mutation. */
int
bind_svg_reflect_write(
	struct svg_reflect *state,
	const char *text)
{
	struct vm_heap *heap;
	struct vm_string *name;
	struct vm_string *value;
	int error;

	/* The attribute's name and its new value. */
	heap = state->owner->node.document->heap;
	name = vm_atom_from_ascii(heap, state->attribute);
	if (name == NULL)
		return ENOMEM;
	value = vm_string_fixed_utf8(heap, text, strlen(text));
	if (value == NULL)
		return ENOMEM;

	/* Sets it, which tells the observers and the layout. */
	error = dom_element_set_attribute(state->owner, name, value);
	if (error != 0)
		return error;

	/* Succeeded: the attribute holds the text. */
	return 0;
}

/* The getter of every SVGAnimatedLength member of the table's SVG elements. */
int
bind_svg_reflect_length(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element's record of the member's attribute, as a length. */
	error = svg_reflect_member(realm, this_value, SVG_REFLECT_LENGTH, result);
	if (error != 0)
		return error;

	/* Succeeded: the same object every time. */
	return 0;
}

/* The getter of every SVGAnimatedNumber member of the table's SVG elements. */
int
bind_svg_reflect_number(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element's record of the member's attribute, as a number. */
	error = svg_reflect_member(realm, this_value, SVG_REFLECT_NUMBER, result);
	if (error != 0)
		return error;

	/* Succeeded: the same object every time. */
	return 0;
}

/* The getter of every SVGAnimatedInteger member of the table's SVG elements. */
int
bind_svg_reflect_integer(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element's record of the member's attribute, as an integer. */
	error = svg_reflect_member(realm, this_value, SVG_REFLECT_INTEGER, result);
	if (error != 0)
		return error;

	/* Succeeded: the same object every time. */
	return 0;
}

/* The getter of every SVGAnimatedEnumeration member of the table's SVG elements. */
int
bind_svg_reflect_enumeration(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element's record of the member's attribute, as an enumeration. */
	error = svg_reflect_member(realm, this_value, SVG_REFLECT_ENUMERATION, result);
	if (error != 0)
		return error;

	/* Succeeded: the same object every time. */
	return 0;
}

/* The getter of every SVGAnimatedBoolean member of the table's SVG elements. */
int
bind_svg_reflect_boolean(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element's record of the member's attribute, as a boolean. */
	error = svg_reflect_member(realm, this_value, SVG_REFLECT_BOOLEAN, result);
	if (error != 0)
		return error;

	/* Succeeded: the same object every time. */
	return 0;
}

/* The getter of viewBox, an SVGAnimatedRect. */
int
bind_svg_reflect_rect(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element's record of viewBox. */
	error = svg_reflect_member(realm, this_value, SVG_REFLECT_RECT, result);
	if (error != 0)
		return error;

	/* Succeeded: the same object every time. */
	return 0;
}

/* The getter of preserveAspectRatio, an SVGAnimatedPreserveAspectRatio. */
int
bind_svg_reflect_aspect(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element's record of preserveAspectRatio. */
	error = svg_reflect_member(realm, this_value, SVG_REFLECT_ASPECT, result);
	if (error != 0)
		return error;

	/* Succeeded: the same object every time. */
	return 0;
}

/* The getter of the transform lists (transform, gradientTransform, patternTransform). */
int
bind_svg_reflect_transforms(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element's record of the member's attribute, as a list of transforms. */
	error = svg_reflect_member(realm, this_value, SVG_REFLECT_TRANSFORMS, result);
	if (error != 0)
		return error;

	/* Succeeded: the same object every time. */
	return 0;
}

/* The points of a polygon or polyline: the list a script writes. */
int
bind_svg_reflect_points(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element's writable list. */
	error = svg_reflect_points_member(realm, this_value, 0, result);
	if (error != 0)
		return error;

	/* Succeeded: the same list every time. */
	return 0;
}

/* The animatedPoints of a polygon or polyline: the read-only list of the same points. */
int
bind_svg_reflect_animated_points(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element's read-only list. */
	error = svg_reflect_points_member(realm, this_value, 1, result);
	if (error != 0)
		return error;

	/* Succeeded: the same list every time. */
	return 0;
}

/* requiredExtensions and systemLanguage of the table's elements. */
int
bind_svg_reflect_strings(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct surface_interface *entry;
	const struct surface_member *member;
	struct dom_element *element;
	uint32_t number;
	uint32_t index;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The member the running function is for, whose name is the attribute's. */
	error = bind_surface_callee(realm, &number, &index);
	if (error != 0)
		return error;
	entry = bind_surface_entry(number);
	member = bind_surface_entry_member(entry, index);
	if (member == NULL)
		return EINVAL;

	/* The receiver must be an element of the interface that declares it. */
	element = NULL;
	error = svg_reflect_element(realm, this_value, number, &element);
	if (error != 0)
		return error;

	/* Its list. */
	error = bind_svg_reflect_strings_of(element, member->name, realm, result);
	if (error != 0)
		return error;

	/* Succeeded: the same list every time. */
	return 0;
}

/* Gives the list of strings of an element's attribute. */
int
bind_svg_reflect_strings_of(
	struct dom_element *element,
	const char *attribute,
	struct vm_realm *realm,
	vm_value *result)
{
	struct svg_reflect_request request;
	struct svg_reflect *state;
	int error;

	/* The element's record of the attribute. */
	memset(&request, 0, sizeof(request));
	request.attribute = attribute;
	request.kind = SVG_REFLECT_STRINGS;
	state = NULL;
	error = bind_svg_reflect_state(element, &request, realm, &state);
	if (error != 0)
		return error;

	/* The list its script group makes of the record. */
	error = svg_reflect_list(realm, state, 0, result);
	if (error != 0)
		return error;

	/* Succeeded: the list. */
	return 0;
}

/*
 * The href of an element of the table that refers to another (a gradient, a
 * pattern, a filter, an mpath, an feImage, a script): the SVGAnimatedString
 * the script's hook keeps for the element.
 */
int
bind_svg_reflect_href(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_element *element;
	uint32_t number;
	uint32_t index;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The receiver must be an element of the interface the running member is of. */
	error = bind_surface_callee(realm, &number, &index);
	if (error != 0)
		return error;
	element = NULL;
	error = svg_reflect_element(realm, this_value, number, &element);
	if (error != 0)
		return error;

	/* A realm without the prelude has no handles. */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	if (window->svg_string_hook == NULL)
		return 0;

	/* Succeeded or not: the hook answers. */
	return vm_call(realm, vm_value_cell(window->svg_string_hook), VM_VALUE_UNDEFINED, &this_value, 1U, result);
}

/* The type of an SVG script: the attribute as it is, empty when there is none. */
int
bind_svg_script_type_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_string *value;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The script element. */
	element = NULL;
	error = svg_reflect_script(realm, this_value, &element);
	if (error != 0)
		return error;

	/* Its attribute. */
	value = dom_attribute_ascii(element, "type");
	if (value == NULL) {
		error = bind_string(realm, "", result);
		if (error != 0)
			return error;
		return 0;
	}

	/* Succeeded: the type attribute's text. */
	*result = vm_value_cell(value);
	return 0;
}

/* Writes the type attribute of an SVG script. */
int
bind_svg_script_type_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	int error;

	/* The script element. */
	*result = VM_VALUE_UNDEFINED;
	element = NULL;
	error = svg_reflect_script(realm, this_value, &element);
	if (error != 0)
		return error;

	/* Succeeded or not: the value as a string in the attribute. */
	return svg_reflect_attribute_write(realm, element, "type", js_argument(args, count, 0));
}

/* Whether an SVG script is async: its attribute is there (unlike an HTML script, one a script made is not async without it). */
int
bind_svg_script_async_get(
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

	/* The script element. */
	element = NULL;
	error = svg_reflect_script(realm, this_value, &element);
	if (error != 0)
		return error;

	/* Succeeded: the attribute's presence. */
	*result = vm_value_boolean(dom_attribute_ascii(element, "async") != NULL);
	return 0;
}

/* Adds or removes the async attribute of an SVG script. */
int
bind_svg_script_async_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_string *name;
	vm_value empty;
	int asynchronous;
	int error;

	/* The script element. */
	*result = VM_VALUE_UNDEFINED;
	element = NULL;
	error = svg_reflect_script(realm, this_value, &element);
	if (error != 0)
		return error;

	/* True adds the attribute with an empty value. */
	asynchronous = vm_to_boolean(js_argument(args, count, 0));
	if (asynchronous) {
		error = bind_string(realm, "", &empty);
		if (error != 0)
			return error;
		error = svg_reflect_attribute_write(realm, element, "async", empty);
		return error;
	}

	/* False removes it. */
	name = vm_atom_from_ascii(realm->heap, "async");
	if (name == NULL)
		return ENOMEM;
	error = dom_element_remove_attribute(element, name);
	if (error != 0 && error != ENOENT)
		return error;

	/* Succeeded: the attribute is gone. */
	return 0;
}

/* The preserveAspectRatio of an SVG image, the same object every time. */
int
bind_svg_image_aspect_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct svg_reflect_request request;
	struct svg_reflect *state;
	struct dom_element *element;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The image element. */
	element = NULL;
	error = svg_reflect_named(realm, this_value, "image", &element);
	if (error != 0)
		return error;

	/* Its record of the attribute. */
	memset(&request, 0, sizeof(request));
	request.attribute = "preserveAspectRatio";
	request.fallback_unit = SVG_REFLECT_UNIT_NUMBER;
	request.kind = SVG_REFLECT_ASPECT;
	state = NULL;
	error = bind_svg_reflect_state(element, &request, realm, &state);
	if (error != 0)
		return error;

	/* Succeeded: the record's SVGAnimatedPreserveAspectRatio. */
	*result = vm_value_cell(state->animated);
	return 0;
}

/* baseVal of an SVGAnimated* object: the value itself, or the writable object of it. */
int
bind_svg_animated_base_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct svg_reflect *state;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The record of a wrapper of the getter's interface. */
	state = NULL;
	error = svg_reflect_animated_this(realm, this_value, &state);
	if (error != 0)
		return error;

	/* A transform list is the object its script group makes of the writable one. */
	if (state->kind == SVG_REFLECT_TRANSFORMS) {
		error = svg_reflect_list(realm, state, 0, result);
		if (error != 0)
			return error;
		return 0;
	}

	/* A rectangle and an aspect ratio are objects; the others are the value. */
	if (state->base != NULL) {
		*result = vm_value_cell(state->base);
		return 0;
	}

	/* The value the attribute has now. */
	error = svg_reflect_animated_value(state, result);
	if (error != 0)
		return error;

	/* Succeeded: the attribute's value. */
	return 0;
}

/* animVal of an SVGAnimated* object: the value itself, or the read-only object of it. */
int
bind_svg_animated_anim_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct svg_reflect *state;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The record of a wrapper of the getter's interface. */
	state = NULL;
	error = svg_reflect_animated_this(realm, this_value, &state);
	if (error != 0)
		return error;

	/* A transform list is the object its script group makes of the read-only one. */
	if (state->kind == SVG_REFLECT_TRANSFORMS) {
		error = svg_reflect_list(realm, state, 1, result);
		if (error != 0)
			return error;
		return 0;
	}

	/* A rectangle and an aspect ratio are objects; the others are the value. */
	if (state->animation != NULL) {
		*result = vm_value_cell(state->animation);
		return 0;
	}

	/* The value the attribute has now. */
	error = svg_reflect_animated_value(state, result);
	if (error != 0)
		return error;

	/* Succeeded: the attribute's value. */
	return 0;
}

/* The setter of baseVal of an SVGAnimatedNumber, Integer, Enumeration or Boolean. */
int
bind_svg_animated_base_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct svg_reflect *state;
	struct vm_cell *root;
	int error;

	/* The record of a wrapper of the setter's interface. */
	*result = VM_VALUE_UNDEFINED;
	state = NULL;
	error = svg_reflect_animated_this(realm, this_value, &state);
	if (error != 0)
		return error;

	/* Converting the value may run a page's script, which the record lives through. */
	root = &state->cell;
	error = vm_heap_add_root(realm->heap, &root);
	if (error != 0)
		return error;

	/* Converts and writes the value. */
	error = svg_reflect_animated_write(realm, state, js_argument(args, count, 0));
	vm_heap_remove_root(realm->heap, &root);
	if (error != 0)
		return error;

	/* Succeeded: the attribute holds the value. */
	return 0;
}

/* The getter of x, y, width and height of the SVGRect of a viewBox. */
int
bind_svg_rect_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct svg_reflect *state;
	const char *name;
	double numbers[4];
	int readonly;
	int same;
	int part;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A rectangle of a viewBox, and which of its parts is asked for. */
	state = NULL;
	error = svg_reflect_value_this(realm, this_value, SVG_REFLECT_RECT, &state, &readonly);
	if (error != 0)
		return error;
	name = NULL;
	error = svg_reflect_callee_name(realm, &name);
	if (error != 0)
		return error;

	/* The part's place in the viewBox, by the member's name. */
	part = 0;
	same = strcmp(name, "y");
	if (same == 0)
		part = 1;
	same = strcmp(name, "width");
	if (same == 0)
		part = 2;
	same = strcmp(name, "height");
	if (same == 0)
		part = 3;

	/* The viewBox as the attribute has it now. */
	error = svg_reflect_read_rect(state, numbers);
	if (error != 0)
		return error;

	/* Succeeded: the part's number. */
	*result = vm_value_number(numbers[part]);
	return 0;
}

/* The setter of x, y, width and height of the SVGRect of a viewBox. */
int
bind_svg_rect_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct svg_reflect *state;
	struct vm_cell *root;
	const char *name;
	char text[SVG_REFLECT_TEXT_MAX];
	double numbers[4];
	double number;
	int readonly;
	int same;
	int part;
	int error;

	/* A rectangle of a viewBox, and which of its parts is set. */
	*result = VM_VALUE_UNDEFINED;
	state = NULL;
	error = svg_reflect_value_this(realm, this_value, SVG_REFLECT_RECT, &state, &readonly);
	if (error != 0)
		return error;
	name = NULL;
	error = svg_reflect_callee_name(realm, &name);
	if (error != 0)
		return error;

	/* The part's place in the viewBox, by the member's name. */
	part = 0;
	same = strcmp(name, "y");
	if (same == 0)
		part = 1;
	same = strcmp(name, "width");
	if (same == 0)
		part = 2;
	same = strcmp(name, "height");
	if (same == 0)
		part = 3;

	/* The value, whose conversion may run a page's script, which the record lives through. */
	root = &state->cell;
	error = vm_heap_add_root(realm->heap, &root);
	if (error != 0)
		return error;

	number = 0;
	error = svg_reflect_float(realm, js_argument(args, count, 0), &number);
	if (error == 0 && readonly)
		error = bind_throw_dom(realm, "NoModificationAllowedError", "The animated SVG rectangle is read-only.");

	/* A detached rectangle keeps the part itself; the viewBox is written back as the conversion left it, with the part replaced. */
	if (error == 0 && state->detached) {
		state->own[part] = number;
	} else if (error == 0) {
		error = svg_reflect_read_rect(state, numbers);
		if (error == 0) {
			numbers[part] = number;
			error = svg_reflect_format_rect(numbers, text, sizeof(text));
		}
		if (error == 0)
			error = bind_svg_reflect_write(state, text);
	}

	vm_heap_remove_root(realm->heap, &root);
	if (error != 0)
		return error;

	/* Succeeded: the attribute holds the rectangle. */
	return 0;
}

/* The getter of align and meetOrSlice of an SVGPreserveAspectRatio. */
int
bind_svg_aspect_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct svg_reflect *state;
	const char *name;
	int readonly;
	int align;
	int meet;
	int same;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A preserveAspectRatio object, and which of its parts is asked for. */
	state = NULL;
	error = svg_reflect_value_this(realm, this_value, SVG_REFLECT_ASPECT, &state, &readonly);
	if (error != 0)
		return error;
	name = NULL;
	error = svg_reflect_callee_name(realm, &name);
	if (error != 0)
		return error;

	/* The two parts as the attribute has them now. */
	error = svg_reflect_read_aspect(state, &align, &meet);
	if (error != 0)
		return error;

	/* Succeeded: the part's number. */
	same = strcmp(name, "align");
	if (same == 0)
		*result = vm_value_int32(align);
	else
		*result = vm_value_int32(meet);
	return 0;
}

/* The setter of align and meetOrSlice of an SVGPreserveAspectRatio. */
int
bind_svg_aspect_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct svg_reflect *state;
	struct vm_cell *root;
	const char *name;
	char text[SVG_REFLECT_TEXT_MAX];
	double number;
	double whole;
	int readonly;
	int align;
	int meet;
	int most;
	int finite;
	int same;
	int value;
	int length;
	int error;

	/* A preserveAspectRatio object, and which of its parts is set. */
	*result = VM_VALUE_UNDEFINED;
	state = NULL;
	error = svg_reflect_value_this(realm, this_value, SVG_REFLECT_ASPECT, &state, &readonly);
	if (error != 0)
		return error;
	name = NULL;
	error = svg_reflect_callee_name(realm, &name);
	if (error != 0)
		return error;

	/* The value as an unsigned short, whose conversion may run a page's script, which the record lives through. */
	root = &state->cell;
	error = vm_heap_add_root(realm->heap, &root);
	if (error != 0)
		return error;

	number = 0;
	value = 0;
	error = vm_to_number(realm, js_argument(args, count, 0), &number);
	if (error == 0) {
		finite = isfinite(number);
		if (finite) {
			whole = fmod(trunc(number), 65536.0);
			if (whole < 0)
				whole += 65536.0;
			value = (int)whole;
		}
	}

	/* A read-only object, and then a number the part does not have, are refused. */
	if (error == 0 && readonly)
		error = bind_throw_dom(realm, "NoModificationAllowedError", "The animated preserveAspectRatio is read-only.");
	most = 2;
	same = strcmp(name, "align");
	if (same == 0)
		most = 10;
	if (error == 0 && (value < 1 || value > most))
		error = bind_throw_dom(realm, "NotSupportedError", "The preserveAspectRatio value is not one that can be set.");

	/* The attribute as the conversion left it, with the part replaced, written back. */
	align = SVG_REFLECT_ALIGN_DEFAULT;
	meet = SVG_REFLECT_MEET_DEFAULT;
	if (error == 0)
		error = svg_reflect_read_aspect(state, &align, &meet);
	if (error == 0) {
		if (same == 0)
			align = value;
		else
			meet = value;
		length = snprintf(text, sizeof(text), "%s %s", svg_reflect_alignments[align - 1], svg_reflect_meet[meet - 1]);
		if (length < 0 || (size_t)length >= sizeof(text))
			error = EOVERFLOW;
		else
			error = bind_svg_reflect_write(state, text);
	}

	vm_heap_remove_root(realm->heap, &root);
	if (error != 0)
		return error;

	/* Succeeded: the attribute holds the alignment. */
	return 0;
}

/*
 * The native "attributeText" of the group "svg-values": the text of the
 * attribute of a list's object (the first argument), or null when the element
 * has none.
 */
int
bind_svg_list_text(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct vm_string *value;
	struct svg_reflect *state;
	int error;

	UNUSED_PARAMETER(this_value);

	/* A list. */
	state = NULL;
	error = svg_reflect_list_this(realm, js_argument(args, count, 0), &state);
	if (error != 0)
		return error;

	/* The attribute's own string. */
	value = dom_attribute_ascii(state->owner, state->attribute);
	if (value == NULL) {
		*result = VM_VALUE_NULL;
		return 0;
	}

	/* Succeeded: the text. */
	*result = vm_value_cell((void *)value);
	return 0;
}

/*
 * The native "transformRead" of the group "svg-values": an array of the
 * transforms the attribute of a transform list's object lists, eight numbers
 * for each (see svg_reflect_transform), empty when the text is not valid.
 */
int
bind_svg_transforms_read(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct svg_reflect *state;
	double *entries;
	uint32_t total;
	int readonly;
	int error;

	UNUSED_PARAMETER(this_value);

	/* A transform list. */
	state = NULL;
	error = svg_reflect_value_this(realm, js_argument(args, count, 0), SVG_REFLECT_TRANSFORMS, &state, &readonly);
	if (error != 0)
		return error;

	/* What the attribute lists now. */
	entries = NULL;
	total = 0;
	error = svg_reflect_read_transforms(state, &entries, &total);
	if (error != 0)
		return error;

	/* The array of the numbers. */
	error = svg_reflect_numbers(realm, entries, total * SVG_REFLECT_ENTRY, result);
	free(entries);
	if (error != 0)
		return error;

	/* Succeeded: the transforms. */
	return 0;
}

/*
 * The native "pointsRead" of the group "svg-values": an array of the points
 * the attribute of a list's object lists, x and y of each.
 */
int
bind_svg_points_read(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct svg_reflect *state;
	double *numbers;
	uint32_t total;
	int readonly;
	int error;

	UNUSED_PARAMETER(this_value);

	/* A list of points. */
	state = NULL;
	error = svg_reflect_value_this(realm, js_argument(args, count, 0), SVG_REFLECT_POINTS, &state, &readonly);
	if (error != 0)
		return error;

	/* What the attribute lists now. */
	numbers = NULL;
	total = 0;
	error = svg_reflect_read_points(state, &numbers, &total);
	if (error != 0)
		return error;

	/* The array of the numbers. */
	error = svg_reflect_numbers(realm, numbers, total, result);
	free(numbers);
	if (error != 0)
		return error;

	/* Succeeded: the points. */
	return 0;
}

/*
 * The native "attributeWrite" of the group "svg-values": writes the second
 * argument's string to the attribute of a list's object, or removes the
 * attribute when it is null.
 */
int
bind_svg_list_write(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct svg_reflect *state;
	struct vm_string *name;
	struct vm_string *text;
	vm_value given;
	int string;
	int error;

	UNUSED_PARAMETER(this_value);

	/* A list. */
	state = NULL;
	error = svg_reflect_list_this(realm, js_argument(args, count, 0), &state);
	if (error != 0)
		return error;

	/* The attribute's name. */
	name = vm_atom_from_ascii(state->owner->node.document->heap, state->attribute);
	if (name == NULL)
		return ENOMEM;

	/* Null takes the attribute away, which is done when it has none. */
	*result = VM_VALUE_UNDEFINED;
	given = js_argument(args, count, 1);
	if (given == VM_VALUE_NULL) {
		dom_element_remove_attribute(state->owner, name);
		return 0;
	}

	/* The text, read after the name was made (an argument keeps it). */
	string = vm_value_is_string(given);
	if (!string)
		return EINVAL;
	text = (struct vm_string *)vm_value_as_cell(given);

	/* Sets it, which tells the observers and the layout. */
	error = dom_element_set_attribute(state->owner, name, text);
	if (error != 0)
		return error;

	/* Succeeded: the attribute holds the text. */
	return 0;
}

/* Traces the element, the next record and the wrappers, so that any one of them keeps the others. */
static void
svg_reflect_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct svg_reflect *state;

	/* The element, which traces its document and so the prototypes. */
	state = (struct svg_reflect *)cell;
	vm_visit_fixed(visitor, &state->owner->node.cell);

	/* The element's other records. */
	if (state->next != NULL)
		vm_visit_fixed(visitor, state->next);

	/* The wrappers made so far (a record is traced while it is being made). */
	if (state->animated != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, state->animated);
	if (state->base != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, state->base);
	if (state->animation != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, state->animation);
}

/* The one type of the records, by whose identity a wrapper's cell is told. */
static const struct vm_cell_type *
svg_reflect_type(
	void)
{
	/* The descriptor lives as long as the program. */
	static const struct vm_cell_type type = { "svg-reflect", svg_reflect_trace, NULL, VM_CELL_FIXED };

	/* Succeeded: the descriptor. */
	return &type;
}

/* Makes a record and its wrappers, and puts it on the element's list. */
static int
svg_reflect_make(
	struct dom_element *element,
	const struct svg_reflect_request *request,
	struct vm_realm *realm,
	struct svg_reflect **out)
{
	struct vm_heap *heap;
	struct svg_reflect *state;
	struct vm_cell *owner_root;
	struct vm_cell *state_root;
	const struct vm_cell_type *type;
	int error;

	/* The element lives while the record is allocated. */
	*out = NULL;
	heap = element->node.document->heap;
	owner_root = &element->node.cell;
	error = vm_heap_add_root(heap, &owner_root);
	if (error != 0)
		return error;

	type = svg_reflect_type();
	state = vm_heap_alloc(heap, type, sizeof(*state));
	if (state == NULL) {
		vm_heap_remove_root(heap, &owner_root);
		return ENOMEM;
	}

	/* Every field the tracer reads is set before the next allocation. */
	state->owner = element;
	state->next = NULL;
	state->attribute = request->attribute;
	state->keywords = request->keywords;
	state->fallback = request->fallback;
	state->fallback_unit = request->fallback_unit;
	state->percentage = request->percentage;
	state->kind = request->kind;
	state->number = SVG_REFLECT_NO_SURFACE;
	state->detached = 0;
	state->own_unit = 0;
	state->own[0] = 0;
	state->own[1] = 0;
	state->own[2] = 0;
	state->own[3] = 0;
	state->animated = NULL;
	state->base = NULL;
	state->animation = NULL;

	/* The record lives while its wrappers are allocated. */
	state_root = &state->cell;
	error = vm_heap_add_root(heap, &state_root);
	if (error != 0) {
		vm_heap_remove_root(heap, &owner_root);
		return error;
	}

	/* Its wrappers; a failed one leaves the record unpublished. */
	error = svg_reflect_wrappers(state, realm);
	if (error == 0) {
		/* The record goes first on the element's list, which is read only from here on. */
		state->next = element->svg_reflect;
		vm_heap_barrier(heap, &state->cell, state->next);
		element->svg_reflect = &state->cell;
		dom_node_barrier(&element->node, state);
	}

	/* The list, when published, keeps the record from here on. */
	vm_heap_remove_root(heap, &state_root);
	vm_heap_remove_root(heap, &owner_root);
	if (error != 0)
		return error;

	/* Succeeded: the element has the record. */
	*out = state;
	return 0;
}

/* Makes the wrappers a record of its kind has. */
static int
svg_reflect_wrappers(
	struct svg_reflect *state,
	struct vm_realm *realm)
{
	struct vm_heap *heap;
	const char *animated;
	const char *value;
	uint32_t value_number;
	int error;

	/* A length has the binding's own SVGAnimatedLength and two SVGLength objects. */
	heap = state->owner->node.document->heap;
	if (state->kind == SVG_REFLECT_LENGTH) {
		error = svg_reflect_length_wrapper(state, BIND_SVG_ANIMATED_LENGTH, &state->animated);
		if (error != 0)
			return error;
		vm_heap_barrier(heap, &state->cell, state->animated);

		/* The writable length. */
		error = svg_reflect_length_wrapper(state, BIND_SVG_LENGTH, &state->base);
		if (error != 0)
			return error;
		vm_heap_barrier(heap, &state->cell, state->base);

		/* The read-only one. */
		error = svg_reflect_length_wrapper(state, BIND_SVG_LENGTH, &state->animation);
		if (error != 0)
			return error;
		vm_heap_barrier(heap, &state->cell, state->animation);

		/* Succeeded: the length's three objects. */
		return 0;
	}

	/* A list of points has a writable and a read-only list, a list of strings the one; neither has an SVGAnimated* object. */
	if (state->kind == SVG_REFLECT_POINTS || state->kind == SVG_REFLECT_STRINGS) {
		value = "SVGStringList";
		if (state->kind == SVG_REFLECT_POINTS)
			value = "SVGPointList";
		error = svg_reflect_wrapper(state, realm, value, &value_number, &state->base);
		if (error != 0)
			return error;
		vm_heap_barrier(heap, &state->cell, state->base);

		/* The read-only list of animatedPoints. */
		if (state->kind == SVG_REFLECT_POINTS) {
			error = svg_reflect_wrapper(state, realm, value, &value_number, &state->animation);
			if (error != 0)
				return error;
			vm_heap_barrier(heap, &state->cell, state->animation);
		}

		/* Succeeded: the lists are made. */
		return 0;
	}

	/* The names of the table's interfaces of the other kinds. */
	value = NULL;
	switch (state->kind) {
	case SVG_REFLECT_NUMBER:
		animated = "SVGAnimatedNumber";
		break;
	case SVG_REFLECT_INTEGER:
		animated = "SVGAnimatedInteger";
		break;
	case SVG_REFLECT_ENUMERATION:
		animated = "SVGAnimatedEnumeration";
		break;
	case SVG_REFLECT_BOOLEAN:
		animated = "SVGAnimatedBoolean";
		break;
	case SVG_REFLECT_RECT:
		animated = "SVGAnimatedRect";
		value = "SVGRect";
		break;
	case SVG_REFLECT_ASPECT:
		animated = "SVGAnimatedPreserveAspectRatio";
		value = "SVGPreserveAspectRatio";
		break;
	case SVG_REFLECT_TRANSFORMS:
		animated = "SVGAnimatedTransformList";
		value = "SVGTransformList";
		break;
	default:
		return EINVAL;
	}

	/* The SVGAnimated* object. */
	error = svg_reflect_wrapper(state, realm, animated, &state->number, &state->animated);
	if (error != 0)
		return error;
	vm_heap_barrier(heap, &state->cell, state->animated);

	/* The kinds whose value is a number or a boolean have no other object. */
	if (value == NULL)
		return 0;

	/* The writable and the read-only object of the value. */
	error = svg_reflect_wrapper(state, realm, value, &value_number, &state->base);
	if (error != 0)
		return error;
	vm_heap_barrier(heap, &state->cell, state->base);

	/* The read-only one. */
	error = svg_reflect_wrapper(state, realm, value, &value_number, &state->animation);
	if (error != 0)
		return error;
	vm_heap_barrier(heap, &state->cell, state->animation);

	/* Succeeded: the wrappers are made. */
	return 0;
}

/* Makes a wrapper of a table's interface for a record, with the prototype of the element's window. */
static int
svg_reflect_wrapper(
	struct svg_reflect *state,
	struct vm_realm *realm,
	const char *interface,
	uint32_t *number,
	struct vm_object **out)
{
	struct bind_window *window;
	struct vm_object *prototype;
	struct vm_object *object;
	int error;

	/* The element's document's window; a factory's document whose window is gone uses the running one. */
	window = bind_document_window(state->owner->node.document);
	if (window == NULL)
		window = bind_window_of(realm);
	if (window == NULL)
		return EINVAL;

	/* The interface's prototype. */
	error = bind_surface_number(interface, number);
	if (error != 0)
		return error;
	error = bind_surface_prototype(window, *number, &prototype);
	if (error != 0)
		return error;

	/* The object, which holds the record. */
	object = vm_object_create(state->owner->node.document->heap, prototype);
	if (object == NULL)
		return ENOMEM;
	object->kind = VM_KIND_PLATFORM;
	object->internal = vm_value_cell(state);
	*out = object;

	/* Succeeded: the wrapper is made. */
	return 0;
}

/* Makes a wrapper of SVGAnimatedLength or SVGLength, with the prototype the element's document keeps or its window's. */
static int
svg_reflect_length_wrapper(
	struct svg_reflect *state,
	int interface,
	struct vm_object **out)
{
	struct dom_document *document;
	struct bind_window *window;
	struct vm_object *prototype;
	struct vm_object *object;
	vm_value snapshot;
	int valid;
	size_t mark;
	int error;

	/* A factory's document keeps its own copy of the binding's prototypes. */
	document = state->owner->node.document;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(document->heap);
	vm_pin_local(document->heap, &snapshot);

	if (document->binding_prototypes != NULL) {
		error = vm_object_get(document->heap, document->binding_prototypes, vm_value_int32(interface), &snapshot);
		if (error != 0)
			return vm_pin_return(document->heap, mark, error);
		valid = vm_value_is_object(snapshot);
		if (!valid)
			return vm_pin_return(document->heap, mark, EINVAL);
		prototype = vm_object_of(snapshot);
	} else {
		/* Any other document's objects are its window's, never the calling realm's. */
		window = bind_document_window(document);
		if (window == NULL)
			return vm_pin_return(document->heap, mark, EINVAL);
		prototype = window->prototypes[interface];
	}

	/* The object, which holds the record. */
	object = vm_object_create(document->heap, prototype);
	if (object == NULL)
		return vm_pin_return(document->heap, mark, ENOMEM);
	object->kind = VM_KIND_PLATFORM;
	object->internal = vm_value_cell(state);
	*out = object;

	/* Succeeded: the wrapper is made. */
	return vm_pin_return(document->heap, mark, 0);
}

/* The getter of an element's member: which interface and attribute the running function is for, and the element's object for it. */
static int
svg_reflect_member(
	struct vm_realm *realm,
	vm_value this_value,
	int kind,
	vm_value *result)
{
	const struct surface_interface *entry;
	const struct surface_member *member;
	struct svg_reflect_request request;
	struct svg_reflect *state;
	struct dom_element *element;
	uint32_t number;
	uint32_t index;
	int error;

	/* The member the running function is for. */
	error = bind_surface_callee(realm, &number, &index);
	if (error != 0)
		return error;
	entry = bind_surface_entry(number);
	member = bind_surface_entry_member(entry, index);
	if (member == NULL)
		return EINVAL;

	/* The receiver must be an element of the interface that declares it. */
	element = NULL;
	error = svg_reflect_element(realm, this_value, number, &element);
	if (error != 0)
		return error;

	/* What the attribute is, and what a missing one reads as. */
	request.attribute = member->name;
	request.keywords = NULL;
	request.percentage = 0;
	request.kind = kind;
	svg_reflect_missing(entry, member, &request);
	if (kind == SVG_REFLECT_ENUMERATION) {
		error = svg_reflect_keywords(entry, member, &request);
		if (error != 0)
			return error;
	}

	/* The element's record of it. */
	state = NULL;
	error = bind_svg_reflect_state(element, &request, realm, &state);
	if (error != 0)
		return error;

	/* Succeeded: the record's SVGAnimated* object. */
	*result = vm_value_cell(state->animated);
	return 0;
}

/* The SVG element a member of a table's interface is used on: one whose interface is that one or inherits from it. */
static int
svg_reflect_element(
	struct vm_realm *realm,
	vm_value this_value,
	uint32_t number,
	struct dom_element **element)
{
	const struct surface_interface *entry;
	struct dom_node *node;
	struct dom_element *found;
	uint32_t current;
	uint32_t steps;
	int error;

	/* The receiver must be an SVG element. */
	node = NULL;
	error = bind_this_node(realm, this_value, &node);
	if (error != 0)
		return error;
	if (node->type != DOM_ELEMENT) {
		error = bind_throw_illegal(realm);
		return error;
	}

	/* Of the SVG namespace. */
	found = (struct dom_element *)node;
	if (found->ns != DOM_NS_SVG) {
		error = bind_throw_illegal(realm);
		return error;
	}

	/* Its own interface in the table. */
	error = bind_surface_svg_element(found->local_name, &current);
	if (error != 0) {
		error = bind_throw_illegal(realm);
		return error;
	}

	/* Follows the parents up to the interface of the member; the bound keeps a looping table from looping here. */
	for (steps = 0; current != number; steps++) {
		entry = bind_surface_entry(current);
		if (entry == NULL || entry->parent_kind != SURFACE_PARENT_SURFACE || steps >= SVG_REFLECT_DEPTH) {
			error = bind_throw_illegal(realm);
			return error;
		}

		current = (uint32_t)entry->parent;
	}

	/* Succeeded: the element has the member. */
	*element = found;
	return 0;
}

/* The receiver as the SVG element of a local name, for the members of one element only. */
static int
svg_reflect_named(
	struct vm_realm *realm,
	vm_value this_value,
	const char *name,
	struct dom_element **element)
{
	struct dom_node *node;
	struct dom_element *found;
	int error;
	int same;

	/* An element of the SVG namespace. */
	node = NULL;
	error = bind_this_node(realm, this_value, &node);
	if (error != 0)
		return error;
	if (node->type != DOM_ELEMENT)
		return bind_throw_illegal(realm);
	found = (struct dom_element *)node;
	if (found->ns != DOM_NS_SVG)
		return bind_throw_illegal(realm);

	/* Of that name. */
	same = vm_string_equal_ascii(found->local_name, name);
	if (!same)
		return bind_throw_illegal(realm);

	/* Succeeded: the element has the member. */
	*element = found;
	return 0;
}

/* The receiver as an SVG script element. */
static int
svg_reflect_script(
	struct vm_realm *realm,
	vm_value this_value,
	struct dom_element **element)
{
	/* Succeeded or not: the script of the SVG namespace. */
	return svg_reflect_named(realm, this_value, "script", element);
}

/* Writes a value, converted to a string as a DOMString is, to an element's attribute. */
static int
svg_reflect_attribute_write(
	struct vm_realm *realm,
	struct dom_element *element,
	const char *name,
	vm_value value)
{
	struct vm_string *attribute;
	struct vm_string *text;
	vm_value kept[1];
	size_t mark;
	int error;

	/* The value's string, kept while the attribute's name is made. */
	mark = vm_pin_enter(realm->heap);
	kept[0] = value;
	vm_pin_local_values(realm->heap, kept, 1U);
	text = NULL;
	error = bind_to_string(realm, kept[0], &text);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	kept[0] = vm_value_cell(text);
	attribute = vm_atom_from_ascii(realm->heap, name);
	if (attribute == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);

	/* Succeeded or not: the attribute takes the string. */
	error = dom_element_set_attribute(element, attribute, (struct vm_string *)vm_value_as_cell(kept[0]));
	return vm_pin_return(realm->heap, mark, error);
}

/* Sets what a missing attribute of a member reads as: the listed value, a filter primitive's subregion, or zero. */
static void
svg_reflect_missing(
	const struct surface_interface *entry,
	const struct surface_member *member,
	struct svg_reflect_request *request)
{
	const struct svg_reflect_default *listed;
	int same;
	int primitive;

	/* Zero, written as a plain number, unless the lists below say otherwise. */
	request->fallback = 0;
	request->fallback_unit = SVG_REFLECT_UNIT_NUMBER;

	/* A filter primitive's subregion is the whole of the filter region. */
	primitive = strncmp(entry->name, "SVGFE", 5);
	if (primitive == 0 && request->kind == SVG_REFLECT_LENGTH) {
		request->fallback_unit = SVG_REFLECT_UNIT_PERCENTAGE;
		same = strcmp(member->name, "width");
		if (same == 0)
			request->fallback = 100;
		same = strcmp(member->name, "height");
		if (same == 0)
			request->fallback = 100;
	}

	/* The attributes listed with a value of their own. */
	for (listed = svg_reflect_defaults;
	     listed->member != NULL;
	     listed++) {
		same = strcmp(listed->member, member->name);
		if (same != 0)
			continue;
		if (listed->interface != NULL) {
			same = strcmp(listed->interface, entry->name);
			if (same != 0)
				continue;
		}

		request->fallback = listed->number;
		request->fallback_unit = listed->unit;
		break;
	}

	/* A gradient stop's offset may be written as a percentage. */
	same = strcmp(entry->name, "SVGStopElement");
	if (same == 0)
		request->percentage = 1;
}

/* Sets the keywords and the missing value of an enumerated member; EINVAL when the member is not listed. */
static int
svg_reflect_keywords(
	const struct surface_interface *entry,
	const struct surface_member *member,
	struct svg_reflect_request *request)
{
	const struct svg_reflect_enumerated *listed;
	int same;

	/* The first listed row of the member's name, for the interface or for any. */
	for (listed = svg_reflect_enumerations;
	     listed->member != NULL;
	     listed++) {
		same = strcmp(listed->member, member->name);
		if (same != 0)
			continue;
		if (listed->interface != NULL) {
			same = strcmp(listed->interface, entry->name);
			if (same != 0)
				continue;
		}

		request->keywords = listed->keywords;
		request->fallback = listed->fallback;
		return 0;
	}

	/* A member the table makes an enumeration has to be listed. */
	return EINVAL;
}

/* The record of an SVGAnimated* wrapper of the running member's interface. */
static int
svg_reflect_animated_this(
	struct vm_realm *realm,
	vm_value this_value,
	struct svg_reflect **state)
{
	struct vm_object *object;
	struct svg_reflect *found;
	uint32_t number;
	uint32_t index;
	int error;

	/* The interface the running function belongs to. */
	error = bind_surface_callee(realm, &number, &index);
	if (error != 0)
		return error;

	/* A wrapper of a record. */
	found = NULL;
	object = NULL;
	error = bind_svg_reflect_this(realm, this_value, &found, &object);
	if (error != 0)
		return error;

	/* The SVGAnimated* wrapper of that interface, not another kind's or a value's. */
	if (!vm_same_object_at(object, found->animated) || found->number != number) {
		error = bind_throw_illegal(realm);
		return error;
	}

	/* Succeeded: the record. */
	*state = found;
	return 0;
}

/* The record of a value object of a kind; readonly tells the animVal one. */
static int
svg_reflect_value_this(
	struct vm_realm *realm,
	vm_value this_value,
	int kind,
	struct svg_reflect **state,
	int *readonly)
{
	struct vm_object *object;
	struct svg_reflect *found;
	int error;

	/* A wrapper of a record. */
	found = NULL;
	object = NULL;
	error = bind_svg_reflect_this(realm, this_value, &found, &object);
	if (error != 0)
		return error;

	/* One of the two objects of a value of the kind. */
	if (found->kind != kind || (!vm_same_object_at(object, found->base) && !vm_same_object_at(object, found->animation))) {
		error = bind_throw_illegal(realm);
		return error;
	}

	/* The animVal object is read-only. */
	*readonly = 0;
	if (vm_same_object_at(object, found->animation))
		*readonly = 1;

	/* Succeeded: the record. */
	*state = found;
	return 0;
}

/* The name of the member the running function is for. */
static int
svg_reflect_callee_name(
	const struct vm_realm *realm,
	const char **name)
{
	const struct surface_interface *entry;
	const struct surface_member *member;
	uint32_t number;
	uint32_t index;
	int error;

	/* The member the function keeps in its data. */
	error = bind_surface_callee(realm, &number, &index);
	if (error != 0)
		return error;
	entry = bind_surface_entry(number);
	member = bind_surface_entry_member(entry, index);
	if (member == NULL)
		return EINVAL;

	/* Succeeded: its name. */
	*name = member->name;
	return 0;
}

/* The value of a number, integer, enumeration or boolean as a script value. */
static int
svg_reflect_animated_value(
	const struct svg_reflect *state,
	vm_value *result)
{
	double number;
	int32_t integer;
	int value;
	int error;

	/* The kind decides how the attribute is read. */
	switch (state->kind) {
	case SVG_REFLECT_NUMBER:
		error = svg_reflect_read_number(state, &number);
		if (error != 0)
			return error;
		*result = vm_value_number(number);
		break;
	case SVG_REFLECT_INTEGER:
		error = svg_reflect_read_integer(state, &integer);
		if (error != 0)
			return error;
		*result = vm_value_int32(integer);
		break;
	case SVG_REFLECT_ENUMERATION:
		error = svg_reflect_read_enumeration(state, &value);
		if (error != 0)
			return error;
		*result = vm_value_int32(value);
		break;
	case SVG_REFLECT_BOOLEAN:
		error = svg_reflect_read_boolean(state, &value);
		if (error != 0)
			return error;
		*result = vm_value_boolean(value);
		break;
	default:
		return EINVAL;
	}

	/* Succeeded: the value. */
	return 0;
}

/* Converts a value by the record's kind and writes it to the attribute. */
static int
svg_reflect_animated_write(
	struct vm_realm *realm,
	struct svg_reflect *state,
	vm_value given)
{
	char text[SVG_REFLECT_TEXT_MAX];
	const char *keyword;
	double number;
	double whole;
	int32_t integer;
	int value;
	int finite;
	int total;
	int length;
	int error;

	/* Each kind converts as WebIDL converts its type, and serializes. */
	keyword = NULL;
	length = 0;
	switch (state->kind) {
	case SVG_REFLECT_NUMBER:
		number = 0;
		error = svg_reflect_float(realm, given, &number);
		if (error != 0)
			return error;
		error = bind_svg_reflect_format(number, text, sizeof(text));
		if (error != 0)
			return error;
		length = (int)strlen(text);
		break;
	case SVG_REFLECT_INTEGER:
		integer = 0;
		error = vm_to_int32(realm, given, &integer);
		if (error != 0)
			return error;
		length = snprintf(text, sizeof(text), "%ld", (long)integer);
		break;
	case SVG_REFLECT_ENUMERATION:
		number = 0;
		error = vm_to_number(realm, given, &number);
		if (error != 0)
			return error;

		/* An unsigned short: not finite is 0, else the whole part modulo 65536. */
		value = 0;
		finite = isfinite(number);
		if (finite) {
			whole = fmod(trunc(number), 65536.0);
			if (whole < 0)
				whole += 65536.0;
			value = (int)whole;
		}

		/* 0 (unknown) and a number past the last keyword cannot be set. */
		total = 0;
		while (state->keywords[total] != NULL)
			total++;
		if (value < 1 || value > total) {
			error = vm_throw_type_error(realm, "The enumeration value cannot be set.");
			return error;
		}

		keyword = state->keywords[value - 1];
		break;
	case SVG_REFLECT_BOOLEAN:
		keyword = "false";
		value = vm_to_boolean(given);
		if (value)
			keyword = "true";
		break;
	default:
		return EINVAL;
	}

	/* A serialized number must fit its buffer; a keyword is written as it is. */
	if (keyword == NULL) {
		if (length < 0 || (size_t)length >= sizeof(text))
			return EOVERFLOW;
		keyword = text;
	}

	/* Writes it to the element. */
	error = bind_svg_reflect_write(state, keyword);
	if (error != 0)
		return error;

	/* Succeeded: the attribute holds the value. */
	return 0;
}

/* Gives the record's attribute as an ASCII string the caller frees; NULL when it is missing or has a unit that is not ASCII. */
static int
svg_reflect_text(
	const struct svg_reflect *state,
	char **out)
{
	const struct vm_string *value;
	char *bytes;
	size_t index;
	uint16_t unit;

	/* A missing attribute. */
	*out = NULL;
	value = dom_attribute_ascii(state->owner, state->attribute);
	if (value == NULL)
		return 0;

	/* The bytes and the end of the string. */
	bytes = malloc((size_t)value->length + 1U);
	if (bytes == NULL)
		return ENOMEM;

	/* Nothing these attributes take is outside ASCII, so such a value is not valid. */
	for (index = 0; index < value->length; index++) {
		unit = vm_string_at(value, index);
		if (unit == 0 || unit > 127U) {
			free(bytes);
			return 0;
		}

		bytes[index] = (char)unit;
	}

	/* Succeeded: the text. */
	bytes[value->length] = '\0';
	*out = bytes;
	return 0;
}

/* Gives the first character that is not SVG white space. */
static const char *
svg_reflect_space(
	const char *text)
{
	/* Skips the white space of the SVG grammar. */
	while (*text == ' ' || *text == '\t' || *text == '\r' || *text == '\n' || *text == '\f')
		text++;

	/* Succeeded: where the next token starts. */
	return text;
}

/* Reads one finite number of the SVG grammar; gives where it ends, or NULL when there is none. */
static const char *
svg_reflect_scan(
	const char *text,
	double *number)
{
	const char *end;
	char *parsed;
	int digits;
	int finite;

	/* The sign, then the whole digits, which may be none. */
	end = text;
	if (*end == '+' || *end == '-')
		end++;
	digits = 0;
	while (*end >= '0' && *end <= '9') {
		digits++;
		end++;
	}

	/* The digits after the point, of which there is at least one. */
	if (*end == '.') {
		end++;
		if (*end < '0' || *end > '9')
			return NULL;
		while (*end >= '0' && *end <= '9') {
			digits++;
			end++;
		}
	}

	/* A number has a digit. */
	if (digits == 0)
		return NULL;

	/* An exponent only when a digit follows it (else it is the start of something else). */
	if ((*end == 'e' || *end == 'E') &&
	    ((end[1] >= '0' && end[1] <= '9') ||
	     ((end[1] == '+' || end[1] == '-') && end[2] >= '0' && end[2] <= '9'))) {
		end += 2;
		while (*end >= '0' && *end <= '9')
			end++;
	}

	/* The host's conversion must end where the grammar ends, within a float. */
	*number = strtod(text, &parsed);
	finite = isfinite(*number);
	if (parsed != end || !finite || *number > FLT_MAX || *number < -FLT_MAX)
		return NULL;

	/* Succeeded: WebIDL floats. */
	*number = (float)*number;
	return end;
}

/* Reads a number attribute, or its missing value. */
static int
svg_reflect_read_number(
	const struct svg_reflect *state,
	double *number)
{
	const char *at;
	char *text;
	double parsed;
	int error;

	/* The missing value, unless the text is one number (and a percentage, where allowed). */
	*number = state->fallback;
	text = NULL;
	error = svg_reflect_text(state, &text);
	if (error != 0)
		return error;
	if (text == NULL)
		return 0;

	/* One number, and the percent sign where the attribute takes one. */
	at = svg_reflect_space(text);
	at = svg_reflect_scan(at, &parsed);
	if (at != NULL && state->percentage && *at == '%') {
		parsed = (float)(parsed / 100.0);
		at++;
	}

	/* Nothing else may follow it. */
	if (at != NULL) {
		at = svg_reflect_space(at);
		if (*at == '\0')
			*number = parsed;
	}

	/* Succeeded: the value. */
	free(text);
	return 0;
}

/* Reads an integer attribute, or its missing value. */
static int
svg_reflect_read_integer(
	const struct svg_reflect *state,
	int32_t *number)
{
	const char *at;
	const char *digits;
	char *text;
	char *parsed;
	long value;
	int error;

	/* The missing value, unless the text is one whole number that fits. */
	*number = (int32_t)state->fallback;
	text = NULL;
	error = svg_reflect_text(state, &text);
	if (error != 0)
		return error;
	if (text == NULL)
		return 0;

	/* The number starts with a digit, after an optional sign. */
	at = svg_reflect_space(text);
	digits = at;
	if (*digits == '+' || *digits == '-')
		digits++;
	if (*digits >= '0' && *digits <= '9') {
		errno = 0;
		value = strtol(at, &parsed, 10);
		at = svg_reflect_space(parsed);
		if (*at == '\0' && errno == 0 && value >= INT32_MIN && value <= INT32_MAX)
			*number = (int32_t)value;
	}

	/* Succeeded: the value. */
	free(text);
	return 0;
}

/* Reads an enumerated attribute as its number from 1, or its missing value. */
static int
svg_reflect_read_enumeration(
	const struct svg_reflect *state,
	int *value)
{
	char *text;
	int index;
	int same;
	int error;

	/* The missing value, unless the text is one of the keywords. */
	*value = (int)state->fallback;
	text = NULL;
	error = svg_reflect_text(state, &text);
	if (error != 0)
		return error;
	if (text == NULL)
		return 0;

	/* Looks the text up among the keywords. */
	for (index = 0; state->keywords[index] != NULL; index++) {
		same = strcmp(text, state->keywords[index]);
		if (same == 0) {
			*value = index + 1;
			break;
		}
	}

	/* Succeeded: the value. */
	free(text);
	return 0;
}

/* Reads a boolean attribute; only "true" is true. */
static int
svg_reflect_read_boolean(
	const struct svg_reflect *state,
	int *value)
{
	char *text;
	int same;
	int error;

	/* False unless the text is "true". */
	*value = 0;
	text = NULL;
	error = svg_reflect_text(state, &text);
	if (error != 0)
		return error;
	if (text == NULL)
		return 0;

	/* The one spelling of true. */
	same = strcmp(text, "true");
	if (same == 0)
		*value = 1;

	/* Succeeded: the value. */
	free(text);
	return 0;
}

/* Reads a viewBox as x, y, width and height; all zero when it is missing or not four numbers. */
static int
svg_reflect_read_rect(
	const struct svg_reflect *state,
	double *numbers)
{
	const char *at;
	char *text;
	double parsed[4];
	int index;
	int error;

	/* A detached rectangle holds its own four numbers. */
	if (state->detached) {
		memcpy(numbers, state->own, sizeof(state->own));
		return 0;
	}

	/* The missing value. */
	numbers[0] = 0;
	numbers[1] = 0;
	numbers[2] = 0;
	numbers[3] = 0;
	text = NULL;
	error = svg_reflect_text(state, &text);
	if (error != 0)
		return error;
	if (text == NULL)
		return 0;

	/* Four numbers, separated by white space, a comma or both. */
	at = text;
	for (index = 0; index < 4 && at != NULL; index++) {
		at = svg_reflect_space(at);
		if (index > 0 && *at == ',')
			at = svg_reflect_space(at + 1);
		at = svg_reflect_scan(at, &parsed[index]);
	}

	/* Nothing else may follow them. */
	if (at != NULL) {
		at = svg_reflect_space(at);
		if (*at == '\0') {
			numbers[0] = parsed[0];
			numbers[1] = parsed[1];
			numbers[2] = parsed[2];
			numbers[3] = parsed[3];
		}
	}

	/* Succeeded: the rectangle. */
	free(text);
	return 0;
}

/* Reads preserveAspectRatio as its alignment and meet-or-slice numbers; xMidYMid meet when it is missing or not valid. */
static int
svg_reflect_read_aspect(
	const struct svg_reflect *state,
	int *align,
	int *meet)
{
	const char *at;
	char *text;
	int alignment;
	int part;
	int error;

	/* The missing value. */
	*align = SVG_REFLECT_ALIGN_DEFAULT;
	*meet = SVG_REFLECT_MEET_DEFAULT;
	text = NULL;
	error = svg_reflect_text(state, &text);
	if (error != 0)
		return error;
	if (text == NULL)
		return 0;

	/* An alignment keyword, then optionally meet or slice, and nothing else. */
	part = 0;
	at = svg_reflect_space(text);
	at = svg_reflect_word(at, svg_reflect_alignments, &alignment);

	/* The second word, when something follows the first. */
	if (at != NULL) {
		at = svg_reflect_space(at);
		if (*at != '\0')
			at = svg_reflect_word(at, svg_reflect_meet, &part);
	}

	/* Both words were known and nothing is left. */
	if (at != NULL) {
		at = svg_reflect_space(at);
		if (*at == '\0') {
			*align = alignment;
			if (part != 0)
				*meet = part;
		}
	}

	/* Succeeded: the two numbers. */
	free(text);
	return 0;
}

/* Reads one of a list of words ended by white space or the end; found is its number from 1.  NULL when it is none of them. */
static const char *
svg_reflect_word(
	const char *text,
	const char *const *words,
	int *found)
{
	const char *after;
	size_t length;
	int index;
	int same;

	/* Each word of the list. */
	*found = 0;
	for (index = 0; words[index] != NULL; index++) {
		length = strlen(words[index]);
		same = strncmp(text, words[index], length);
		if (same != 0)
			continue;

		/* The word must end at white space or the end of the text. */
		after = svg_reflect_space(text + length);
		if (text[length] != '\0' && after == text + length)
			continue;

		/* Succeeded: the word and its end. */
		*found = index + 1;
		return text + length;
	}

	/* None of them. */
	return NULL;
}

/*
 * Reads the transforms of an attribute's list into an allocated array the
 * caller frees, eight numbers for each (see svg_reflect_transform).  The list
 * is empty (no array) when the attribute is missing or any part of it is not
 * valid.
 */
static int
svg_reflect_read_transforms(
	const struct svg_reflect *state,
	double **entries,
	uint32_t *count)
{
	const char *at;
	char *text;
	double *list;
	double *grown;
	uint32_t total;
	uint32_t capacity;
	int comma;
	int error;

	/* The empty list. */
	*entries = NULL;
	*count = 0;
	text = NULL;
	error = svg_reflect_text(state, &text);
	if (error != 0)
		return error;
	if (text == NULL)
		return 0;

	/* Transforms one after another, with white space and at most one comma between them. */
	list = NULL;
	total = 0;
	capacity = 0;
	comma = 0;
	at = svg_reflect_space(text);
	while (*at != '\0') {
		/* Makes room for one more before it is read. */
		if (total == capacity) {
			if (capacity > UINT32_MAX / SVG_REFLECT_ENTRY / 2U) {
				free(list);
				free(text);
				return ENOMEM;
			}
			if (capacity == 0U)
				capacity = SVG_REFLECT_ENTRIES;
			else
				capacity *= 2U;
			grown = realloc(list, (size_t)capacity * SVG_REFLECT_ENTRY * sizeof(*list));
			if (grown == NULL) {
				free(list);
				free(text);
				return ENOMEM;
			}
			list = grown;
		}

		/* The transform. */
		at = svg_reflect_transform(at, &list[total * SVG_REFLECT_ENTRY]);
		if (at == NULL)
			break;
		total++;

		/* The separator before the next one. */
		at = svg_reflect_space(at);
		comma = 0;
		if (*at == ',') {
			comma = 1;
			at = svg_reflect_space(at + 1);
		}
	}
	free(text);

	/* A part that was no transform, or a comma at the end, makes the list empty. */
	if (at == NULL || comma) {
		free(list);
		return 0;
	}

	/* Succeeded: the transforms. */
	*entries = list;
	*count = total;
	return 0;
}

/*
 * Reads one transform function of the SVG grammar with a number of arguments
 * it takes; gives where it ends, or NULL.  entry gets eight numbers: the type
 * (the SVG_TRANSFORM_* number, which is the function's place from 1), how many
 * arguments are written, and six arguments, the ones not written 0.
 */
static const char *
svg_reflect_transform(
	const char *text,
	double *entry)
{
	static const char *const names[] = { "matrix", "translate", "scale", "rotate", "skewX", "skewY", NULL };
	const char *at;
	const char *next;
	double number;
	size_t length;
	int arguments;
	int index;
	int same;
	int fits;

	/* Nothing is written yet. */
	for (index = 0; index < (int)SVG_REFLECT_ENTRY; index++)
		entry[index] = 0;

	/* The name of the function. */
	for (index = 0; names[index] != NULL; index++) {
		length = strlen(names[index]);
		same = strncmp(text, names[index], length);
		if (same == 0)
			break;
	}

	/* Not one of the functions. */
	if (names[index] == NULL)
		return NULL;

	/* The parenthesis that opens the arguments. */
	length = strlen(names[index]);
	at = svg_reflect_space(text + length);
	if (*at != '(')
		return NULL;

	/* The numbers, separated by white space, a comma or nothing where the grammar allows. */
	at = svg_reflect_space(at + 1);
	for (arguments = 0; *at != ')'; arguments++) {
		if (arguments > 0 && *at == ',')
			at = svg_reflect_space(at + 1);
		next = svg_reflect_scan(at, &number);
		if (next == NULL)
			return NULL;
		if (arguments < 6)
			entry[2 + arguments] = number;
		at = svg_reflect_space(next);
	}

	/* matrix takes 6, translate and scale 1 or 2, rotate 1 or 3, the skews 1. */
	fits = 0;

	/* The counts by the function's place in the list. */
	switch (index) {
	case 0:
		if (arguments == 6)
			fits = 1;
		break;
	case 1:
	case 2:
		if (arguments == 1 || arguments == 2)
			fits = 1;
		break;
	case 3:
		if (arguments == 1 || arguments == 3)
			fits = 1;
		break;
	default:
		if (arguments == 1)
			fits = 1;
		break;
	}

	/* A wrong count makes the list invalid. */
	if (!fits)
		return NULL;

	/* Succeeded: after the closing parenthesis. */
	entry[0] = index + 1;
	entry[1] = arguments;
	return at + 1;
}

/* Gives the object a script group makes of one of a transform list record's two wrappers. */
static int
svg_reflect_list(
	struct vm_realm *realm,
	struct svg_reflect *state,
	int readonly,
	vm_value *result)
{
	const char *interface;
	const char *kind;
	vm_value given[3];
	size_t mark;
	int same;
	int error;

	/* The interface of the list and the kind of its items, as the group names it. */
	interface = "SVGTransformList";
	kind = "transforms";
	if (state->kind == SVG_REFLECT_POINTS) {
		interface = "SVGPointList";
		kind = "points";
	} else if (state->kind == SVG_REFLECT_STRINGS) {
		interface = "SVGStringList";
		kind = "tokens";
		same = strcmp(state->attribute, "systemLanguage");
		if (same == 0)
			kind = "commas";
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	given[0] = VM_VALUE_UNDEFINED;
	given[1] = VM_VALUE_UNDEFINED;
	given[2] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, given, 3U);

	/* The wrapper the list is made of, the kind of its items and whether it is the read-only one. */
	if (readonly)
		given[0] = vm_value_cell(state->animation);
	else
		given[0] = vm_value_cell(state->base);
	error = bind_string(realm, kind, &given[1]);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	given[2] = vm_value_boolean(readonly);

	/* The group gives the same object for the same wrapper. */
	error = bind_surface_group_call(realm, interface, "valueList", given, 3U, result);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the list. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* The record a list's object holds (a list of transforms, points or strings), or a TypeError. */
static int
svg_reflect_list_this(
	struct vm_realm *realm,
	vm_value this_value,
	struct svg_reflect **state)
{
	struct vm_object *object;
	struct svg_reflect *found;
	int error;

	/* A wrapper of a record. */
	found = NULL;
	object = NULL;
	error = bind_svg_reflect_this(realm, this_value, &found, &object);
	if (error != 0)
		return error;

	/* Of a list, and one of its two list objects. */
	if (found->kind != SVG_REFLECT_TRANSFORMS && found->kind != SVG_REFLECT_POINTS && found->kind != SVG_REFLECT_STRINGS) {
		error = bind_throw_illegal(realm);
		return error;
	}
	if (!vm_same_object_at(object, found->base) && !vm_same_object_at(object, found->animation)) {
		error = bind_throw_illegal(realm);
		return error;
	}

	/* Succeeded: the record. */
	*state = found;
	return 0;
}

/* The writable or read-only list of points of a polygon or polyline. */
static int
svg_reflect_points_member(
	struct vm_realm *realm,
	vm_value this_value,
	int readonly,
	vm_value *result)
{
	struct svg_reflect_request request;
	struct svg_reflect *state;
	struct dom_element *element;
	uint32_t number;
	uint32_t index;
	int error;

	/* The interface of the running member. */
	error = bind_surface_callee(realm, &number, &index);
	if (error != 0)
		return error;

	/* The receiver must be an element of it. */
	element = NULL;
	error = svg_reflect_element(realm, this_value, number, &element);
	if (error != 0)
		return error;

	/* The element's record of its points. */
	memset(&request, 0, sizeof(request));
	request.attribute = "points";
	request.kind = SVG_REFLECT_POINTS;
	state = NULL;
	error = bind_svg_reflect_state(element, &request, realm, &state);
	if (error != 0)
		return error;

	/* The list its script group makes of the record. */
	error = svg_reflect_list(realm, state, readonly, result);
	if (error != 0)
		return error;

	/* Succeeded: the list. */
	return 0;
}

/*
 * Reads the numbers of a points attribute: pairs of numbers with white space
 * and at most one comma between them.  Anything else makes the list empty, and
 * a last number without its pair is left out.
 */
static int
svg_reflect_read_points(
	const struct svg_reflect *state,
	double **numbers,
	uint32_t *count)
{
	const char *at;
	char *text;
	double *list;
	double *grown;
	double number;
	uint32_t total;
	uint32_t capacity;
	int error;

	/* The empty list. */
	*numbers = NULL;
	*count = 0;
	text = NULL;
	error = svg_reflect_text(state, &text);
	if (error != 0)
		return error;
	if (text == NULL)
		return 0;

	/* The numbers one after another. */
	list = NULL;
	total = 0;
	capacity = 0;
	at = svg_reflect_space(text);
	while (*at != '\0') {
		/* Makes room for one more before it is read. */
		if (total == capacity) {
			if (capacity > UINT32_MAX / 4U) {
				free(list);
				free(text);
				return ENOMEM;
			}
			if (capacity == 0U)
				capacity = SVG_REFLECT_NUMBERS;
			else
				capacity *= 2U;
			grown = realloc(list, (size_t)capacity * sizeof(*list));
			if (grown == NULL) {
				free(list);
				free(text);
				return ENOMEM;
			}
			list = grown;
		}

		/* The number, a float. */
		at = svg_reflect_scan(at, &number);
		if (at == NULL) {
			total = 0;
			break;
		}
		list[total] = (float)number;
		total++;

		/* The separator before the next one. */
		at = svg_reflect_space(at);
		if (*at == ',')
			at = svg_reflect_space(at + 1);
	}

	free(text);

	/* Succeeded: the pairs. */
	*numbers = list;
	*count = total & ~(uint32_t)1U;
	return 0;
}

/* Gives a script array of numbers. */
static int
svg_reflect_numbers(
	struct vm_realm *realm,
	const double *numbers,
	uint32_t length,
	vm_value *result)
{
	vm_value *values;
	uint32_t index;
	int error;

	/* The numbers as values, which are no cells; one more keeps an empty list's allocation from being empty. */
	values = malloc(((size_t)length + 1U) * sizeof(*values));
	if (values == NULL)
		return ENOMEM;
	for (index = 0; index < length; index++)
		values[index] = vm_value_number(numbers[index]);

	/* The array of the numbers. */
	error = js_builtin_array(realm, values, length, result);
	free(values);
	if (error != 0)
		return error;

	/* Succeeded: the array. */
	return 0;
}

/* Converts a value to a WebIDL float: finite and within a float, or a TypeError. */
static int
svg_reflect_float(
	struct vm_realm *realm,
	vm_value given,
	double *number)
{
	double value;
	int finite;
	int error;

	/* The conversion to a number, which may run a page's script. */
	value = 0;
	error = vm_to_number(realm, given, &value);
	if (error != 0)
		return error;

	/* What a float cannot hold is refused. */
	finite = isfinite(value);
	if (!finite || value > FLT_MAX || value < -FLT_MAX) {
		error = vm_throw_type_error(realm, "The provided float value is not finite.");
		return error;
	}

	/* Succeeded: the float. */
	*number = (float)value;
	return 0;
}

/* Serializes a viewBox: its four floats separated by spaces. */
static int
svg_reflect_format_rect(
	const double *numbers,
	char *text,
	size_t capacity)
{
	char part[32];
	size_t used;
	size_t length;
	int index;
	int error;

	/* Each number after the last, with a space between. */
	used = 0;
	for (index = 0; index < 4; index++) {
		error = bind_svg_reflect_format(numbers[index], part, sizeof(part));
		if (error != 0)
			return error;
		length = strlen(part);
		if (used + length + 2U > capacity)
			return EOVERFLOW;
		if (index > 0) {
			text[used] = ' ';
			used++;
		}

		memcpy(text + used, part, length);
		used += length;
	}

	/* Succeeded: the rectangle's text. */
	text[used] = '\0';
	return 0;
}
