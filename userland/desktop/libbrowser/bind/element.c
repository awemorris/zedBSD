/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Elements for scripts: the Element interface (names, attributes and the
 * mixins' members) and HTMLElement (the reflected attributes the first
 * pass needs, and click).
 */

#include "bind/internal.h"

#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static int element_this(struct vm_realm *realm, vm_value this_value, struct dom_element **element);
static int element_tag_name(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_namespace_uri(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_prefix(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_local_name(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_id_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_id_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_slot_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_slot_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_class_name_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_class_name_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_attributes_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_title_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_title_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_lang_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_lang_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_dir_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_dir_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_keyword_match(const struct vm_string *value, const char *keyword);
static struct dom_element *element_parent_or_host(const struct dom_element *element);
static int element_inherited(const struct dom_element *element, const char *name, const char *on, const char *off);
static int element_translated(const struct dom_element *element);
static int element_keyword_index(const struct vm_string *value, const char *const *keywords);
static int element_form_inheriting(const struct dom_element *element);
static int element_input_type_is(const struct dom_element *element, const char *type);
static const char *element_autocapitalize_hint(const struct vm_string *value);
static int element_reflect_set_ascii(struct vm_realm *realm, vm_value this_value, const char *name, const char *text);
static int element_reflect_keyword(struct vm_realm *realm, vm_value this_value, const char *name, const char *const *keywords, vm_value *result);
static int element_translate_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_translate_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_access_key_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_access_key_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_draggable_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_draggable_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_spellcheck_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_spellcheck_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_autocapitalize_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_autocapitalize_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_autocorrect_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_autocorrect_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_enter_key_hint_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_enter_key_hint_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_input_mode_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_input_mode_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_writing_suggestions_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_writing_suggestions_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_hidden_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_hidden_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_hidden_until_found(const struct vm_string *value);
static int element_inert_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_inert_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int details_open_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int details_open_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int details_toggle_task(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int details_toggle_unqueue(struct bind_window *window, struct dom_element *element, int *found);
static int element_get_attribute(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_set_attribute(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_remove_attribute(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_has_attribute(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_has_attributes(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_get_attribute_names(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_attribute_put(struct vm_realm *realm, struct dom_element *element, vm_value name, vm_value value, int judge);
static int element_attribute_judge(struct vm_realm *realm, struct dom_element *element, const struct vm_string *name, vm_value given, vm_value *value);
static int element_attribute_drop(struct vm_realm *realm, struct dom_element *element, vm_value name);
static int element_attribute_toggle(struct vm_realm *realm, struct dom_element *element, vm_value name, int given, int force, int *present);
static int element_toggle_attribute(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_get_attribute_ns(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_has_attribute_ns(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_find_ns(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, struct dom_attribute **attribute);
static int element_click(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_set_pointer_capture(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_release_pointer_capture(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_has_pointer_capture(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int element_capture(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, int op, int *answer);
static int element_attribute_name(struct vm_realm *realm, const struct dom_element *element, vm_value value, struct vm_string **name);
static int image_src_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int image_src_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int image_alt_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int image_alt_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int image_width_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int image_width_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int image_height_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int image_height_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int image_current_src(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int image_complete(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int image_state(struct vm_realm *realm, struct dom_element *element, struct bind_image *state);
static int image_natural_width(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int image_natural_height(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int image_dimension(struct vm_realm *realm, vm_value this_value, const char *name, vm_value *result);
static int image_x_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int image_y_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int image_position(struct vm_realm *realm, vm_value this_value, int top, vm_value *result);
static int script_src_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int script_src_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int script_type_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int script_type_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int script_async_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int script_async_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int script_text_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int script_text_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int script_this(struct vm_realm *realm, vm_value this_value, struct dom_element **element);
static int element_reflect_get(struct vm_realm *realm, vm_value this_value, const char *name, vm_value *result);
static int element_reflect_set(struct vm_realm *realm, vm_value this_value, const char *name, const vm_value *args, unsigned count);

/*
 * The attributes of Element, with the members of its mixins.  The table
 * is constant for the life of the program.
 */
static const struct bind_attribute element_attributes[] = {
	{ "tagName", element_tag_name, NULL },
	{ "localName", element_local_name, NULL },
	{ "namespaceURI", element_namespace_uri, NULL },
	{ "prefix", element_prefix, NULL },
	{ "id", element_id_get, element_id_set },
	{ "className", element_class_name_get, element_class_name_set },
	{ "attributes", element_attributes_get, NULL },
	{ "children", bind_children, NULL },
	{ "firstElementChild", bind_first_element_child_get, NULL },
	{ "lastElementChild", bind_last_element_child_get, NULL },
	{ "childElementCount", bind_child_element_count, NULL },
	{ "previousElementSibling", bind_previous_element_sibling, NULL },
	{ "nextElementSibling", bind_next_element_sibling, NULL },
	{ "classList", bind_class_list, bind_class_list_set },
	{ "part", bind_part_list_get, bind_part_list_set },
	{ "clientWidth", bind_client_width, NULL },
	{ "clientHeight", bind_client_height, NULL },
	{ "clientTop", bind_client_top, NULL },
	{ "clientLeft", bind_client_left, NULL },
	{ "scrollWidth", bind_scroll_width, NULL },
	{ "scrollHeight", bind_scroll_height, NULL },
	{ "scrollTop", bind_scroll_top, bind_scroll_top_set },
	{ "scrollLeft", bind_scroll_left, bind_scroll_position_set },
	{ "shadowRoot", bind_shadow_root_get, NULL },
	{ "slot", element_slot_get, element_slot_set },
	{ "assignedSlot", bind_assigned_slot_get, NULL },
	{ "innerHTML", bind_inner_html_get, bind_inner_html_set },
	{ "outerHTML", bind_outer_html_get, bind_outer_html_set },
	{ "currentCSSZoom", bind_current_css_zoom, NULL },
	{ NULL, NULL, NULL }
};

/*
 * The operations of Element, with the members of its mixins.  The table
 * is constant for the life of the program.
 */
static const struct bind_operation element_operations[] = {
	{ "attachShadow", 1, bind_attach_shadow },
	{ "computedStyleMap", 0, bind_typed_om_computed_map },
	{ "getAttribute", 1, element_get_attribute },
	{ "setAttribute", 2, element_set_attribute },
	{ "removeAttribute", 1, element_remove_attribute },
	{ "hasAttribute", 1, element_has_attribute },
	{ "hasAttributes", 0, element_has_attributes },
	{ "getAttributeNames", 0, element_get_attribute_names },
	{ "toggleAttribute", 1, element_toggle_attribute },
	{ "getAttributeNS", 2, element_get_attribute_ns },
	{ "hasAttributeNS", 2, element_has_attribute_ns },
	{ "setAttributeNS", 3, bind_set_attribute_ns },
	{ "removeAttributeNS", 2, bind_remove_attribute_ns },
	{ "getAttributeNode", 1, bind_get_attribute_node },
	{ "getAttributeNodeNS", 2, bind_get_attribute_node_ns },
	{ "setAttributeNode", 1, bind_set_attribute_node },
	{ "setAttributeNodeNS", 1, bind_set_attribute_node_ns },
	{ "removeAttributeNode", 1, bind_remove_attribute_node },
	{ "getElementsByTagName", 1, bind_get_elements_by_tag_name },
	{ "getElementsByTagNameNS", 2, bind_get_elements_by_tag_name_ns },
	{ "getElementsByClassName", 1, bind_get_elements_by_class_name },
	{ "append", 0, bind_append },
	{ "prepend", 0, bind_prepend },
	{ "replaceChildren", 0, bind_replace_children },
	{ "moveBefore", 2, bind_move_before },
	{ "remove", 0, bind_remove },
	{ "before", 0, bind_before },
	{ "after", 0, bind_after },
	{ "replaceWith", 0, bind_replace_with },
	{ "querySelector", 1, bind_query_selector },
	{ "querySelectorAll", 1, bind_query_selector_all },
	{ "matches", 1, bind_matches },
	{ "webkitMatchesSelector", 1, bind_webkit_matches_selector },
	{ "closest", 1, bind_closest },
	{ "getBoundingClientRect", 0, bind_get_bounding_client_rect },
	{ "getClientRects", 0, bind_get_client_rects },
	{ "checkVisibility", 0, bind_check_visibility },
	{ "insertAdjacentHTML", 2, bind_insert_adjacent_html },
	{ "setHTMLUnsafe", 1, bind_set_html_unsafe },
	{ "insertAdjacentElement", 2, bind_insert_adjacent_element },
	{ "insertAdjacentText", 2, bind_insert_adjacent_text },
	{ "scrollIntoView", 0, bind_scroll_into_view },
	{ "scrollIntoViewIfNeeded", 0, bind_scroll_into_view_if_needed },
	{ "scrollTo", 0, bind_element_scroll_to },
	{ "scroll", 0, bind_element_scroll_to },
	{ "scrollBy", 0, bind_element_scroll_by },
	{ "setPointerCapture", 1, element_set_pointer_capture },
	{ "releasePointerCapture", 1, element_release_pointer_capture },
	{ "hasPointerCapture", 1, element_has_pointer_capture },
	{ NULL, 0, NULL }
};

/*
 * The Element interface.
 */
const struct bind_interface bind_element_interface = {
	"Element", BIND_NODE, 0, NULL, element_attributes, element_operations, NULL
};

/*
 * The attributes of HTMLElement.  The table is constant for the life of
 * the program.
 */
static const struct bind_attribute html_element_attributes[] = {
	{ "title", element_title_get, element_title_set },
	{ "lang", element_lang_get, element_lang_set },
	{ "dir", element_dir_get, element_dir_set },
	{ "hidden", element_hidden_get, element_hidden_set },
	{ "inert", element_inert_get, element_inert_set },
	{ "translate", element_translate_get, element_translate_set },
	{ "accessKey", element_access_key_get, element_access_key_set },
	{ "draggable", element_draggable_get, element_draggable_set },
	{ "spellcheck", element_spellcheck_get, element_spellcheck_set },
	{ "autocapitalize", element_autocapitalize_get, element_autocapitalize_set },
	{ "autocorrect", element_autocorrect_get, element_autocorrect_set },
	{ "enterKeyHint", element_enter_key_hint_get, element_enter_key_hint_set },
	{ "inputMode", element_input_mode_get, element_input_mode_set },
	{ "writingSuggestions", element_writing_suggestions_get, element_writing_suggestions_set },
	{ "dataset", bind_dataset, NULL },
	{ "style", bind_style, bind_style_set },
	{ "attributeStyleMap", bind_typed_om_attribute_map, NULL },
	{ "offsetWidth", bind_offset_width, NULL },
	{ "offsetHeight", bind_offset_height, NULL },
	{ "offsetParent", bind_offset_parent, NULL },
	{ "offsetTop", bind_offset_top, NULL },
	{ "offsetLeft", bind_offset_left, NULL },
	{ NULL, NULL, NULL }
};

/*
 * The operations of HTMLElement.  The table is constant for the life of
 * the program.
 */
static const struct bind_operation html_element_operations[] = {
	{ "click", 0, element_click },
	{ NULL, 0, NULL }
};

/*
 * The HTMLElement interface (every HTML element's, in this pass).
 */
const struct bind_interface bind_html_element_interface = {
	"HTMLElement", BIND_ELEMENT, 0, NULL, html_element_attributes, html_element_operations, NULL
};

/*
 * The attributes of MathMLElement.
 */
static const struct bind_attribute mathml_element_attributes[] = {
	{ "dataset", bind_dataset, NULL },
	{ "style", bind_style, bind_style_set },
	{ "attributeStyleMap", bind_typed_om_attribute_map, NULL },
	{ NULL, NULL, NULL }
};

/*
 * The MathMLElement interface.
 */
const struct bind_interface bind_mathml_element_interface = {
	"MathMLElement", BIND_ELEMENT, 0, NULL, mathml_element_attributes, NULL, NULL
};

/* The boolean open attribute belongs only to HTMLDetailsElement. */
static const struct bind_attribute details_attributes[] = {
	{ "open", details_open_get, details_open_set },
	{ NULL, NULL, NULL }
};

/* A details element has its own interface and inherits all HTMLElement members. */
const struct bind_interface bind_html_details_element_interface = {
	"HTMLDetailsElement", BIND_HTML_ELEMENT, 0, NULL, details_attributes, NULL, NULL
};

/* A dialog element has its own interface (its members are made by the prelude) and inherits all HTMLElement members. */
const struct bind_interface bind_html_dialog_element_interface = {
	"HTMLDialogElement", BIND_HTML_ELEMENT, 0, NULL, NULL, NULL, NULL
};

/* The a and area elements have their own interfaces (their members, the hyperlink utilities, are made by the prelude). */
static const struct bind_attribute anchor_attributes[] = {
	{ "relList", bind_anchor_rel_list_get, bind_anchor_rel_list_set },
	{ NULL, NULL, NULL }
};

const struct bind_interface bind_html_anchor_element_interface = {
	"HTMLAnchorElement", BIND_HTML_ELEMENT, 0, NULL, anchor_attributes, NULL, NULL
};

const struct bind_interface bind_html_area_element_interface = {
	"HTMLAreaElement", BIND_HTML_ELEMENT, 0, NULL, anchor_attributes, NULL, NULL
};

/*
 * The attributes of HTMLImageElement.  The table is constant for the life
 * of the program.
 */
static const struct bind_attribute image_attributes[] = {
	{ "src", image_src_get, image_src_set },
	{ "srcset", bind_image_srcset_get, bind_image_srcset_set },
	{ "sizes", bind_image_sizes_get, bind_image_sizes_set },
	{ "currentSrc", image_current_src, NULL },
	{ "loading", bind_image_loading_get, bind_image_loading_set },
	{ "decoding", bind_image_decoding_get, bind_image_decoding_set },
	{ "alt", image_alt_get, image_alt_set },
	{ "width", image_width_get, image_width_set },
	{ "height", image_height_get, image_height_set },
	{ "complete", image_complete, NULL },
	{ "naturalWidth", image_natural_width, NULL },
	{ "naturalHeight", image_natural_height, NULL },
	{ "x", image_x_get, NULL },
	{ "y", image_y_get, NULL },
	{ NULL, NULL, NULL }
};

/*
 * The HTMLImageElement interface (img elements', and new Image()'s).  An
 * image a script makes is not loaded in this pass: it is complete and
 * has no natural size.
 */
const struct bind_interface bind_html_image_element_interface = {
	"HTMLImageElement", BIND_HTML_ELEMENT, 0, NULL, image_attributes, NULL, NULL
};

/* The members of HTMLScriptElement that need the element's own state (the others reflect in the prelude). */
static const struct bind_attribute script_attributes[] = {
	{ "src", script_src_get, script_src_set },
	{ "type", script_type_get, script_type_set },
	{ "async", script_async_get, script_async_set },
	{ "text", script_text_get, script_text_set },
	{ "blocking", bind_script_blocking_get, bind_script_blocking_set },
	{ NULL, NULL, NULL }
};

/* The HTMLScriptElement interface (script elements'). */
const struct bind_interface bind_html_script_element_interface = {
	"HTMLScriptElement", BIND_HTML_ELEMENT, 0, NULL, script_attributes, NULL, NULL
};

/*
 * Tells whether an element's class attribute lists a class name (an
 * atom), as a whole word between ASCII whitespace; in a quirks-mode
 * document without regard to ASCII case.
 */
int
bind_element_has_class(
	const struct dom_element *element,
	const struct vm_string *name)
{
	const struct dom_attribute *attribute;
	const struct vm_string *classes;
	size_t index;
	size_t start;
	size_t length;
	size_t offset;
	uint16_t unit;
	uint16_t word_unit;
	uint16_t name_unit;
	int space;
	int same;
	int folds;

	/* The class attribute (its name's atom is found by comparing names). */
	classes = NULL;
	for (index = 0; index < element->attribute_count; index++) {
		attribute = &element->attributes[index];
		if (attribute->ns != DOM_NS_NONE)
			continue;
		same = vm_string_equal_ascii(attribute->name, "class");
		if (same) {
			classes = attribute->value;
			break;
		}
	}

	/* No class attribute has no classes. */
	if (classes == NULL)
		return 0;

	/* Compares each word of the attribute with the name, both folded in a quirks-mode document. */
	folds = element->node.document != NULL && element->node.document->quirks == DOM_QUIRKS;
	start = 0;
	for (index = 0; index <= classes->length; index++) {
		/* The end of the value ends the last word. */
		space = 1;
		if (index < classes->length) {
			unit = vm_string_at(classes, index);
			space = 0;
			if (unit == 0x20U || unit == 0x09U || unit == 0x0aU || unit == 0x0cU || unit == 0x0dU)
				space = 1;
		}

		/* A character of a word goes on to the next. */
		if (!space)
			continue;

		/* A word of the name's length with the same units is the class. */
		length = index - start;
		same = 0;
		if (length == name->length && length != 0)
			same = 1;
		for (offset = 0; same && offset < length; offset++) {
			word_unit = vm_string_at(classes, start + offset);
			name_unit = vm_string_at(name, offset);
			if (folds && word_unit >= 'A' && word_unit <= 'Z')
				word_unit = (uint16_t)(word_unit + 0x20U);
			if (folds && name_unit >= 'A' && name_unit <= 'Z')
				name_unit = (uint16_t)(name_unit + 0x20U);
			if (word_unit != name_unit)
				same = 0;
		}

		/* The word is the class, or the next word starts after the space. */
		if (same)
			return 1;
		start = index + 1U;
	}

	/* No word is the name. */
	return 0;
}

/*
 * Gives an image's rendered content width or height (an img or an image
 * input): *available is set with the value in *result when it has a box.
 */
int
bind_image_rendered_dimension(
	struct vm_realm *realm,
	struct dom_element *element,
	const char *name,
	int *available,
	vm_value *result)
{
	struct dom_document *document;
	struct bind_window *window;
	struct bind_box box;
	struct vm_cell *roots[2];
	double pixels;
	unsigned index;
	int connected;
	int found;
	int same;
	int finite;
	int status;

	/* A detached image or inactive owner has only its existing attribute fallback. */
	*available = 0;
	document = element->node.document;
	window = document->view;
	if (window == NULL ||
	    window->detached ||
	    window->host.node_box == NULL)
		return 0;
	connected = dom_is_connected(&element->node);
	if (!connected)
		return 0;

	/* Both native target and actual owner survive GC even if the host retires the child. */
	roots[0] = &element->node.cell;
	roots[1] = &window->realm->cell;
	for (index = 0; index < 2U; index++) {
		status = vm_heap_add_root(realm->heap, &roots[index]);
		if (status != 0) {
			/* Release only earlier registrations if a root slot cannot be installed. */
			while (index != 0) {
				index--;
				vm_heap_remove_root(realm->heap, &roots[index]);
			}

			/* Allocation failure never publishes an unprotected host observation. */
			return status;
		}
	}

	/* The native host provides actual layout, never a CSS string or author width getter. */
	memset(&box, 0, sizeof(box));
	found = window->host.node_box(window->host.context, &element->node, &box);
	status = 0;
	if (found &&
	    !window->detached &&
	    element->node.document == document &&
	    document->view == window) {
		/* Revalidate connection after callbacks that may remove the queried image. */
		connected = dom_is_connected(&element->node);
		if (connected) {
			/* Image IDL dimensions exclude actual used borders and padding on each axis. */
			same = strcmp(name, "width");
			if (same == 0) {
				pixels = box.width - box.border_left - box.border_right - box.padding_left - box.padding_right;
			} else {
				pixels = box.height - box.border_top - box.border_bottom - box.padding_top - box.padding_bottom;
			}

			/* Checked nonnegative fixed-unit sizes fit the existing integer image IDL result. */
			finite = isfinite(pixels);
			if (!finite || pixels > INT_MAX) {
				status = EOVERFLOW;
			} else {
				/* Negative content extents have zero unsigned image size. */
				if (pixels < 0)
					pixels = 0;
				*result = vm_value_int32((int32_t)pixels);
				*available = 1;
			}
		}
	}

	/* Every host outcome releases the target and owner roots before returning. */
	for (index = 0; index < 2U; index++)
		vm_heap_remove_root(realm->heap, &roots[index]);
	if (status != 0)
		return status;

	/* Succeeded: available distinguishes rendered dimensions from attribute fallback. */
	return 0;
}

/* Finds the element a method's this value stands for, throwing a TypeError otherwise. */
static int
element_this(
	struct vm_realm *realm,
	vm_value this_value,
	struct dom_element **element)
{
	struct dom_node *node;
	int status;

	/* The node, which must be an element. */
	node = bind_node_of(this_value);
	if (node == NULL || node->type != DOM_ELEMENT) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the element is found. */
	*element = (struct dom_element *)node;
	return 0;
}

/* Returns the element's NamedNodeMap, the same object each time. */
static int
element_attributes_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element. */
	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;

	/* Its map. */
	status = bind_named_node_map(realm, element, result);
	if (status != 0)
		return status;

	/* Succeeded: the map is reported. */
	return 0;
}

/* Reports a qualified name, uppercasing HTML elements only within HTML Documents. */
static int
element_tag_name(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct wb_units units;
	uint16_t unit;
	size_t index;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element. */
	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;

	/* The qualified name: the prefix, a colon and the local name. */
	wb_units_init(&units);
	status = 0;
	if (element->prefix != NULL) {
		status = vm_string_append_units(element->prefix, &units);
		if (status == 0)
			status = wb_units_append_code_point(&units, ':');
	}

	/* Then the local name. */
	if (status == 0)
		status = vm_string_append_units(element->local_name, &units);

	/* Only an HTML Document uppercases the qualified name of an HTML element. */
	for (index = 0;
	     status == 0 &&
	     element->ns == DOM_NS_HTML &&
	     element->node.document->content == DOM_CONTENT_HTML &&
	     index < units.length;
	     index++) {
		unit = units.data[index];
		if (unit >= 'a' && unit <= 'z')
			units.data[index] = (uint16_t)(unit - 0x20U);
	}

	/* The string. */
	if (status == 0)
		status = bind_units(realm, units.data, units.length, result);
	wb_units_release(&units);
	if (status != 0)
		return status;

	/* Succeeded: the tag name is reported. */
	return 0;
}

/* Reports the element's local name (localName). */
static int
element_local_name(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element. */
	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;

	/* Succeeded: the name's atom is the string. */
	*result = vm_value_cell(element->local_name);
	return 0;
}

/* Reports the URL of the element's namespace (namespaceURI). */
static int
element_namespace_uri(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	static const char *const urls[] = {
		[DOM_NS_HTML] = "http://www.w3.org/1999/xhtml",
		[DOM_NS_SVG] = "http://www.w3.org/2000/svg",
		[DOM_NS_MATHML] = "http://www.w3.org/1998/Math/MathML"
	};
	struct dom_element *element;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element. */
	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;

	/* Script-created elements retain their exact namespace URI, including custom ones. */
	if (element->namespace_uri != NULL) {
		*result = vm_value_cell(element->namespace_uri);
		return 0;
	}

	/* Parser-created elements retain their existing built-in namespace mapping. */
	if (element->ns >= sizeof(urls) / sizeof(urls[0]) || urls[element->ns] == NULL) {
		*result = VM_VALUE_NULL;
		return 0;
	}

	/* Succeeded: the namespace's URL. */
	status = bind_string(realm, urls[element->ns], result);
	if (status != 0)
		return status;
	return 0;
}

/* Reports an element's namespace prefix, or null when its name has no prefix. */
static int
element_prefix(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A borrowed getter still requires an actual Element receiver. */
	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;

	/* The stored prefix is part of identity rather than a parsed attribute. */
	*result = VM_VALUE_NULL;
	if (element->prefix != NULL)
		*result = vm_value_cell(element->prefix);

	/* Succeeded: the receiver's exact prefix or its absence is reported. */
	return 0;
}

/* Reports the id attribute, or the empty string (id). */
static int
element_id_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The reflected attribute. */
	status = element_reflect_get(realm, this_value, "id", result);
	if (status != 0)
		return status;

	/* Succeeded: the id is reported. */
	return 0;
}

/* Reports the slot attribute (slot). */
static int
element_slot_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	return element_reflect_get(realm, this_value, "slot", result);
}

/* Sets the slot attribute (slot). */
static int
element_slot_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	*result = VM_VALUE_UNDEFINED;
	return element_reflect_set(realm, this_value, "slot", args, count);
}

/* Sets the id attribute (id). */
static int
element_id_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The reflected attribute. */
	*result = VM_VALUE_UNDEFINED;
	status = element_reflect_set(realm, this_value, "id", args, count);
	if (status != 0)
		return status;

	/* Succeeded: the id is set. */
	return 0;
}

/* Reports the class attribute, or the empty string (className). */
static int
element_class_name_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The reflected attribute. */
	status = element_reflect_get(realm, this_value, "class", result);
	if (status != 0)
		return status;

	/* Succeeded: the classes are reported. */
	return 0;
}

/* Sets the class attribute (className). */
static int
element_class_name_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The reflected attribute. */
	*result = VM_VALUE_UNDEFINED;
	status = element_reflect_set(realm, this_value, "class", args, count);
	if (status != 0)
		return status;

	/* Succeeded: the classes are set. */
	return 0;
}

/* Reports the title attribute, or the empty string (title). */
static int
element_title_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The reflected attribute. */
	status = element_reflect_get(realm, this_value, "title", result);
	if (status != 0)
		return status;

	/* Succeeded: the title is reported. */
	return 0;
}

/* Sets the title attribute (title). */
static int
element_title_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The reflected attribute. */
	*result = VM_VALUE_UNDEFINED;
	status = element_reflect_set(realm, this_value, "title", args, count);
	if (status != 0)
		return status;

	/* Succeeded: the title is set. */
	return 0;
}

/* Reports the lang attribute, or the empty string (lang). */
static int
element_lang_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The reflected attribute. */
	status = element_reflect_get(realm, this_value, "lang", result);
	if (status != 0)
		return status;

	/* Succeeded: the language is reported. */
	return 0;
}

/* Sets the lang attribute (lang). */
static int
element_lang_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The reflected attribute. */
	*result = VM_VALUE_UNDEFINED;
	status = element_reflect_set(realm, this_value, "lang", args, count);
	if (status != 0)
		return status;

	/* Succeeded: the language is set. */
	return 0;
}

/* An ASCII-insensitive match of an attribute value with one lower-case keyword. */
static int
element_keyword_match(
	const struct vm_string *value,
	const char *keyword)
{
	size_t length;
	size_t index;
	uint16_t unit;

	/* Absence matches no keyword. */
	if (value == NULL)
		return 0;
	length = strlen(keyword);
	if (value->length != length)
		return 0;

	/* Only ASCII upper case folds; the value is not trimmed. */
	for (index = 0U; index < length; index++) {
		unit = vm_string_at(value, index);
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit + 0x20U);
		if (unit != (uint16_t)(unsigned char)keyword[index])
			return 0;
	}

	/* Succeeded: the value names the keyword. */
	return 1;
}

/* Reports the dir attribute's keyword in lower case, or the empty string when it is missing or unknown (dir). */
static int
element_dir_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element. */
	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;

	/* Succeeded: its keyword is reported. */
	return bind_string(realm, bind_element_dir_keyword(element), result);
}

/* The dir attribute's keyword in lower case, or the empty string when it is missing or unknown. */
const char *
bind_element_dir_keyword(
	const struct dom_element *element)
{
	static const char *const keywords[] = { "ltr", "rtl", "auto", NULL };
	struct vm_string *attribute;
	unsigned index;

	/* A known keyword reports its canonical spelling. */
	attribute = dom_attribute_ascii(element, "dir");
	for (index = 0U; keywords[index] != NULL; index++) {
		if (element_keyword_match(attribute, keywords[index]))
			return keywords[index];
	}

	/* A missing or unknown value has no state. */
	return "";
}

/* Sets the dir attribute to the given text, unchanged (dir). */
static int
element_dir_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The reflected attribute. */
	*result = VM_VALUE_UNDEFINED;
	status = element_reflect_set(realm, this_value, "dir", args, count);
	if (status != 0)
		return status;

	/* Succeeded: the direction is set. */
	return 0;
}

/* An ASCII-insensitive match for the hidden attribute's special keyword. */
static int
element_hidden_until_found(const struct vm_string *value)
{
	static const char keyword[] = "until-found";
	size_t index;
	uint16_t unit;

	if (value == NULL || value->length != sizeof(keyword) - 1U)
		return 0;
	for (index = 0U; index < sizeof(keyword) - 1U; index++) {
		unit = vm_string_at(value, index);
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit + 0x20U);
		if (unit != (uint16_t)keyword[index])
			return 0;
	}
	return 1;
}

/* Reports the hidden attribute's missing, hidden or until-found state. */
static int
element_hidden_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_string *attribute;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	attribute = dom_attribute_ascii(element, "hidden");
	if (element_hidden_until_found(attribute))
		return bind_string(realm, "until-found", result);
	*result = vm_value_boolean(attribute != NULL);
	return 0;
}

/* Adds or removes the hidden attribute (hidden). */
static int
element_hidden_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_cell *roots[2];
	vm_value pair[2];
	vm_value given;
	struct vm_string *text;
	const char *new_value;
	double number;
	unsigned registered;
	int remove;
	int status;

	/* The element. */
	*result = VM_VALUE_UNDEFINED;
	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;

	/* The special keyword keeps its spelling; the other false-like values remove. */
	given = js_argument(args, count, 0);
	remove = 0;
	new_value = "";
	if (vm_value_is_string(given)) {
		text = (struct vm_string *)vm_value_as_cell(given);
		if (element_hidden_until_found(text))
			new_value = "until-found";
		else if (text->length == 0U)
			remove = 1;
	} else if (given == VM_VALUE_FALSE || given == VM_VALUE_NULL ||
	    given == VM_VALUE_UNDEFINED) {
		remove = 1;
	} else if (vm_value_is_number(given)) {
		number = vm_value_as_number(given);
		if (number == 0.0 || number != number)
			remove = 1;
	}

	/* Keeps in slots what is read after a call that may collect. */
	pair[0] = VM_VALUE_UNDEFINED;
	pair[1] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, pair, 2U);

	/* The attribute's name and its resulting value stay live through mutation. */
	status = bind_string(realm, "hidden", &pair[0]);
	if (status != 0)
		return status;
	roots[0] = vm_value_as_cell(pair[0]);
	registered = 0;
	status = vm_heap_add_root(realm->heap, &roots[0]);
	if (status != 0)
		return status;
	registered++;

	/* The name stays live while the empty value is allocated. */
	status = bind_string(realm, new_value, &pair[1]);
	if (status != 0)
		goto cleanup;
	roots[1] = vm_value_as_cell(pair[1]);
	status = vm_heap_add_root(realm->heap, &roots[1]);
	if (status != 0)
		goto cleanup;
	registered++;

	/* The omitted state removes; all other values set the content attribute. */
	if (remove)
		status = element_attribute_drop(realm, element, pair[0]);
	else
		status = element_attribute_put(realm, element, pair[0], pair[1], 0);

cleanup:
	/* Both temporary arguments leave the root set on every outcome. */
	while (registered != 0U) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* Either may have thrown. */
	if (status != 0)
		return status;

	/* Succeeded: the attribute follows the value. */
	return 0;
}

/* Reports whether the inert attribute is present (inert). */
static int
element_inert_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	*result = vm_value_boolean(dom_attribute_ascii(element, "inert") != NULL);
	return 0;
}

/* Adds the empty inert attribute for a true value and removes it for a false one (inert). */
static int
element_inert_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	vm_value name;
	int inert;
	int present;
	int status;

	/* The element. */
	*result = VM_VALUE_UNDEFINED;
	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &name);

	/* The attribute is there when the value is true, and not when it is false. */
	status = bind_string(realm, "inert", &name);
	if (status != 0)
		return status;
	inert = vm_to_boolean(js_argument(args, count, 0));
	status = element_attribute_toggle(realm, element, name, 1, inert, &present);
	if (status != 0)
		return status;

	/* Succeeded: the attribute follows the value. */
	return 0;
}

/* Finds the parent element, or the host when the parent is a shadow root. */
static struct dom_element *
element_parent_or_host(
	const struct dom_element *element)
{
	struct dom_node *parent;

	/* The parent node. */
	parent = element->node.parent;
	if (parent == NULL)
		return NULL;
	if (parent->type == DOM_ELEMENT)
		return (struct dom_element *)parent;

	/* Succeeded: a shadow root's host, or nothing. */
	return dom_shadow_host(parent);
}

/* Walks from an element to its ancestors for the nearest attribute naming the on or off state; the empty value is on, and none at all is on. */
static int
element_inherited(
	const struct dom_element *element,
	const char *name,
	const char *on,
	const char *off)
{
	const struct dom_element *current;
	struct vm_string *value;

	/* The nearest decided value wins. */
	for (current = element; current != NULL; current = element_parent_or_host(current)) {
		value = dom_attribute_ascii(current, name);
		if (value == NULL)
			continue;
		if (value->length == 0U || element_keyword_match(value, on))
			return 1;
		if (element_keyword_match(value, off))
			return 0;
	}

	/* Succeeded: nothing decided, which is on. */
	return 1;
}

/*
 * Tells whether an element is to be translated: the nearest translate attribute of an HTML element decides.
 * Unlike the other inherited states, an element of another namespace is passed over, and a shadow root ends the walk.
 */
static int
element_translated(
	const struct dom_element *element)
{
	const struct dom_node *node;
	struct vm_string *value;

	/* The nearest decided value wins. */
	for (node = &element->node; node != NULL && node->type == DOM_ELEMENT; node = node->parent) {
		element = (const struct dom_element *)node;
		if (element->ns != DOM_NS_HTML)
			continue;
		value = dom_attribute_ascii(element, "translate");
		if (value == NULL)
			continue;
		if (value->length == 0U || element_keyword_match(value, "yes"))
			return 1;
		if (element_keyword_match(value, "no"))
			return 0;
	}

	/* Succeeded: nothing decided, which is on. */
	return 1;
}

/* Finds the index of the keyword a value matches, or -1. */
static int
element_keyword_index(
	const struct vm_string *value,
	const char *const *keywords)
{
	int index;

	/* Absence matches nothing. */
	if (value == NULL)
		return -1;
	for (index = 0; keywords[index] != NULL; index++) {
		if (element_keyword_match(value, keywords[index]))
			return index;
	}

	/* Succeeded: no keyword is the value. */
	return -1;
}

/* Tells whether the element takes its autocapitalize and autocorrect state from its form owner. */
static int
element_form_inheriting(
	const struct dom_element *element)
{
	/* The listed controls that have a form owner. */
	return dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_BUTTON) ||
	    dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_FIELDSET) ||
	    dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_INPUT) ||
	    dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_OUTPUT) ||
	    dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_SELECT) ||
	    dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_TEXTAREA);
}

/* Tells whether the element is an input of the given type. */
static int
element_input_type_is(
	const struct dom_element *element,
	const char *type)
{
	/* An unknown type is text, so an exact match is enough. */
	if (!dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_INPUT))
		return 0;
	return element_keyword_match(dom_attribute_ascii(element, "type"), type);
}

/* Maps an autocapitalize attribute to its canonical state; a missing or empty value is the empty string. */
static const char *
element_autocapitalize_hint(
	const struct vm_string *value)
{
	static const char *const keywords[] = { "off", "none", "on", "sentences", "words", "characters", NULL };
	static const char *const states[] = { "none", "none", "sentences", "sentences", "words", "characters" };
	int index;

	/* No value has no state. */
	if (value == NULL || value->length == 0U)
		return "";

	/* A known keyword, or the default of an unknown one. */
	index = element_keyword_index(value, keywords);
	if (index < 0)
		return "sentences";

	/* Succeeded: the canonical state. */
	return states[index];
}

/* Sets a reflected attribute to fixed ASCII text. */
static int
element_reflect_set_ascii(
	struct vm_realm *realm,
	vm_value this_value,
	const char *name,
	const char *text)
{
	struct dom_element *element;
	struct vm_string *atom;
	struct vm_string *value;
	int status;

	/* The element and the atoms of the name and the text. */
	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	atom = vm_atom_from_ascii(realm->heap, name);
	value = vm_atom_from_ascii(realm->heap, text);
	if (atom == NULL || value == NULL)
		return ENOMEM;

	/* Succeeded when the attribute takes it. */
	return dom_element_set_attribute(element, atom, value);
}

/* Reports an attribute's value as the canonical spelling of a keyword it names, or the empty string. */
static int
element_reflect_keyword(
	struct vm_realm *realm,
	vm_value this_value,
	const char *name,
	const char *const *keywords,
	vm_value *result)
{
	struct dom_element *element;
	int index;
	int status;

	/* The element and its attribute's keyword. */
	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	index = element_keyword_index(dom_attribute_ascii(element, name), keywords);

	/* Succeeded: a known keyword reports its spelling; anything else has no state. */
	return bind_string(realm, index >= 0 ? keywords[index] : "", result);
}

/* Reports whether the element is to be translated, from the nearest translate attribute (translate). */
static int
element_translate_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element. */
	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;

	/* Succeeded: the state is reported. */
	*result = vm_value_boolean(element_translated(element));
	return 0;
}

/* Sets the translate attribute to yes or no (translate). */
static int
element_translate_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The attribute follows the value as a boolean. */
	*result = VM_VALUE_UNDEFINED;
	status = element_reflect_set_ascii(realm, this_value, "translate",
	    vm_to_boolean(js_argument(args, count, 0)) ? "yes" : "no");
	if (status != 0)
		return status;

	/* Succeeded: the attribute is set. */
	return 0;
}

/* Reports the accesskey attribute, or the empty string (accessKey). */
static int
element_access_key_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The reflected attribute. */
	status = element_reflect_get(realm, this_value, "accesskey", result);
	if (status != 0)
		return status;

	/* Succeeded: the key is reported. */
	return 0;
}

/* Sets the accesskey attribute to the given text (accessKey). */
static int
element_access_key_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The reflected attribute. */
	*result = VM_VALUE_UNDEFINED;
	status = element_reflect_set(realm, this_value, "accesskey", args, count);
	if (status != 0)
		return status;

	/* Succeeded: the attribute is set. */
	return 0;
}

/* Tells what an element's draggable attribute says (bind.h). */
int
bind_element_draggable_set(
	const struct dom_element *element)
{
	struct vm_string *value;
	int matches;

	/* The two keywords; anything else says nothing. */
	value = dom_attribute_ascii(element, "draggable");
	matches = element_keyword_match(value, "true");
	if (matches)
		return 1;
	matches = element_keyword_match(value, "false");
	if (matches)
		return 0;
	return -1;
}

/* Tells whether an element is draggable: the attribute decides, else images and links with an href are. */
int
bind_element_draggable(
	const struct dom_element *element)
{
	struct vm_string *href;
	int matches;
	int said;

	/* An explicit value decides. */
	said = bind_element_draggable_set(element);
	if (said != -1)
		return said;

	/* An image is. */
	matches = dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_IMG);
	if (matches)
		return 1;

	/* So is a link with an href, and nothing else. */
	matches = dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_A);
	if (!matches)
		return 0;
	href = dom_attribute_ascii(element, "href");
	if (href == NULL)
		return 0;
	return 1;
}

/* Reports whether the element is draggable (draggable). */
static int
element_draggable_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	int draggable;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element. */
	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;

	/* Succeeded: the state is reported. */
	draggable = bind_element_draggable(element);
	*result = vm_value_boolean(draggable);
	return 0;
}

/* Sets the draggable attribute to true or false (draggable). */
static int
element_draggable_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The attribute follows the value as a boolean. */
	*result = VM_VALUE_UNDEFINED;
	status = element_reflect_set_ascii(realm, this_value, "draggable",
	    vm_to_boolean(js_argument(args, count, 0)) ? "true" : "false");
	if (status != 0)
		return status;

	/* Succeeded: the attribute is set. */
	return 0;
}

/* Reports whether the element is to be spell-checked, from the nearest spellcheck attribute; a password input only when it says so itself (spellcheck). */
static int
element_spellcheck_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_string *value;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element. */
	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;

	/* A password input does not inherit. */
	if (element_input_type_is(element, "password")) {
		value = dom_attribute_ascii(element, "spellcheck");
		*result = vm_value_boolean(value != NULL &&
		    (value->length == 0U || element_keyword_match(value, "true")));
		return 0;
	}

	/* Succeeded: the nearest decided value. */
	*result = vm_value_boolean(element_inherited(element, "spellcheck", "true", "false"));
	return 0;
}

/* Sets the spellcheck attribute to true or false (spellcheck). */
static int
element_spellcheck_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The attribute follows the value as a boolean. */
	*result = VM_VALUE_UNDEFINED;
	status = element_reflect_set_ascii(realm, this_value, "spellcheck",
	    vm_to_boolean(js_argument(args, count, 0)) ? "true" : "false");
	if (status != 0)
		return status;

	/* Succeeded: the attribute is set. */
	return 0;
}

/* Reports the autocapitalize state: the attribute's, else the form owner's for a form control, else the empty string (autocapitalize). */
static int
element_autocapitalize_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct dom_element *form;
	const char *text;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element. */
	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;

	/* The element's own attribute. */
	text = element_autocapitalize_hint(dom_attribute_ascii(element, "autocapitalize"));

	/* Without one a form control follows its form owner. */
	if (text[0] == '\0' && element_form_inheriting(element)) {
		form = dom_form_owner(element);
		if (form != NULL)
			text = element_autocapitalize_hint(dom_attribute_ascii(form, "autocapitalize"));
	}

	/* Succeeded: the state is reported. */
	return bind_string(realm, text, result);
}

/* Sets the autocapitalize attribute to the given text (autocapitalize). */
static int
element_autocapitalize_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The reflected attribute. */
	*result = VM_VALUE_UNDEFINED;
	status = element_reflect_set(realm, this_value, "autocapitalize", args, count);
	if (status != 0)
		return status;

	/* Succeeded: the attribute is set. */
	return 0;
}

/* Reports whether autocorrection is on: the attribute's, else the form owner's for a form control; never for url, email and password inputs (autocorrect). */
static int
element_autocorrect_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_string *value;
	struct dom_element *form;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element. */
	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;

	/* These inputs never correct. */
	if (element_input_type_is(element, "url") ||
	    element_input_type_is(element, "email") ||
	    element_input_type_is(element, "password")) {
		*result = vm_value_boolean(0);
		return 0;
	}

	/* The element's own attribute decides, else a form control follows its form owner. */
	value = dom_attribute_ascii(element, "autocorrect");
	if (value == NULL && element_form_inheriting(element)) {
		form = dom_form_owner(element);
		if (form != NULL)
			value = dom_attribute_ascii(form, "autocorrect");
	}

	/* Succeeded: only off turns it off. */
	*result = vm_value_boolean(!element_keyword_match(value, "off"));
	return 0;
}

/* Sets the autocorrect attribute to on or off (autocorrect). */
static int
element_autocorrect_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The attribute follows the value as a boolean. */
	*result = VM_VALUE_UNDEFINED;
	status = element_reflect_set_ascii(realm, this_value, "autocorrect",
	    vm_to_boolean(js_argument(args, count, 0)) ? "on" : "off");
	if (status != 0)
		return status;

	/* Succeeded: the attribute is set. */
	return 0;
}

/* Reports the enterkeyhint attribute's keyword, or the empty string (enterKeyHint). */
static int
element_enter_key_hint_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	static const char *const keywords[] = { "enter", "done", "go", "next", "previous", "search", "send", NULL };
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The keyword the attribute names. */
	status = element_reflect_keyword(realm, this_value, "enterkeyhint", keywords, result);
	if (status != 0)
		return status;

	/* Succeeded: the hint is reported. */
	return 0;
}

/* Sets the enterkeyhint attribute to the given text (enterKeyHint). */
static int
element_enter_key_hint_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The reflected attribute. */
	*result = VM_VALUE_UNDEFINED;
	status = element_reflect_set(realm, this_value, "enterkeyhint", args, count);
	if (status != 0)
		return status;

	/* Succeeded: the attribute is set. */
	return 0;
}

/* Reports the inputmode attribute's keyword, or the empty string (inputMode). */
static int
element_input_mode_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	static const char *const keywords[] = { "none", "text", "tel", "url", "email", "numeric", "decimal", "search", NULL };
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The keyword the attribute names. */
	status = element_reflect_keyword(realm, this_value, "inputmode", keywords, result);
	if (status != 0)
		return status;

	/* Succeeded: the mode is reported. */
	return 0;
}

/* Sets the inputmode attribute to the given text (inputMode). */
static int
element_input_mode_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The reflected attribute. */
	*result = VM_VALUE_UNDEFINED;
	status = element_reflect_set(realm, this_value, "inputmode", args, count);
	if (status != 0)
		return status;

	/* Succeeded: the attribute is set. */
	return 0;
}

/* Reports true or false from the nearest writingsuggestions attribute (writingSuggestions). */
static int
element_writing_suggestions_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element. */
	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;

	/* Succeeded: the nearest decided value. */
	return bind_string(realm,
	    element_inherited(element, "writingsuggestions", "true", "false") ? "true" : "false", result);
}

/* Sets the writingsuggestions attribute to the given text (writingSuggestions). */
static int
element_writing_suggestions_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The reflected attribute. */
	*result = VM_VALUE_UNDEFINED;
	status = element_reflect_set(realm, this_value, "writingsuggestions", args, count);
	if (status != 0)
		return status;

	/* Succeeded: the attribute is set. */
	return 0;
}

/*
 * Queues a details toggle task as a timer of the browser's own; one that is
 * queued goes, and the new one at the end of the queue tells of all the
 * changes since the state before the first.
 */
int
bind_details_queue_toggle(
	struct bind_window *window,
	struct dom_element *element)
{
	struct vm_function *function;
	struct vm_cell *roots[2];
	unsigned registered;
	int was_open;
	int found;
	int status;

	/* The state before the first change; a task queued on another window's timers tells of this change too. */
	was_open = element->toggle_was_open;
	if (!element->toggle_pending)
		was_open = dom_attribute_ascii(element, "open") == NULL;
	else {
		status = details_toggle_unqueue(window, element, &found);
		if (status != 0 || !found)
			return status;
	}
	element->toggle_pending = 0;
	roots[0] = &element->node.cell;
	roots[1] = NULL;
	registered = 0U;
	status = vm_heap_add_root(window->realm->heap, &roots[0]);
	if (status != 0)
		return status;
	registered++;
	status = js_builtin_function(window->realm, "details toggle task", 0, details_toggle_task, NULL, &function);
	if (status != 0)
		goto cleanup;
	roots[1] = &function->object.cell;
	status = vm_heap_add_root(window->realm->heap, &roots[1]);
	if (status != 0)
		goto cleanup;
	registered++;
	function->data = vm_value_cell(element);
	status = bind_timer_start(window->realm, vm_value_cell(function), 0.0, BIND_TIMER_OWN);
	if (status == 0) {
		element->toggle_pending = 1;
		element->toggle_was_open = was_open;
	}

cleanup:
	while (registered != 0U) {
		registered--;
		vm_heap_remove_root(window->realm->heap, &roots[registered]);
	}
	return status;
}

/* Takes the element's toggle task off the window's timers, if it is there (found: 1). */
static int
details_toggle_unqueue(
	struct bind_window *window,
	struct dom_element *element,
	int *found)
{
	const struct bind_timer *timer;
	const struct vm_function *function;
	size_t index;

	*found = 0;
	for (index = 0; index < window->timers.count; index++) {
		timer = wb_vector_at(&window->timers, index);
		if (!timer->own || timer->animation || !vm_value_is_object(timer->callback) ||
		    vm_value_as_cell(timer->callback)->type != &vm_function_type)
			continue;
		function = vm_function_of(timer->callback);
		if (function->native != details_toggle_task || function->data != vm_value_cell(element))
			continue;

		*found = 1;
		bind_timer_stop(window->realm, timer->id);
		return 0;
	}
	return 0;
}

/* Runs after the current script task and sends one non-bubbling toggle. */
static int
details_toggle_task(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_function *callee;
	struct dom_element *element;
	int canceled;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	*result = VM_VALUE_UNDEFINED;
	callee = js_builtin_callee(realm);
	element = (struct dom_element *)vm_value_as_cell(callee->data);
	element->toggle_pending = 0;
	canceled = 0;
	return bind_fire_event(bind_window_of(realm), &element->node, "toggle", 0U, &canceled);
}

/* Reports the details element's reflected boolean open attribute. */
static int
details_open_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_DETAILS)
		return bind_throw_illegal(realm);
	*result = vm_value_boolean(dom_attribute_ascii(element, "open") != NULL);
	return 0;
}

/* Sets or removes the details element's open content attribute. */
static int
details_open_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_cell *roots[2];
	vm_value pair[2];
	unsigned registered;
	int was_open;
	int open;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	pair[0] = VM_VALUE_UNDEFINED;
	pair[1] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, pair, 2U);

	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_DETAILS)
		return bind_throw_illegal(realm);
	*result = VM_VALUE_UNDEFINED;
	was_open = dom_attribute_ascii(element, "open") != NULL;
	open = vm_to_boolean(js_argument(args, count, 0));
	status = bind_string(realm, "open", &pair[0]);
	if (status != 0)
		return status;
	roots[0] = vm_value_as_cell(pair[0]);
	registered = 0U;
	status = vm_heap_add_root(realm->heap, &roots[0]);
	if (status != 0)
		return status;
	registered++;
	status = bind_string(realm, "", &pair[1]);
	if (status != 0)
		goto cleanup;
	roots[1] = vm_value_as_cell(pair[1]);
	status = vm_heap_add_root(realm->heap, &roots[1]);
	if (status != 0)
		goto cleanup;
	registered++;
	if (open)
		status = element_attribute_put(realm, element, pair[0], pair[1], 0);
	else
		status = element_attribute_drop(realm, element, pair[0]);
	if (status == 0 && was_open != open)
		status = bind_details_queue_toggle(bind_window_of(realm), element);

cleanup:
	while (registered != 0U) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}
	return status;
}

/* Reports an attribute's value, or null when the element does not have it (getAttribute). */
static int
element_get_attribute(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct dom_attribute *attribute;
	struct vm_string *name;
	int status;

	/* The element and the attribute's name. */
	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	if (count < 1U) {
		status = vm_throw_type_error(realm, "Failed to execute 'getAttribute' on 'Element': 1 argument required, but only 0 present.");
		return status;
	}
	status = element_attribute_name(realm, element, js_argument(args, count, 0), &name);
	if (status != 0)
		return status;

	/* The attribute whose qualified name this is, if the element has it. */
	attribute = dom_element_find_attribute_qualified(element, name, 0);
	if (attribute == NULL) {
		*result = VM_VALUE_NULL;
		return 0;
	}

	/* Succeeded: the value is reported. */
	*result = vm_value_cell(attribute->value);
	return 0;
}

/* Sets an attribute's value, adding the attribute when needed (setAttribute). */
static int
element_set_attribute(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	int status;

	/* The element, then the attribute's name and the value. */
	*result = VM_VALUE_UNDEFINED;
	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	status = element_attribute_put(realm, element, js_argument(args, count, 0), js_argument(args, count, 1), 1);
	if (status != 0)
		return status;

	/* Succeeded: the attribute is set. */
	return 0;
}

/*
 * Sets an attribute of an element, adding it when needed.  The name and the
 * value are any values, converted in this order; a name that is empty throws.
 * judge is nonzero for setAttribute, whose value a document that requires
 * trusted values judges.
 */
static int
element_attribute_put(
	struct vm_realm *realm,
	struct dom_element *element,
	vm_value name,
	vm_value value,
	int judge)
{
	struct dom_attribute *attribute;
	struct vm_string *atom;
	struct vm_string *text;
	vm_value given;
	size_t mark;
	int status;

	/* The two values, and in their places what they are converted to; the value given is kept for a sink. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &name);
	vm_pin_argument(realm->heap, &value);
	vm_pin_local(realm->heap, &given);
	given = value;
	status = element_attribute_name(realm, element, name, &atom);
	if (status != 0)
		goto cleanup;
	atom = vm_string_fix(realm->heap, vm_value_cell(atom));
	if (atom == NULL) {
		status = ENOMEM;
		goto cleanup;
	}
	name = vm_value_cell(atom);
	status = bind_to_string(realm, value, &text);
	if (status != 0)
		goto cleanup;
	value = vm_value_cell(text);

	/* Rejects invalid attribute local names per the DOM standard. */
	if (!bind_attribute_local_name_valid(atom)) {
		struct wb_buffer message;

		wb_buffer_init(&message);
		status = wb_buffer_append_string(&message,
		    "Failed to execute 'setAttribute' on 'Element': '");
		if (status == 0)
			status = vm_string_to_utf8(atom, &message);
		if (status == 0)
			status = wb_buffer_append_string(&message,
			    "' is not a valid attribute name.");
		if (status == 0)
			status = bind_throw_dom(realm, "InvalidCharacterError",
			    wb_buffer_string(&message));
		wb_buffer_release(&message);
		goto cleanup;
	}

	/* A document that requires trusted values judges what setAttribute gives an attribute that takes one; script may run. */
	if (judge) {
		status = element_attribute_judge(realm, element, atom, given, &value);
		if (status != 0)
			goto cleanup;
		text = (struct vm_string *)vm_value_as_cell(value);
	}

	/* An attribute of a namespace that this qualified name names takes the value in place; else the element's own does. */
	attribute = dom_element_find_attribute_qualified(element, atom, 0);
	if (attribute != NULL && attribute->ns != DOM_NS_NONE)
		status = dom_element_change_attribute(element, attribute, text);
	else
		status = dom_element_set_attribute(element, atom, text);

	/* A frame's new source is told to the document it shows, which may cancel the load. */
	if (status == 0 && judge)
		status = bind_frame_source_navigate(realm, element, atom);

cleanup:
	/* Succeeded or failed: the values are the caller's again. */
	vm_pin_leave(realm->heap, mark);
	return status;
}

/*
 * Judges the value setAttribute gives the attribute of a qualified name, for a
 * window that requires trusted values: the attribute of that name the element
 * has, else one of no namespace, is judged with the value given (a trusted
 * value) or the string it was converted to, which *value holds, and the string
 * to set takes its place.  value is a slot the caller has pinned.  Returns 0,
 * VM_THROWN or an error number.
 */
static int
element_attribute_judge(
	struct vm_realm *realm,
	struct dom_element *element,
	const struct vm_string *name,
	vm_value given,
	vm_value *value)
{
	const struct vm_string *local;
	struct dom_attribute *attribute;
	struct bind_window *window;
	vm_value judged;
	vm_value string;
	size_t mark;
	int is_trusted;
	int is_string;
	int kind;
	int ns;
	int status;

	/* A window that requires nothing is not asked, and nothing is looked up for it. */
	window = bind_document_window(element->node.document);
	if (window == NULL || !window->trusted_required)
		return 0;

	/* The attribute the name stands for. */
	local = name;
	ns = DOM_NS_NONE;
	attribute = dom_element_find_attribute_qualified(element, name, 0);
	if (attribute != NULL && attribute->ns != DOM_NS_NONE) {
		local = attribute->name;
		ns = attribute->ns;
	}

	/* A trusted value is judged as it is; anything else by the string it was converted to, once. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &judged);
	judged = *value;
	is_trusted = bind_trusted_value(given, &kind, &string);
	if (is_trusted)
		judged = given;
	status = bind_trusted_attribute(realm, element, ns, local, "Failed to execute 'setAttribute' on 'Element'", &judged);

	/* An attribute that takes a plain string leaves a trusted value as it is, and the converted string stands. */
	is_string = vm_value_is_string(judged);
	if (status == 0 && is_string)
		*value = judged;
	return vm_pin_return(realm->heap, mark, status);
}

/* Removes an attribute (removeAttribute). */
static int
element_remove_attribute(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	int status;

	/* The element, then the attribute's name. */
	*result = VM_VALUE_UNDEFINED;
	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	status = element_attribute_drop(realm, element, js_argument(args, count, 0));
	if (status != 0)
		return status;

	/* Succeeded: the element does not have the attribute. */
	return 0;
}

/* Removes the attribute of an element that has a qualified name, which is any value, converted; one that is not there is no failure. */
static int
element_attribute_drop(
	struct vm_realm *realm,
	struct dom_element *element,
	vm_value name)
{
	struct dom_attribute *attribute;
	struct vm_string *atom;
	size_t mark;
	int status;

	/* The name, and in its place the atom it is converted to. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &name);
	status = element_attribute_name(realm, element, name, &atom);
	if (status != 0)
		goto cleanup;
	name = vm_value_cell(atom);

	/* The attribute goes, if the element has it. */
	attribute = dom_element_find_attribute_qualified(element, atom, 0);
	if (attribute != NULL)
		status = dom_element_remove_attribute_record(element, attribute);

cleanup:
	/* Succeeded or failed: the name is the caller's again. */
	vm_pin_leave(realm->heap, mark);
	return status;
}

/* Reports whether the element has an attribute (hasAttribute). */
static int
element_has_attribute(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct dom_attribute *attribute;
	struct vm_string *name;
	int status;

	/* The element and the attribute's name. */
	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	if (count < 1U) {
		status = vm_throw_type_error(realm, "Failed to execute 'hasAttribute' on 'Element': 1 argument required, but only 0 present.");
		return status;
	}
	status = element_attribute_name(realm, element, js_argument(args, count, 0), &name);
	if (status != 0)
		return status;

	/* Whether the element has it. */
	attribute = dom_element_find_attribute_qualified(element, name, 0);
	*result = VM_VALUE_FALSE;
	if (attribute != NULL)
		*result = VM_VALUE_TRUE;

	/* Succeeded: the answer is reported. */
	return 0;
}

/* Reports whether the element has any attribute (hasAttributes). */
static int
element_has_attributes(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element. */
	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;

	/* Succeeded: whether any attribute is present is reported. */
	*result = vm_value_boolean(element->attribute_count != 0U);
	return 0;
}

/* Reports the qualified names of the attributes, in the order the element holds them (getAttributeNames). */
static int
element_get_attribute_names(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	vm_value array;
	struct vm_string *qualified;
	struct vm_cell *array_root;
	struct vm_cell *name_root;
	size_t index;
	struct vm_object *made;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &array);

	/* The element and an empty list that survives the string allocations. */
	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	status = bind_array_create(realm, &made);
	if (status != 0)
		return status;
	array = vm_value_cell(made);
	array_root = vm_value_as_cell(array);
	status = vm_heap_add_root(realm->heap, &array_root);
	if (status != 0)
		return status;

	/* Each attribute's qualified name is appended in order. */
	for (index = 0; index < element->attribute_count; index++) {
		status = bind_attribute_qualified(realm, &element->attributes[index], &qualified);
		if (status != 0)
			break;
		name_root = &qualified->cell;
		status = vm_heap_add_root(realm->heap, &name_root);
		if (status != 0)
			break;
		status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32((int32_t)index), vm_value_cell(qualified), VM_PROPERTY_DEFAULT);
		vm_heap_remove_root(realm->heap, &name_root);
		if (status != 0)
			break;
	}
	vm_heap_remove_root(realm->heap, &array_root);
	if (status != 0)
		return status;

	/* Succeeded: the list is reported. */
	*result = array;
	return 0;
}

/* Toggles an attribute, or forces its presence or absence, and reports whether it is present (toggleAttribute). */
static int
element_toggle_attribute(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	vm_value force;
	int present;
	int status;

	/* The element and the attribute's name, which is required. */
	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	if (count == 0U) {
		status = vm_throw_type_error(realm, "toggleAttribute requires an argument.");
		return status;
	}

	/* An absent or undefined force leaves the choice to the attribute's presence. */
	force = js_argument(args, count, 1);
	status = element_attribute_toggle(realm, element, args[0], force != VM_VALUE_UNDEFINED, vm_to_boolean(force), &present);
	if (status != 0)
		return status;

	/* Succeeded: whether the element has the attribute now. */
	*result = vm_value_boolean(present);
	return 0;
}

/*
 * Toggles an attribute of an element, or, with given, forces it to be there
 * (force) or not to be, and tells whether it is there afterwards.  The name
 * is any value; one that is converted to no valid name throws.
 */
static int
element_attribute_toggle(
	struct vm_realm *realm,
	struct dom_element *element,
	vm_value name,
	int given,
	int force,
	int *present)
{
	struct dom_attribute *attribute;
	struct vm_string *atom;
	vm_value empty;
	size_t mark;
	int status;

	/* The name, and in its place the atom it is converted to, which must be a valid name. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &name);
	vm_pin_local(realm->heap, &empty);
	status = element_attribute_name(realm, element, name, &atom);
	if (status != 0)
		goto cleanup;
	name = vm_value_cell(atom);
	if (!bind_attribute_local_name_valid(atom)) {
		status = bind_throw_dom(realm, "InvalidCharacterError", "The attribute name is not a valid name.");
		goto cleanup;
	}

	/* A present attribute goes unless force asks for it to stay. */
	attribute = dom_element_find_attribute_qualified(element, atom, 0);
	if (attribute != NULL) {
		*present = given && force;
		if (!*present)
			status = element_attribute_drop(realm, element, name);
		goto cleanup;
	}

	/* An absent attribute stays absent only when force asks for that. */
	*present = !given || force;
	if (!*present)
		goto cleanup;

	/* Otherwise the attribute is added with an empty value. */
	status = bind_string(realm, "", &empty);
	if (status == 0)
		status = element_attribute_put(realm, element, name, empty, 0);

cleanup:
	/* Succeeded or failed: the name is the caller's again. */
	vm_pin_leave(realm->heap, mark);
	return status;
}

/* Reports the value of the attribute of a namespace and a local name, or null (getAttributeNS). */
static int
element_get_attribute_ns(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_attribute *attribute;
	int status;

	/* The attribute, if the element has it. */
	status = element_find_ns(realm, this_value, args, count, &attribute);
	if (status != 0)
		return status;

	/* Succeeded: its value, or null. */
	*result = VM_VALUE_NULL;
	if (attribute != NULL)
		*result = vm_value_cell(attribute->value);
	return 0;
}

/* Reports whether the element has the attribute of a namespace and a local name (hasAttributeNS). */
static int
element_has_attribute_ns(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_attribute *attribute;
	int status;

	/* The attribute, if the element has it. */
	status = element_find_ns(realm, this_value, args, count, &attribute);
	if (status != 0)
		return status;

	/* Succeeded: whether it has it. */
	*result = vm_value_boolean(attribute != NULL);
	return 0;
}

/* Finds the attribute that a namespace (null or empty for none) and a local name (as written) name. */
static int
element_find_ns(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	struct dom_attribute **attribute)
{
	struct dom_element *element;
	struct vm_string *uri;
	struct vm_string *name;
	struct vm_cell *name_root;
	vm_value space;
	int status;

	/* The element, the local name and the namespace. */
	*attribute = NULL;
	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	status = bind_to_atom(realm, js_argument(args, count, 1), 0, &name);
	if (status != 0)
		return status;
	name = vm_string_fix(realm->heap, vm_value_cell(name));
	if (name == NULL)
		return ENOMEM;
	name_root = &name->cell;
	status = vm_heap_add_root(realm->heap, &name_root);
	if (status != 0)
		return status;
	uri = NULL;
	space = js_argument(args, count, 0);
	if (space != VM_VALUE_NULL && space != VM_VALUE_UNDEFINED) {
		status = bind_to_string(realm, space, &uri);
		if (status != 0) {
			vm_heap_remove_root(realm->heap, &name_root);
			return status;
		}
	}

	/* Succeeded: the attribute, or NULL. */
	*attribute = dom_element_find_attribute_uri(element, uri, name);
	vm_heap_remove_root(realm->heap, &name_root);
	return 0;
}

/* Performs a synthetic script click through native activation and event dispatch. */
static int
element_click(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_element *element;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element. */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;

	/* Use the target document realm when a method is borrowed across windows (a template's contents, that of the document they are for). */
	if (bind_document_window(element->node.document) != NULL)
		window = bind_document_window(element->node.document);
	status = bind_click_covered(vm_cover_native(realm, element_click), window, element);
	if (status != 0)
		return status;

	/* Succeeded: the click is dispatched. */
	return 0;
}

/* Makes the element the target of a pointer's events until it is released (setPointerCapture). */
static int
element_set_pointer_capture(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int answer;
	int status;

	/* The host takes the capture, or says why it cannot. */
	*result = VM_VALUE_UNDEFINED;
	status = element_capture(realm, this_value, args, count, BIND_CAPTURE_SET, &answer);
	if (status != 0)
		return status;

	/* Succeeded: the capture is asked for. */
	return 0;
}

/* Gives up the element's capture of a pointer (releasePointerCapture). */
static int
element_release_pointer_capture(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int answer;
	int status;

	/* The host lets go, or says why it cannot. */
	*result = VM_VALUE_UNDEFINED;
	status = element_capture(realm, this_value, args, count, BIND_CAPTURE_RELEASE, &answer);
	if (status != 0)
		return status;

	/* Succeeded: the capture is given up. */
	return 0;
}

/* Tells whether the element has a pointer's capture (hasPointerCapture). */
static int
element_has_pointer_capture(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int answer;
	int status;

	/* The host's answer; a pointer that is not active is not captured. */
	answer = 0;
	status = element_capture(realm, this_value, args, count, BIND_CAPTURE_HAS, &answer);
	if (status != 0)
		return status;
	*result = VM_VALUE_FALSE;
	if (answer)
		*result = VM_VALUE_TRUE;

	/* Succeeded: the answer is given. */
	return 0;
}

/*
 * Asks the host for a capture operation on the element for the pointer a call names: a pointer that is not
 * active throws NotFoundError, an element out of the document InvalidStateError.  A has asks without throwing.
 */
static int
element_capture(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	int op,
	int *answer)
{
	struct bind_window *window;
	struct dom_element *element;
	int32_t id;
	int status;

	/* The element and the pointer's number (a call without one is a TypeError). */
	*answer = 0;
	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	if (count < 1U)
		return vm_throw_type_error(realm, "Failed to execute a pointer capture call: 1 argument required, but only 0 present.");
	status = vm_to_int32(realm, js_argument(args, count, 0), &id);
	if (status != 0)
		return status;

	/* The window of the element's document asks (a borrowed method keeps the element's own). */
	window = bind_window_of(realm);
	if (element->node.document->view != NULL)
		window = element->node.document->view;

	/* No host, no active pointer. */
	if (window->host.pointer_capture == NULL) {
		if (op == BIND_CAPTURE_HAS)
			return 0;
		return bind_throw_dom(realm, "NotFoundError", "No active pointer is found with the given id.");
	}
	status = window->host.pointer_capture(window->host.context, element, id, op, answer);
	if (status == ENOENT) {
		*answer = 0;
		if (op == BIND_CAPTURE_HAS)
			return 0;
		return bind_throw_dom(realm, "NotFoundError", "No active pointer is found with the given id.");
	}
	if (status == EINVAL)
		return bind_throw_dom(realm, "InvalidStateError", "The element is not connected to a document.");
	if (status != 0)
		return status;

	/* Succeeded: the host did it. */
	return 0;
}

/* Converts an attribute name argument to its atom, in lower case for an HTML element. */
static int
element_attribute_name(
	struct vm_realm *realm,
	const struct dom_element *element,
	vm_value value,
	struct vm_string **name)
{
	int lower;
	int status;

	/* Only HTML elements in HTML documents fold attribute names to lower case. */
	lower = 0;
	if (element->ns == DOM_NS_HTML && element->node.document->content == DOM_CONTENT_HTML)
		lower = 1;

	/* The atom. */
	status = bind_to_atom(realm, value, lower, name);
	if (status != 0)
		return status;

	/* Succeeded: the name is found. */
	return 0;
}

/* Reports the src attribute resolved against the document's URL, or the empty string (src). */
static int
image_src_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The reflected attribute, resolved against the document's URL. */
	status = bind_reflect_url_get(realm, this_value, DOM_TAG_IMG, "src", result);
	if (status != 0)
		return status;

	/* Succeeded: the URL is reported. */
	return 0;
}

/* Sets the src attribute (src). */
static int
image_src_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The reflected attribute. */
	*result = VM_VALUE_UNDEFINED;
	status = element_reflect_set(realm, this_value, "src", args, count);
	if (status != 0)
		return status;

	/* Succeeded: the attribute is set. */
	return 0;
}

/* Reports the script's src attribute resolved against the document's URL, or the empty string (src). */
static int
script_src_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The reflected attribute of a <script> receiver, resolved against the document's URL. */
	status = bind_reflect_url_get(realm, this_value, DOM_TAG_SCRIPT, "src", result);
	if (status != 0)
		return status;

	/* Succeeded: the URL is reported. */
	return 0;
}

/* Sets the script's src attribute, which a document that requires trusted values judges first. */
static int
script_src_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The URL reflection of the attribute. */
	status = bind_reflect_url_set(realm, this_value, DOM_TAG_SCRIPT, "src", args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: the attribute is set. */
	return 0;
}

/* Reports the script's type attribute. */
static int
script_type_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	return element_reflect_get(realm, this_value, "type", result);
}

/* Sets the script's type attribute. */
static int
script_type_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	*result = VM_VALUE_UNDEFINED;
	return element_reflect_set(realm, this_value, "type", args, count);
}

/*
 * Reports the script's async: true while its force-async state holds (the
 * element was made by a script and neither the async property nor the async
 * attribute has been set), and whenever the async attribute is present.
 */
static int
script_async_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	int forced;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	status = script_this(realm, this_value, &element);
	if (status != 0)
		return status;

	/* Force-async is off for a parser's script and after the property or the attribute is set. */
	forced = (element->node.flags & (DOM_NODE_SCRIPT_ORDERED | DOM_NODE_PARSER_CREATED)) == 0U;
	*result = vm_value_boolean(forced || dom_attribute_ascii(element, "async") != NULL);

	/* Succeeded: async is reported. */
	return 0;
}

/* Adds or removes the script's async attribute. */
static int
script_async_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_cell *roots[2];
	vm_value pair[2];
	unsigned registered;
	int asynchronous;
	int status;

	/* The element. */
	*result = VM_VALUE_UNDEFINED;
	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	pair[0] = VM_VALUE_UNDEFINED;
	pair[1] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, pair, 2U);

	/* The attribute's name and the Boolean value. */
	asynchronous = vm_to_boolean(js_argument(args, count, 0));
	status = bind_string(realm, "async", &pair[0]);
	if (status != 0)
		return status;
	roots[0] = vm_value_as_cell(pair[0]);
	registered = 0;
	status = vm_heap_add_root(realm->heap, &roots[0]);
	if (status != 0)
		return status;
	registered++;

	/* The name stays live while the empty value is allocated. */
	status = bind_string(realm, "", &pair[1]);
	if (status != 0)
		goto cleanup;
	roots[1] = vm_value_as_cell(pair[1]);
	status = vm_heap_add_root(realm->heap, &roots[1]);
	if (status != 0)
		goto cleanup;
	registered++;

	/* The requested Boolean chooses addition or removal. */
	if (asynchronous) {
		status = element_attribute_put(realm, element, pair[0], pair[1], 0);
	} else {
		status = element_attribute_drop(realm, element, pair[0]);
	}

cleanup:
	/* Both temporary arguments leave the root set on every outcome. */
	while (registered != 0U) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* A failed attribute change leaves the ordering flag alone. */
	if (status != 0)
		return status;

	/* Setting the property, to either value, turns force-async off. */
	element->node.flags |= DOM_NODE_SCRIPT_ORDERED;

	/* Succeeded: the attribute and ordering state follow the property. */
	return 0;
}

/* Finds the script element a method's this value stands for, throwing a TypeError for any other receiver. */
static int
script_this(
	struct vm_realm *realm,
	vm_value this_value,
	struct dom_element **element)
{
	int status;

	/* The element, which must be a script in the HTML namespace. */
	status = element_this(realm, this_value, element);
	if (status != 0)
		return status;
	if ((*element)->ns != DOM_NS_HTML || (*element)->tag != DOM_TAG_SCRIPT) {
		status = bind_throw_illegal(realm);
		if (status != 0)
			return status;

		/* A host that failed to publish the exception still cannot admit this receiver. */
		return EINVAL;
	}

	/* Succeeded: the script element is found. */
	return 0;
}

/* Reports the script's text: the data of its own text children, joined. */
static int
script_text_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct wb_units units;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	status = script_this(realm, this_value, &element);
	if (status != 0)
		return status;

	/* The children's text. */
	wb_units_init(&units);
	status = bind_child_text_content(&element->node, &units);
	if (status == 0)
		status = bind_units(realm, units.data, units.length, result);
	wb_units_release(&units);

	/* The text is reported, or the failure. */
	return status;
}

/* Sets the script's text: replaces all its children with one text node (null is the text "null"). */
static int
script_text_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct wb_units units;
	vm_value given;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_argument(realm->heap, &this_value);

	/* The script. */
	*result = VM_VALUE_UNDEFINED;
	status = script_this(realm, this_value, &element);
	if (status != 0)
		return status;

	/* A document that requires trusted values judges the new text first, while the old children stand. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &given);
	given = js_argument(args, count, 0);
	status = bind_trusted_property(realm, element, DOM_TAG_SCRIPT, "text", &given);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The new text, converted as a DOMString. */
	wb_units_init(&units);
	status = bind_value_to_units(realm, given, &units);

	/* The children go and the text takes their place. */
	if (status == 0)
		status = bind_replace_all_text(realm, &element->node, units.data, units.length);
	wb_units_release(&units);

	/* The text is set, or the failure. */
	return vm_pin_return(realm->heap, mark, status);
}

/* Reports the alt attribute, or the empty string (alt). */
static int
image_alt_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The reflected attribute. */
	status = element_reflect_get(realm, this_value, "alt", result);
	if (status != 0)
		return status;

	/* Succeeded: the attribute is reported. */
	return 0;
}

/* Sets the alt attribute (alt). */
static int
image_alt_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The reflected attribute. */
	*result = VM_VALUE_UNDEFINED;
	status = element_reflect_set(realm, this_value, "alt", args, count);
	if (status != 0)
		return status;

	/* Succeeded: the attribute is set. */
	return 0;
}

/* Reports the width attribute as a whole number of pixels, 0 when it has none (width). */
static int
image_width_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The attribute's number. */
	status = image_dimension(realm, this_value, "width", result);
	if (status != 0)
		return status;

	/* Succeeded: the size is reported. */
	return 0;
}

/* Sets the width attribute to a number's text (width). */
static int
image_width_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The reflected attribute. */
	*result = VM_VALUE_UNDEFINED;
	status = element_reflect_set(realm, this_value, "width", args, count);
	if (status != 0)
		return status;

	/* Succeeded: the attribute is set. */
	return 0;
}

/* Reports the height attribute as a whole number of pixels, 0 when it has none (height). */
static int
image_height_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The attribute's number. */
	status = image_dimension(realm, this_value, "height", result);
	if (status != 0)
		return status;

	/* Succeeded: the size is reported. */
	return 0;
}

/* Sets the height attribute to a number's text (height). */
static int
image_height_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The reflected attribute. */
	*result = VM_VALUE_UNDEFINED;
	status = element_reflect_set(realm, this_value, "height", args, count);
	if (status != 0)
		return status;

	/* Succeeded: the attribute is set. */
	return 0;
}

/* Asks the host for an image's state; without a host an image has no source loaded. */
static int
image_state(
	struct vm_realm *realm,
	struct dom_element *element,
	struct bind_image *state)
{
	struct bind_window *window;

	/* Nothing until the host says. */
	memset(state, 0, sizeof(*state));
	window = bind_window_of(realm);
	if (window->host.image == NULL)
		return 0;
	return window->host.image(window->host.context, element, 0, state);
}

/* Reports the URL of the source the image chose (srcset, sizes and its picture's sources), or the empty string (currentSrc). */
static int
image_current_src(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_element *element;
	struct wb_buffer location;
	struct vm_string *string;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* this must be an element. */
	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;

	/* The host's choice (empty without one). */
	wb_buffer_init(&location);
	window = bind_window_of(realm);
	if (window->host.image_current != NULL) {
		status = window->host.image_current(window->host.context, element, &location);
		if (status != 0) {
			wb_buffer_release(&location);
			return status;
		}
	}
	string = vm_string_from_utf8(realm->heap, location.data == NULL ? "" : wb_buffer_string(&location), location.length);
	wb_buffer_release(&location);
	if (string == NULL)
		return ENOMEM;

	/* Succeeded: the URL. */
	*result = vm_value_cell((struct vm_cell *)string);
	return 0;
}

/* Reports whether the image is complete: without a source, decoded or broken, but not while it loads (complete). */
static int
image_complete(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct bind_image state;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* this must be an element. */
	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	status = image_state(realm, element, &state);
	if (status != 0)
		return status;

	/* Succeeded: whether it is done. */
	*result = vm_value_boolean(state.state != BIND_IMAGE_LOADING);
	return 0;
}

/* Reports the image's natural width: its decoded width, or 0 (naturalWidth). */
static int
image_natural_width(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct bind_image state;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* this must be an element. */
	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	status = image_state(realm, element, &state);
	if (status != 0)
		return status;

	/* Succeeded: the width. */
	*result = vm_value_int32(state.width);
	return 0;
}

/* Reports the image's natural height: its decoded height, or 0 (naturalHeight). */
static int
image_natural_height(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct bind_image state;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* this must be an element. */
	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	status = image_state(realm, element, &state);
	if (status != 0)
		return status;

	/* Succeeded: the height. */
	*result = vm_value_int32(state.height);
	return 0;
}

/* Reads a rendered image size or its nonrendered content attribute fallback. */
static int
image_dimension(
	struct vm_realm *realm,
	vm_value this_value,
	const char *name,
	vm_value *result)
{
	const struct vm_string *text;
	struct dom_element *element;
	struct bind_image state;
	int available;
	int same;
	vm_value attribute;
	uint16_t unit;
	size_t index;
	size_t first;
	int32_t pixels;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &attribute);
	vm_pin_argument(realm->heap, &this_value);

	/* Width and height accessors belong only to actual HTML namespace img elements. */
	status = element_this(realm, this_value, &element);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	same = vm_string_equal_ascii(element->local_name, "img");
	if (element->ns != DOM_NS_HTML || !same) {
		status = bind_throw_illegal(realm);
		return vm_pin_return(realm->heap, mark, status);
	}

	/* Rendered content dimensions precede the nonrendered content-attribute fallback. */
	status = bind_image_rendered_dimension(realm, element, name, &available, result);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (available)
		return vm_pin_return(realm->heap, mark, 0);

	/* The attribute's text. */
	status = element_reflect_get(realm, this_value, name, &attribute);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	text = (const struct vm_string *)vm_value_as_cell(attribute);

	/* Skips the leading spaces. */
	pixels = 0;
	index = 0;
	while (index < text->length) {
		unit = vm_string_at(text, index);
		if (unit != ' ' && unit != '\t' && unit != '\n')
			break;
		index++;
	}

	/* Accumulates the digits. */
	first = index;
	for (; index < text->length; index++) {
		/* The digits end at anything else. */
		unit = vm_string_at(text, index);
		if (unit < '0' || unit > '9')
			break;

		/* A number too large to grow further keeps its value so far. */
		if (pixels > 100000000)
			break;

		/* One more decimal place. */
		pixels = pixels * 10 + (int32_t)(unit - '0');
	}

	/* An attribute that gives no number leaves the picture's natural size (0 while it has none). */
	if (index == first) {
		status = image_state(realm, element, &state);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		same = strcmp(name, "width");
		pixels = same == 0 ? state.width : state.height;
	}

	/* Succeeded: the number. */
	*result = vm_value_int32(pixels);
	return vm_pin_return(realm->heap, mark, 0);
}

/* Reports a reflected attribute's value, or the empty string when the element does not have it. */
static int
element_reflect_get(
	struct vm_realm *realm,
	vm_value this_value,
	const char *name,
	vm_value *result)
{
	struct dom_element *element;
	struct dom_attribute *attribute;
	struct vm_string *atom;
	int status;

	/* The element and the attribute's atom. */
	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	atom = vm_atom_from_ascii(realm->heap, name);
	if (atom == NULL)
		return ENOMEM;

	/* An attribute the element does not have reflects as the empty string. */
	attribute = dom_element_find_attribute(element, DOM_NS_NONE, atom);
	if (attribute == NULL) {
		status = bind_string(realm, "", result);
		return status;
	}

	/* Succeeded: the value is reported. */
	*result = vm_value_cell(attribute->value);
	return 0;
}

/* Sets a reflected attribute to a value's string. */
static int
element_reflect_set(
	struct vm_realm *realm,
	vm_value this_value,
	const char *name,
	const vm_value *args,
	unsigned count)
{
	struct dom_element *element;
	struct vm_string *atom;
	struct vm_string *value;
	int status;

	/* The element, the attribute's atom and the value. */
	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	atom = vm_atom_from_ascii(realm->heap, name);
	if (atom == NULL)
		return ENOMEM;
	status = bind_to_string(realm, js_argument(args, count, 0), &value);
	if (status != 0)
		return status;

	/* The attribute takes it. */
	status = dom_element_set_attribute(element, atom, value);
	if (status != 0)
		return status;

	/* Succeeded: the attribute is set. */
	return 0;
}

/* x: how far the image's border box is from the left of the document. */
static int
image_x_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The distance across. */
	status = image_position(realm, this_value, 0, result);
	if (status != 0)
		return status;

	/* Succeeded: the distance. */
	return 0;
}

/* y: how far the image's border box is from the top of the document. */
static int
image_y_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The distance down. */
	status = image_position(realm, this_value, 1, result);
	if (status != 0)
		return status;

	/* Succeeded: the distance. */
	return 0;
}

/* Reports the x or y of an img's box, whole CSS pixels from the document's top left; 0 without a box. */
static int
image_position(
	struct vm_realm *realm,
	vm_value this_value,
	int top,
	vm_value *result)
{
	struct dom_element *element;
	int same;
	int status;

	/* Only an HTML img has them. */
	status = element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	same = vm_string_equal_ascii(element->local_name, "img");
	if (element->ns != DOM_NS_HTML || !same) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the place of its box. */
	*result = vm_value_int32((int32_t)bind_geometry_document_position(element, top));
	return 0;
}
