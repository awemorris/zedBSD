/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The SVG element interfaces.  The text methods answer from the characters the
 * drawing side places (bind_host.node_svg_text), so what script measures is
 * what is drawn.
 */

#include "bind/internal.h"
#include "bind/svg-reflect.h"
#include "css/css.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int svg_text_chars(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int svg_text_length(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int svg_text_substring_length(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);

/* The text methods of SVGTextContentElement. */
static const struct bind_operation svg_text_operations[] = {
    {"getNumberOfChars", 0, svg_text_chars},
    {"getComputedTextLength", 0, svg_text_length},
    {"getSubStringLength", 2, svg_text_substring_length},
    {NULL, 0, NULL}};

/* Length adjustment constants retain their specified native interface values without fabricating metrics APIs. */
static const struct bind_constant svg_text_constants[] = {
    {"LENGTHADJUST_UNKNOWN", 0},
    {"LENGTHADJUST_SPACING", 1},
    {"LENGTHADJUST_SPACINGANDGLYPHS", 2},
    {NULL, 0}};

/* SVGElement includes HTMLOrSVGElement (dataset) and ElementCSSInlineStyle (style), as HTMLElement does. */
static const struct bind_attribute svg_element_attributes[] = {
    {"ownerSVGElement", bind_svg_owner_element_get, NULL},
    {"viewportElement", bind_svg_viewport_element_get, NULL},
    {"dataset", bind_dataset, NULL},
    {"style", bind_style, bind_style_set},
    {NULL, NULL, NULL}};

/* The geometry of SVG's graphics elements: where they are and which viewports they are in (svg-geometry.c). */
static const struct bind_attribute svg_graphics_attributes[] = {
    {"transform", bind_svg_graphics_transform_get, NULL},
    {"nearestViewportElement", bind_svg_nearest_viewport_get, NULL},
    {"farthestViewportElement", bind_svg_farthest_viewport_get, NULL},
    {NULL, NULL, NULL}};

static const struct bind_operation svg_graphics_operations[] = {
    {"getBBox", 0, bind_svg_get_bbox},
    {"getCTM", 0, bind_svg_get_ctm},
    {"getScreenCTM", 0, bind_svg_get_screen_ctm},
    {NULL, 0, NULL}};

/* Canonical SVG nodes inherit Element and have the inline style and dataset members of their mixins. */
const struct bind_interface bind_svg_element_interface = {
    "SVGElement", BIND_ELEMENT, 0, NULL, svg_element_attributes, NULL, NULL};

/* Supported graphical SVG text nodes have their actual inherited interface identity. */
const struct bind_interface bind_svg_graphics_element_interface = {
    "SVGGraphicsElement", BIND_SVG_ELEMENT, 0, NULL, svg_graphics_attributes, svg_graphics_operations, NULL};

/* Only real text-content nodes expose the supported addressable-character operation. */
const struct bind_interface bind_svg_text_content_element_interface = {
    "SVGTextContentElement", BIND_SVG_GRAPHICS_ELEMENT, 0, NULL, NULL, svg_text_operations, svg_text_constants};

/* Text and tspan share their native text-positioning prototype without new placeholder attributes. */
const struct bind_interface bind_svg_text_positioning_element_interface = {
    "SVGTextPositioningElement", BIND_SVG_TEXT_CONTENT_ELEMENT, 0, NULL, NULL, NULL, NULL};

/* Exact SVG text nodes use their own actual native subtype. */
const struct bind_interface bind_svg_text_element_interface = {
    "SVGTextElement", BIND_SVG_TEXT_POSITIONING_ELEMENT, 0, NULL, NULL, NULL, NULL};

/* Exact SVG tspan nodes retain the supported positioning/text-content inheritance. */
const struct bind_interface bind_svg_tspan_element_interface = {
    "SVGTSpanElement", BIND_SVG_TEXT_POSITIONING_ELEMENT, 0, NULL, NULL, NULL, NULL};

/* Exact textPath nodes inherit text-content operations independently of positioning elements. */
const struct bind_interface bind_svg_text_path_element_interface = {
    "SVGTextPathElement", BIND_SVG_TEXT_CONTENT_ELEMENT, 0, NULL, NULL, NULL, NULL};

/* SVG a, use and image are graphics elements whose href the prelude reflects. */
const struct bind_interface bind_svg_a_element_interface = {
    "SVGAElement", BIND_SVG_GRAPHICS_ELEMENT, 0, NULL, NULL, NULL, NULL};

/* Exact SVG use nodes have their own interface. */
const struct bind_interface bind_svg_use_element_interface = {
    "SVGUseElement", BIND_SVG_GRAPHICS_ELEMENT, 0, NULL, bind_svg_use_attributes, NULL, NULL};

/* Exact SVG image nodes have their own interface. */
const struct bind_interface bind_svg_image_element_interface = {
    "SVGImageElement", BIND_SVG_GRAPHICS_ELEMENT, 0, NULL, bind_svg_image_attributes, NULL, NULL};

static int svg_text_this(struct vm_realm *realm, vm_value receiver, struct dom_element **element);
static int svg_text_read(struct vm_realm *realm, vm_value receiver, struct bind_svg_chars *chars);
static float svg_text_sum(const struct bind_svg_chars *chars, size_t begin, size_t end);
static int svg_text_bound(struct vm_realm *realm, const char *method, uint32_t number, const struct bind_svg_chars *chars);

/*
 * Classifies canonical SVG nodes by exact native local name without allocation.
 */
int
bind_svg_node_interface(
	const struct dom_element *element)
{
	int same;

	/* The caller establishes the real canonical SVG namespace before classification. */
	same = vm_string_equal_ascii(element->local_name, "text");
	if (same)
		return BIND_SVG_TEXT_ELEMENT;

	/* A tspan inherits text positioning on its exact canonical local identity. */
	same = vm_string_equal_ascii(element->local_name, "tspan");
	if (same)
		return BIND_SVG_TSPAN_ELEMENT;

	/* A textPath inherits text content independently of positioning. */
	same = vm_string_equal_ascii(element->local_name, "textPath");
	if (same)
		return BIND_SVG_TEXT_PATH_ELEMENT;

	/* The exact supported geometry subtype retains its own native width interface. */
	same = vm_string_equal_ascii(element->local_name, "rect");
	if (same)
		return BIND_SVG_RECT_ELEMENT;

	/* The link, use and image nodes have their own interfaces with an href. */
	if (vm_string_equal_ascii(element->local_name, "a"))
		return BIND_SVG_A_ELEMENT;
	if (vm_string_equal_ascii(element->local_name, "use"))
		return BIND_SVG_USE_ELEMENT;
	if (vm_string_equal_ascii(element->local_name, "image"))
		return BIND_SVG_IMAGE_ELEMENT;

	/* A style element has its sheet. */
	if (vm_string_equal_ascii(element->local_name, "style"))
		return BIND_SVG_STYLE_ELEMENT;

	/* Succeeded: other SVG nodes retain their genuine generic SVG identity. */
	return BIND_SVG_ELEMENT;
}

/* getNumberOfChars(): the UTF-16 units of the element's text as it is laid out. */
static int
svg_text_chars(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_svg_chars chars;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The characters the drawing places for the element. */
	error = svg_text_read(realm, receiver, &chars);
	if (error != 0)
		return error;
	*result = vm_value_number((double)(chars.last - chars.first));
	free(chars.items);

	/* Succeeded: the number is given. */
	return 0;
}

/* getComputedTextLength(): how far the pen moves over the element's characters. */
static int
svg_text_length(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_svg_chars chars;
	float length;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The advances of the characters, the gaps between them not counted. */
	error = svg_text_read(realm, receiver, &chars);
	if (error != 0)
		return error;
	length = svg_text_sum(&chars, chars.first, chars.last);
	*result = vm_value_number((double)length);
	free(chars.items);

	/* Succeeded: the length is given. */
	return 0;
}

/* getSubStringLength(charnum, nchars): the advances of nchars units from charnum, or to the end. */
static int
svg_text_substring_length(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_svg_chars chars;
	struct dom_element *element;
	char message[192];
	uint32_t charnum;
	uint32_t nchars;
	size_t units;
	size_t end;
	size_t mark;
	float length;
	int error;

	/* Both arguments must be given. */
	if (count < 2U) {
		snprintf(message, sizeof(message), "Failed to execute 'getSubStringLength' on 'SVGTextContentElement': 2 arguments required, but only %u present.", count);
		error = vm_throw_type_error(realm, message);
		return error;
	}

	/* A receiver that is no text is refused before the arguments are converted. */
	error = svg_text_this(realm, receiver, &element);
	if (error != 0)
		return error;

	/* The conversions may run script, so they come before the characters are recorded. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &receiver);
	error = vm_to_uint32(realm, args[0], &charnum);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = vm_to_uint32(realm, args[1], &nchars);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = svg_text_read(realm, receiver, &chars);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* charnum must name a unit of the element's text. */
	error = svg_text_bound(realm, "getSubStringLength", charnum, &chars);
	if (error != 0) {
		free(chars.items);
		return vm_pin_return(realm->heap, mark, error);
	}

	/* The end is the last unit's when nchars reaches past it. */
	units = chars.last - chars.first;
	end = units;
	if ((size_t)nchars <= units - (size_t)charnum)
		end = (size_t)charnum + (size_t)nchars;
	length = svg_text_sum(&chars, chars.first + (size_t)charnum, chars.first + end);
	*result = vm_value_number((double)length);
	free(chars.items);

	/* Succeeded: the length of the part is given. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Records the characters of a text receiver through the host; a document with
 * no window, and a receiver that is not in it, have none.  Returns 0 and
 * chars (whose items the caller frees), or the status of a refused receiver.
 */
static int
svg_text_read(
	struct vm_realm *realm,
	vm_value receiver,
	struct bind_svg_chars *chars)
{
	struct dom_element *element;
	struct bind_window *window;
	size_t mark;
	int connected;
	int error;

	/* Only a text receiver has characters. */
	memset(chars, 0, sizeof(*chars));
	error = svg_text_this(realm, receiver, &element);
	if (error != 0)
		return error;

	/* A document with no window, or a receiver out of it, has none. */
	window = element->node.document->view;
	if (window == NULL || window->detached || window->host.node_svg_text == NULL)
		return 0;
	connected = dom_is_inclusive_ancestor(&window->document->node, &element->node);
	if (!connected)
		return 0;

	/* The receiver lives while the layout is brought up to date. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &receiver);
	(void)window->host.node_svg_text(window->host.context, &element->node, chars);

	/* Succeeded: the characters are recorded, none when there are none. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* The sum of the advances of the units [begin, end), each character once. */
static float
svg_text_sum(
	const struct bind_svg_chars *chars,
	size_t begin,
	size_t end)
{
	double sum;
	size_t index;

	/* A part that starts in the middle of a character still has its advance. */
	sum = 0.0;
	for (index = begin; index < end; index++) {
		if (index == begin || chars->items[index].lead)
			sum += (double)chars->items[index].advance;
	}

	/* Succeeded: the sum, a float as the method returns it. */
	return (float)sum;
}

/* Throws the IndexSizeError of a charnum at or past the number of the element's units; 0 when it names one. */
static int
svg_text_bound(
	struct vm_realm *realm,
	const char *method,
	uint32_t number,
	const struct bind_svg_chars *chars)
{
	char message[192];
	const char *relation;
	size_t units;
	int status;

	/* A charnum inside the text is fine. */
	units = chars->last - chars->first;
	if ((size_t)number < units)
		return 0;

	/* The message tells a charnum equal to the number of units from one past it. */
	relation = "greater than";
	if ((size_t)number == units)
		relation = "greater than or equal to";
	snprintf(message, sizeof(message), "Failed to execute '%s' on 'SVGTextContentElement': The charnum provided (%u) is %s the maximum bound (%zu).", method, number, relation, units);
	status = bind_throw_dom(realm, "IndexSizeError", message);
	return status;
}

/* Rejects wrong namespace, local case, unrelated interfaces and forged platform receivers. */
static int
svg_text_this(
	struct vm_realm *realm,
	vm_value receiver,
	struct dom_element **element)
{
	struct dom_node *node;
	int interface;
	int error;

	/* Existing native node branding rejects public prototype and expando imitations. */
	error = bind_this_node(realm, receiver, &node);
	if (error != 0)
		return error;

	/* Non-elements cannot carry the supported native SVG text-content brand. */
	if (node->type != DOM_ELEMENT) {
		error = bind_throw_illegal(realm);
		if (error != 0)
			return error;

		/* Succeeded: the receiver refusal follows the existing native throw contract. */
		return 0;
	}

	/* Only canonical SVG text-content subtypes share this actual operation. */
	*element = (struct dom_element *)node;
	if ((*element)->ns != DOM_NS_SVG) {
		error = bind_throw_illegal(realm);
		if (error != 0)
			return error;

		/* Succeeded: the namespace refusal follows the existing native throw contract. */
		return 0;
	}

	/* Exact local spelling determines the native inherited interface, independent of folded tag IDs. */
	interface = bind_svg_node_interface(*element);
	if (interface != BIND_SVG_TEXT_ELEMENT &&
	    interface != BIND_SVG_TSPAN_ELEMENT &&
	    interface != BIND_SVG_TEXT_PATH_ELEMENT) {
		error = bind_throw_illegal(realm);
		if (error != 0)
			return error;

		/* Succeeded: the subtype refusal follows the existing native throw contract. */
		return 0;
	}

	/* Succeeded: this is a genuine supported native text-content element. */
	return 0;
}

/*
 * Gives the computed style of an element of window's document, from the
 * host's style callback or the window's own.  ENOENT when the window no
 * longer shows the element's document.
 */
int
bind_svg_computed_style(
	struct bind_window *window,
	struct dom_element *element,
	struct css_style *style)
{
	int error;

	/* An inactive owner cannot dereference an old Page host context. */
	if (window->detached || element->node.document != window->document)
		return ENOENT;

	/* Uses the actual owner's host style callback or its existing child fallback. */
	if (window->host.computed_style != NULL) {
		error = window->host.computed_style(window->host.context, element, style);
		if (error != 0)
			return error;
	} else {
		error = bind_style_context_compute(window, element, style);
		if (error != 0)
			return error;
	}

	/* Succeeded: the actual computed display and whitespace fields are available. */
	return 0;
}
