/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The element names the engine knows, and the lookup from a name to its
 * tag number.
 */

#include "dom/dom.h"

#include <string.h>

/* The longest known name ("annotation-xml"), in characters. */
#define NAMES_LONGEST		16U

/*
 * The names in enum dom_tag order, which is byte order, so a name is found
 * by binary search.  The first entry stands for unknown names.
 */
static const char *const dom_tag_names[DOM_TAG_COUNT] = {
	"",
	"a",
	"abbr",
	"acronym",
	"address",
	"annotation-xml",
	"applet",
	"area",
	"article",
	"aside",
	"audio",
	"b",
	"base",
	"basefont",
	"bdi",
	"bdo",
	"bgsound",
	"big",
	"blink",
	"blockquote",
	"body",
	"br",
	"button",
	"canvas",
	"caption",
	"center",
	"cite",
	"code",
	"col",
	"colgroup",
	"data",
	"datalist",
	"dd",
	"del",
	"desc",
	"details",
	"dfn",
	"dialog",
	"dir",
	"div",
	"dl",
	"dt",
	"em",
	"embed",
	"fieldset",
	"figcaption",
	"figure",
	"font",
	"footer",
	"foreignobject",
	"form",
	"frame",
	"frameset",
	"h1",
	"h2",
	"h3",
	"h4",
	"h5",
	"h6",
	"head",
	"header",
	"hgroup",
	"hr",
	"html",
	"i",
	"iframe",
	"image",
	"img",
	"input",
	"ins",
	"isindex",
	"kbd",
	"keygen",
	"label",
	"legend",
	"li",
	"link",
	"listing",
	"main",
	"malignmark",
	"map",
	"mark",
	"marquee",
	"math",
	"menu",
	"menuitem",
	"meta",
	"meter",
	"mglyph",
	"mi",
	"mn",
	"mo",
	"ms",
	"mtext",
	"multicol",
	"nav",
	"nextid",
	"nobr",
	"noembed",
	"noframes",
	"noscript",
	"object",
	"ol",
	"optgroup",
	"option",
	"output",
	"p",
	"param",
	"picture",
	"plaintext",
	"pre",
	"progress",
	"q",
	"rb",
	"rp",
	"rt",
	"rtc",
	"ruby",
	"s",
	"samp",
	"script",
	"search",
	"section",
	"select",
	"slot",
	"small",
	"source",
	"spacer",
	"span",
	"strike",
	"strong",
	"style",
	"sub",
	"summary",
	"sup",
	"svg",
	"table",
	"tbody",
	"td",
	"template",
	"textarea",
	"tfoot",
	"th",
	"thead",
	"time",
	"title",
	"tr",
	"track",
	"tt",
	"u",
	"ul",
	"var",
	"video",
	"wbr",
	"xmp",
};

/*
 * Finds the tag number of a lower case element name, or DOM_TAG_UNKNOWN.
 */
int
dom_tag_lookup(
	const uint16_t *units,
	size_t length)
{
	char name[NAMES_LONGEST + 1U];
	size_t index;
	int low;
	int high;
	int middle;
	int order;

	/* A name longer than any known one is unknown. */
	if (length == 0 || length > NAMES_LONGEST)
		return DOM_TAG_UNKNOWN;

	/* Copies the name as a C string; known names are ASCII. */
	for (index = 0; index < length; index++) {
		/* A character past ASCII makes the name unknown. */
		if (units[index] > 0x7fU)
			return DOM_TAG_UNKNOWN;

		/* Keeps the character. */
		name[index] = (char)units[index];
	}

	/* Ends the C string. */
	name[length] = '\0';

	/* Searches the sorted names after the unknown entry. */
	low = 1;
	high = DOM_TAG_COUNT - 1;
	while (low <= high) {
		middle = low + (high - low) / 2;
		order = strcmp(name, dom_tag_names[middle]);
		if (order == 0)
			return middle;

		/* Continues in the half that can hold the name. */
		if (order < 0) {
			high = middle - 1;
		} else {
			low = middle + 1;
		}
	}

	/* The name is not a known one. */
	return DOM_TAG_UNKNOWN;
}

/*
 * Names a tag number (the empty string for DOM_TAG_UNKNOWN).
 */
const char *
dom_tag_name(
	int tag)
{
	/* Anything outside the table is unknown. */
	if (tag <= DOM_TAG_UNKNOWN || tag >= DOM_TAG_COUNT)
		return "";

	/* Reports the name. */
	return dom_tag_names[tag];
}

/*
 * Reports whether a local name is a valid custom element name: a lower
 * case letter, then anything but white space, '/', '>', NUL and upper case
 * letters with at least one '-', and not one of the names the platform
 * reserves.
 */
int
dom_custom_name(
	const struct vm_string *name)
{
	static const char *const reserved[] = {
		"annotation-xml", "color-profile", "font-face", "font-face-src",
		"font-face-uri", "font-face-format", "font-face-name", "missing-glyph"
	};
	size_t length;
	size_t index;
	uint16_t unit;
	int hyphen;

	/* The first character is a lower case letter. */
	length = name->length;
	if (length < 2)
		return 0;
	unit = vm_string_at(name, 0);
	if (unit < 'a' || unit > 'z')
		return 0;

	/* The rest are any characters a name of an element may have but upper case letters, one at least a hyphen. */
	hyphen = 0;
	for (index = 1; index < length; index++) {
		unit = vm_string_at(name, index);
		if (unit == '-')
			hyphen = 1;
		else if ((unit >= 'A' && unit <= 'Z') || unit == '/' || unit == '>' || unit == 0)
			return 0;
		else if (unit == ' ' || unit == '\t' || unit == '\n' || unit == '\f' || unit == '\r')
			return 0;
	}
	if (!hyphen)
		return 0;

	/* The reserved names are not custom element names. */
	for (index = 0; index < sizeof(reserved) / sizeof(reserved[0]); index++) {
		if (vm_string_equal_ascii(name, reserved[index]))
			return 0;
	}

	/* Succeeded: a valid custom element name. */
	return 1;
}

/*
 * Tells whether an element matches :defined: one a constructor built, or
 * one no definition has touched that is not an HTML element of a valid
 * custom element name (such an element waits for its definition).
 */
int
dom_element_defined(
	const struct dom_element *element)
{
	/* A definition's verdict. */
	if (element->custom_state == DOM_CUSTOM_BUILT)
		return 1;
	if (element->custom_state == DOM_CUSTOM_FAILED)
		return 0;

	/* Otherwise the name decides (a known tag's name is no custom element name). */
	if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_UNKNOWN || element->local_name == NULL)
		return 1;
	return !dom_custom_name(element->local_name);
}

/*
 * Tells whether a custom element has a state that :state() names: one of the
 * names its CustomStateSet keeps, compared with case.
 */
int
dom_element_has_custom_state(
	const struct dom_element *element,
	const struct vm_string *name)
{
	const struct vm_string *states;
	size_t start;
	size_t end;
	size_t index;
	uint16_t unit;
	uint16_t wanted;

	states = element->custom_states;
	if (states == NULL || name->length == 0)
		return 0;

	/* Each name sits between two U+0000 units; the one of the same length and units is the state. */
	for (start = 1; start < states->length; start = end + 1U) {
		for (end = start; end < states->length; end++) {
			unit = vm_string_at(states, end);
			if (unit == 0U)
				break;
		}
		if (end - start != name->length)
			continue;
		for (index = 0; index < name->length; index++) {
			unit = vm_string_at(states, start + index);
			wanted = vm_string_at(name, index);
			if (unit != wanted)
				break;
		}
		if (index == name->length)
			return 1;
	}

	/* Succeeded: the element has no such state. */
	return 0;
}

/*
 * Sets what a definition made of an element (DOM_CUSTOM_*); the page is
 * styled again when that changes whether the element is :defined.
 */
void
dom_element_set_custom_state(
	struct dom_element *element,
	int state)
{
	int before;

	/* An element a definition touches waits for none any more. */
	if (state != DOM_CUSTOM_NONE)
		dom_custom_count(element, element->node.document, 0);

	/* Only a change of :defined restyles. */
	before = dom_element_defined(element);
	element->custom_state = state;
	if (before != dom_element_defined(element))
		dom_note_change(&element->node, DOM_CHANGE_DEFINED, NULL, NULL);
}

/* The bucket of a document's custom_waiting that a local name is counted in. */
static unsigned
names_custom_bucket(
	struct vm_string *name)
{
	return vm_string_hash(name) % DOM_CUSTOM_BUCKETS;
}

/*
 * Counts an element in a document's custom_waiting (add nonzero) or takes
 * it out, when it waits for a custom element definition: an HTML element
 * of a valid custom element name no definition has touched.
 */
void
dom_custom_count(
	struct dom_element *element,
	struct dom_document *document,
	int add)
{
	uint16_t *count;

	/* Only an element that waits is counted (a known tag's name is no custom element name). */
	if (element->custom_state != DOM_CUSTOM_NONE || element->ns != DOM_NS_HTML || element->tag != DOM_TAG_UNKNOWN ||
	    element->local_name == NULL || !dom_custom_name(element->local_name))
		return;

	/* A count too high only costs a search: a full one stays full (it no longer knows how many it holds), and none goes below 0. */
	count = &document->custom_waiting[names_custom_bucket(element->local_name)];
	if (*count == UINT16_MAX)
		return;
	if (add)
		(*count)++;
	else if (*count != 0)
		(*count)--;
}

/*
 * Tells whether an element of the document may wait for the definition of
 * a name: when not, no element of the document's trees is of that name and
 * untouched by a definition.
 */
int
dom_custom_waiting(
	const struct dom_document *document,
	struct vm_string *name)
{
	return document->custom_waiting[names_custom_bucket(name)] != 0;
}
