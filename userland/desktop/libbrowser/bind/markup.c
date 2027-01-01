/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Markup for scripts: innerHTML and outerHTML, and
 * insertAdjacentHTML, insertAdjacentElement and insertAdjacentText.
 *
 * Reading serializes the nodes (dom/serialize.c) with scripting as the
 * node's document has it.  Writing parses the text as an HTML fragment
 * in the context of an element (html_parser_create_fragment): the
 * element itself for innerHTML and for insertAdjacentHTML inside it, its
 * parent for outerHTML and for insertAdjacentHTML beside it, and a body
 * element in place of a fragment or of the html element.  The script
 * elements of a fragment do not run, as in other browsers.  setHTMLUnsafe
 * parses the same way with declarative shadow roots allowed.
 */

#include "bind/internal.h"
#include "html/html.h"
#include "xml/dom.h"

#include <stdlib.h>

#include <errno.h>
#include <stdio.h>
#include <string.h>

/*
 * Where insertAdjacent* puts a node relative to the element.
 */
enum markup_position {
	MARKUP_BEFORE_BEGIN,
	MARKUP_AFTER_BEGIN,
	MARKUP_BEFORE_END,
	MARKUP_AFTER_END
};

static int markup_template_content(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int markup_template_this(struct vm_realm *realm, vm_value this_value, struct dom_element **element);
static int markup_template_bool_get(struct vm_realm *realm, vm_value this_value, const char *attr, vm_value *result);
static int markup_template_bool_set(struct vm_realm *realm, vm_value this_value, const char *attr, vm_value value, vm_value *result);
static int markup_template_mode_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int markup_template_mode_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int markup_template_delegates_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int markup_template_delegates_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int markup_template_clonable_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int markup_template_clonable_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int markup_template_serializable_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int markup_template_serializable_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int markup_template_slot_assignment_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int markup_template_slot_assignment_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int markup_template_registry_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int markup_template_registry_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int markup_element_this(struct vm_realm *realm, vm_value this_value, struct dom_element **element);
static int markup_serialize(struct vm_realm *realm, const struct dom_node *node, int self, vm_value *result);
static int markup_parse(struct vm_realm *realm, struct dom_element *context, const struct dom_node *place, vm_value text, int shadow_roots, int null_empty, struct dom_node **fragment);
static int markup_parse_xml(struct vm_realm *realm, struct dom_element *context, const struct dom_node *place, const uint16_t *units, size_t length, struct dom_node **fragment);
static void markup_registries(struct dom_node *made, const struct dom_node *place);
static int markup_xml_append_ascii(struct wb_units *out, const char *ascii);
static int markup_xml_append_escaped(struct wb_units *out, const uint16_t *units, size_t length);
static int markup_xml_seen(const struct wb_vector *seen, const struct vm_string *prefix);
static int markup_xml_scopes(struct dom_element *context, struct wb_units *out);
static int markup_set_children(struct vm_realm *realm, vm_value this_value, vm_value text, int shadow_roots, const struct bind_trusted_sink *element_sink, const struct bind_trusted_sink *shadow_sink, int null_empty);
static int markup_set_outer(struct vm_realm *realm, struct dom_element *element, const vm_value *text);
static int markup_insert_text(struct vm_realm *realm, struct dom_element *element, vm_value place_name, const vm_value *text);
static int markup_mark_scripts(struct dom_node *node, int started);
static int markup_body(struct bind_window *window, struct dom_document *document, struct dom_element **context);
static int markup_context(struct bind_window *window, struct dom_node *node, struct dom_element **context);
static int markup_position(struct vm_realm *realm, const char *operation, vm_value value, int *position);
static int markup_insert(struct vm_realm *realm, struct dom_element *element, int position, struct dom_node *node, int *inserted);

/*
 * The places that make HTML of a string, which take a TrustedHTML where the
 * document requires one.  The table is constant for the life of the program.
 */
static const struct bind_trusted_sink markup_inner_html = {
	BIND_TRUSTED_HTML, "Failed to set the 'innerHTML' property on 'Element'", "Element innerHTML", 1
};
static const struct bind_trusted_sink markup_outer_html = {
	BIND_TRUSTED_HTML, "Failed to set the 'outerHTML' property on 'Element'", "Element outerHTML", 1
};
static const struct bind_trusted_sink markup_adjacent_html = {
	BIND_TRUSTED_HTML, "Failed to execute 'insertAdjacentHTML' on 'Element'", "Element insertAdjacentHTML", 0
};
static const struct bind_trusted_sink markup_unsafe_html = {
	BIND_TRUSTED_HTML, "Failed to execute 'setHTMLUnsafe' on 'Element'", "Element setHTMLUnsafe", 0
};
static const struct bind_trusted_sink markup_shadow_inner_html = {
	BIND_TRUSTED_HTML, "Failed to set the 'innerHTML' property on 'ShadowRoot'", "ShadowRoot innerHTML", 1
};
static const struct bind_trusted_sink markup_shadow_unsafe_html = {
	BIND_TRUSTED_HTML, "Failed to execute 'setHTMLUnsafe' on 'ShadowRoot'", "ShadowRoot setHTMLUnsafe", 0
};

/*
 * The attributes of HTMLTemplateElement.  The table is constant for the
 * life of the program.
 */
static const struct bind_attribute template_attributes[] = {
	{ "content", markup_template_content, NULL },
	{ "shadowRootMode", markup_template_mode_get, markup_template_mode_set },
	{ "shadowRootDelegatesFocus", markup_template_delegates_get, markup_template_delegates_set },
	{ "shadowRootClonable", markup_template_clonable_get, markup_template_clonable_set },
	{ "shadowRootSerializable", markup_template_serializable_get, markup_template_serializable_set },
	{ "shadowRootSlotAssignment", markup_template_slot_assignment_get, markup_template_slot_assignment_set },
	{ "shadowRootCustomElementRegistry", markup_template_registry_get, markup_template_registry_set },
	{ NULL, NULL, NULL }
};

/*
 * The HTMLTemplateElement interface (template elements').
 */
const struct bind_interface bind_html_template_element_interface = {
	"HTMLTemplateElement", BIND_HTML_ELEMENT, 0, NULL, template_attributes, NULL, NULL
};

/*
 * Finds where an element's children go for markup: a template's
 * contents, made when the template has none yet (a template a script
 * made or copied), or the element itself.
 */
int
bind_template_contents(
	struct dom_element *element,
	struct dom_node **contents)
{
	int template;

	/* An element other than a template holds its own children. */
	*contents = &element->node;
	template = dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_TEMPLATE);
	if (!template)
		return 0;

	/* A template without contents gets them. */
	if (element->content == NULL) {
		element->content = dom_template_content_create(element);
		if (element->content == NULL)
			return ENOMEM;
		dom_node_barrier(&element->node, element->content);
	}

	/* Succeeded: the template's contents. */
	*contents = element->content;
	return 0;
}

/*
 * Reports the HTML of an element's children, or of a template's contents
 * (innerHTML).
 */
int
bind_inner_html_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct dom_shadow_root *shadow;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A shadow root's children, or the element's. */
	shadow = dom_shadow_of(bind_node_of(this_value));
	if (shadow != NULL) {
		status = markup_serialize(realm, &shadow->node, 0, result);
		return status;
	}

	/* The element. */
	status = markup_element_this(realm, this_value, &element);
	if (status != 0)
		return status;

	/* Succeeded: its children's HTML. */
	status = markup_serialize(realm, &element->node, 0, result);
	if (status != 0)
		return status;
	return 0;
}

/*
 * The native getHTML() of the prelude: an element or a shadow root, whether
 * serializable shadow roots are written, and then the shadow roots named.
 */
int
bind_get_html(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_serialize_shadows shadows;
	struct dom_node **roots;
	struct dom_node *node;
	struct dom_node *given;
	struct wb_units units;
	unsigned index;
	int status;

	UNUSED_PARAMETER(this_value);
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || (node->type != DOM_ELEMENT && dom_shadow_of(node) == NULL))
		return bind_throw_illegal(realm);

	/* The shadow roots named. */
	shadows.serializable = vm_to_boolean(js_argument(args, count, 1));
	shadows.root_count = count > 2U ? count - 2U : 0U;
	roots = NULL;
	if (shadows.root_count != 0) {
		roots = malloc(shadows.root_count * sizeof(*roots));
		if (roots == NULL)
			return ENOMEM;
	}
	for (index = 0; index < shadows.root_count; index++) {
		given = bind_node_of(args[index + 2U]);
		if (dom_shadow_of(given) == NULL) {
			free(roots);
			return vm_throw_type_error(realm, "Failed to execute 'getHTML': Failed to convert value to 'ShadowRoot'.");
		}
		roots[index] = given;
	}
	shadows.roots = roots;

	/* The markup, as HTML whatever the document's kind. */
	wb_units_init(&units);
	status = dom_serialize_html(node, bind_document_scripting(node->document), &shadows, &units);
	free(roots);
	if (status == 0)
		status = bind_units(realm, units.data, units.length, result);
	wb_units_release(&units);
	return status;
}

/*
 * Replaces an element's children (or a template's contents) with the
 * nodes of an HTML fragment (innerHTML).
 */
int
bind_inner_html_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	/* The fragment is parsed with declarative shadow roots refused; null is the empty string. */
	*result = VM_VALUE_UNDEFINED;
	return markup_set_children(realm, this_value, js_argument(args, count, 0), 0, &markup_inner_html, &markup_shadow_inner_html, 1);
}

/*
 * Replaces an element's children with the nodes of an HTML fragment parsed
 * with declarative shadow roots allowed (setHTMLUnsafe).
 */
int
bind_set_html_unsafe(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	/* The one argument is required; null is the string "null". */
	*result = VM_VALUE_UNDEFINED;
	if (count < 1)
		return vm_throw_type_error(realm, "Failed to execute 'setHTMLUnsafe': 1 argument required, but only 0 present.");
	return markup_set_children(realm, this_value, args[0], 1, &markup_unsafe_html, &markup_shadow_unsafe_html, 0);
}

/*
 * Replaces the children of the element args[0] with the nodes of the HTML
 * args[1], for the engine's own editing: no sink is judged.
 */
int
bind_markup_put(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(this_value);

	/* The fragment is parsed as innerHTML's; null is the empty string. */
	*result = VM_VALUE_UNDEFINED;
	status = markup_set_children(realm, js_argument(args, count, 0), js_argument(args, count, 1), 0, NULL, NULL, 1);

	/* Succeeded: the nodes are the element's children, or the status of putting them. */
	return status;
}

/*
 * Replaces the children of an element, a shadow root or a template's
 * contents with the nodes of an HTML fragment parsed from the text, judged by
 * the sink of an element or of a shadow root (NULL: not judged).
 */
static int
markup_set_children(
	struct vm_realm *realm,
	vm_value this_value,
	vm_value text,
	int shadow_roots,
	const struct bind_trusted_sink *element_sink,
	const struct bind_trusted_sink *shadow_sink,
	int null_empty)
{
	const struct bind_trusted_sink *sink;
	struct dom_element *element;
	struct dom_node *target;
	struct dom_node *fragment;
	struct dom_shadow_root *shadow;
	struct dom_document *document;
	struct vm_cell *fragment_root;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &text);

	/* The element (a shadow root's host), and the fragment parsed in its context. */
	shadow = dom_shadow_of(bind_node_of(this_value));
	if (shadow != NULL) {
		element = shadow->host;
	} else {
		status = markup_element_this(realm, this_value, &element);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* The text the document lets the sink take; its default policy may run script. */
	sink = element_sink;
	document = element->node.document;
	if (shadow != NULL) {
		sink = shadow_sink;
		document = shadow->node.document;
	}
	if (sink != NULL) {
		status = bind_trusted_apply(realm, document, sink, &text);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* A shadow root takes the nodes, a template's contents, and any other element's children. */
	if (shadow != NULL) {
		target = &shadow->node;
	} else {
		status = bind_template_contents(element, &target);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* The nodes are read in the element's context and take the registry of the node they go into. */
	status = markup_parse(realm, element, target, text, shadow_roots, null_empty, &fragment);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The fragment survives the listeners of the frames that are unloaded. */
	fragment_root = &fragment->cell;
	status = vm_heap_add_root(realm->heap, &fragment_root);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The frames in the old children are unloaded before they go. */
	status = bind_frames_unload(target, 0);
	if (status != 0)
		goto cleanup;

	/* The old children go and the fragment's nodes are the children, as one change. */
	status = bind_replace_all(realm, target, fragment);

cleanup:
	/* The fragment is held until the children are inserted. */
	vm_heap_remove_root(realm->heap, &fragment_root);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the fragment's nodes are the children. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Parses HTML as a fragment in the context of a node, as
 * Range.createContextualFragment does: the node when it is an element, its
 * parent element when it is text, and a body element of the node's document
 * otherwise (or when the context would be the html element).  Unlike
 * innerHTML's, the fragment's scripts run when it is inserted.
 */
int
bind_markup_contextual_fragment(
	struct vm_realm *realm,
	struct dom_node *node,
	vm_value text,
	struct dom_node **fragment)
{
	struct bind_window *window;
	struct dom_element *context;
	struct dom_node *element;
	int html;
	int status;

	/* The element that the text is read in, if the node has one. */
	window = bind_window_of(realm);
	element = node;
	if (node->type == DOM_TEXT ||
	    node->type == DOM_CDATA_SECTION ||
	    node->type == DOM_COMMENT ||
	    node->type == DOM_PROCESSING_INSTRUCTION)
		element = node->parent;

	/* A node without an element, and the html element in HTML documents, stand for a body element. */
	html = 0;
	if (element != NULL && element->type == DOM_ELEMENT && node->document->content == DOM_CONTENT_HTML)
		html = dom_element_is(element, DOM_NS_HTML, DOM_TAG_HTML);
	if (element != NULL && element->type == DOM_ELEMENT && !html) {
		context = (struct dom_element *)element;
	} else {
		status = markup_body(window, node->document, &context);
		if (status != 0)
			return status;
	}

	/* The fragment, whose scripts may run when it goes into a document. */
	status = markup_parse(realm, context, element, text, 0, 0, fragment);
	if (status != 0)
		return status;
	status = markup_mark_scripts(*fragment, 0);
	if (status != 0)
		return status;

	/* Succeeded: the fragment. */
	return 0;
}

/*
 * Reports the HTML of an element itself with its descendants (outerHTML).
 */
int
bind_outer_html_get(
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
	status = markup_element_this(realm, this_value, &element);
	if (status != 0)
		return status;

	/* Succeeded: its HTML. */
	status = markup_serialize(realm, &element->node, 1, result);
	if (status != 0)
		return status;
	return 0;
}

/*
 * Replaces an element with the nodes of an HTML fragment parsed in its
 * parent's context (outerHTML); an element without a parent is left, and
 * a child of the document cannot be replaced.
 */
int
bind_outer_html_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	vm_value text;
	size_t mark;
	int status;

	/* The element. */
	*result = VM_VALUE_UNDEFINED;
	status = markup_element_this(realm, this_value, &element);
	if (status != 0)
		return status;

	/* The text the document lets the sink take; its default policy may run script. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &text);
	text = js_argument(args, count, 0);
	status = bind_trusted_apply(realm, element->node.document, &markup_outer_html, &text);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The replacement, which reads the element's parent only now. */
	status = markup_set_outer(realm, element, &text);
	return vm_pin_return(realm->heap, mark, status);
}

/* Replaces an element with the nodes of the HTML text, a slot the caller has pinned: what the unloaded frames run may move the string. */
static int
markup_set_outer(
	struct vm_realm *realm,
	struct dom_element *element,
	const vm_value *text)
{
	struct bind_window *window;
	struct dom_element *context;
	struct dom_node *parent;
	struct dom_node *fragment;
	struct vm_cell *fragment_root;
	int status;

	/* The frames in the element are unloaded before it goes. */
	window = bind_window_of(realm);
	status = bind_frames_unload(&element->node, 1);
	if (status != 0)
		return status;
	parent = element->node.parent;

	/* Without a parent nothing happens; the document's element cannot be replaced. */
	if (parent == NULL)
		return 0;
	if (parent->type == DOM_DOCUMENT) {
		status = bind_throw_dom(realm, "NoModificationAllowedError",
		    "Failed to set the 'outerHTML' property on 'Element': This element's parent is a Document, which may not be modified.");
		return status;
	}

	/* The fragment, parsed in the parent's context; null is the empty string. */
	status = markup_context(window, parent, &context);
	if (status != 0)
		return status;
	status = markup_parse(realm, context, parent, *text, 0, 1, &fragment);
	if (status != 0)
		return status;

	/* The fragment survives the listeners of the frames that are unloaded. */
	fragment_root = &fragment->cell;
	status = vm_heap_add_root(realm->heap, &fragment_root);
	if (status != 0)
		return status;

	/* Its nodes go where the element was, and the element goes, as one change. */
	status = bind_validate_replace(realm, parent, fragment, &element->node);
	if (status == 0)
		status = bind_replace_child(realm, parent, fragment, &element->node);
	vm_heap_remove_root(realm->heap, &fragment_root);
	if (status != 0)
		return status;

	/* Succeeded: the element is replaced. */
	return 0;
}

/*
 * Parses HTML and inserts its nodes before the element, as its first or
 * last children, or after it (insertAdjacentHTML).
 */
int
bind_insert_adjacent_html(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	vm_value text;
	size_t mark;
	int status;

	/* The element. */
	*result = VM_VALUE_UNDEFINED;
	status = markup_element_this(realm, this_value, &element);
	if (status != 0)
		return status;

	/* The text the document lets the sink take, before the position is looked at; its default policy may run script. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &text);
	text = js_argument(args, count, 1);
	status = bind_trusted_apply(realm, element->node.document, &markup_adjacent_html, &text);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The insertion at the named position. */
	status = markup_insert_text(realm, element, js_argument(args, count, 0), &text);
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * Inserts the nodes of the HTML text at the position place_name names by the
 * element.  text is a slot the caller has pinned: the conversion of place_name
 * may run script, which may move the string.
 */
static int
markup_insert_text(
	struct vm_realm *realm,
	struct dom_element *element,
	vm_value place_name,
	const vm_value *text)
{
	struct bind_window *window;
	struct dom_element *context;
	struct dom_node *place;
	struct dom_node *fragment;
	int position;
	int inserted;
	int status;

	/* The position. */
	window = bind_window_of(realm);
	status = markup_position(realm, "insertAdjacentHTML", place_name, &position);
	if (status != 0)
		return status;

	/* Beside the element the parent is the context, which must be an element or a fragment. */
	place = &element->node;
	if (position == MARKUP_BEFORE_BEGIN || position == MARKUP_AFTER_END) {
		place = element->node.parent;
		if (place == NULL || place->type == DOM_DOCUMENT) {
			status = bind_throw_dom(realm, "NoModificationAllowedError",
			    "Failed to execute 'insertAdjacentHTML' on 'Element': The element has no parent.");
			return status;
		}
	}

	/* The fragment, parsed in that context. */
	status = markup_context(window, place, &context);
	if (status != 0)
		return status;
	status = markup_parse(realm, context, place, *text, 0, 0, &fragment);
	if (status != 0)
		return status;

	/* Succeeded: its nodes are inserted. */
	status = markup_insert(realm, element, position, fragment, &inserted);
	if (status != 0)
		return status;
	return 0;
}

/*
 * Inserts an element before, at the start of, at the end of or after the
 * element, and reports it, or null when there is no parent to insert it
 * beside the element in (insertAdjacentElement).
 */
int
bind_insert_adjacent_element(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct dom_node *node;
	vm_value given;
	int position;
	int inserted;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &given);

	/* The element, the position and the element to insert. */
	status = markup_element_this(realm, this_value, &element);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = markup_position(realm, "insertAdjacentElement", js_argument(args, count, 0), &position);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	given = js_argument(args, count, 1);
	node = bind_node_of(given);
	if (node == NULL || node->type != DOM_ELEMENT) {
		status = vm_throw_type_error(realm, "Failed to execute 'insertAdjacentElement' on 'Element': parameter 2 is not of type 'Element'.");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* The insertion. */
	status = markup_insert(realm, element, position, node, &inserted);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Nowhere to insert it reports null. */
	if (!inserted) {
		*result = VM_VALUE_NULL;
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* Succeeded: the element inserted. */
	*result = given;
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Inserts a text node before, at the start of, at the end of or after the
 * element (insertAdjacentText).
 */
int
bind_insert_adjacent_text(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_element *element;
	struct dom_node *text;
	struct wb_units units;
	int position;
	int inserted;
	int status;

	/* The element and the position. */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	status = markup_element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	status = markup_position(realm, "insertAdjacentText", js_argument(args, count, 0), &position);
	if (status != 0)
		return status;

	/* The text's characters. */
	wb_units_init(&units);
	status = bind_value_to_units(realm, js_argument(args, count, 1), &units);
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}

	/* The text node, made from the units, which are freed. */
	text = dom_text_create(window->document, units.data, units.length);
	wb_units_release(&units);
	if (text == NULL)
		return ENOMEM;

	/* Succeeded: it is inserted (nowhere is no failure). */
	status = markup_insert(realm, element, position, text, &inserted);
	if (status != 0)
		return status;
	return 0;
}

/* Validates that this_value is an HTML template element. */
static int
markup_template_this(
	struct vm_realm *realm,
	vm_value this_value,
	struct dom_element **element)
{
	int status;

	status = markup_element_this(realm, this_value, element);
	if (status != 0)
		return status;
	if (!dom_element_is(&(*element)->node, DOM_NS_HTML, DOM_TAG_TEMPLATE))
		return bind_throw_illegal(realm);
	return 0;
}

/* Reads a reflected boolean content attribute on an HTMLTemplateElement. */
static int
markup_template_bool_get(
	struct vm_realm *realm,
	vm_value this_value,
	const char *attr,
	vm_value *result)
{
	struct dom_element *element;
	int status;

	status = markup_template_this(realm, this_value, &element);
	if (status != 0)
		return status;
	*result = dom_attribute_ascii(element, attr) != NULL ? VM_VALUE_TRUE : VM_VALUE_FALSE;
	return 0;
}

/* Sets or removes a reflected boolean content attribute on an HTMLTemplateElement. */
static int
markup_template_bool_set(
	struct vm_realm *realm,
	vm_value this_value,
	const char *attr,
	vm_value value,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_string *name;
	struct vm_string *empty;
	struct vm_cell *roots[2];
	int on;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &value);

	*result = VM_VALUE_UNDEFINED;
	status = markup_template_this(realm, this_value, &element);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	on = vm_to_boolean(value);
	roots[0] = &element->node.cell;
	roots[1] = NULL;
	status = vm_heap_add_root(realm->heap, &roots[0]);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = vm_heap_add_root(realm->heap, &roots[1]);
	if (status != 0) {
		vm_heap_remove_root(realm->heap, &roots[0]);
		return vm_pin_return(realm->heap, mark, status);
	}
	name = vm_atom_from_ascii(realm->heap, attr);
	if (name == NULL) {
		status = ENOMEM;
	} else {
		roots[1] = &name->cell;
		element = (struct dom_element *)roots[0];
		if (!on) {
			dom_element_remove_attribute(element, (struct vm_string *)roots[1]);
			status = 0;
		} else {
			empty = vm_atom_from_ascii(realm->heap, "");
			if (empty == NULL)
				status = ENOMEM;
			else
				status = dom_element_set_attribute((struct dom_element *)roots[0], (struct vm_string *)roots[1], empty);
		}
	}
	vm_heap_remove_root(realm->heap, &roots[1]);
	vm_heap_remove_root(realm->heap, &roots[0]);
	return vm_pin_return(realm->heap, mark, status);
}

/* Compares a VM string to an ASCII lowercase keyword case-insensitively. */
static int
markup_ascii_folded_equal(
	const struct vm_string *value,
	const char *lower)
{
	size_t index;
	uint16_t unit;

	if (value == NULL)
		return 0;
	for (index = 0; lower[index] != '\0'; index++) {
		if (index >= value->length)
			return 0;
		unit = vm_string_at(value, index);
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit + ('a' - 'A'));
		if (unit != (uint16_t)(unsigned char)lower[index])
			return 0;
	}
	return index == value->length;
}

/* Reports shadowRootMode ("open", "closed", or ""). */
static int
markup_template_mode_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	const struct vm_string *value;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	status = markup_template_this(realm, this_value, &element);
	if (status != 0)
		return status;
	value = dom_attribute_ascii(element, "shadowrootmode");
	if (markup_ascii_folded_equal(value, "open"))
		return bind_string(realm, "open", result);
	if (markup_ascii_folded_equal(value, "closed"))
		return bind_string(realm, "closed", result);
	return bind_string(realm, "", result);
}

/* Sets the shadowrootmode content attribute on an HTMLTemplateElement. */
static int
markup_template_mode_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_string *text;
	struct vm_string *name;
	struct vm_cell *roots[2];
	int status;

	*result = VM_VALUE_UNDEFINED;
	status = markup_template_this(realm, this_value, &element);
	if (status != 0)
		return status;
	roots[0] = &element->node.cell;
	roots[1] = NULL;
	status = vm_heap_add_root(realm->heap, &roots[0]);
	if (status != 0)
		return status;
	status = vm_heap_add_root(realm->heap, &roots[1]);
	if (status != 0) {
		vm_heap_remove_root(realm->heap, &roots[0]);
		return status;
	}
	status = bind_to_string(realm, js_argument(args, count, 0), &text);
	if (status == 0) {
		roots[1] = &text->cell;
		name = vm_atom_from_ascii(realm->heap, "shadowrootmode");
		if (name == NULL)
			status = ENOMEM;
		else
			status = dom_element_set_attribute((struct dom_element *)roots[0], name, (struct vm_string *)roots[1]);
	}
	vm_heap_remove_root(realm->heap, &roots[1]);
	vm_heap_remove_root(realm->heap, &roots[0]);
	return status;
}

/* Reports shadowRootDelegatesFocus. */
static int
markup_template_delegates_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	return markup_template_bool_get(realm, this_value, "shadowrootdelegatesfocus", result);
}

/* Sets shadowRootDelegatesFocus. */
static int
markup_template_delegates_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	return markup_template_bool_set(realm, this_value, "shadowrootdelegatesfocus", js_argument(args, count, 0), result);
}

/* Reports shadowRootClonable. */
static int
markup_template_clonable_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	return markup_template_bool_get(realm, this_value, "shadowrootclonable", result);
}

/* Sets shadowRootClonable. */
static int
markup_template_clonable_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	return markup_template_bool_set(realm, this_value, "shadowrootclonable", js_argument(args, count, 0), result);
}

/* Reports shadowRootSerializable. */
static int
markup_template_serializable_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	return markup_template_bool_get(realm, this_value, "shadowrootserializable", result);
}

/* Sets shadowRootSerializable. */
static int
markup_template_serializable_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	return markup_template_bool_set(realm, this_value, "shadowrootserializable", js_argument(args, count, 0), result);
}

/* Reports shadowRootSlotAssignment ("named", "manual", or ""). */
static int
markup_template_slot_assignment_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	const struct vm_string *value;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	status = markup_template_this(realm, this_value, &element);
	if (status != 0)
		return status;
	value = dom_attribute_ascii(element, "shadowrootslotassignment");
	if (markup_ascii_folded_equal(value, "named"))
		return bind_string(realm, "named", result);
	if (markup_ascii_folded_equal(value, "manual"))
		return bind_string(realm, "manual", result);
	return bind_string(realm, "", result);
}

/* Sets the shadowrootslotassignment content attribute on an HTMLTemplateElement. */
static int
markup_template_slot_assignment_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_string *text;
	struct vm_string *name;
	struct vm_cell *roots[2];
	int status;

	*result = VM_VALUE_UNDEFINED;
	status = markup_template_this(realm, this_value, &element);
	if (status != 0)
		return status;
	roots[0] = &element->node.cell;
	roots[1] = NULL;
	status = vm_heap_add_root(realm->heap, &roots[0]);
	if (status != 0)
		return status;
	status = vm_heap_add_root(realm->heap, &roots[1]);
	if (status != 0) {
		vm_heap_remove_root(realm->heap, &roots[0]);
		return status;
	}
	status = bind_to_string(realm, js_argument(args, count, 0), &text);
	if (status == 0) {
		roots[1] = &text->cell;
		name = vm_atom_from_ascii(realm->heap, "shadowrootslotassignment");
		if (name == NULL)
			status = ENOMEM;
		else
			status = dom_element_set_attribute((struct dom_element *)roots[0], name, (struct vm_string *)roots[1]);
	}
	vm_heap_remove_root(realm->heap, &roots[1]);
	vm_heap_remove_root(realm->heap, &roots[0]);
	return status;
}

/* Reports shadowRootCustomElementRegistry, the attribute's text. */
static int
markup_template_registry_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	status = bind_reflection_get(realm, this_value, DOM_TAG_TEMPLATE, "shadowrootcustomelementregistry", result);
	return status;
}

/* Sets shadowRootCustomElementRegistry, the attribute's text. */
static int
markup_template_registry_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	status = bind_reflection_set(realm, this_value, DOM_TAG_TEMPLATE, "shadowrootcustomelementregistry", args, count);
	if (status != 0)
		return status;

	/* Succeeded: the attribute holds the text. */
	*result = VM_VALUE_UNDEFINED;
	return 0;
}

/* Reports a template's contents, a DocumentFragment (content). */
static int
markup_template_content(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct dom_node *contents;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element and its contents. */
	status = markup_element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	status = bind_template_contents(element, &contents);
	if (status != 0)
		return status;

	/* Succeeded: the contents' object. */
	status = bind_wrap(bind_window_of(realm), contents, result);
	if (status != 0)
		return status;
	return 0;
}

/* Finds the element a method's this value stands for, throwing a TypeError otherwise. */
static int
markup_element_this(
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

	/* Succeeded: the element. */
	*element = (struct dom_element *)node;
	return 0;
}

/* Reports the markup of a node's children, or with self of the node itself, as a string: HTML, or XML in an XML document. */
static int
markup_serialize(
	struct vm_realm *realm,
	const struct dom_node *node,
	int self,
	vm_value *result)
{
	struct wb_units units;
	int status;

	/* A node of an XML document is written as XML, one of an HTML document as HTML with its scripting. */
	wb_units_init(&units);
	if (node->document->content != DOM_CONTENT_HTML) {
		status = dom_serialize_xml(node, self, &units);
	} else if (self) {
		status = dom_serialize_node(node, bind_document_scripting(node->document), &units);
	} else {
		status = dom_serialize_children(node, bind_document_scripting(node->document), &units);
	}

	/* A failed serialization frees the units. */
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}

	/* Succeeded: as a string. */
	status = bind_units(realm, units.data, units.length, result);
	wb_units_release(&units);
	if (status != 0)
		return status;
	return 0;
}

/*
 * Parses a value's string as an HTML or XML fragment in the context of an
 * element, into a new DocumentFragment of the context's document.  place is
 * the node the fragment goes into (NULL: the context), whose custom element
 * registry its nodes take.  Declarative shadow roots (shadow_roots) are read
 * by the HTML parser in any document.
 */
static int
markup_parse(
	struct vm_realm *realm,
	struct dom_element *context,
	const struct dom_node *place,
	vm_value text,
	int shadow_roots,
	int null_empty,
	struct dom_node **fragment)
{
	struct html_parser *parser;
	struct dom_element *root;
	struct dom_node *made;
	struct vm_cell *context_root;
	struct wb_units units;
	int status;

	/* Keeps the context element rooted while string conversion may run script. */
	context_root = &context->node.cell;
	status = vm_heap_add_root(realm->heap, &context_root);
	if (status != 0)
		return status;

	/* The text's characters (null is the empty string when the setter uses LegacyNullToEmptyString). */
	wb_units_init(&units);
	if (!null_empty || text != VM_VALUE_NULL) {
		status = bind_value_to_units(realm, text, &units);
		if (status != 0) {
			wb_units_release(&units);
			vm_heap_remove_root(realm->heap, &context_root);
			return status;
		}
	}

	/* XML documents use the XML fragment parsing algorithm, but for setHTMLUnsafe. */
	if (context->node.document->content != DOM_CONTENT_HTML && !shadow_roots) {
		status = markup_parse_xml(realm, context, place, units.data, units.length, fragment);
		wb_units_release(&units);
		vm_heap_remove_root(realm->heap, &context_root);
		return status;
	}

	/* The fragment parser, which is fed the text and finished. */
	status = html_parser_create_fragment(&parser, context, bind_document_scripting(context->node.document));
	if (status != 0) {
		wb_units_release(&units);
		vm_heap_remove_root(realm->heap, &context_root);
		return status;
	}
	html_parser_set_shadow_roots(parser, shadow_roots);
	html_parser_set_registry_place(parser, place);

	/* The text goes through it, and its units are freed. */
	status = html_parser_feed(parser, units.data, units.length);
	if (status == 0)
		status = html_parser_finish(parser);
	wb_units_release(&units);
	if (status != 0) {
		html_parser_destroy(parser);
		vm_heap_remove_root(realm->heap, &context_root);
		return status;
	}

	/* The DocumentFragment the root's children move to. */
	made = dom_fragment_create(context->node.document);
	if (made == NULL) {
		html_parser_destroy(parser);
		vm_heap_remove_root(realm->heap, &context_root);
		return ENOMEM;
	}

	/* The root's children move, and the parser goes. */
	root = html_parser_fragment_root(parser);
	while (root->node.first_child != NULL)
		dom_insert_before(made, root->node.first_child, NULL);
	html_parser_destroy(parser);
	vm_heap_remove_root(realm->heap, &context_root);

	/* Fragment-created scripts are inert, including after they are moved later. */
	status = markup_mark_scripts(made, 1);
	if (status != 0)
		return status;

	/* Succeeded: the fragment. */
	*fragment = made;
	return 0;
}

/* Appends an ASCII string to a UTF-16 unit buffer. */
static int
markup_xml_append_ascii(
	struct wb_units *out,
	const char *ascii)
{
	size_t index;
	int status;

	/* Each byte as a UTF-16 code unit. */
	for (index = 0; ascii[index] != '\0'; index++) {
		status = wb_units_append_code_point(out, (unsigned char)ascii[index]);
		if (status != 0)
			return status;
	}

	/* Succeeded: all characters appended. */
	return 0;
}

/* Appends XML-escaped attribute value units to a UTF-16 unit buffer. */
static int
markup_xml_append_escaped(
	struct wb_units *out,
	const uint16_t *units,
	size_t length)
{
	size_t index;
	int status;

	/* Escapes characters that cannot appear literally inside a double-quoted XML attribute. */
	for (index = 0; index < length; index++) {
		if (units[index] == '&')
			status = markup_xml_append_ascii(out, "&amp;");
		else if (units[index] == '<')
			status = markup_xml_append_ascii(out, "&lt;");
		else if (units[index] == '>')
			status = markup_xml_append_ascii(out, "&gt;");
		else if (units[index] == '"')
			status = markup_xml_append_ascii(out, "&quot;");
		else
			status = wb_units_append(out, &units[index], 1U);
		if (status != 0)
			return status;
	}

	/* Succeeded: escaped units appended. */
	return 0;
}

/* Reports whether a namespace prefix string has already been recorded. */
static int
markup_xml_seen(
	const struct wb_vector *seen,
	const struct vm_string *prefix)
{
	const struct vm_string *const *items;
	size_t index;
	int same;

	/* Checks each recorded prefix in scope. */
	items = seen->items;
	for (index = 0; index < seen->count; index++) {
		same = vm_string_equal(items[index], prefix);
		if (same)
			return 1;
	}

	/* Not yet recorded. */
	return 0;
}

/* Writes the in-scope namespace declarations of an element and its ancestors onto a synthetic wrapper tag. */
static int
markup_xml_scopes(
	struct dom_element *context,
	struct wb_units *out)
{
	const struct dom_node *walk;
	const struct dom_element *ancestor;
	const struct dom_attribute *attribute;
	const struct vm_string *prefix;
	const char *fixed;
	struct wb_vector seen;
	struct wb_units value;
	size_t index;
	int has_default;
	int status;

	/* Walks from the context element up to the root, keeping the innermost binding for each prefix. */
	wb_vector_init(&seen, sizeof(const struct vm_string *));
	wb_units_init(&value);
	has_default = 0;
	status = 0;
	for (walk = &context->node; walk != NULL && walk->type == DOM_ELEMENT && status == 0; walk = walk->parent) {
		ancestor = (const struct dom_element *)walk;

		/* First considers explicit xmlns and xmlns:prefix attributes on this element. */
		for (index = 0; index < ancestor->attribute_count && status == 0; index++) {
			attribute = &ancestor->attributes[index];
			if (attribute->prefix == NULL && vm_string_equal_ascii(attribute->name, "xmlns")) {
				if (has_default)
					continue;
				has_default = 1;
				value.length = 0;
				status = vm_string_append_units(attribute->value, &value);
				if (status == 0)
					status = markup_xml_append_ascii(out, " xmlns=\"");
				if (status == 0)
					status = markup_xml_append_escaped(out, value.data, value.length);
				if (status == 0)
					status = markup_xml_append_ascii(out, "\"");
			} else if (attribute->ns == DOM_NS_XMLNS && attribute->prefix != NULL) {
				if (vm_string_equal_ascii(attribute->name, "xml") ||
				    vm_string_equal_ascii(attribute->name, "xmlns") ||
				    markup_xml_seen(&seen, attribute->name))
					continue;
				prefix = attribute->name;
				status = wb_vector_push(&seen, &prefix);
				if (status != 0)
					break;
				value.length = 0;
				status = vm_string_append_units(attribute->value, &value);
				if (status == 0)
					status = markup_xml_append_ascii(out, " xmlns:");
				if (status == 0)
					status = vm_string_append_units(attribute->name, out);
				if (status == 0)
					status = markup_xml_append_ascii(out, "=\"");
				if (status == 0)
					status = markup_xml_append_escaped(out, value.data, value.length);
				if (status == 0)
					status = markup_xml_append_ascii(out, "\"");
			}
		}

		/* Then considers the element's own namespace when no explicit declaration shadowed it. */
		if (status != 0)
			break;
		if (ancestor->prefix == NULL) {
			if (!has_default) {
				has_default = 1;
				value.length = 0;
				if (ancestor->namespace_uri != NULL) {
					status = vm_string_append_units(ancestor->namespace_uri, &value);
				} else {
					fixed = dom_namespace_uri_ascii(ancestor->ns);
					if (fixed != NULL)
						status = markup_xml_append_ascii(&value, fixed);
				}
				if (status == 0)
					status = markup_xml_append_ascii(out, " xmlns=\"");
				if (status == 0)
					status = markup_xml_append_escaped(out, value.data, value.length);
				if (status == 0)
					status = markup_xml_append_ascii(out, "\"");
			}
		} else if (!vm_string_equal_ascii(ancestor->prefix, "xml") &&
			   !vm_string_equal_ascii(ancestor->prefix, "xmlns") &&
			   !markup_xml_seen(&seen, ancestor->prefix)) {
			value.length = 0;
			if (ancestor->namespace_uri != NULL) {
				status = vm_string_append_units(ancestor->namespace_uri, &value);
			} else {
				fixed = dom_namespace_uri_ascii(ancestor->ns);
				if (fixed != NULL)
					status = markup_xml_append_ascii(&value, fixed);
			}
			if (status == 0 && value.length > 0U) {
				prefix = ancestor->prefix;
				status = wb_vector_push(&seen, &prefix);
				if (status == 0)
					status = markup_xml_append_ascii(out, " xmlns:");
				if (status == 0)
					status = vm_string_append_units(ancestor->prefix, out);
				if (status == 0)
					status = markup_xml_append_ascii(out, "=\"");
				if (status == 0)
					status = markup_xml_append_escaped(out, value.data, value.length);
				if (status == 0)
					status = markup_xml_append_ascii(out, "\"");
			}
		}
	}
	wb_units_release(&value);
	wb_vector_release(&seen);
	return status;
}

/*
 * Parses UTF-16 units as an XML fragment in the namespace scope of context,
 * returning a DocumentFragment owned by context's document or throwing SyntaxError.
 */
static int
markup_parse_xml(
	struct vm_realm *realm,
	struct dom_element *context,
	const struct dom_node *place,
	const uint16_t *units,
	size_t length,
	struct dom_node **fragment)
{
	struct xml_document *model;
	struct xml_error failure;
	struct dom_document *projected;
	struct dom_node *wrapper;
	struct dom_node *child;
	struct dom_node *made;
	struct vm_cell *roots[2];
	struct wb_units wrapped;
	struct wb_buffer utf8;
	unsigned registered;
	unsigned slot;
	int status;

	/* Wraps the fragment in a synthetic element carrying the context's in-scope namespaces. */
	wb_units_init(&wrapped);
	wb_buffer_init(&utf8);
	status = markup_xml_append_ascii(&wrapped, "<_");
	if (status == 0)
		status = markup_xml_scopes(context, &wrapped);
	if (status == 0)
		status = markup_xml_append_ascii(&wrapped, ">");
	if (status == 0)
		status = wb_units_append(&wrapped, units, length);
	if (status == 0)
		status = markup_xml_append_ascii(&wrapped, "</_>");
	if (status == 0)
		status = wb_units_to_utf8(wrapped.data, wrapped.length, &utf8);
	wb_units_release(&wrapped);
	if (status != 0) {
		wb_buffer_release(&utf8);
		return status;
	}

	/* Parses the wrapped markup with the strict XML parser. */
	model = NULL;
	status = xml_document_parse_flags(&model, utf8.data, utf8.length, XML_PARSE_DECODED, &failure);
	wb_buffer_release(&utf8);
	if (status == ENOMEM)
		return ENOMEM;
	if (status != 0 ||
	    model == NULL ||
	    model->node.first_child == NULL ||
	    model->node.first_child != model->node.last_child ||
	    model->node.first_child->type != XML_ELEMENT) {
		if (model != NULL)
			xml_document_destroy(model);
		return bind_throw_dom(realm, "SyntaxError", "The provided markup is not well-formed XML.");
	}

	/* Registers GC roots before projecting the XML document and creating the fragment. */
	roots[0] = NULL;
	roots[1] = NULL;
	registered = 0;
	status = 0;
	for (slot = 0; slot < 2U; slot++) {
		status = vm_heap_add_root(realm->heap, &roots[slot]);
		if (status != 0)
			break;
		registered++;
	}

	/* Projects the parsed model into a temporary document and moves its wrapper's children to the fragment. */
	projected = NULL;
	made = NULL;
	if (status == 0)
		status = xml_document_project(realm->heap, model, context->node.document->content, &projected);
	xml_document_destroy(model);
	if (status == 0) {
		roots[0] = &projected->node.cell;
		made = dom_fragment_create(context->node.document);
		if (made == NULL)
			status = ENOMEM;
	}
	if (status == 0) {
		roots[1] = &made->cell;
		wrapper = projected->node.first_child;
		while (wrapper != NULL && wrapper->first_child != NULL) {
			child = wrapper->first_child;
			dom_remove(child);
			status = dom_adopt(context->node.document, child);
			if (status != 0)
				break;
			dom_insert_before(made, child, NULL);
		}
	}

	/* The nodes take the custom element registry of the place they go. */
	if (status == 0)
		markup_registries(made, place != NULL ? place : &context->node);

	/* The XML parser asks no policy, so the fragment's style attributes are asked while it is held. */
	if (status == 0)
		status = bind_csp_styles_made(made);

	/* Releases temporary roots before returning. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}
	if (status != 0)
		return status;

	/* Fragment-created scripts are inert unless the caller clears the flag. */
	status = markup_mark_scripts(made, 1);
	if (status != 0)
		return status;

	/* Succeeded: the XML fragment. */
	*fragment = made;
	return 0;
}

/*
 * Gives the elements of an XML fragment that hold no custom element registry
 * of their own the one of place, the node the fragment goes into, when that
 * holds one; a template element's (one not put in its contents, which take
 * none) have the null one.  Template contents and shadow trees are not walked.
 */
static void
markup_registries(
	struct dom_node *made,
	const struct dom_node *place)
{
	struct dom_node *node;
	int template;

	/* Most places hold none. */
	template = dom_element_is(place, DOM_NS_HTML, DOM_TAG_TEMPLATE);
	if (!template && (place->flags & DOM_NODE_REGISTRY_OWN) == 0U)
		return;

	/* The elements of the fragment, in tree order. */
	node = made->first_child;
	while (node != NULL) {
		if (node->type == DOM_ELEMENT && (node->flags & DOM_NODE_REGISTRY_OWN) == 0U) {
			if (template)
				dom_registry_set(node, NULL, 0);
			else
				dom_registry_inherit(node, place);
		}

		/* The next node in tree order below the fragment. */
		if (node->first_child != NULL) {
			node = node->first_child;
			continue;
		}
		while (node != made && node->next == NULL)
			node = node->parent;
		if (node == made)
			break;
		node = node->next;
	}
}

/*
 * Marks every script made by the fragment parser as already started, or
 * (started 0) lets each HTML one run again when it is inserted; an SVG one
 * stays started either way.  A fragment parser's HTML script is not
 * force-async either way.  Returns 0, or ENOMEM (the caller drops the
 * fragment).
 */
static int
markup_mark_scripts(
	struct dom_node *node,
	int started)
{
	struct dom_node *inline_roots[32];
	struct dom_node **roots;
	struct dom_node **grown;
	size_t count;
	size_t capacity;
	struct dom_node *root;
	struct dom_node *walk;
	struct dom_element *element;
	int script;
	int svg_script;

	if (node == NULL)
		return 0;

	roots = inline_roots;
	capacity = sizeof(inline_roots) / sizeof(inline_roots[0]);
	count = 0;
	roots[count++] = node;

	/* Walks each root tree iteratively without a depth cap, queuing template contents and shadow roots. */
	while (count > 0U) {
		root = roots[--count];
		walk = root;
		while (walk != NULL) {
			/* A script in the fragment is already started and remains inert, unless the caller wants it to run. */
			script = dom_element_is(walk, DOM_NS_HTML, DOM_TAG_SCRIPT);
			if (script) {
				walk->flags |= DOM_NODE_SCRIPT_STARTED | DOM_NODE_SCRIPT_ORDERED;
				if (!started)
					walk->flags &= ~(uint32_t)DOM_NODE_SCRIPT_STARTED;
			}

			/* An SVG script made from text stays inert, whoever asked for the fragment; it is never ordered. */
			svg_script = dom_element_is(walk, DOM_NS_SVG, DOM_TAG_SCRIPT);
			if (svg_script)
				walk->flags |= DOM_NODE_SCRIPT_STARTED;

			/* Queues a template's separate contents and any attached shadow tree. */
			if (walk->type == DOM_ELEMENT) {
				struct dom_node *extra[2];
				size_t i;

				element = (struct dom_element *)walk;
				extra[0] = element->content;
				extra[1] = element->shadow_root;
				for (i = 0; i < 2U; i++) {
					if (extra[i] == NULL)
						continue;
					if (count == capacity) {
						size_t next_cap;

						next_cap = capacity * 2U;
						if (roots == inline_roots) {
							grown = malloc(next_cap * sizeof(*grown));
							if (grown != NULL)
								memcpy(grown, inline_roots, count * sizeof(*grown));
						} else {
							grown = realloc(roots, next_cap * sizeof(*grown));
						}
						if (grown == NULL) {
							if (roots != inline_roots)
								free(roots);
							return ENOMEM;
						}

						roots = grown;
						capacity = next_cap;
					}
					roots[count++] = extra[i];
				}
			}

			if (walk->first_child != NULL) {
				walk = walk->first_child;
				continue;
			}
			while (walk != root && walk->next == NULL)
				walk = walk->parent;
			if (walk == root)
				break;
			walk = walk->next;
		}
	}

	if (roots != inline_roots)
		free(roots);

	/* Succeeded: every script of the fragment is marked. */
	return 0;
}

/*
 * Chooses the context element for a fragment inserted in a node: the node
 * itself when it is an element other than html, and a new body element
 * otherwise (a DocumentFragment, or the html element).
 */
static int
markup_context(
	struct bind_window *window,
	struct dom_node *node,
	struct dom_element **context)
{
	int html;
	int status;

	/* An element other than html in an HTML document is the context. */
	html = 0;
	if (node->type == DOM_ELEMENT && node->document->content == DOM_CONTENT_HTML)
		html = dom_element_is(node, DOM_NS_HTML, DOM_TAG_HTML);
	if (node->type == DOM_ELEMENT && !html) {
		*context = (struct dom_element *)node;
		return 0;
	}

	/* Otherwise a body element of the node's document. */
	status = markup_body(window, node->document, context);
	if (status != 0)
		return status;

	/* Succeeded: the body. */
	return 0;
}

/* Makes a body element of a document, to be a fragment's context. */
static int
markup_body(
	struct bind_window *window,
	struct dom_document *document,
	struct dom_element **context)
{
	struct vm_string *body;

	/* The element's name. */
	body = vm_atom_from_ascii(window->realm->heap, "body");
	if (body == NULL)
		return ENOMEM;
	*context = dom_element_create(document, DOM_NS_HTML, body, NULL);
	if (*context == NULL)
		return ENOMEM;

	/* Succeeded: the body. */
	return 0;
}

/*
 * Reads an insertAdjacent* position, in any ASCII case; any other word
 * throws a SyntaxError.
 */
static int
markup_position(
	struct vm_realm *realm,
	const char *operation,
	vm_value value,
	int *position)
{
	static const char *const names[] = { "beforebegin", "afterbegin", "beforeend", "afterend", NULL };
	struct vm_string *word;
	char folded[16];
	size_t index;
	uint16_t unit;
	int same;
	int status;

	/* The word. */
	status = bind_to_string(realm, value, &word);
	if (status != 0)
		return status;

	/* In lower case, when it is short enough to be one of them. */
	folded[0] = '\0';
	if (word->length < sizeof(folded)) {
		for (index = 0; index < word->length; index++) {
			unit = vm_string_at(word, index);
			if (unit >= 'A' && unit <= 'Z')
				unit = (uint16_t)(unit + 0x20U);
			if (unit > 0x7fU)
				unit = '?';
			folded[index] = (char)unit;
		}

		/* The folded word ends. */
		folded[word->length] = '\0';
	}

	/* Compares it with each position's name. */
	for (index = 0; names[index] != NULL; index++) {
		same = strcmp(folded, names[index]);
		if (same == 0) {
			*position = (int)index;
			return 0;
		}
	}

	/* No position. */
	{
		struct wb_buffer message;

		wb_buffer_init(&message);
		status = wb_buffer_printf(&message,
		    "Failed to execute '%s' on 'Element': The value provided ('", operation);
		if (status == 0)
			status = vm_string_to_utf8(word, &message);
		if (status == 0)
			status = wb_buffer_append_string(&message,
			    "') is not one of 'beforeBegin', 'afterBegin', 'beforeEnd', or 'afterEnd'.");
		if (status == 0)
			status = bind_throw_dom(realm, "SyntaxError", wb_buffer_string(&message));
		wb_buffer_release(&message);
	}
	return status;
}

/*
 * Inserts a node (a DocumentFragment's children, or a node) at a position
 * relative to an element; inserted is 0 when there is no parent to insert
 * beside the element in.
 */
static int
markup_insert(
	struct vm_realm *realm,
	struct dom_element *element,
	int position,
	struct dom_node *node,
	int *inserted)
{
	struct dom_node *parent;
	struct dom_node *reference;
	struct vm_cell *roots[2];
	unsigned registered;
	int status;

	/* Chooses where the node goes. */
	*inserted = 0;
	parent = element->node.parent;
	reference = NULL;
	switch (position) {
	case MARKUP_BEFORE_BEGIN:
		if (parent == NULL)
			return 0;
		reference = &element->node;
		break;
	case MARKUP_AFTER_BEGIN:
		parent = &element->node;
		reference = element->node.first_child;
		break;
	case MARKUP_BEFORE_END:
		parent = &element->node;
		break;
	default:
		if (parent == NULL)
			return 0;
		reference = element->node.next;
		break;
	}

	/* The place survives the listeners that the insertion runs. */
	roots[0] = &parent->cell;
	roots[1] = reference != NULL ? &reference->cell : NULL;
	for (registered = 0; registered < 2U; registered++) {
		status = vm_heap_add_root(realm->heap, &roots[registered]);
		if (status != 0)
			break;
	}
	if (registered == 2U)
		status = bind_insert(realm, parent, node, reference);
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* A failed insertion. */
	if (status != 0)
		return status;

	/* Succeeded: the node is inserted. */
	*inserted = 1;
	return 0;
}
