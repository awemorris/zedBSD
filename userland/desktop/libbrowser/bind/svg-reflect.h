/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The reflection of SVG content attributes to script: the SVGAnimated*
 * objects of the elements and the values their baseVal and animVal give.
 * No SVG animation changes an attribute here, so an animVal is the
 * attribute's value, readable and not writable.
 */

#ifndef KEILAND_BROWSER_BIND_SVG_REFLECT_H
#define KEILAND_BROWSER_BIND_SVG_REFLECT_H

#include "bind/internal.h"

#include <stdint.h>

/* What a reflected attribute is to script. */
enum svg_reflect_kind {
	SVG_REFLECT_LENGTH,
	SVG_REFLECT_NUMBER,
	SVG_REFLECT_INTEGER,
	SVG_REFLECT_ENUMERATION,
	SVG_REFLECT_BOOLEAN,
	SVG_REFLECT_RECT,
	SVG_REFLECT_ASPECT,
	SVG_REFLECT_TRANSFORMS,
	SVG_REFLECT_POINTS,
	SVG_REFLECT_STRINGS
};

/* What a relative length is a part of (bind_svg_length_basis). */
enum svg_length_basis {
	SVG_LENGTH_BASIS_VIEWPORT,   /* a percentage */
	SVG_LENGTH_BASIS_FONT,       /* em */
	SVG_LENGTH_BASIS_HALF_FONT,  /* ex */
	SVG_LENGTH_BASIS_ROOT_FONT,  /* rem */
	SVG_LENGTH_BASIS_UNKNOWN     /* a unit that is not worked out (vw, ch and the like) */
};

/*
 * One attribute of one element that a script has asked for.  The element
 * keeps a list of them, so that every read gives the same objects; each of
 * its wrappers traces it, so that it, the element and the other wrappers
 * live as long as any one of them.
 *
 * animated is the SVGAnimated* object; base and animation are the two
 * objects baseVal and animVal give when those are objects (a length, a
 * rectangle, a preserveAspectRatio, a transform list), and NULL otherwise.
 * A list of points and a list of strings have no SVGAnimated* object: base is
 * the list itself, and animation the read-only list of animatedPoints.
 */
struct svg_reflect {
	struct vm_cell cell;
	struct dom_element *owner;
	struct vm_cell *next;        /* the element's next reflected attribute, or NULL */
	const char *attribute;       /* the content attribute's name, which lives as long as the program */
	const char *const *keywords; /* an enumeration's keywords in the order of its values from 1, ending with NULL */
	double fallback;             /* what a missing or invalid attribute reads as: a number, or an enumeration's value */
	int fallback_unit;           /* a length's unit of that number */
	int percentage;              /* a number that is also written as a percentage */
	int kind;                    /* enum svg_reflect_kind */
	uint32_t number;             /* the surface number of the SVGAnimated* interface; UINT32_MAX for a length */
	int detached;                /* a value of no attribute (createSVGRect, getBBox): its parts are own, not the element's */
	int own_unit;                /* a detached length's unit */
	double own[4];               /* a detached rectangle's x, y, width and height; a detached length's number */
	struct vm_object *animated;
	struct vm_object *base;
	struct vm_object *animation;
};

/*
 * What an attribute reads as when a script first asks for it: its name,
 * kind and what a missing value is.
 */
struct svg_reflect_request {
	const char *attribute;
	const char *const *keywords;
	double fallback;
	int fallback_unit;
	int percentage;
	int kind;
};

/* Gives the element's record of an attribute, making it and its wrappers the first time (svg-reflect.c). */
int bind_svg_reflect_state(struct dom_element *element, const struct svg_reflect_request *request, struct vm_realm *realm, struct svg_reflect **state);
/*
 * Makes a new SVGRect (kind SVG_REFLECT_RECT, the four numbers of parts) or
 * SVGLength (SVG_REFLECT_LENGTH, parts[0] user units) of no attribute, whose
 * prototype is that of element's window; object is the wrapper (svg-reflect.c).
 */
int bind_svg_reflect_detached(struct dom_element *element, int kind, const double *parts, struct vm_realm *realm, struct vm_object **object);
/* The record a wrapper object holds, or a TypeError for any other receiver (svg-reflect.c). */
int bind_svg_reflect_this(struct vm_realm *realm, vm_value receiver, struct svg_reflect **state, struct vm_object **object);
/* Writes a float as the shortest text that reads back as it (svg-reflect.c). */
int bind_svg_reflect_format(double number, char *text, size_t capacity);
/* Writes text to the record's content attribute (svg-reflect.c). */
int bind_svg_reflect_write(struct svg_reflect *state, const char *text);

/* Gives how many user units one of a relative unit is for an element's attribute (svg-viewport.c). */
int bind_svg_length_basis(struct vm_realm *realm, struct dom_element *element, const char *attribute, int basis, double *size);
/*
 * Gives a length attribute of an element in user units, and whether the
 * element has it (svg-length.c): 0 for a unit that cannot be worked out.
 */
int bind_svg_length_pixels(struct vm_realm *realm, struct dom_element *element, const char *attribute, double *value, int *present);
/*
 * Gives the computed style of an element of window's document (svg-text.c);
 * ENOENT when the window no longer shows the element's document.
 */
int bind_svg_computed_style(struct bind_window *window, struct dom_element *element, struct css_style *style);

/* The getters of the table's SVG members, one for each kind of attribute (svg-reflect.c). */
int bind_svg_reflect_length(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_svg_reflect_number(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_svg_reflect_integer(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_svg_reflect_enumeration(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_svg_reflect_boolean(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_svg_reflect_rect(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_svg_reflect_aspect(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_svg_reflect_transforms(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
/*
 * The points and animatedPoints of a polygon or polyline, and the lists of
 * strings (requiredExtensions, systemLanguage) of the table's elements
 * (svg-reflect.c).
 */
int bind_svg_reflect_points(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_svg_reflect_animated_points(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_svg_reflect_strings(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
/* Gives the list of strings of an element's attribute, whose name lives as long as the program (svg-reflect.c). */
int bind_svg_reflect_strings_of(struct dom_element *element, const char *attribute, struct vm_realm *realm, vm_value *result);
/* The href of the table's elements that refer to another: the SVGAnimatedString the script's hook makes (svg-reflect.c). */
int bind_svg_reflect_href(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
/* The type and async of SVGScriptElement (svg-reflect.c). */
int bind_svg_script_type_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_svg_script_type_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_svg_script_async_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_svg_script_async_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
/* The preserveAspectRatio of SVGImageElement, one of the binding's interfaces (svg-reflect.c). */
int bind_svg_image_aspect_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
/* The members of the SVGAnimated* objects other than SVGAnimatedLength, and of the objects they give (svg-reflect.c). */
int bind_svg_animated_base_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_svg_animated_anim_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_svg_animated_base_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_svg_rect_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_svg_rect_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_svg_aspect_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_svg_aspect_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
/* The getters of SVGGraphicsElement's transform, requiredExtensions and systemLanguage (svg-geometry.c). */
int bind_svg_graphics_transform_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_svg_graphics_extensions_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_svg_graphics_language_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
/*
 * The natives of the group "svg-values" that read a list's attribute; the
 * first argument is the list's object (svg-reflect.c).
 * attributeText gives the attribute's text, or null when it is missing.
 * transformRead gives the transforms it lists in one array of numbers, eight
 * for each: the type (SVG_TRANSFORM_*), how many arguments are written, and
 * six numbers, the ones not written 0; an empty array when the text is not valid.
 * pointsRead gives the points it lists as x0, y0, x1 and so on; an empty array
 * when the text is not valid, and a last number without its pair is left out.
 */
int bind_svg_list_text(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_svg_transforms_read(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_svg_points_read(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
/*
 * The native of the group "svg-values" that writes a list's attribute
 * (svg-reflect.c): the first argument is the list's object, the second the
 * text, or null to remove the attribute.
 */
int bind_svg_list_write(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

#endif
