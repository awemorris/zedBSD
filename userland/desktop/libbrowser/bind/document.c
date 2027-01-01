/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Document interface: the document's parts (its root element, head,
 * body and title), finding elements, and making nodes.
 */

#include "base/encoding.h"
#include "bind/internal.h"
#include "html/html.h"
#include "net/net.h"
#include "userland/desktop/website/psl.h"
#include "xml/xml.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int document_this(struct vm_realm *realm, vm_value this_value, struct dom_document **document);
static int document_write(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_writeln(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_write_text(struct vm_cover cover, struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result, int newline);
static int document_custom_parsing(struct vm_realm *realm, const struct dom_document *document, const char *refused);
static int document_write_judge(struct vm_realm *realm, struct dom_document *document, const struct bind_trusted_sink *sink, struct wb_units *text);
static int document_open(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_close(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static void document_erase_listeners(struct bind_window *window);
static int document_stream_open(struct bind_window *window);
static int document_stream_url(struct bind_window *window);
static void document_load_drop(struct bind_window *window);
static int document_stream_finish(struct vm_cover cover, struct bind_window *window);
static int document_stream_closable(const struct bind_window *window);
static int document_stream_pointless(const struct bind_window *window);
static int document_stream_script(struct vm_cover cover, void *context, struct dom_element *script, uint32_t line, uint32_t column);
static int document_stream_image(void *context, struct dom_element *image);
static struct dom_element *document_html_child(const struct dom_document *document, int tag);
static struct dom_element *document_body_element(const struct dom_document *document);
static struct dom_node *document_find_title(const struct dom_document *document);
static int document_element(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_root_element(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_head(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_body(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_doctype(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_title_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_title_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static struct dom_element *document_html_root(const struct dom_document *document);
static int document_dir_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_dir_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_ready_state(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_fonts(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_default_view(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_get_elements_by_name(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_get_element_by_id(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_create_element(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_create_element_ns(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_create_attribute(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_create_attribute_ns(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_import_node(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_adopt_node(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_element_name_valid(const struct vm_string *name);
static int document_prefix_valid(const struct vm_string *prefix);
static int document_namespace_id(const struct vm_string *uri);
static int document_create_text_node(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_create_comment(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_create_fragment(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_create_cdata_section(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_create_processing_instruction(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_create_made(struct vm_realm *realm, struct dom_document *document, struct dom_node *node, vm_value *result);
static int document_require(struct vm_realm *realm, const char *operation, unsigned required, unsigned count);
static int document_namespace_error(struct vm_realm *realm, const char *interface_name, const char *operation, const struct vm_string *uri, const struct vm_string *qualified);
static int document_script_type_fold(const struct vm_string *value, int prefix_text, char *folded, size_t size);
static int document_script_type_classic(const struct vm_string *value, int prefix_text);
static int document_script_type_module(const struct vm_string *value);
static int document_refuse_data(struct vm_realm *realm, const char *operation, const char *before, const struct vm_string *text, const char *after);
static int document_last_modified(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static struct dom_element *document_color_body(struct dom_document *document);
static int document_color_get(struct vm_realm *realm, vm_value this_value, const char *attribute, vm_value *result);
static int document_color_set(struct vm_realm *realm, vm_value this_value, const char *attribute, const vm_value *args, unsigned count);
static int document_bg_color_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_bg_color_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_fg_color_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_fg_color_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_link_color_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_link_color_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_vlink_color_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_vlink_color_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_alink_color_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_alink_color_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_obsolete_nothing(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_element_from_point(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_elements_from_point(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_cookie_window(struct dom_document *document, struct bind_window **window, int *opaque, struct wb_buffer *url);
static int document_cookie_refuse(struct vm_realm *realm, struct dom_document *document, const char *action);
static int document_cookie_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_cookie_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_cookie_store(struct dom_document *document, const struct wb_buffer *text, int *opaque);
static int document_url(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_domain(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_domain_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_location(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_location_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_referrer(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_hidden(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_visibility_state(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_xml_encoding(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_xml_version(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_xml_version_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_xml_standalone(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_xml_standalone_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_compat_mode(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_design_mode_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_design_mode_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_content_type(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_current_script(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_character_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int document_constant_string(struct vm_realm *realm, vm_value this_value, const char *text, vm_value *result);
static int document_create_character_data(struct vm_realm *realm, vm_value this_value, int type, const vm_value *args, unsigned count, vm_value *result);

/* The two places of a write that take HTML, so a document may ask them for TrustedHTML. */
static const struct bind_trusted_sink document_write_html = {
	BIND_TRUSTED_HTML, "Failed to execute 'write' on 'Document'", "Document write", 0
};
static const struct bind_trusted_sink document_writeln_html = {
	BIND_TRUSTED_HTML, "Failed to execute 'writeln' on 'Document'", "Document writeln", 0
};

/*
 * The attributes of Document, with ParentNode's.  The table is constant
 * for the life of the program.
 */
static const struct bind_attribute document_attributes[] = {
	{ "implementation", bind_document_implementation, NULL },
	{ "contentType", document_content_type, NULL },
	{ "documentElement", document_element, NULL },
	{ "rootElement", document_root_element, NULL },
	{ "head", document_head, NULL },
	{ "body", document_body, NULL },
	{ "doctype", document_doctype, NULL },
	{ "title", document_title_get, document_title_set },
	{ "dir", document_dir_get, document_dir_set },
	{ "readyState", document_ready_state, NULL },
	{ "currentScript", document_current_script, NULL },
	{ "fonts", document_fonts, NULL },
	{ "cookie", document_cookie_get, document_cookie_set },
	{ "URL", document_url, NULL },
	{ "documentURI", document_url, NULL },
	{ "domain", document_domain, document_domain_set },
	{ "location", document_location, document_location_set },
	{ "referrer", document_referrer, NULL },
	{ "hidden", document_hidden, NULL },
	{ "visibilityState", document_visibility_state, NULL },
	{ "webkitHidden", document_hidden, NULL },
	{ "webkitVisibilityState", document_visibility_state, NULL },
	{ "lastModified", document_last_modified, NULL },
	{ "bgColor", document_bg_color_get, document_bg_color_set },
	{ "fgColor", document_fg_color_get, document_fg_color_set },
	{ "linkColor", document_link_color_get, document_link_color_set },
	{ "vlinkColor", document_vlink_color_get, document_vlink_color_set },
	{ "alinkColor", document_alink_color_get, document_alink_color_set },
	{ "compatMode", document_compat_mode, NULL },
	{ "xmlEncoding", document_xml_encoding, NULL },
	{ "xmlVersion", document_xml_version, document_xml_version_set },
	{ "xmlStandalone", document_xml_standalone, document_xml_standalone_set },
	{ "designMode", document_design_mode_get, document_design_mode_set },
	{ "characterSet", document_character_set, NULL },
	{ "charset", document_character_set, NULL },
	{ "inputEncoding", document_character_set, NULL },
	{ "defaultView", document_default_view, NULL },
	{ "forms", bind_document_forms, NULL },
	{ "links", bind_document_links, NULL },
	{ "anchors", bind_document_anchors, NULL },
	{ "embeds", bind_document_embeds, NULL },
	{ "plugins", bind_document_embeds, NULL },
	{ "applets", bind_document_applets, NULL },
	{ "children", bind_children, NULL },
	{ "firstElementChild", bind_first_element_child_get, NULL },
	{ "lastElementChild", bind_last_element_child_get, NULL },
	{ "childElementCount", bind_child_element_count, NULL },
	{ "images", bind_document_images, NULL },
	{ "scripts", bind_document_scripts, NULL },
	{ "all", bind_document_all, NULL },
	{ "styleSheets", bind_cssom_document_sheets, NULL },
	{ NULL, NULL, NULL }
};

/*
 * The operations of Document, with ParentNode's.  The table is constant
 * for the life of the program.
 */
static const struct bind_operation document_operations[] = {
	{ "write", 0, document_write },
	{ "writeln", 0, document_writeln },
	{ "getElementById", 1, document_get_element_by_id },
	{ "getElementsByTagName", 1, bind_get_elements_by_tag_name },
	{ "getElementsByTagNameNS", 2, bind_get_elements_by_tag_name_ns },
	{ "getElementsByClassName", 1, bind_get_elements_by_class_name },
	{ "getElementsByName", 1, document_get_elements_by_name },
	{ "createElement", 1, document_create_element },
	{ "createElementNS", 2, document_create_element_ns },
	{ "createAttribute", 1, document_create_attribute },
	{ "createAttributeNS", 2, document_create_attribute_ns },
	{ "importNode", 1, document_import_node },
	{ "adoptNode", 1, document_adopt_node },
	{ "createTextNode", 1, document_create_text_node },
	{ "createComment", 1, document_create_comment },
	{ "createDocumentFragment", 0, document_create_fragment },
	{ "createCDATASection", 1, document_create_cdata_section },
	{ "createProcessingInstruction", 2, document_create_processing_instruction },
	{ "clear", 0, document_obsolete_nothing },
	{ "captureEvents", 0, document_obsolete_nothing },
	{ "releaseEvents", 0, document_obsolete_nothing },
	{ "createEvent", 1, bind_document_create_event },
	{ "createTreeWalker", 1, bind_create_tree_walker },
	{ "createNodeIterator", 1, bind_create_node_iterator },
	{ "createRange", 0, bind_create_range },
	{ "elementFromPoint", 2, document_element_from_point },
	{ "elementsFromPoint", 2, document_elements_from_point },
	{ "append", 0, bind_append },
	{ "prepend", 0, bind_prepend },
	{ "replaceChildren", 0, bind_replace_children },
	{ "moveBefore", 2, bind_move_before },
	{ "querySelector", 1, bind_query_selector },
	{ "querySelectorAll", 1, bind_query_selector_all },
	{ "open", 0, document_open },
	{ "close", 0, document_close },
	{ NULL, 0, NULL }
};

/*
 * Checks a namespace and a qualified name, and splits the name (DOM's "validate and extract").
 *
 * The prefix is what precedes the first colon (NULL without one) and the local name what lies
 * between that colon and the next one (or the end).  Both come back as atoms nothing holds yet:
 * the caller roots them before its next allocation.  The caller roots uri and qualified.
 */
int
bind_validate_and_extract(
	struct vm_realm *realm,
	struct vm_string *uri,
	struct vm_string *qualified,
	int attribute,
	struct vm_string **prefix_out,
	struct vm_string **local_out)
{
	struct vm_string *prefix;
	struct vm_string *local;
	struct vm_cell *prefix_root;
	struct wb_units units;
	size_t colon;
	size_t end;
	const char *interface_name;
	const char *operation;
	int is_attr;
	int ns;
	int valid;
	int xml_prefix;
	int xmlns_name;
	int status;

	/* Selects the calling interface and operation from the mode selector. */
	is_attr = (attribute == 1 || attribute == 2);
	if (attribute == 1) {
		interface_name = "Document";
		operation = "createAttributeNS";
	} else if (attribute == 2) {
		interface_name = "Element";
		operation = "setAttributeNS";
	} else if (attribute == 3) {
		interface_name = "DOMImplementation";
		operation = "createDocument";
	} else {
		interface_name = "Document";
		operation = "createElementNS";
	}

	/* Copies both string representations into checked UTF-16 slice storage. */
	*prefix_out = NULL;
	*local_out = NULL;
	wb_units_init(&units);
	status = vm_string_append_units(qualified, &units);
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}

	/* The first colon separates the prefix from the remaining local name. */
	prefix = NULL;
	for (colon = 0; colon < units.length; colon++) {
		if (units.data[colon] == ':')
			break;
	}

	/* The local name runs to the next colon, or to the end. */
	end = units.length;
	if (colon < units.length) {
		for (end = colon + 1U; end < units.length; end++) {
			if (units.data[end] == ':')
				break;
		}
	}

	/* Allocates and checks each name slice before consuming its contents. */
	prefix_root = NULL;
	if (colon < units.length) {
		prefix = vm_atom_from_units(realm->heap, units.data, colon);
		if (prefix == NULL) {
			wb_units_release(&units);
			return ENOMEM;
		}

		/* The prefix survives allocation of the local-name atom. */
		prefix_root = &prefix->cell;
		status = vm_heap_add_root(realm->heap, &prefix_root);
		if (status != 0) {
			wb_units_release(&units);
			return status;
		}
		local = vm_atom_from_units(realm->heap, units.data + colon + 1U, end - colon - 1U);
	} else {
		local = vm_atom_from_units(realm->heap, units.data, units.length);
	}

	/* Name atoms now own their data independently of temporary slice storage. */
	wb_units_release(&units);
	if (prefix_root != NULL)
		vm_heap_remove_root(realm->heap, &prefix_root);
	if (local == NULL)
		return ENOMEM;

	/* Prefix syntax errors precede local-name and namespace-binding errors. */
	if (prefix != NULL) {
		valid = document_prefix_valid(prefix);
		if (!valid) {
			status = bind_throw_dom(realm, "InvalidCharacterError", "The namespace prefix is not valid.");
			return status;
		}
	}

	/* Rejects malformed local names before checking reserved namespace bindings. */
	if (is_attr) {
		valid = bind_attribute_local_name_valid(local);
	} else {
		valid = document_element_name_valid(local);
	}
	if (!valid) {
		status = bind_throw_dom(realm, "InvalidCharacterError", "The local name is not valid.");
		return status;
	}

	/* A nonempty prefix cannot be bound to a missing namespace. */
	ns = document_namespace_id(uri);
	if (prefix != NULL && ns == DOM_NS_NONE)
		return document_namespace_error(realm, interface_name, operation, uri, qualified);

	/* The xml prefix is reserved for the exact XML namespace URI. */
	xml_prefix = 0;
	if (prefix != NULL)
		xml_prefix = vm_string_equal_ascii(prefix, "xml");

	/* A reserved XML prefix cannot name any unrelated namespace. */
	if (xml_prefix && ns != DOM_NS_XML)
		return document_namespace_error(realm, interface_name, operation, uri, qualified);

	/* The xmlns name or prefix is reserved for the XMLNS namespace URI. */
	xmlns_name = vm_string_equal_ascii(qualified, "xmlns");
	if (prefix != NULL) {
		valid = vm_string_equal_ascii(prefix, "xmlns");
		if (valid)
			xmlns_name = 1;
	}

	/* Namespace declarations cannot be represented in an unrelated namespace. */
	if (xmlns_name && ns != DOM_NS_XMLNS)
		return document_namespace_error(realm, interface_name, operation, uri, qualified);

	/* The XMLNS namespace is reserved exclusively for xmlns names. */
	if (ns == DOM_NS_XMLNS && !xmlns_name)
		return document_namespace_error(realm, interface_name, operation, uri, qualified);

	/* Succeeded: the checked names are reported. */
	*prefix_out = prefix;
	*local_out = local;
	return 0;
}

/*
 * Creates a namespaced element from already-converted namespace and name strings.
 *
 * Both Document creation APIs use the same validation before exposing any node.
 */
int
bind_create_element_ns(
	struct vm_realm *realm,
	struct dom_document *document,
	struct vm_string *uri,
	struct vm_string *qualified,
	struct dom_element **created)
{
	struct dom_element *element;
	struct vm_string *prefix;
	struct vm_string *local;
	struct vm_cell *roots[4];
	unsigned registered;
	int ns;
	int status;

	/* Retains caller strings and the new name slices until the element owns them. */
	roots[0] = NULL;
	if (uri != NULL)
		roots[0] = &uri->cell;
	roots[1] = &qualified->cell;
	roots[2] = NULL;
	roots[3] = NULL;
	registered = 0;
	while (registered < 4U) {
		status = vm_heap_add_root(document->heap, &roots[registered]);
		if (status != 0)
			goto cleanup;
		registered++;
	}

	/* The names are checked and split exactly as an attribute's are, except for the local name's syntax. */
	status = bind_validate_and_extract(realm, uri, qualified, 0, &prefix, &local);
	if (status != 0)
		goto cleanup;
	roots[2] = NULL;
	if (prefix != NULL)
		roots[2] = &prefix->cell;
	roots[3] = &local->cell;

	/* Records the complete namespace identity before allocating its wrapper. */
	ns = document_namespace_id(uri);
	element = dom_element_create(document, ns, local, prefix);
	if (element == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* The newly allocated element retains the full namespace identity. */
	element->namespace_uri = uri;

	/* Succeeded: the validated element retains the complete namespace identity. */
	*created = element;
	status = 0;

cleanup:
	/* The caller or new element owns every name after this factory returns. */
	while (registered != 0U) {
		registered--;
		vm_heap_remove_root(document->heap, &roots[registered]);
	}

	/* A failed validation or allocation leaves no published element. */
	if (status != 0)
		return status;

	/* Succeeded: the new element is available for publication. */
	return 0;
}

/*
 * The Document interface.
 */
const struct bind_interface bind_document_interface = {
	"Document", BIND_NODE, 0, bind_document_construct, document_attributes, document_operations, NULL
};

/*
 * The XMLDocument interface shares Document operations and keeps a distinct prototype.
 */
const struct bind_interface bind_xml_document_interface = {
	"XMLDocument", BIND_DOCUMENT, 0, NULL, NULL, NULL, NULL
};

/*
 * The HTMLDocument interface: an HTML document's class, with no members of its own.
 */
const struct bind_interface bind_html_document_interface = {
	"HTMLDocument", BIND_DOCUMENT, 0, NULL, NULL, NULL, NULL
};

/*
 * Executes supported inline classic text in its actual child realm.
 */
int
bind_run_inline_script(
	struct bind_window *window,
	struct dom_element *script)
{
	int status;

	/* No place in a document's source is known: the text's own places. */
	status = bind_run_inline_script_at(window, script, 1U, 1U);
	return status;
}

/*
 * Folds a script's type or language value to compare it with ASCII names:
 * a type without the ASCII whitespace around it, a language behind "text/",
 * ASCII letters in lower case.  Returns 1, or 0 when it can match none (too
 * long, or a unit outside ASCII).
 */
static int
document_script_type_fold(
	const struct vm_string *value,
	int prefix_text,
	char *folded,
	size_t size)
{
	size_t start;
	size_t end;
	size_t out_len;
	size_t index;
	uint16_t unit;

	/* Strips leading and trailing ASCII whitespace for type attributes (not language). */
	start = 0;
	end = value->length;
	if (!prefix_text) {
		while (start < end) {
			unit = vm_string_at(value, start);
			if (unit != ' ' && unit != '\t' && unit != '\n' && unit != '\f' && unit != '\r')
				break;
			start++;
		}
		while (end > start) {
			unit = vm_string_at(value, end - 1U);
			if (unit != ' ' && unit != '\t' && unit != '\n' && unit != '\f' && unit != '\r')
				break;
			end--;
		}
	}

	/* Folds ASCII uppercase letters and prepends "text/" for legacy language attributes. */
	out_len = 0;
	if (prefix_text) {
		memcpy(folded, "text/", 5U);
		out_len = 5U;
	}
	if (end - start + out_len >= size)
		return 0;
	for (index = start; index < end; index++) {
		unit = vm_string_at(value, index);
		if (unit > 0x7fU)
			return 0;
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit + ('a' - 'A'));
		folded[out_len++] = (char)unit;
	}
	folded[out_len] = '\0';

	/* Succeeded: the value is folded. */
	return 1;
}

/* Tells whether a script type or language value matches a classic JavaScript MIME type essence. */
static int
document_script_type_classic(
	const struct vm_string *value,
	int prefix_text)
{
	static const char *const types[] = {
		"application/ecmascript",
		"application/javascript",
		"application/x-ecmascript",
		"application/x-javascript",
		"text/ecmascript",
		"text/javascript",
		"text/javascript1.0",
		"text/javascript1.1",
		"text/javascript1.2",
		"text/javascript1.3",
		"text/javascript1.4",
		"text/javascript1.5",
		"text/jscript",
		"text/livescript",
		"text/x-ecmascript",
		"text/x-javascript",
		NULL
	};
	char folded[40];
	size_t index;
	int matchable;

	/* A value that cannot be folded names no type. */
	matchable = document_script_type_fold(value, prefix_text, folded, sizeof(folded));
	if (!matchable)
		return 0;

	/* Matches against the standard JavaScript MIME type essence table. */
	for (index = 0; types[index] != NULL; index++) {
		if (strcmp(folded, types[index]) == 0)
			return 1;
	}
	return 0;
}

/* Tells whether a script type value asks for a module. */
static int
document_script_type_module(
	const struct vm_string *value)
{
	char folded[8];
	int matchable;
	int differs;

	/* A value that cannot be folded is not "module". */
	matchable = document_script_type_fold(value, 0, folded, sizeof(folded));
	if (!matchable)
		return 0;

	/* The one name. */
	differs = strcmp(folded, "module");
	if (differs != 0)
		return 0;

	/* Succeeded: a module. */
	return 1;
}

/*
 * Executes the inline classic text as bind_run_inline_script does, the
 * text starting on line and in column (1-based) of the parser's input.
 * An empty script, or one of another type that is not a module, is given up
 * as the page's parser gives it up: it stops being parser-created, so that a
 * later change can prepare it.  An SVG script reads of its attributes only the
 * file it names and its type.
 */
int
bind_run_inline_script_at(
	struct bind_window *window,
	struct dom_element *script,
	uint32_t line,
	uint32_t column)
{
	return bind_run_inline_script_at_covered(VM_COVER_NONE, window, script, line, column);
}

int
bind_run_inline_script_at_covered(
	struct vm_cover cover,
	struct bind_window *window,
	struct dom_element *script,
	uint32_t line,
	uint32_t column)
{
	struct dom_attribute *attribute;
	struct dom_attribute *type_attr;
	struct dom_attribute *lang_attr;
	struct dom_node *child;
	struct dom_character_data *data;
	struct vm_string *source;
	struct wb_units text;
	struct bind_script_scope scope;
	size_t index;
	int svg;
	int runs;
	int module;
	int nomodule;
	int allowed;
	int trusted;
	int status;

	/* Already-started scripts do not run again. */
	if ((script->node.flags & DOM_NODE_SCRIPT_STARTED) != 0)
		return 0;

	/* An SVG script that names a file (href or xlink:href) is not run from its text, as one with src is not. */
	svg = script->ns == DOM_NS_SVG;
	source = NULL;
	if (svg)
		source = dom_script_source(script);
	if (source != NULL) {
		script->node.flags |= DOM_NODE_SCRIPT_STARTED;
		return 0;
	}

	/* Inspects src, type, language, and nomodule attributes (of an SVG script only type). */
	type_attr = NULL;
	lang_attr = NULL;
	nomodule = 0;
	for (index = 0; index < script->attribute_count; index++) {
		attribute = &script->attributes[index];
		if (attribute->ns != DOM_NS_NONE)
			continue;
		if (svg && !vm_string_equal_ascii(attribute->name, "type"))
			continue;
		if (vm_string_equal_ascii(attribute->name, "src")) {
			script->node.flags |= DOM_NODE_SCRIPT_STARTED;
			return 0;
		}
		if (vm_string_equal_ascii(attribute->name, "type"))
			type_attr = attribute;
		else if (vm_string_equal_ascii(attribute->name, "language"))
			lang_attr = attribute;
		else if (vm_string_equal_ascii(attribute->name, "nomodule"))
			nomodule = 1;
	}

	/* Evaluates classic script eligibility per HTML Standard prepare-the-script-element. */
	runs = 1;
	if (type_attr != NULL) {
		if (type_attr->value->length != 0)
			runs = document_script_type_classic(type_attr->value, 0);
	} else if (lang_attr != NULL) {
		if (lang_attr->value->length != 0)
			runs = document_script_type_classic(lang_attr->value, 1);
	}

	/* One of another type is given up, but a module, which is not run from here, stays the parser's. */
	if (!runs) {
		module = 0;
		if (type_attr != NULL)
			module = document_script_type_module(type_attr->value);
		if (!module)
			script->node.flags &= ~(uint32_t)DOM_NODE_PARSER_CREATED;
		return 0;
	}

	/* A classic script for browsers without modules does not run. */
	if (nomodule)
		return 0;

	/* Copy only native text children before script execution can mutate the element. */
	wb_units_init(&text);
	status = 0;
	for (child = script->node.first_child; child != NULL; child = child->next) {
		if (child->type != DOM_TEXT && child->type != DOM_CDATA_SECTION)
			continue;
		data = (struct dom_character_data *)child;
		status = wb_units_append(&text, data->data.data, data->data.length);
		if (status != 0)
			break;
	}

	/* A text that cannot be copied runs nothing. */
	if (status != 0) {
		wb_units_release(&text);
		return status;
	}

	/* Empty inline scripts are not marked started so later text insertion can execute them. */
	if (text.length == 0) {
		script->node.flags &= ~(uint32_t)DOM_NODE_PARSER_CREATED;
		wb_units_release(&text);
		return 0;
	}

	/* Marks the script started only when it actually prepares to execute. */
	script->node.flags |= DOM_NODE_SCRIPT_STARTED;

	/* The actual child interpreter supplies native document globals and nested insertion writes. */
	allowed = 1;
	trusted = 0;
	status = bind_csp_check_script(window, script, NULL, text.data, text.length, 0, &allowed, &trusted);
	if (status == 0 && allowed)
		status = bind_window_enter_script(window, script, &scope);
	if (status == 0 && allowed) {
		status = bind_run_script_at_covered(cover, window, text.data, text.length, "(document stream)", 1, trusted, line, column);
		bind_window_leave_script(window, &scope);
	}
	wb_units_release(&text);
	if (status != 0)
		return status;

	/* Succeeded: this parser hook completed without a fatal execution failure. */
	return 0;
}

/* Inserts the arguments into the active document parser. */
static int
document_write(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_cover cover;
	int status;

	/* The common path concatenates every argument before inserting text. */
	cover = vm_cover_native(realm, document_write);
	status = document_write_text(cover, realm, this_value, args, count, result, 0);
	if (status != 0)
		return status;

	/* Succeeded: write returns undefined. */
	return 0;
}

/* Inserts the arguments and one line feed into the active document parser. */
static int
document_writeln(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_cover cover;
	int status;

	/* The common path adds the line feed after concatenating the arguments. */
	cover = vm_cover_native(realm, document_writeln);
	status = document_write_text(cover, realm, this_value, args, count, result, 1);
	if (status != 0)
		return status;

	/* Succeeded: writeln returns undefined. */
	return 0;
}

/* Converts ordered arguments before feeding the receiver's actual HTML parser; the scripts in them run with the cover of the native that calls. */
static int
document_write_text(
	struct vm_cover cover,
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result,
	int newline)
{
	struct bind_window *window;
	struct dom_document *document;
	const struct bind_trusted_sink *sink;
	struct vm_string *string;
	struct vm_cell *owner;
	struct wb_units text;
	const char *refused;
	vm_value kept;
	unsigned index;
	int judged;
	int trusted;
	int given;
	int kind;
	int replace;
	int stream;
	int pointless;
	int closable;
	int status;

	/* Native receiver and content kind precede any argument conversion side effects. */
	*result = VM_VALUE_UNDEFINED;
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;

	/* XML documents have no HTML insertion stream. */
	if (document->content != DOM_CONTENT_HTML) {
		status = bind_throw_dom(realm, "InvalidStateError", "XML documents cannot accept HTML writes.");
		return status;
	}

	/* A custom element's constructor the parser runs writes nothing into it. */
	refused = "Failed to execute 'write' on 'Document': Custom Element constructor should not use write().";
	if (newline)
		refused = "Failed to execute 'writeln' on 'Document': Custom Element constructor should not use write().";
	status = document_custom_parsing(realm, document, refused);
	if (status != 0)
		return status;

	/* Borrowed methods resolve the native owner rather than the callee's global. */
	window = document->view;
	if (window == NULL || window->detached) {
		status = bind_throw_dom(realm, "NotSupportedError", "No active document owner is available.");
		return status;
	}

	/* The owner retains the real Document and parser throughout conversion and inline GC. */
	owner = &window->realm->cell;
	status = vm_heap_add_root(realm->heap, &owner);
	if (status != 0)
		return status;
	wb_units_init(&text);

	/* A document that requires TrustedHTML takes values the engine made of it as they are, and judges any other text. */
	judged = window->trusted_required && count > 0U;
	trusted = 1;

	/* Converts all arguments before any partial string enters the parser. */
	for (index = 0; index < count; index++) {
		given = 0;
		kind = 0;
		if (judged)
			given = bind_trusted_value(args[index], &kind, &kept);
		if (given && kind == BIND_TRUSTED_HTML) {
			string = (struct vm_string *)vm_value_as_cell(kept);
		} else {
			trusted = 0;
			status = vm_to_string(realm, args[index], &string);
			if (status != 0) {
				wb_units_release(&text);
				vm_heap_remove_root(realm->heap, &owner);
				return status;
			}
		}

		/* Copy conversion output before another argument may invoke script or GC. */
		status = vm_string_append_units(string, &text);
		if (status != 0) {
			wb_units_release(&text);
			vm_heap_remove_root(realm->heap, &owner);
			return status;
		}
	}

	/* The joined text is judged once, before the newline of writeln. */
	if (judged && !trusted) {
		sink = &document_write_html;
		if (newline)
			sink = &document_writeln_html;
		status = document_write_judge(realm, document, sink, &text);
		if (status != 0) {
			wb_units_release(&text);
			vm_heap_remove_root(realm->heap, &owner);
			return status;
		}

		/* The default policy's script removed the frame: nothing is written. */
		if (document->view != window || window->detached) {
			wb_units_release(&text);
			vm_heap_remove_root(realm->heap, &owner);
			return 0;
		}
	}

	/* Writeln adds exactly one newline after the complete converted argument list. */
	if (newline) {
		status = wb_units_append_code_point(&text, 0x0aU);
		if (status != 0) {
			wb_units_release(&text);
			vm_heap_remove_root(realm->heap, &owner);
			return status;
		}
	}

	/* Conversion may retire the child, but may not leave a stale C owner in use. */
	if (document->view != window || window->detached) {
		status = bind_throw_dom(realm, "NotSupportedError", "The document owner was retired during conversion.");
		wb_units_release(&text);
		vm_heap_remove_root(realm->heap, &owner);
		return status;
	}

	/* A document whose parser was aborted takes no more text, and the write opens nothing. */
	if (window->parser_aborted) {
		wb_units_release(&text);
		vm_heap_remove_root(realm->heap, &owner);
		return 0;
	}

	/* A frame's script that runs after its parse has no insertion point: its write is ignored, as the page's own is. */
	pointless = document_stream_pointless(window);
	if (window->owned && pointless && window->ignore_writes > 0) {
		bind_console(window, BIND_CONSOLE_WARN, "document.write was ignored: a script that runs after the parse cannot write into the document");
		wb_units_release(&text);
		vm_heap_remove_root(realm->heap, &owner);
		return 0;
	}

	/* Existing primary Page writes remain owned by the Page's active source parser, unless a script opened its stream. */
	stream = window->owned || window->document_parser != NULL;
	if (!stream) {
		status = ENOTSUP;
		if (window->host.document_write != NULL)
			status = window->host.document_write(cover, window->host.context, text.data, text.length);

		/* With no insertion point, a document being unloaded ignores the write. */
		if (status == ENOTSUP && (window->unloading || window->unload_depth != 0)) {
			wb_units_release(&text);
			vm_heap_remove_root(realm->heap, &owner);
			return 0;
		}

		/* With no insertion point and no parse under way, the write opens the document as document.open does. */
		if (status == ENOTSUP && window->host.document_open != NULL) {
			status = window->host.document_open(window->host.context, &replace);
			if (status == 0 && !replace)
				status = ENOTSUP;
			if (status == 0)
				status = document_stream_open(window);
			stream = status == 0;
		}
	}
	if (stream) {
		/* A child write without an input stream does nothing while its document is unloaded. */
		pointless = document_stream_pointless(window);
		if (pointless && (window->unloading || window->unload_depth != 0)) {
			wb_units_release(&text);
			vm_heap_remove_root(realm->heap, &owner);
			return 0;
		}

		/* A child write without an input stream starts actual replacement parsing. */
		pointless = document_stream_pointless(window);
		if (pointless) {
			status = document_stream_open(window);
			if (status != 0) {
				wb_units_release(&text);
				vm_heap_remove_root(realm->heap, &owner);
				return status;
			}
		}

		/* Depth keeps a nested close from freeing the parser on its executing C stack. */
		window->document_parser_depth++;
		if (window->document_parser_depth > 1U) {
			status = html_parser_write_covered(cover, window->document_parser, text.data, text.length);
		} else {
			status = html_parser_feed_covered(cover, window->document_parser, text.data, text.length);
		}

		/* The outer caller becomes eligible to finish or discard parser storage. */
		window->document_parser_depth--;

		/* Only the outer parse can finish EOF or discard a failed parser safely. */
		if (window->document_parser_depth == 0) {
			closable = document_stream_closable(window);
			if (status == 0 && closable)
				status = document_stream_finish(VM_COVER_NONE, window);
			if (status != 0) {
				html_parser_destroy(window->document_parser);
				window->document_parser = NULL;
				window->document_parser_close = 0;
				window->ready_state = "complete";
			}
		}
	}

	/* Written source is copied by the parser; every outcome releases temporary ownership. */
	wb_units_release(&text);
	vm_heap_remove_root(realm->heap, &owner);
	if (status == ENOTSUP) {
		status = bind_throw_dom(realm, "NotSupportedError", "Writing outside an active primary parser is not supported.");
		return status;
	}

	/* Existing parser insertion bounds remain visible as ordinary RangeError. */
	if (status == ELOOP) {
		status = vm_throw_range_error(realm, "Document write nesting limit exceeded.");
		return status;
	}

	/* Allocation, conversion and parser failures are never converted to success. */
	if (status != 0)
		return status;

	/* Succeeded: all converted arguments entered the receiver's own parser. */
	return 0;
}

/*
 * Throws InvalidStateError with refused when a custom element's constructor (or its first attribute callbacks) that the
 * parser runs writes into the document.
 */
static int
document_custom_parsing(
	struct vm_realm *realm,
	const struct dom_document *document,
	const char *refused)
{
	const struct bind_window *window;
	int status;

	/* Only a document with a window has a parser a constructor could write into. */
	window = document->view;
	if (window == NULL || window->custom_parsing == 0U)
		return 0;
	status = bind_throw_dom(realm, "InvalidStateError", refused);

	/* Succeeded: the call is refused. */
	return status;
}

/* Judges the joined text of a write as one string, and puts what may be written in its place. */
static int
document_write_judge(
	struct vm_realm *realm,
	struct dom_document *document,
	const struct bind_trusted_sink *sink,
	struct wb_units *text)
{
	vm_value value;
	size_t mark;
	int status;

	/* The text as a string, which the document judges; the default policy's script may run. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);
	status = bind_units(realm, text->data, text->length, &value);
	if (status == 0)
		status = bind_trusted_apply(realm, document, sink, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* What may be written takes the place of the text. */
	wb_units_clear(text);
	status = vm_string_append_units((const struct vm_string *)vm_value_as_cell(value), text);
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * Reports the elements at a point of the viewport seen from a document or shadow root (scope): the top one, or all of
 * them from the top as an array, each as the scope sees it.  The point's two coordinates use JavaScript's numeric
 * conversion and must be finite.
 * https://drafts.csswg.org/cssom-view/#dom-document-elementsfrompoint
 */
int
bind_elements_from_point(
	struct vm_realm *realm,
	struct dom_node *scope,
	const char *method,
	const char *interface,
	const vm_value *args,
	unsigned count,
	int all,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_window *view;
	struct dom_document *document;
	struct dom_node *node;
	struct dom_node *last;
	struct dom_node *target;
	struct dom_element *root_element;
	vm_value list;
	struct vm_cell *list_root;
	struct wb_vector hits;
	char message[200];
	vm_value value;
	double point[2];
	size_t index;
	unsigned which;
	struct vm_object *made;
	size_t mark;
	int status;

	if (count < 2U) {
		snprintf(message, sizeof(message), "Failed to execute '%s' on '%s': 2 arguments required, but only %u present.", method, interface, count);
		return vm_throw_type_error(realm, message);
	}
	for (which = 0; which < 2U; which++) {
		status = vm_to_number(realm, args[which], &point[which]);
		if (status != 0)
			return status;
		if (!isfinite(point[which])) {
			snprintf(message, sizeof(message), "Failed to execute '%s' on '%s': The provided double value is non-finite.", method, interface);
			return vm_throw_type_error(realm, message);
		}
	}

	window = bind_window_of(realm);
	document = scope->type == DOM_DOCUMENT ? (struct dom_document *)scope : scope->document;
	view = document != NULL ? document->view : NULL;
	wb_vector_init(&hits, sizeof(struct dom_node *));
	target = NULL;
	status = ENOENT;
	if (view != NULL && !view->detached) {
		if (view->frame != NULL && view->host.child_elements_at != NULL)
			status = view->host.child_elements_at(view->host.context, view, point[0], point[1], all, &hits, &target);
		else if (view->frame == NULL && view->host.elements_at != NULL)
			status = view->host.elements_at(view->host.context, point[0], point[1], all, &hits, &target);
	}
	if (status != 0 && status != ENOENT) {
		wb_vector_release(&hits);
		return status;
	}
	root_element = NULL;
	if (status == 0) {
		root_element = bind_first_element_child(&document->node);
		node = NULL;
		if (hits.count > 0)
			node = *(struct dom_node **)wb_vector_at(&hits, hits.count - 1U);
		if (root_element != NULL && node != &root_element->node) {
			node = &root_element->node;
			status = wb_vector_push(&hits, &node);
			if (status != 0) {
				wb_vector_release(&hits);
				return status;
			}
		}
	}

	if (!all) {
		/* The element a click would target, else the top one. */
		node = target;
		if (node == NULL && hits.count > 0)
			node = *(struct dom_node **)wb_vector_at(&hits, 0);
		if (node != NULL)
			node = dom_retarget(node, scope);
		wb_vector_release(&hits);
		return bind_wrap_or_null(window, node, result);
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &list);
	vm_pin_local(realm->heap, &value);

	status = bind_array_create(realm, &made);
	if (status != 0) {
		wb_vector_release(&hits);
		return vm_pin_return(realm->heap, mark, status);
	}
	list = vm_value_cell(made);
	list_root = vm_value_as_cell(list);
	status = vm_heap_add_root(realm->heap, &list_root);
	if (status != 0) {
		wb_vector_release(&hits);
		return vm_pin_return(realm->heap, mark, status);
	}
	last = NULL;
	for (index = 0; status == 0 && index < hits.count; index++) {
		node = dom_retarget(*(struct dom_node **)wb_vector_at(&hits, index), scope);
		if (node == last)
			continue;
		last = node;
		status = bind_wrap(window, node, &value);
		if (status == 0)
			status = vm_object_define(realm->heap, vm_object_of(list), vm_value_int32((int32_t)vm_object_now(vm_object_of(list))->length), value, VM_PROPERTY_DEFAULT);
	}
	vm_heap_remove_root(realm->heap, &list_root);
	wb_vector_release(&hits);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	*result = list;
	return vm_pin_return(realm->heap, mark, 0);
}

/* Finds the top element at a viewport point, or null when none is there. */
static int
document_element_from_point(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	int status;

	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;
	return bind_elements_from_point(realm, &document->node, "elementFromPoint", "Document", args, count, 0, result);
}

/* Reports the elements at a viewport point from the top as an array. */
static int
document_elements_from_point(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	int status;

	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;
	return bind_elements_from_point(realm, &document->node, "elementsFromPoint", "Document", args, count, 1, result);
}

/* Reports the MIME content kind retained by the actual Document. */
static int
document_content_type(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	const char *mime;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only actual Documents expose this content-kind accessor. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;

	/* Real response metadata takes precedence over factory defaults. */
	if (document->resource_mime != NULL) {
		*result = vm_value_cell(document->resource_mime);
		return 0;
	}

	/* The current parser always creates HTML; factories retain their XML MIME kind. */
	mime = "text/html";
	if (document->content == DOM_CONTENT_XML) {
		mime = "application/xml";
	} else if (document->content == DOM_CONTENT_XHTML) {
		mime = "application/xhtml+xml";
	} else if (document->content == DOM_CONTENT_SVG) {
		mime = "image/svg+xml";
	}

	/* Exposes the chosen MIME type as an ordinary readonly DOMString. */
	status = bind_string(realm, mime, result);
	if (status != 0)
		return status;

	/* Succeeded: the receiver's content kind is reported. */
	return 0;
}

/* Finds the document a method's this value stands for, throwing a TypeError otherwise. */
static int
document_this(
	struct vm_realm *realm,
	vm_value this_value,
	struct dom_document **document)
{
	struct dom_node *node;
	int status;

	/* The node, which must be a document. */
	node = bind_node_of(this_value);
	if (node == NULL || node->type != DOM_DOCUMENT) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the document is found. */
	*document = (struct dom_document *)node;
	return 0;
}

/* Opens an object-preserving HTML replacement stream on an active managed child. */
static int
document_open(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct bind_window *window;
	struct vm_cell *owner;
	int replace;
	int status;

	UNUSED_PARAMETER(args);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_argument(realm->heap, &this_value);

	/* Genuine Document receivers and XML refusal precede stream access. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;
	if (document->content != DOM_CONTENT_HTML) {
		status = bind_throw_dom(realm, "InvalidStateError", "XML documents cannot open HTML streams.");
		return status;
	}

	/* A custom element's constructor the parser runs opens nothing. */
	status = document_custom_parsing(realm, document, "Failed to execute 'open' on 'Document': Custom Element constructor should not use open().");
	if (status != 0)
		return status;

	/* A document being unloaded (its beforeunload, pagehide, hiding or unload, or being left) opens nothing. */
	window = document->view;
	if (count < 3U && window != NULL && !window->detached && (window->unloading || window->unload_depth != 0)) {
		*result = this_value;
		return 0;
	}

	/* A document whose parser was aborted opens nothing and gets the document back. */
	if (count < 3U && window != NULL && !window->detached && window->parser_aborted) {
		*result = this_value;
		return 0;
	}

	/* A script the document's script-created parser runs opens nothing and gets the document back. */
	if (count < 3U && window != NULL && !window->detached && window->document_parser_depth != 0) {
		*result = this_value;
		return 0;
	}

	/* A primary Page's script run by its parser opens nothing; with no active parser, a script-created one replaces the document. */
	replace = window != NULL && window->owned;
	if (count < 3U && window != NULL && !window->owned && !window->detached) {
		status = ENOTSUP;
		if (window->host.document_open != NULL)
			status = window->host.document_open(window->host.context, &replace);
		if (status == 0 && !replace) {
			*result = this_value;
			return 0;
		}
		if (status != 0 && status != ENOTSUP)
			return status;
		if (status != 0)
			replace = 0;
	}

	/* A primary Page's parse under way and the separate Window.open overload have no stream here. */
	if (count >= 3U ||
	    window == NULL ||
	    !replace ||
	    window->detached) {
		status = bind_throw_dom(realm, "NotSupportedError", "This Document has no managed HTML replacement stream.");
		return status;
	}

	/* Replacement allocations and mutation records retain the actual owner. */
	*result = this_value;
	owner = &window->realm->cell;
	status = vm_heap_add_root(realm->heap, &owner);
	if (status != 0)
		return status;
	status = document_stream_open(window);
	vm_heap_remove_root(realm->heap, &owner);
	if (status != 0)
		return status;

	/* Succeeded: replacement parsing reuses the receiver's actual identity. */
	return 0;
}

/* Finishes a child-created stream while keeping executing parser storage alive. */
static int
document_close(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct bind_window *window;
	struct vm_cell *owner;
	struct vm_cover cover;
	int closable;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The end of the input runs events, after which nothing here uses a cell that is in no root. */
	cover = vm_cover_native(realm, document_close);

	/* XML closing is invalid even when there is no associated stream. */
	*result = VM_VALUE_UNDEFINED;
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;
	if (document->content != DOM_CONTENT_HTML) {
		status = bind_throw_dom(realm, "InvalidStateError", "XML documents cannot close HTML streams.");
		return status;
	}

	/* A custom element's constructor the parser runs closes nothing. */
	status = document_custom_parsing(realm, document, "Failed to execute 'close' on 'Document': Custom Element constructor should not use close().");
	if (status != 0)
		return status;

	/* No script-created parser makes close an ordinary no-op. */
	window = document->view;
	if (window == NULL || window->document_parser == NULL)
		return 0;

	/* Requested EOF waits for the executing parse's outer frame, and for a script the parser waits for. */
	window->document_parser_close = 1;
	closable = document_stream_closable(window);
	if (!closable)
		return 0;

	/* EOF scripts and checkpoints may collect or retire the child owner. */
	owner = &window->realm->cell;
	status = vm_heap_add_root(realm->heap, &owner);
	if (status != 0)
		return status;
	status = document_stream_finish(cover, window);
	vm_heap_remove_root(realm->heap, &owner);
	if (status != 0)
		return status;

	/* Succeeded: the real HTML parser consumed EOF before storage was released. */
	return 0;
}

/* Erases the listeners of the window's document, every node of it (shadow trees too) and the window. */
static void
document_erase_listeners(
	struct bind_window *window)
{
	struct bind_listeners *listeners;
	struct dom_node *node;

	/* A removed listener does not run in a dispatch under way: it is looked up again before each call. */
	for (node = &window->document->node; node != NULL; node = dom_shadow_following(node, &window->document->node)) {
		listeners = (struct bind_listeners *)node->listeners;
		if (listeners != NULL)
			bind_listeners_clear(listeners);
	}
	listeners = (struct bind_listeners *)window->listeners;
	if (listeners != NULL)
		bind_listeners_clear(listeners);
}

/* Replaces actual children only after checked parser allocation succeeds. */
static int
document_stream_open(
	struct bind_window *window)
{
	struct html_parser *parser;
	int status;

	/* Prepare the real HTML parser before abandoning any previous input or DOM. */
	status = html_parser_create(&parser, window->document, (window->sandbox & BIND_SANDBOX_SCRIPTS) == 0);
	if (status != 0)
		return status;

	/* Everything a stream parses was written by a script. */
	html_parser_set_written(parser);
	html_parser_set_script_hook(parser, document_stream_script, window);
	html_parser_set_image_hook(parser, document_stream_image, window);
	if (window->host.document_stream_start != NULL) {
		status = window->host.document_stream_start(window->host.context, window, parser);
		if (status != 0) {
			html_parser_destroy(parser);
			return status;
		}
	}
	html_parser_set_meta_hook(parser, bind_csp_meta_parsed, window);
	html_parser_destroy(window->document_parser);
	window->document_parser = parser;
	html_parser_transfer_ownership(parser);
	window->document_parser_close = 0;
	window->stream_opens++;
	window->stream_quiet = 0;
	window->ready_state = "loading";
	window->document->quirks = DOM_NO_QUIRKS;

	/* The listeners and event handlers of the document, its nodes and its window are erased. */
	document_erase_listeners(window);

	/* Native removals repair ranges, iterators and nested frame retirement, and notify as one change. */
	status = bind_replace_all(window->realm, &window->document->node, NULL);
	if (status != 0) {
		html_parser_destroy(window->document_parser);
		window->document_parser = NULL;
		window->ready_state = "complete";
		return status;
	}

	/* What the frame was about to be navigated to no longer replaces what is written. */
	bind_frame_navigation_drop(window);

	/* Nor does what its element was loading or was going to load. */
	document_load_drop(window);

	/* The document has the URL of the one that opened it. */
	status = document_stream_url(window);
	if (status != 0)
		return status;

	/* Succeeded: the preserved child Document now owns an empty HTML input stream. */
	return 0;
}

/* Gives a frame's document that another's script opens that document's URL, without its fragment (HTML's document open steps).  0 or ENOMEM. */
static int
document_stream_url(
	struct bind_window *window)
{
	struct dom_document *document;
	struct bind_window *opener;
	struct vm_string *url;
	struct wb_buffer text;
	int about;
	int status;

	/* A page's own document keeps its URL, which its host has. */
	document = window->document;
	if (!window->owned || window->detached)
		return 0;

	/* One its own script opens keeps its URL. */
	opener = bind_window_incumbent(window->realm);
	if (opener == window || opener->document == NULL)
		return 0;

	/* The opener's URL, up to its fragment. */
	wb_buffer_init(&text);
	status = bind_document_url(opener->document, 0, &text);
	if (status != 0) {
		wb_buffer_release(&text);
		return status;
	}
	if (text.length != 0U)
		text.data[strcspn(wb_buffer_string(&text), "#")] = '\0';

	/* An about: URL is not passed on, as in other browsers. */
	about = strncmp(wb_buffer_string(&text), "about:", 6U) == 0;
	if (about) {
		wb_buffer_release(&text);
		return 0;
	}

	/* A blank document says it as the URL it was asked for as; a loaded one has it in place of its own. */
	if (document->resource_url == NULL) {
		status = bind_document_set_blank_url(document, wb_buffer_string(&text));
	} else {
		url = vm_string_from_utf8(document->heap, wb_buffer_string(&text), strlen(wb_buffer_string(&text)));
		if (url == NULL) {
			status = ENOMEM;
		} else {
			document->resource_url = url;
			dom_node_barrier(&document->node, url);
		}
	}
	wb_buffer_release(&text);
	if (status != 0)
		return status;

	/* Its relative URLs resolve against it from now on, and not against the base it fell back to. */
	window->base_url = NULL;
	document->url_epoch++;

	/* Succeeded: the document has the opener's URL. */
	return 0;
}

/*
 * Supersedes what a connected iframe was loading, or was going to load, when
 * its document's open() gives it a written document, so that the load does not
 * replace what is written.  A load of the document's own (its parse under way,
 * its completion events) goes on.
 */
static void
document_load_drop(
	struct bind_window *window)
{
	struct dom_element *element;
	struct vm_string *source;
	struct vm_string *replacing;
	struct vm_string *srcdoc;
	int traversing;
	int reopened;
	int same;
	int equal;
	int blank;

	/* Only a connected iframe of this agent loads into its window. */
	if (window->detached || window->frame == NULL)
		return;
	element = window->frame;
	if (element->tag != DOM_TAG_IFRAME || element->ns != DOM_NS_HTML)
		return;

	/* A step in the history is still taken. */
	traversing = bind_session_traversing(element);
	if (traversing)
		return;

	/* The load of an earlier stream the page holds is taken back with that stream. */
	reopened = 0;
	if (window->stream_ended == 2)
		reopened = 1;
	window->stream_ended = 0;

	/* What the element's attributes name now, as a scan of the frames reads them. */
	srcdoc = dom_attribute_ascii(element, "srcdoc");
	source = srcdoc;
	if (source == NULL)
		source = dom_attribute_ascii(element, "src");

	/* The attributes are unchanged when the source is the one the last attempt took. */
	same = 0;
	if (element->child_load_seen) {
		if (source == element->child_attribute) {
			same = 1;
		} else if (source != NULL && element->child_attribute != NULL) {
			equal = vm_string_equal(source, element->child_attribute);
			if (equal)
				same = 1;
		}
	}

	/* A value given again since is a source not yet taken, as another one is. */
	if (element->child_set)
		same = 0;

	/* Nothing is to replace the document that is shown: its own load goes on. */
	if (same &&
	    element->child_loaded_epoch == element->child_epoch &&
	    !reopened)
		return;

	/*
	 * The blank document a source naming nothing completes where it stands does not replace what is written, and
	 * its load is the one that fires.  While that first load is still to come, opening again keeps it too; only the
	 * record of an earlier written document is given up.
	 */
	if (window->document->resource_url == NULL && srcdoc == NULL) {
		replacing = source;
		if (same)
			replacing = element->child_source;
		blank = 0;
		if (replacing == NULL || replacing->length == 0)
			blank = 1;
		else
			blank = vm_string_equal_ascii(replacing, "about:blank");
		if (blank && (!reopened || !same || element->child_loaded_epoch != element->child_epoch))
			return;
	}

	/* A source not yet taken is taken now, with what was going to be navigated to. */
	if (!same) {
		dom_embedder_source_take(element, source);
		element->child_source = source;
		element->child_navigation = NULL;
		element->child_unload_asked = 0;
		free(element->child_post);
		element->child_post = NULL;
	}

	/* A new generation ends the load under way, and counts as loaded by the written document. */
	element->child_load_seen = 1;
	element->child_revalidate = 0;
	element->child_epoch++;
	element->child_loaded_epoch = element->child_epoch;
	bind_session_drop_pending(element);

	/* The load of the document shown was superseded with the generation: it is over. */
	if (window->document->resource_url != NULL && !window->load_ended)
		bind_window_set_load_ended(window);

	/* Succeeded: nothing the element was loading replaces the written document. */
	return;
}

/*
 * Runs EOF under active-parser ownership and releases storage only after
 * return.  cover is the close's (vm/gc.h), for the events of the page's end.
 */
static int
document_stream_finish(
	struct vm_cover cover,
	struct bind_window *window)
{
	struct dom_element *element;
	int written;
	int pending;
	int status;

	/* Inline EOF scripts observe an active parse and cannot destroy it through close. */
	written = html_parser_written(window->document_parser);
	window->document_parser_depth++;
	status = html_parser_finish(window->document_parser);
	window->document_parser_depth--;
	html_parser_destroy(window->document_parser);
	window->document_parser = NULL;
	window->document_parser_close = 0;

	/* A frame's load drives on its own parser's document: its readiness and its events. */
	if (window->owned && !written)
		return status;

	/* A primary Page's document runs the end of its parse (its readiness moves with it). */
	if (status == 0 && !window->owned && !window->parser_aborted && window->host.document_stream_end != NULL)
		return window->host.document_stream_end(cover, window->host.context);
	window->ready_state = "complete";
	if (status != 0)
		return status;

	/*
	 * A frame's written document whose completion nothing else brings has its load made by the next scan of the
	 * page's frames.  A load of the document's own under way, or of the blank one the element has not heard, brings it
	 * with the document's events.
	 */
	if (window->owned &&
	    !window->detached &&
	    !window->parser_aborted &&
	    window->frame != NULL) {
		element = window->frame;

		/* The document's own load, or the one its element waits for, would fire it. */
		pending = 0;
		if (window->document->resource_url != NULL && !window->load_ended)
			pending = 1;
		else if (!element->child_load_seen || element->child_loaded_epoch != element->child_epoch)
			pending = 1;

		/* Nothing else does: the next scan makes the task. */
		window->stream_ended = 1;
		if (pending)
			window->stream_ended = 2;
	}

	/* Succeeded: both parser storage and its hidden DOM stack references were released. */
	return 0;
}

/* Tells whether the end of the input, asked for by close, may be taken now. */
static int
document_stream_closable(
	const struct bind_window *window)
{
	int blocked;

	/* A parse on the stack, or a script the parser waits for, keeps the input open. */
	if (window->document_parser == NULL || window->document_parser_depth != 0 || !window->document_parser_close)
		return 0;
	blocked = html_parser_blocked(window->document_parser);
	if (blocked)
		return 0;

	/* Succeeded: the close can be done. */
	return 1;
}

/*
 * Tells whether the window's stream has no insertion point for a write: it has
 * no parser, or one whose close waits for a script the parser waits for, with
 * no script of the parser running.
 */
static int
document_stream_pointless(
	const struct bind_window *window)
{
	int blocked;

	/* No parser at all. */
	if (window->document_parser == NULL)
		return 1;

	/* A parse on the stack has its insertion point. */
	if (window->document_parser_depth != 0 || !window->document_parser_close)
		return 0;
	blocked = html_parser_blocked(window->document_parser);
	if (!blocked)
		return 0;

	/* Succeeded: what is written would start a stream over. */
	return 1;
}

/* Gives the script a script-created parser waited for its insertion point. */
void
bind_stream_script_begin(
	struct bind_window *window)
{
	/* A parse counts as under way, so that open does nothing and close only asks. */
	window->document_parser_depth++;
	if (window->document_parser != NULL)
		html_parser_unblock(window->document_parser);
	else if (window->host.parser_unblock != NULL)
		window->host.parser_unblock(window->host.context);
}

/*
 * Parses on after the script a script-created parser waited for, and ends the
 * input when a close asked for it.  A window that was detached parses no
 * more.
 */
int
bind_stream_script_end(
	struct bind_window *window)
{
	int closable;
	int status;

	/* The parse goes on where the script left it: the script-created parser's, or else the page's own. */
	status = 0;
	if (window->document_parser != NULL && !window->detached)
		status = html_parser_resume(window->document_parser);
	else if (window->document_parser == NULL && !window->detached && window->host.parser_resume != NULL)
		status = window->host.parser_resume(window->host.context);
	window->document_parser_depth--;

	/* Only the outer parse can finish EOF or discard a failed parser safely. */
	if (window->document_parser_depth == 0) {
		closable = document_stream_closable(window);
		if (status == 0 && closable)
			status = document_stream_finish(VM_COVER_NONE, window);
		if (status != 0 && window->document_parser != NULL) {
			html_parser_destroy(window->document_parser);
			window->document_parser = NULL;
			window->document_parser_close = 0;
			window->ready_state = "complete";
		}
	}

	/* Succeeded: the written text is parsed, or waits for the next script. */
	return status;
}

/* Runs the inline script of a stream whose host sets no script hook of its own, through the shared preparation. */
static int
document_stream_script(
	struct vm_cover cover,
	void *context,
	struct dom_element *script,
	uint32_t line,
	uint32_t column)
{
	int present;
	int error;

	/* The microtasks of what the parser put in run first; a callback may take the script out. */
	error = bind_script_checkpoint(cover, context, script, &present);
	if (error != 0)
		return error;
	if (!present)
		return 0;

	/* The actual Window owns the parser and its insertion point. */
	error = bind_run_inline_script_at_covered(cover, context, script, line, column);
	if (error != 0)
		return error;

	/* Succeeded: the production parser hook executed the supported inline text. */
	return 0;
}

/*
 * Starts the load of an <img> the script-created parser inserted, so that its
 * load or error event follows even when a script takes it out; only running
 * out of memory stops the parse.
 */
static int
document_stream_image(
	void *context,
	struct dom_element *image)
{
	struct bind_window *window;
	int error;

	/* The actual Window owns the parser; an image watched before is on its way. */
	window = context;
	if (image->image_watched || window->host.image == NULL)
		return 0;
	error = window->host.image(window->host.context, image, 0, NULL);
	if (error == ENOMEM)
		return error;

	/* Succeeded: the image is loaded, on its way, or fails on its own. */
	return 0;
}

/* Finds the first HTML child of a tag of the document's <html> element (its head or body). */
static struct dom_element *
document_html_child(
	const struct dom_document *document,
	int tag)
{
	struct dom_element *root;
	struct dom_node *child;
	int matches;

	/* The root must be an HTML <html>. */
	root = bind_first_element_child(&document->node);
	matches = 0;
	if (root != NULL)
		matches = dom_element_is(&root->node, DOM_NS_HTML, DOM_TAG_HTML);
	if (!matches)
		return NULL;

	/* Its first child of the tag. */
	for (child = root->node.first_child; child != NULL; child = child->next) {
		matches = dom_element_is(child, DOM_NS_HTML, tag);
		if (matches)
			return (struct dom_element *)child;
	}

	/* None. */
	return NULL;
}

/* Finds the body element: the first child of the document's <html> element that is a <body> or a <frameset>. */
static struct dom_element *
document_body_element(
	const struct dom_document *document)
{
	struct dom_element *root;
	struct dom_node *child;
	int matches;

	/* The root must be an HTML <html>. */
	root = bind_first_element_child(&document->node);
	if (root == NULL)
		return NULL;

	/* Any other root has no body. */
	matches = dom_element_is(&root->node, DOM_NS_HTML, DOM_TAG_HTML);
	if (!matches)
		return NULL;

	/* The one that comes first of the two, whichever it is. */
	for (child = root->node.first_child; child != NULL; child = child->next) {
		/* A body. */
		matches = dom_element_is(child, DOM_NS_HTML, DOM_TAG_BODY);
		if (matches)
			return (struct dom_element *)child;

		/* A frameset, which stands in its place. */
		matches = dom_element_is(child, DOM_NS_HTML, DOM_TAG_FRAMESET);
		if (matches)
			return (struct dom_element *)child;
	}

	/* None. */
	return NULL;
}

/* Finds the document's first <title> element in tree order. */
static struct dom_node *
document_find_title(
	const struct dom_document *document)
{
	struct dom_node *walk;
	int is_title;

	/* The first <title> of the whole tree. */
	for (walk = bind_following(&document->node, &document->node);
	     walk != NULL;
	     walk = bind_following(walk, &document->node)) {
		is_title = dom_element_is(walk, DOM_NS_HTML, DOM_TAG_TITLE);
		if (is_title)
			return walk;
	}

	/* The document has no title. */
	return NULL;
}

/* Reports the document's root element (documentElement). */
static int
document_element(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct dom_element *root;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The document. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;

	/* Its element child, or null. */
	root = bind_first_element_child(&document->node);
	status = bind_wrap_or_null(bind_window_of(realm), (struct dom_node *)root, result);
	if (status != 0)
		return status;

	/* Succeeded: the root is reported. */
	return 0;
}

/* Reports the document's SVG root element (rootElement), or null when the root is not an <svg>. */
static int
document_root_element(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct dom_element *root;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Brand-checks the receiver as a Document. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;

	/* Returns the root element only when it is an SVG <svg> element. */
	root = bind_first_element_child(&document->node);
	if (root == NULL || root->ns != DOM_NS_SVG || root->tag != DOM_TAG_SVG) {
		*result = VM_VALUE_NULL;
		return 0;
	}
	status = bind_wrap_or_null(bind_window_of(realm), (struct dom_node *)root, result);
	if (status != 0)
		return status;

	/* Succeeded: the SVG root element is reported. */
	return 0;
}

/* Reports the document's <head> (head). */
static int
document_head(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct dom_element *head;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The document. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;

	/* The <head> child of <html>, or null. */
	head = document_html_child(document, DOM_TAG_HEAD);
	status = bind_wrap_or_null(bind_window_of(realm), (struct dom_node *)head, result);
	if (status != 0)
		return status;

	/* Succeeded: the head is reported. */
	return 0;
}

/* Reports the document's <body> (body). */
static int
document_body(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct dom_element *body;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The document. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;

	/* The <body> or <frameset> child of <html> that comes first, or null. */
	body = document_body_element(document);
	status = bind_wrap_or_null(bind_window_of(realm), (struct dom_node *)body, result);
	if (status != 0)
		return status;

	/* Succeeded: the body is reported. */
	return 0;
}

/* Reports the document's DOCTYPE node (doctype). */
static int
document_doctype(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct dom_node *child;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The document. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;

	/* Its DOCTYPE child. */
	for (child = document->node.first_child; child != NULL; child = child->next) {
		if (child->type == DOM_DOCUMENT_TYPE)
			break;
	}

	/* The DOCTYPE, or null. */
	status = bind_wrap_or_null(bind_window_of(realm), child, result);
	if (status != 0)
		return status;

	/* Succeeded: the DOCTYPE is reported. */
	return 0;
}

/* Reports the document's title: its <title>'s text with whitespace collapsed and trimmed (title). */
static int
document_title_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct dom_node *title;
	struct wb_units text;
	struct wb_units collapsed;
	uint16_t unit;
	size_t index;
	int space;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The document and its title's text. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;
	title = document_find_title(document);
	wb_units_init(&text);
	wb_units_init(&collapsed);
	status = 0;
	if (title != NULL)
		status = bind_text_content(title, &text);

	/* Each run of whitespace becomes one space, and none at either end. */
	space = 0;
	for (index = 0; status == 0 && index < text.length; index++) {
		unit = text.data[index];
		if (unit == 0x20U || unit == 0x09U || unit == 0x0aU || unit == 0x0cU || unit == 0x0dU) {
			space = 1;
			continue;
		}

		/* The space before a character, when text precedes it. */
		if (space && collapsed.length != 0)
			status = wb_units_append_code_point(&collapsed, 0x20U);
		space = 0;
		if (status == 0)
			status = wb_units_append(&collapsed, &text.data[index], 1);
	}

	/* The string. */
	if (status == 0)
		status = bind_units(realm, collapsed.data, collapsed.length, result);
	wb_units_release(&text);
	wb_units_release(&collapsed);
	if (status != 0)
		return status;

	/* Succeeded: the title is reported. */
	return 0;
}

/* Sets the document's title: the text of its <title>, made in the head when there is none (title). */
static int
document_title_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct dom_element *head;
	struct dom_element *created;
	struct dom_node *title;
	struct vm_string *string;
	struct vm_string *name;
	struct vm_cell *string_root;
	struct vm_cell *name_root;
	struct wb_units units;
	int status;

	/* The document and the new title. */
	*result = VM_VALUE_UNDEFINED;
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;
	status = bind_to_string(realm, js_argument(args, count, 0), &string);
	if (status != 0)
		return status;
	string_root = &string->cell;
	status = vm_heap_add_root(realm->heap, &string_root);
	if (status != 0)
		return status;

	/* The <title>, or a new one at the end of the head (without a head, nothing changes). */
	title = document_find_title(document);
	if (title == NULL) {
		head = document_html_child(document, DOM_TAG_HEAD);
		if (head == NULL) {
			vm_heap_remove_root(realm->heap, &string_root);
			return 0;
		}

		/* Allocates the title name before making its element. */
		name = vm_atom_from_ascii(realm->heap, "title");
		if (name == NULL) {
			vm_heap_remove_root(realm->heap, &string_root);
			return ENOMEM;
		}

		/* The title name survives the native element allocation. */
		name_root = &name->cell;
		status = vm_heap_add_root(document->heap, &name_root);
		if (status != 0) {
			vm_heap_remove_root(realm->heap, &string_root);
			return status;
		}

		/* Creates and attaches the missing title element. */
		created = dom_element_create(document, DOM_NS_HTML, name, NULL);
		vm_heap_remove_root(document->heap, &name_root);
		if (created == NULL) {
			vm_heap_remove_root(realm->heap, &string_root);
			return ENOMEM;
		}

		/* The head owns the new title before text replacement begins; mutation observers hear of it. */
		title = &created->node;
		status = bind_insert(realm, &head->node, title, NULL);
		if (status != 0) {
			vm_heap_remove_root(realm->heap, &string_root);
			return status;
		}
	}

	/* One text node takes the place of its children, as one change. */
	wb_units_init(&units);
	status = vm_string_append_units((struct vm_string *)string_root, &units);
	vm_heap_remove_root(realm->heap, &string_root);
	if (status == 0)
		status = bind_replace_all_text(realm, title, units.data, units.length);
	wb_units_release(&units);
	if (status != 0)
		return status;

	/* Succeeded: the title is set. */
	return 0;
}

/* The document's root element when it is an HTML <html>, or NULL. */
static struct dom_element *
document_html_root(
	const struct dom_document *document)
{
	struct dom_element *root;

	/* Another root, or none, is no <html>. */
	root = bind_first_element_child(&document->node);
	if (root == NULL || !dom_element_is(&root->node, DOM_NS_HTML, DOM_TAG_HTML))
		return NULL;

	/* Succeeded: the root is the <html>. */
	return root;
}

/* Reports the <html> element's dir keyword, or the empty string without one (dir). */
static int
document_dir_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct dom_element *root;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The document and its <html>. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;
	root = document_html_root(document);
	if (root == NULL)
		return bind_string(realm, "", result);

	/* Succeeded: the root's keyword is reported. */
	return bind_string(realm, bind_element_dir_keyword(root), result);
}

/* Sets the <html> element's dir attribute to the given text; without an <html>, nothing changes (dir). */
static int
document_dir_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct dom_element *root;
	struct vm_string *value;
	struct vm_string *name;
	int status;

	/* The document, the attribute's atom and the value, converted before the root is looked at. */
	*result = VM_VALUE_UNDEFINED;
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;
	name = vm_atom_from_ascii(realm->heap, "dir");
	if (name == NULL)
		return ENOMEM;
	status = bind_to_string(realm, js_argument(args, count, 0), &value);
	if (status != 0)
		return status;

	/* The <html> takes it; without one, nothing changes. */
	root = document_html_root(document);
	if (root == NULL)
		return 0;
	status = dom_element_set_attribute(root, name, value);
	if (status != 0)
		return status;

	/* Succeeded: the direction is set. */
	return 0;
}

/* Reports the classic script element that is running, or null (currentScript). */
static int
document_current_script(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct bind_window *window;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;
	window = document->view;
	if (window == NULL || window->current_script == NULL) {
		*result = VM_VALUE_NULL;
		return 0;
	}
	return bind_wrap_or_null(window, window->current_script, result);
}

/* Reports how far the document is loaded: loading, interactive or complete (readyState). */
static int
document_ready_state(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct bind_window *window;
	const char *state;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The document. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;

	/* Borrowed accessors report the Document's owner, not the callee's Window. */
	window = document->view;
	if (window == NULL && bind_window_of(realm) != NULL && bind_window_of(realm)->document == document)
		window = bind_window_of(realm);
	state = "complete";
	if (window != NULL)
		state = window->ready_state;
	status = bind_string(realm, state, result);
	if (status != 0)
		return status;

	/* Succeeded: the state is reported. */
	return 0;
}

/* Returns the Document's one initial font set and its stable ready promise. */
static int
document_fonts(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct vm_object *made;
	struct vm_string *key;
	vm_value set;
	vm_value promise;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;
	if (document->font_set != NULL) {
		*result = vm_value_cell(document->font_set);
		return 0;
	}

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &promise);
	vm_pin_local(realm->heap, &set);

	/* Creates the FontFaceSet object and stores it in the pinned slot. */
	made = vm_object_create(realm->heap, realm->object_prototype);
	if (made == NULL)
		return ENOMEM;
	set = vm_value_cell(made);

	/* The set takes listeners: the prelude gives it the interface of a set of faces, an event target's. */
	status = bind_event_target_init(realm, vm_object_of(set));
	if (status != 0)
		return status;

	/* Allocates the initial ready promise and installs it as a configurable property. */
	status = vm_promise_create(realm, NULL, &promise);
	if (status != 0)
		return status;
	key = vm_atom_from_ascii(realm->heap, "ready");
	if (key == NULL)
		return ENOMEM;

	/* Configurable: the prelude puts its own ready in its place, released after the load() calls it settles. */
	status = vm_object_define(realm->heap, vm_object_of(set), vm_value_cell(key), promise,
	                          VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE);
	if (status != 0)
		return status;

	/* Publish only a complete, GC-traced SameObject graph. */
	document->font_set = vm_object_of(set);
	document->font_ready = &vm_object_of(promise)->cell;
	if (document->view == NULL || document->fonts_settled) {
		status = vm_promise_resolve(realm, promise, set);
		if (status != 0) {
			document->font_set = NULL;
			document->font_ready = NULL;
			return status;
		}
	}

	/* Succeeded: returns the document's FontFaceSet object. */
	*result = set;
	return 0;
}

/* A completed page layout releases the pending initial ready promise. */
int
bind_document_fonts_settle(
	struct dom_document *document)
{
	struct bind_window *window;
	int status;

	if (document->fonts_settled)
		return 0;
	if (document->font_ready != NULL) {
		window = document->view;
		if (window == NULL)
			return 0;
		status = vm_promise_resolve(window->realm, vm_value_cell(document->font_ready),
		                            vm_value_cell(document->font_set));
		if (status != 0)
			return status;
	}
	document->fonts_settled = 1;
	return 0;
}

/*
 * cookieList(): the cookies a script may see for the URL of the window's
 * document, each with its attributes (net_cookie_list's form); null for a
 * document of an opaque origin, which has none, and the empty string for one
 * whose host keeps no cookies.
 */
int
bind_cookie_list(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_window *shown;
	struct wb_buffer url;
	struct wb_buffer text;
	struct vm_string *string;
	int opaque;
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The document of the window that asks. */
	window = bind_window_of(realm);
	wb_buffer_init(&url);
	wb_buffer_init(&text);
	status = document_cookie_window(window->document, &shown, &opaque, &url);
	if (status == 0 && shown != NULL && shown->host.cookie_list != NULL)
		status = shown->host.cookie_list(shown->host.context, shown, url.length != 0 ? wb_buffer_string(&url) : NULL, url.length, &text);
	wb_buffer_release(&url);
	if (status != 0) {
		wb_buffer_release(&text);
		return status;
	}

	/* An opaque origin has no cookies to tell. */
	if (opaque) {
		wb_buffer_release(&text);
		*result = VM_VALUE_NULL;
		return 0;
	}

	/* The string, from the UTF-8 text. */
	string = vm_string_from_utf8(realm->heap, wb_buffer_string(&text), text.length);
	wb_buffer_release(&text);
	if (string == NULL)
		return ENOMEM;

	/* Succeeded: the list is reported. */
	*result = vm_value_cell(string);
	return 0;
}

/*
 * cookieChanges(): the changes of the cookies since the window last asked, for
 * the URL of its document (net_cookie_changes' form); the empty string where
 * there are none to tell.
 */
int
bind_cookie_changes(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_window *shown;
	struct wb_buffer url;
	struct wb_buffer text;
	struct vm_string *string;
	int opaque;
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The document of the window that asks. */
	window = bind_window_of(realm);
	wb_buffer_init(&url);
	wb_buffer_init(&text);
	status = document_cookie_window(window->document, &shown, &opaque, &url);
	if (status == 0 && shown != NULL && shown->host.cookie_changes != NULL)
		status = shown->host.cookie_changes(shown->host.context, shown, url.length != 0 ? wb_buffer_string(&url) : NULL, url.length,
		    &window->cookie_seen, &text);
	wb_buffer_release(&url);
	if (status != 0) {
		wb_buffer_release(&text);
		return status;
	}

	/* The string, from the UTF-8 text. */
	string = vm_string_from_utf8(realm->heap, wb_buffer_string(&text), text.length);
	wb_buffer_release(&text);
	if (string == NULL)
		return ENOMEM;

	/* Succeeded: the changes are reported. */
	*result = vm_value_cell(string);
	return 0;
}

/*
 * cookieWrite(line): keeps one cookie of the window's document, a line in the
 * form of a Set-Cookie header, as document.cookie does.  A document of an
 * opaque origin keeps none (the caller has refused it already).
 */
int
bind_cookie_write(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_string *value;
	struct wb_buffer text;
	int opaque;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The line, as UTF-8. */
	status = bind_to_string(realm, js_argument(args, count, 0), &value);
	if (status != 0)
		return status;
	wb_buffer_init(&text);
	status = vm_string_to_utf8(value, &text);
	if (status != 0) {
		wb_buffer_release(&text);
		return status;
	}

	/* Keeps it for the document's URL. */
	window = bind_window_of(realm);
	status = document_cookie_store(window->document, &text, &opaque);
	wb_buffer_release(&text);
	if (status != 0)
		return status;

	/* Succeeded: the cookie went to the host, or was dropped. */
	return 0;
}

/*
 * Finds whose cookies a document has: *window the window that shows it, whose host keeps them, and url the URL they
 * are for, left empty for the page's own document (the host's own URL).  *window is NULL when it has none: no window
 * shows it (it was made by a script, or its frame went), or its origin is opaque, when *opaque is also set.  A
 * document at an about: URL (blank or srcdoc) has those of the document whose origin it takes, if that is its parent,
 * else it has none.  0 or ENOMEM.
 */
static int
document_cookie_window(
	struct dom_document *document,
	struct bind_window **window,
	int *opaque,
	struct wb_buffer *url)
{
	struct bind_window *current;
	const char *text;
	int differs;
	int error;

	/* The window that shows the document, walked up while the document takes its parent's origin. */
	*window = NULL;
	*opaque = 0;
	current = document->view;
	for (;;) {
		if (current == NULL || current->detached)
			return 0;
		if (current->opaque) {
			*opaque = 1;
			return 0;
		}
		if (!current->owned)
			break;
		wb_buffer_clear(url);
		error = bind_document_url(current->document, 0, url);
		if (error != 0)
			return error;
		text = wb_buffer_string(url);
		differs = strncmp(text, "about:", 6U);
		if (differs != 0)
			break;
		wb_buffer_clear(url);

		/* Only a parent of the same origin has them: a document another origin made blank has no cookies to see. */
		if (current->frame == NULL || current->frame->node.document->view == NULL ||
		    !bind_origin_same(bind_window_origin(current), bind_window_origin(current->frame->node.document->view)))
			return 0;
		current = current->frame->node.document->view;
	}

	/* Succeeded: the document's own window keeps them (its host is its page's). */
	*window = document->view;
	return 0;
}

/*
 * Throws the SecurityError a document of an opaque origin gets for touching its cookies, which it has none of.
 * action names the access ("read the 'cookie' property from" or "set the 'cookie' property on").
 */
static int
document_cookie_refuse(
	struct vm_realm *realm,
	struct dom_document *document,
	const char *action)
{
	struct bind_window *window;
	struct wb_buffer url;
	const char *reason;
	char message[256];
	int status;

	/* Why it has none: its sandbox, its data: URL, or another opaque origin. */
	window = document->view;
	reason = "Access is denied for this document.";
	if (window != NULL && (window->sandbox & BIND_SANDBOX_ORIGIN) != 0) {
		reason = "This document is sandboxed without 'allow-same-origin'.";
	} else {
		wb_buffer_init(&url);
		status = bind_document_url(document, 0, &url);
		if (status == 0 && strncmp(wb_buffer_string(&url), "data:", 5U) == 0)
			reason = "A document loaded from a 'data:' URL has no cookies.";
		wb_buffer_release(&url);
		if (status != 0)
			return status;
	}

	/* Succeeded: the error is thrown. */
	snprintf(message, sizeof(message), "Failed to %s 'Document': %s", action, reason);
	return bind_throw_dom(realm, "SecurityError", message);
}

/*
 * Reports the cookies a script may see for the document's URL, as the
 * host keeps them ("a=b; c=d", or the empty string) (cookie).  A
 * document of an opaque origin gets a SecurityError.
 */
static int
document_cookie_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct bind_window *window;
	struct wb_buffer url;
	struct wb_buffer text;
	struct vm_string *string;
	int opaque;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The document. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;

	/* The host writes the cookies of the document's URL. */
	wb_buffer_init(&url);
	wb_buffer_init(&text);
	status = document_cookie_window(document, &window, &opaque, &url);
	if (status == 0 && opaque)
		status = document_cookie_refuse(realm, document, "read the 'cookie' property from");
	if (status == 0 && window != NULL && window->host.cookie_get != NULL)
		status = window->host.cookie_get(window->host.context, window, url.length != 0 ? wb_buffer_string(&url) : NULL, url.length, &text);
	wb_buffer_release(&url);
	if (status != 0) {
		wb_buffer_release(&text);
		return status;
	}

	/* The string, from the UTF-8 text. */
	string = vm_string_from_utf8(realm->heap, wb_buffer_string(&text), text.length);
	wb_buffer_release(&text);
	if (string == NULL)
		return ENOMEM;

	/* Succeeded: the cookies are reported. */
	*result = vm_value_cell(string);
	return 0;
}

/* Sets one cookie of the document's URL, written as a Set-Cookie header would be (cookie); a SecurityError for an opaque origin. */
static int
document_cookie_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct vm_string *value;
	struct wb_buffer text;
	int opaque;
	int status;

	/* The document. */
	*result = VM_VALUE_UNDEFINED;
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;

	/* The text, as UTF-8. */
	status = bind_to_string(realm, js_argument(args, count, 0), &value);
	if (status != 0)
		return status;
	wb_buffer_init(&text);
	status = vm_string_to_utf8(value, &text);
	if (status != 0) {
		wb_buffer_release(&text);
		return status;
	}

	/* A document of an opaque origin is refused. */
	status = document_cookie_store(document, &text, &opaque);
	wb_buffer_release(&text);
	if (status == 0 && opaque)
		status = document_cookie_refuse(realm, document, "set the 'cookie' property on");
	if (status != 0)
		return status;

	/* Succeeded: the cookie is set (or refused, as the host decides). */
	return 0;
}

/*
 * Keeps one cookie (a line in the form of a Set-Cookie header) for a
 * document's URL, through the host of the window that shows it.  A document
 * without cookies, or a host that keeps none, drops it; *opaque is set for
 * a document of an opaque origin, which has none.  0, or an error.
 */
static int
document_cookie_store(
	struct dom_document *document,
	const struct wb_buffer *text,
	int *opaque)
{
	struct bind_window *window;
	struct wb_buffer url;
	size_t name_length;
	int status;

	/* The window that keeps the document's cookies. */
	wb_buffer_init(&url);
	status = document_cookie_window(document, &window, opaque, &url);
	if (status != 0 || window == NULL || window->host.cookie_set == NULL) {
		wb_buffer_release(&url);
		return status;
	}

	/* The line, handed to the host. */
	status = window->host.cookie_set(window->host.context, window, url.length != 0 ? wb_buffer_string(&url) : NULL, url.length,
	    wb_buffer_string(text), text->length);

	/* The dump has the cookie's name and its size, never its value. */
	if (getenv("BROWSER_NET_DUMP") != NULL) {
		name_length = strcspn(wb_buffer_string(text), "=;");
		if (name_length > 64U)
			name_length = 64U;
		fprintf(stderr, "cookie set: %.*s (%zu bytes) -> %d\n", (int)name_length, wb_buffer_string(text), text->length, status);
	}
	wb_buffer_release(&url);
	if (status != 0)
		return status;

	/* Succeeded: the cookie went to the host. */
	return 0;
}

/* Reports the document's URL (URL, documentURI). */
static int
document_url(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct bind_window *window;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The document. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;

	/* Loaded metadata follows the actual Document even after retirement. */
	if (document->resource_url != NULL) {
		*result = vm_value_cell(document->resource_url);
		return 0;
	}

	/* A frame's blank document keeps the URL it was asked for as, after its frame is gone too. */
	if (document->blank_url != NULL) {
		*result = vm_value_cell(document->blank_url);
		return 0;
	}

	/* An owning blank child keeps its own URL even through a borrowed accessor. */
	window = document->view;
	if (window == NULL) {
		status = bind_string(realm, "about:blank", result);
	} else {
		status = bind_location_part(window, BIND_LOCATION_HREF, result);
	}

	/* Allocation failures retain the existing getter contract. */
	if (status != 0)
		return status;

	/* Succeeded: the URL is reported. */
	return 0;
}

/* Reports the document's host name (domain). */
static int
document_domain(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct bind_window *window;
	struct vm_string *string;
	struct wb_buffer text;
	struct net_url url;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The document. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;

	/* The host name of the document's origin: a web origin's own, and none for any other. */
	window = bind_window_of(realm);
	wb_buffer_init(&text);
	memset(&url, 0, sizeof(url));
	status = 0;
	if (window->origin.kind == BIND_ORIGIN_TUPLE) {
		status = net_url_parse(window->origin.text, strlen(window->origin.text), NULL, &url);
		if (status == 0)
			status = net_url_component(&url, NET_URL_HOSTNAME, &text);
	}
	net_url_release(&url);
	if (status != 0) {
		wb_buffer_release(&text);
		return status;
	}
	string = vm_string_from_utf8(realm->heap, wb_buffer_string(&text), text.length);
	wb_buffer_release(&text);
	if (string == NULL)
		return ENOMEM;
	*result = vm_value_cell(string);

	/* Succeeded: the domain is reported. */
	return 0;
}

/*
 * Takes a domain a page gives its document: the host of its origin or a registrable suffix of it.  Nothing changes with it, as in
 * a page Chromium keys by its origin: windows of two hosts of a site stay apart.  Any other name throws a SecurityError.
 */
static int
document_domain_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct bind_window *window;
	struct vm_string *value;
	struct wb_buffer text;
	struct net_url own;
	struct net_url given;
	int allowed;
	int status;

	/* The document and the name. */
	*result = VM_VALUE_UNDEFINED;
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;
	status = bind_to_string(realm, js_argument(args, count, 0), &value);
	if (status != 0)
		return status;

	/* The name as the host of a URL; one with more than a host in it is none. */
	wb_buffer_init(&text);
	memset(&own, 0, sizeof(own));
	memset(&given, 0, sizeof(given));
	allowed = 0;
	status = wb_buffer_append_string(&text, "http://");
	if (status == 0)
		status = vm_string_to_utf8(value, &text);
	if (status != 0)
		goto done;
	if (strpbrk(wb_buffer_string(&text) + strlen("http://"), ":/\\?#@") != NULL)
		goto done;
	if (net_url_parse(wb_buffer_string(&text), text.length, NULL, &given) != 0 || given.host == NULL)
		goto done;

	/* The host of the origin of the document's window: a document without one, and an origin that is no web one, have none. */
	window = document->view;
	if (window == NULL || window->origin.kind != BIND_ORIGIN_TUPLE)
		goto done;
	if (net_url_parse(window->origin.text, strlen(window->origin.text), NULL, &own) != 0 || own.host == NULL || own.host[0] == '\0')
		goto done;

	/* The host itself (an IP address has no other), or a suffix of it no other site shares. */
	allowed = strcmp(given.host, own.host) == 0;
	if (!allowed && (own.host[strlen(own.host) - 1U] < '0' || own.host[strlen(own.host) - 1U] > '9'))
		allowed = net_psl_registrable_suffix(given.host, own.host);
done:
	net_url_release(&given);
	net_url_release(&own);
	wb_buffer_release(&text);
	if (status == 0 && !allowed)
		status = bind_throw_dom(realm, "SecurityError", "Failed to set the 'domain' property on 'Document': the domain is not a suffix of the document's host.");
	return status;
}

/* Reports the Location object of the document's window (location). */
static int
document_location(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct bind_window *window;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The document. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;

	/* A document that no window shows has no location, nor has a window made without its environment. */
	window = document->view;
	*result = VM_VALUE_NULL;
	if (window != NULL && !window->detached && window->location != NULL)
		*result = vm_value_cell(window->location);

	/* Succeeded: the window's location, or null. */
	return 0;
}

/* Sets the location of the document's window: its href, which navigates the window. */
static int
document_location_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct bind_window *window;
	vm_value location;
	vm_value value;
	vm_key key;
	int status;

	*result = VM_VALUE_UNDEFINED;
	vm_pin_argument(realm->heap, &this_value);
	vm_pin_local(realm->heap, &location);
	vm_pin_local(realm->heap, &value);
	value = js_argument(args, count, 0);

	/* The document, and the key before the location is read. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;
	key = vm_key_from_ascii(realm->heap, "href");
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;

	/* A document that no window shows has nothing to navigate. */
	window = document->view;
	if (window != NULL && !window->detached && window->location != NULL)
		location = vm_value_cell(window->location);
	if (location == VM_VALUE_UNDEFINED) {
		status = vm_throw_type_error(realm, "Failed to set the 'location' property on 'HTMLDocument': The attribute value is not an object");
		return status;
	}

	/* The location's href takes the value. */
	status = vm_property_put(realm, &location, key, &value);
	return status;
}

/* Reports the URL the document's request was sent from (the empty string when there is none). */
static int
document_referrer(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_argument(realm->heap, &this_value);

	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;
	if (document->referrer != NULL) {
		*result = vm_value_cell(document->referrer);
		return 0;
	}

	/* The empty string. */
	status = document_constant_string(realm, this_value, "", result);
	if (status != 0)
		return status;

	/* Succeeded: the referrer is reported. */
	return 0;
}

/* Reports whether the document is hidden: its page has been hidden (pagehide) and not shown again (hidden). */
static int
document_hidden(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct bind_window *window;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The document. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;

	/* Succeeded: hidden when its window is (a document without a window is not). */
	window = document->view;
	*result = (window != NULL && window->hidden) ? VM_VALUE_TRUE : VM_VALUE_FALSE;
	return 0;
}

/* Reports the document's visibility: hidden once its page has been hidden, else visible (visibilityState). */
static int
document_visibility_state(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct bind_window *window;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_argument(realm->heap, &this_value);

	/* The document. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;

	/* The state its window is in (a document without a window is visible). */
	window = document->view;
	status = document_constant_string(realm, this_value, (window != NULL && window->hidden) ? "hidden" : "visible", result);
	if (status != 0)
		return status;

	/* Succeeded: the state is reported. */
	return 0;
}

/* Reports whether the whole document is edited: on or off (designMode). */
static int
document_design_mode_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	const char *mode;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The document. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;

	/* Its mode. */
	mode = "off";
	if (document->design_mode)
		mode = "on";
	status = bind_string(realm, mode, result);
	if (status != 0)
		return status;

	/* Succeeded: the mode is told. */
	return 0;
}

/* Sets whether the whole document is edited, by "on" or "off" in any ASCII case; another value does nothing (designMode). */
static int
document_design_mode_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct vm_string *value;
	char text[4];
	size_t index;
	uint16_t unit;
	int status;

	/* The document and the value. */
	*result = VM_VALUE_UNDEFINED;
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;
	status = bind_to_string(realm, js_argument(args, count, 0), &value);
	if (status != 0)
		return status;

	/* The value's letters in lower case, when it is as short as the two words. */
	if (value->length >= sizeof(text))
		return 0;
	for (index = 0; index < value->length; index++) {
		unit = vm_string_at(value, index);
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit + ('a' - 'A'));
		if (unit > 0x7FU)
			return 0;
		text[index] = (char)unit;
	}
	text[index] = '\0';

	/* One of the two words sets the mode. */
	if (strcmp(text, "on") == 0)
		document->design_mode = 1;
	else if (strcmp(text, "off") == 0)
		document->design_mode = 0;

	/* Succeeded: the value is taken, or let go. */
	return 0;
}

/* Reports the encoding the XML declaration names (xmlEncoding), or null. */
static int
document_xml_encoding(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;
	*result = document->xml_encoding != NULL ? vm_value_cell(document->xml_encoding) : VM_VALUE_NULL;

	/* Succeeded: the encoding. */
	return 0;
}

/* Reports a document's XML version (xmlVersion): "1.0", or null for an HTML document no script set one of. */
static int
document_xml_version(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;
	*result = VM_VALUE_NULL;
	if (document->content == DOM_CONTENT_HTML && !document->xml_version_set)
		return 0;
	status = bind_string(realm, "1.0", result);
	if (status != 0)
		return status;

	/* Succeeded: the version. */
	return 0;
}

/* Sets a document's XML version: only "1.0" is one it supports. */
static int
document_xml_version_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct vm_string *version;
	struct wb_buffer message;
	vm_value value;
	int plain;
	int status;

	*result = VM_VALUE_UNDEFINED;
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;
	value = js_argument(args, count, 0);
	version = NULL;
	if (value != VM_VALUE_NULL) {
		status = bind_to_string(realm, value, &version);
		if (status != 0)
			return status;
	}
	plain = version != NULL && vm_string_equal_ascii(version, "1.0");
	if (plain) {
		document->xml_version_set = 1;
		return 0;
	}

	/* The refusal names the version asked for. */
	wb_buffer_init(&message);
	status = wb_buffer_append_string(&message, "Failed to set the 'xmlVersion' property on 'Document': This document does not support the XML version '");
	if (status == 0 && version != NULL)
		status = vm_string_to_utf8(version, &message);
	if (status == 0)
		status = wb_buffer_append_string(&message, "'.");
	if (status == 0)
		status = bind_throw_dom(realm, "NotSupportedError", wb_buffer_string(&message));
	wb_buffer_release(&message);
	return status;
}

/* Reports whether the XML declaration said standalone (xmlStandalone). */
static int
document_xml_standalone(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;
	*result = vm_value_boolean(document->xml_standalone);

	/* Succeeded: the flag. */
	return 0;
}

/* Sets a document's standalone flag. */
static int
document_xml_standalone_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	int status;

	*result = VM_VALUE_UNDEFINED;
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;
	document->xml_standalone = vm_to_boolean(js_argument(args, count, 0));

	/* Succeeded: the flag is set. */
	return 0;
}

/* Reports the document's mode: CSS1Compat, or BackCompat in quirks mode (compatMode). */
static int
document_compat_mode(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	const char *mode;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The document. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;

	/* Only full quirks mode is BackCompat; limited quirks is standards mode to scripts. */
	mode = "CSS1Compat";
	if (document->quirks == DOM_QUIRKS)
		mode = "BackCompat";
	status = bind_string(realm, mode, result);
	if (status != 0)
		return status;

	/* Succeeded: the mode is reported. */
	return 0;
}

/* Reports the name of the encoding the document was decoded from (characterSet). */
static int
document_character_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The document. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;

	/* The encoding's name. */
	status = bind_string(realm, wb_encoding_name(document->character_set), result);
	if (status != 0)
		return status;

	/* Succeeded: the encoding is reported. */
	return 0;
}

/* Reports a fixed string for a document attribute (this must be a document). */
static int
document_constant_string(
	struct vm_realm *realm,
	vm_value this_value,
	const char *text,
	vm_value *result)
{
	struct dom_document *document;
	int status;

	/* The document. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;

	/* The string. */
	status = bind_string(realm, text, result);
	if (status != 0)
		return status;

	/* Succeeded: the string is reported. */
	return 0;
}

/* Reports the document's window (defaultView). */
static int
document_default_view(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct bind_window *window;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The document. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;

	/* Inactive and script-created Documents have no browsing-context view. */
	window = document->view;
	*result = VM_VALUE_NULL;
	if (window != NULL && !window->detached)
		*result = vm_value_cell(window->realm->global);

	/* Succeeded: the actual active owner, or null, is reported. */
	return 0;
}

/* Reports the live NodeList of the HTML elements whose name attribute is a string (getElementsByName). */
static int
document_get_elements_by_name(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct vm_string *name;
	int status;

	/* The document and the name. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;
	status = bind_to_string(realm, js_argument(args, count, 0), &name);
	if (status != 0)
		return status;

	/* The list reads the tree each time it is used. */
	status = bind_collection_element_name(realm, &document->node, name, result);
	if (status != 0)
		return status;

	/* Succeeded: the list is reported. */
	return 0;
}

/* Finds the first element in tree order whose id is a string (getElementById). */
static int
document_get_element_by_id(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	int status;

	/* The document. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;

	/* The element, or null. */
	return bind_element_by_id(realm, &document->node, args, count, result);
}

/* Creates an element using the owning Document's namespace and case policy. */
static int
document_create_element(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct dom_element *element;
	struct vm_string *name;
	struct vm_cell *element_root;
	struct vm_cell *name_root;
	int valid;
	int lower;
	int ns;
	int status;

	/* The document and the name. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;

	/* Only HTML documents fold their local names. */
	lower = 0;
	if (document->content == DOM_CONTENT_HTML)
		lower = 1;
	status = bind_to_atom(realm, js_argument(args, count, 0), lower, &name);
	if (status != 0)
		return status;
	name = vm_string_fix(realm->heap, vm_value_cell(name));
	if (name == NULL)
		return ENOMEM;

	/* Rejects malformed local names before allocating or publishing any node. */
	valid = document_element_name_valid(name);
	if (!valid)
		return document_refuse_data(realm, "createElement",
		    "The tag name provided ('", name, "') is not a valid name.");

	/* XHTML documents keep the HTML namespace while ordinary XML uses none. */
	ns = DOM_NS_NONE;
	if (document->content == DOM_CONTENT_HTML || document->content == DOM_CONTENT_XHTML)
		ns = DOM_NS_HTML;
	name_root = &name->cell;
	status = vm_heap_add_root(document->heap, &name_root);
	if (status != 0)
		return status;
	element = dom_element_create(document, ns, name, NULL);
	vm_heap_remove_root(document->heap, &name_root);
	if (element == NULL)
		return ENOMEM;
	element_root = &element->node.cell;
	status = vm_heap_add_root(document->heap, &element_root);
	if (status != 0)
		return status;

	/* Its object. */
	status = bind_wrap(bind_window_of(realm), &element->node, result);
	vm_heap_remove_root(document->heap, &element_root);
	if (status != 0)
		return status;

	/* Succeeded: the element is made. */
	return 0;
}

/* Copies a node of another document into this one, with its descendants when asked (importNode). */
static int
document_import_node(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct clone_registry registry;
	int deep;
	int status;

	/* The document and the node. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;
	status = document_require(realm, "importNode", 1U, count);
	if (status != 0)
		return status;
	deep = vm_to_boolean(js_argument(args, count, 1));

	/* The nodes with the null custom element registry get the document's. */
	registry.fallback = VM_VALUE_NULL;
	if (document->registry != NULL)
		registry.fallback = vm_value_cell(document->registry);
	registry.given = 1;

	/* Copies the node into the document. */
	status = bind_document_import(realm, document, js_argument(args, count, 0), deep, &registry, result);
	if (status != 0)
		return status;

	/* Succeeded: the copy is detached and belongs to this document. */
	return 0;
}

/*
 * Copies node, which is neither a document nor a shadow root, into document,
 * with its descendants when deep, giving result the copy's object; registry
 * is what its nodes with the null custom element registry get.
 */
int
bind_document_import(
	struct vm_realm *realm,
	struct dom_document *document,
	vm_value node_value,
	int deep,
	const struct clone_registry *registry,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_node *clone;
	struct vm_cell *clone_root;
	int status;

	/* The node, which is neither a document nor a shadow root. */
	status = bind_argument_node(realm, node_value, &node);
	if (status != 0)
		return status;
	if (node->type == DOM_DOCUMENT || dom_shadow_of(node) != NULL) {
		status = bind_throw_dom(realm, "NotSupportedError",
		    "Failed to execute 'importNode' on 'Document': The node provided is a document, which may not be imported.");
		return status;
	}

	/* Native graphs of separate heaps cannot be copied into each other. */
	if (node->document->heap != realm->heap || document->heap != realm->heap) {
		status = bind_throw_dom(realm, "NotSupportedError", "The node belongs to another window.");
		return status;
	}

	/* The copy is complete and rooted before it changes documents. */
	status = bind_clone_node(realm, document, node, deep, registry, &clone);
	if (status != 0)
		return status;
	clone_root = &clone->cell;
	status = vm_heap_add_root(realm->heap, &clone_root);
	if (status != 0)
		return status;

	/* The copy belongs to this document, its images start loading, and its object is made. */
	status = 0;
	if (clone->document != document)
		status = dom_adopt(document, clone);
	if (status == 0)
		status = bind_images_adopted(clone);
	if (status == 0)
		status = bind_wrap(bind_window_of(realm), clone, result);
	vm_heap_remove_root(realm->heap, &clone_root);
	if (status != 0)
		return status;

	/* Succeeded: the copy is in result. */
	return 0;
}

/* Moves a node, with its descendants, out of its parent and into this document (adoptNode). */
static int
document_adopt_node(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct dom_document *origin;
	struct dom_node *node;
	struct dom_node *walk;
	struct dom_attr *attr;
	struct vm_cell *node_root;
	int status;

	/* The document and the node, which is neither a document nor a shadow root. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;
	status = document_require(realm, "adoptNode", 1U, count);
	if (status != 0)
		return status;
	status = bind_argument_node(realm, js_argument(args, count, 0), &node);
	if (status != 0)
		return status;
	if (node->type == DOM_DOCUMENT) {
		status = bind_throw_dom(realm, "NotSupportedError", "The node to be adopted is a document.");
		return status;
	}
	if (dom_shadow_of(node) != NULL) {
		status = bind_throw_dom(realm, "HierarchyRequestError", "The node to be adopted is a shadow root.");
		return status;
	}

	/* Native graphs of separate heaps cannot be moved into each other. */
	if (node->document->heap != realm->heap || document->heap != realm->heap) {
		status = bind_throw_dom(realm, "NotSupportedError", "The node belongs to another window.");
		return status;
	}

	/* The node leaves its parent and joins this document, observers hearing of the removal. */
	node_root = &node->cell;
	status = vm_heap_add_root(realm->heap, &node_root);
	if (status != 0)
		return status;
	status = 0;
	if (node->type == DOM_ATTRIBUTE && ((struct dom_attr *)node)->owner != NULL) {
		/* An Attr on an element leaves it first, as the removal of any attribute is reported. */
		attr = (struct dom_attr *)node;
		status = dom_element_remove_attribute_record(attr->owner, dom_attr_record(attr));
	}
	if (status == 0 && node->type == DOM_DOCUMENT_FRAGMENT) {
		/* A template's contents stay with their template; another fragment has no parent to leave. */
		if (dom_fragment_host(node) == NULL) {
			origin = node->document;
			status = dom_adopt(document, node);
			if (status == 0)
				status = bind_mutation_adopted(origin, node);
		}
	} else if (status == 0) {
		status = bind_adopt_with_removal(realm, &document->node, node);
	}

	/* A node that joined the document is no longer of a template's contents, and its images start loading. */
	if (status == 0 && (node->type != DOM_DOCUMENT_FRAGMENT || dom_fragment_host(node) == NULL)) {
		for (walk = node; walk != NULL; walk = dom_shadow_following(walk, node))
			walk->flags &= ~(uint32_t)DOM_NODE_TEMPLATE_INERT;
		status = bind_images_adopted(node);
	}
	vm_heap_remove_root(realm->heap, &node_root);
	if (status != 0)
		return status;

	/* Succeeded: the node is reported. */
	*result = js_argument(args, count, 0);
	return 0;
}

/* Creates an element with an exact namespace, prefix and case-preserving local name. */
static int
document_create_element_ns(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct dom_element *element;
	struct vm_string *uri;
	struct vm_string *qualified;
	struct vm_cell *uri_root;
	struct vm_cell *element_root;
	vm_value given;
	int status;

	/* Receiver branding precedes argument conversion or creation side effects. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;

	/* Both namespace and qualified name are required by the IDL operation. */
	if (count < 2) {
		status = vm_throw_type_error(realm, "createElementNS requires two arguments.");
		return status;
	}

	/* Nullable namespace conversion runs before qualified-name conversion. */
	uri = NULL;
	given = args[0];
	if (given != VM_VALUE_NULL && given != VM_VALUE_UNDEFINED) {
		status = bind_to_string(realm, given, &uri);
		if (status != 0)
			return status;

		/* An empty namespace has the same identity as no namespace. */
		if (uri->length == 0)
			uri = NULL;
	}

	/* Namespaced names retain their case instead of applying HTML ASCII folding. */
	uri_root = NULL;
	if (uri != NULL)
		uri_root = &uri->cell;
	status = vm_heap_add_root(realm->heap, &uri_root);
	if (status != 0)
		return status;
	status = bind_to_atom(realm, args[1], 0, &qualified);
	if (status != 0) {
		vm_heap_remove_root(realm->heap, &uri_root);
		return status;
	}
	qualified = vm_string_fix(realm->heap, vm_value_cell(qualified));
	vm_heap_remove_root(realm->heap, &uri_root);
	if (qualified == NULL)
		return ENOMEM;

	/* The factory and this API share all validation and reserved namespace rules. */
	status = bind_create_element_ns(realm, document, uri, qualified, &element);
	if (status != 0)
		return status;
	element_root = &element->node.cell;
	status = vm_heap_add_root(document->heap, &element_root);
	if (status != 0)
		return status;

	/* Publishes the wrapper only after complete namespace validation. */
	status = bind_wrap(bind_window_of(realm), &element->node, result);
	vm_heap_remove_root(document->heap, &element_root);
	if (status != 0)
		return status;

	/* Succeeded: the owner Document's namespaced element is available. */
	return 0;
}

/* Makes an Attr on no element (createAttribute); an HTML document folds the name to lower case. */
static int
document_create_attribute(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct dom_attr *attr;
	struct vm_string *name;
	struct vm_string *value;
	struct vm_cell *name_root;
	struct vm_cell *value_root;
	struct vm_cell *attr_root;
	int lower;
	int valid;
	int status;

	/* The document and the name, which the DOM requires. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;
	if (count < 1U) {
		status = vm_throw_type_error(realm, "createAttribute requires an argument.");
		return status;
	}

	/* Only HTML documents fold their local names. */
	lower = 0;
	if (document->content == DOM_CONTENT_HTML)
		lower = 1;
	status = bind_to_atom(realm, args[0], lower, &name);
	if (status != 0)
		return status;
	name = vm_string_fix(realm->heap, vm_value_cell(name));
	if (name == NULL)
		return ENOMEM;

	/* A name the syntax cannot carry makes no attribute. */
	valid = bind_attribute_local_name_valid(name);
	if (!valid)
		return document_refuse_data(realm, "createAttribute",
		    "The localName provided ('", name, "') contains an invalid character.");

	/* The new Attr starts with the empty value. */
	name_root = &name->cell;
	status = vm_heap_add_root(document->heap, &name_root);
	if (status != 0)
		return status;
	value = vm_string_fixed_latin1(document->heap, (const unsigned char *)"", 0U);
	if (value == NULL) {
		vm_heap_remove_root(document->heap, &name_root);
		return ENOMEM;
	}
	value_root = &value->cell;
	status = vm_heap_add_root(document->heap, &value_root);
	if (status != 0) {
		vm_heap_remove_root(document->heap, &name_root);
		return status;
	}
	attr = dom_attr_create(document, DOM_NS_NONE, NULL, NULL, name, value);
	vm_heap_remove_root(document->heap, &value_root);
	vm_heap_remove_root(document->heap, &name_root);
	if (attr == NULL)
		return ENOMEM;

	/* Its object. */
	attr_root = &attr->node.cell;
	status = vm_heap_add_root(document->heap, &attr_root);
	if (status != 0)
		return status;
	status = bind_wrap(bind_window_of(realm), &attr->node, result);
	vm_heap_remove_root(document->heap, &attr_root);
	if (status != 0)
		return status;

	/* Succeeded: the Attr is made. */
	return 0;
}

/* Makes an Attr of an exact namespace, prefix and case-preserving local name (createAttributeNS). */
static int
document_create_attribute_ns(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct dom_attr *attr;
	struct vm_string *uri;
	struct vm_string *qualified;
	struct vm_string *prefix;
	struct vm_string *local;
	struct vm_string *value;
	struct vm_cell *roots[5];
	vm_value given;
	unsigned registered;
	int ns;
	int status;

	/* Receiver branding precedes argument conversion or creation side effects. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;
	if (count < 2U) {
		status = vm_throw_type_error(realm, "createAttributeNS requires two arguments.");
		return status;
	}

	/* Nullable namespace conversion runs before qualified-name conversion. */
	uri = NULL;
	given = args[0];
	if (given != VM_VALUE_NULL && given != VM_VALUE_UNDEFINED) {
		status = bind_to_string(realm, given, &uri);
		if (status != 0)
			return status;
		if (uri->length == 0)
			uri = NULL;
	}

	/* Every value the creation needs is retained until the Attr holds it. */
	roots[0] = NULL;
	if (uri != NULL)
		roots[0] = &uri->cell;
	roots[1] = NULL;
	roots[2] = NULL;
	roots[3] = NULL;
	roots[4] = NULL;
	registered = 0;
	while (registered < 5U) {
		status = vm_heap_add_root(document->heap, &roots[registered]);
		if (status != 0)
			goto cleanup;
		registered++;
	}

	/* Namespaced names retain their case instead of applying HTML ASCII folding. */
	status = bind_to_string(realm, args[1], &qualified);
	if (status != 0)
		goto cleanup;
	roots[1] = &qualified->cell;

	/* The names are checked and split. */
	status = bind_validate_and_extract(realm, uri, qualified, 1, &prefix, &local);
	if (status != 0)
		goto cleanup;
	roots[2] = NULL;
	if (prefix != NULL) {
		roots[2] = &prefix->cell;
		prefix = vm_string_fix(realm->heap, vm_value_cell(prefix));
		if (prefix == NULL) {
			status = ENOMEM;
			goto cleanup;
		}
		roots[2] = &prefix->cell;
	} else {
		prefix = NULL;
	}
	roots[3] = &local->cell;
	local = vm_string_fix(realm->heap, vm_value_cell(local));
	if (local == NULL) {
		status = ENOMEM;
		goto cleanup;
	}
	roots[3] = &local->cell;

	/* The new Attr starts with the empty value. */
	value = vm_string_fixed_latin1(document->heap, (const unsigned char *)"", 0U);
	if (value == NULL) {
		status = ENOMEM;
		goto cleanup;
	}
	roots[4] = &value->cell;
	ns = document_namespace_id(uri);
	attr = dom_attr_create(document, ns, uri, prefix, local, value);
	if (attr == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Its object. */
	roots[4] = &attr->node.cell;
	status = bind_wrap(bind_window_of(realm), &attr->node, result);

cleanup:
	/* No temporary root outlives this call. */
	while (registered != 0U) {
		registered--;
		vm_heap_remove_root(document->heap, &roots[registered]);
	}
	if (status != 0)
		return status;

	/* Succeeded: the Attr is made. */
	return 0;
}

/* Validates an element local name using the DOM name-validation branches. */
static int
document_element_name_valid(
	const struct vm_string *name)
{
	size_t index;
	uint16_t unit;
	int ascii_letter;

	/* Every element must have at least one name character. */
	if (name->length == 0)
		return 0;

	/* ASCII-letter starts use the HTML-compatible forbidden-character branch. */
	unit = vm_string_at(name, 0);
	ascii_letter = 0;
	if (unit >= 'a' && unit <= 'z') {
		ascii_letter = 1;
	} else if (unit >= 'A' && unit <= 'Z') {
		ascii_letter = 1;
	}

	/* Both cases of ASCII-letter starts use the same complete-string exclusions. */
	if (ascii_letter) {
		/* Scans the complete string, including embedded NULL rather than C terminators. */
		for (index = 0; index < name->length; index++) {
			unit = vm_string_at(name, index);
			if (unit == 0 ||
			    unit == '\t' ||
			    unit == '\n' ||
			    unit == '\f' ||
			    unit == '\r' ||
			    unit == ' ' ||
			    unit == '/' ||
			    unit == '>')
				return 0;
		}

		/* Succeeded: an ASCII-letter-start name contains no forbidden character. */
		return 1;
	}

	/* Other starts permit only colon, underscore or non-ASCII code points. */
	if (unit != ':' &&
	    unit != '_' &&
	    unit < 0x80U)
		return 0;

	/* Non-letter starts restrict subsequent ASCII characters to name characters. */
	for (index = 1; index < name->length; index++) {
		unit = vm_string_at(name, index);
		if (unit >= 0x80U)
			continue;

		/* Lowercase ASCII letters are legal after a non-letter start. */
		if (unit >= 'a' && unit <= 'z')
			continue;

		/* Namespaced APIs preserve uppercase ASCII letters as well. */
		if (unit >= 'A' && unit <= 'Z')
			continue;

		/* Digits may occur after the first character. */
		if (unit >= '0' && unit <= '9')
			continue;

		/* These punctuation characters are allowed in a name's suffix. */
		if (unit == '-' ||
		    unit == '.' ||
		    unit == ':' ||
		    unit == '_')
			continue;

		/* Every other ASCII character makes this branch's local name invalid. */
		return 0;
	}

	/* Succeeded: all characters meet the non-letter-start name rules. */
	return 1;
}

/* Validates the namespace prefix without applying local-name start restrictions. */
static int
document_prefix_valid(
	const struct vm_string *prefix)
{
	size_t index;
	uint16_t unit;

	/* A separator without any preceding prefix is invalid. */
	if (prefix->length == 0)
		return 0;

	/* These forbidden characters are checked without NULL-terminated conversion. */
	for (index = 0; index < prefix->length; index++) {
		unit = vm_string_at(prefix, index);
		if (unit == 0 ||
		    unit == '\t' ||
		    unit == '\n' ||
		    unit == '\f' ||
		    unit == '\r' ||
		    unit == ' ' ||
		    unit == '/' ||
		    unit == '>')
			return 0;
	}

	/* Succeeded: this prefix can participate in namespace extraction. */
	return 1;
}

/* Classifies known URI identities without aliasing arbitrary URIs to built-ins. */
static int
document_namespace_id(
	const struct vm_string *uri)
{
	/* Built-in namespace IDs preserve the parser's established classification. */
	static const char *const urls[] = {
		NULL,
		"http://www.w3.org/1999/xhtml",
		"http://www.w3.org/2000/svg",
		"http://www.w3.org/1998/Math/MathML",
		"http://www.w3.org/1999/xlink",
		"http://www.w3.org/XML/1998/namespace",
		"http://www.w3.org/2000/xmlns/"
	};
	unsigned index;
	int same;

	/* No namespace remains distinct from all nonempty URI strings. */
	if (uri == NULL)
		return DOM_NS_NONE;

	/* Compares exact, case-sensitive URI strings with the established built-ins. */
	for (index = DOM_NS_HTML; index <= DOM_NS_XMLNS; index++) {
		same = vm_string_equal_ascii(uri, urls[index]);
		if (same)
			return (int)index;
	}

	/* Succeeded: an arbitrary namespace keeps generic foreign-element behavior. */
	return DOM_NS_OTHER;
}

/* Makes a text node (createTextNode). */
static int
document_create_text_node(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* A text node of the document. */
	status = document_create_character_data(realm, this_value, DOM_TEXT, args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: the node is made. */
	return 0;
}

/* Makes a comment (createComment). */
static int
document_create_comment(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_argument(realm->heap, &this_value);

	/* Requires the comment data argument before creating the node. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;
	status = document_require(realm, "createComment", 1U, count);
	if (status != 0)
		return status;

	/* A comment of the document. */
	status = document_create_character_data(realm, this_value, DOM_COMMENT, args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: the node is made. */
	return 0;
}

/* Makes an empty document fragment (createDocumentFragment). */
static int
document_create_fragment(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct dom_node *fragment;
	struct vm_cell *fragment_root;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The document. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;

	/* The fragment. */
	fragment = dom_fragment_create(document);
	if (fragment == NULL)
		return ENOMEM;
	fragment_root = &fragment->cell;
	status = vm_heap_add_root(document->heap, &fragment_root);
	if (status != 0)
		return status;

	/* Its object. */
	status = bind_wrap(bind_window_of(realm), fragment, result);
	vm_heap_remove_root(document->heap, &fragment_root);
	if (status != 0)
		return status;

	/* Succeeded: the fragment is made. */
	return 0;
}

/* Makes a CDATA section of the document (createCDATASection), which an HTML document refuses. */
static int
document_create_cdata_section(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct dom_node *node;
	struct vm_string *string;
	struct wb_units units;
	size_t index;
	int status;

	/* The document and its one argument. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;
	status = document_require(realm, "createCDATASection", 1U, count);
	if (status != 0)
		return status;
	status = bind_to_string(realm, args[0], &string);
	if (status != 0)
		return status;

	/* An HTML document has no CDATA sections. */
	if (document->content == DOM_CONTENT_HTML) {
		status = bind_throw_dom(realm, "NotSupportedError",
		    "Failed to execute 'createCDATASection' on 'Document': This operation is not supported for HTML documents.");
		return status;
	}

	/* The characters, which may not hold the section's own end. */
	wb_units_init(&units);
	status = vm_string_append_units(string, &units);
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}
	for (index = 0; index + 2U < units.length; index++) {
		if (units.data[index] == ']' && units.data[index + 1U] == ']' && units.data[index + 2U] == '>') {
			wb_units_release(&units);
			status = bind_throw_dom(realm, "InvalidCharacterError",
			    "Failed to execute 'createCDATASection' on 'Document': ']]>' ends a CDATA section, so the data of one cannot hold it.");
			return status;
		}
	}

	/* The node and its object. */
	status = dom_cdata_create(document, units.data, units.length, &node);
	wb_units_release(&units);
	if (status != 0)
		return status;
	status = document_create_made(realm, document, node, result);
	if (status != 0)
		return status;

	/* Succeeded: the section is made. */
	return 0;
}

/* Makes a processing instruction of the document (createProcessingInstruction). */
static int
document_create_processing_instruction(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct dom_node *node;
	struct vm_string *target;
	struct vm_string *data;
	struct vm_cell *target_root;
	struct wb_units units;
	struct wb_units name;
	size_t index;
	int valid;
	int status;

	/* The document and both arguments. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;
	status = document_require(realm, "createProcessingInstruction", 2U, count);
	if (status != 0)
		return status;

	/* The target stays rooted while the data's conversion runs script. */
	status = bind_to_string(realm, args[0], &target);
	if (status != 0)
		return status;
	target_root = &target->cell;
	status = vm_heap_add_root(realm->heap, &target_root);
	if (status != 0)
		return status;
	wb_units_init(&name);
	wb_units_init(&units);
	status = bind_to_string(realm, args[1], &data);
	if (status != 0)
		goto cleanup;

	/* Copies of both strings' characters. */
	status = vm_string_append_units(target, &name);
	if (status != 0)
		goto cleanup;
	status = vm_string_append_units(data, &units);
	if (status != 0)
		goto cleanup;

	/* The target must be an XML name. */
	valid = xml_name_is_valid(name.data, name.length);
	if (!valid) {
		status = document_refuse_data(realm, "createProcessingInstruction", "The target provided ('", target, "') is not a valid name.");
		goto cleanup;
	}

	/* The data may not hold the instruction's own end. */
	for (index = 0; index + 1U < units.length; index++) {
		if (units.data[index] == '?' && units.data[index + 1U] == '>') {
			status = document_refuse_data(realm, "createProcessingInstruction", "The data provided ('", data, "') contains '?>'.");
			goto cleanup;
		}
	}

	/* The node and its object. */
	status = dom_pi_create(document, target, units.data, units.length, &node);
	if (status != 0)
		goto cleanup;
	status = document_create_made(realm, document, node, result);

cleanup:
	/* The copies and the root are this call's own. */
	wb_units_release(&name);
	wb_units_release(&units);
	vm_heap_remove_root(realm->heap, &target_root);

	/* Reports a refusal or a failure. */
	if (status != 0)
		return status;

	/* Succeeded: the instruction is made. */
	return 0;
}

/* Gives a new node of the document its object, the node rooted while it is made. */
static int
document_create_made(
	struct vm_realm *realm,
	struct dom_document *document,
	struct dom_node *node,
	vm_value *result)
{
	struct vm_cell *node_root;
	int status;

	/* Nothing else holds the node yet. */
	node_root = &node->cell;
	status = vm_heap_add_root(document->heap, &node_root);
	if (status != 0)
		return status;

	/* Its object. */
	status = bind_wrap(bind_window_of(realm), node, result);
	vm_heap_remove_root(document->heap, &node_root);
	if (status != 0)
		return status;

	/* Succeeded: the object is made. */
	return 0;
}

/* Throws a NamespaceError naming the interface, operation, namespace URI, and qualified name. */
static int
document_namespace_error(
	struct vm_realm *realm,
	const char *interface_name,
	const char *operation,
	const struct vm_string *uri,
	const struct vm_string *qualified)
{
	struct wb_buffer message;
	int status;

	wb_buffer_init(&message);
	status = wb_buffer_printf(&message,
	    "Failed to execute '%s' on '%s': The namespace URI provided ('",
	    operation, interface_name);
	if (status == 0 && uri != NULL)
		status = vm_string_to_utf8(uri, &message);
	if (status == 0)
		status = wb_buffer_append_string(&message,
		    "') is not valid for the qualified name provided ('");
	if (status == 0 && qualified != NULL)
		status = vm_string_to_utf8(qualified, &message);
	if (status == 0)
		status = wb_buffer_append_string(&message, "').");
	if (status == 0)
		status = bind_throw_dom(realm, "NamespaceError", wb_buffer_string(&message));
	wb_buffer_release(&message);
	return status;
}

/* Throws the TypeError of an operation of Document that was called with too few arguments. */
static int
document_require(
	struct vm_realm *realm,
	const char *operation,
	unsigned required,
	unsigned count)
{
	const char *plural;
	char message[160];
	int status;

	/* Enough arguments. */
	if (count >= required)
		return 0;

	/* One argument, or several. */
	plural = "arguments";
	if (required == 1U)
		plural = "argument";
	snprintf(message, sizeof(message), "Failed to execute '%s' on 'Document': %u %s required, but only %u present.",
		 operation, required, plural, count);
	status = vm_throw_type_error(realm, message);
	return status;
}

/* Throws an InvalidCharacterError whose message quotes the refused string between two parts. */
static int
document_refuse_data(
	struct vm_realm *realm,
	const char *operation,
	const char *before,
	const struct vm_string *text,
	const char *after)
{
	struct wb_buffer message;
	int status;

	/* The message names the operation and the text, as other browsers do. */
	wb_buffer_init(&message);
	status = wb_buffer_printf(&message, "Failed to execute '%s' on 'Document': %s", operation, before);
	if (status != 0) {
		wb_buffer_release(&message);
		return status;
	}
	status = vm_string_to_utf8(text, &message);
	if (status != 0) {
		wb_buffer_release(&message);
		return status;
	}
	status = wb_buffer_append_string(&message, after);
	if (status != 0) {
		wb_buffer_release(&message);
		return status;
	}

	/* The exception. */
	status = bind_throw_dom(realm, "InvalidCharacterError", wb_buffer_string(&message));
	wb_buffer_release(&message);
	return status;
}

/* Reports when the document was last modified, as MM/DD/YYYY hh:mm:ss in local time (lastModified). */
static int
document_last_modified(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	double time;
	int fields[6];
	char text[64];
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The document. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;

	/* The response's time, or now when it gave none. */
	if (document->last_modified_known)
		time = document->last_modified;
	else
		time = js_date_current(realm);

	/* Its local calendar fields. */
	js_date_local_fields(time, fields);
	snprintf(text, sizeof(text), "%02d/%02d/%04d %02d:%02d:%02d", fields[1], fields[2], fields[0], fields[3], fields[4], fields[5]);
	status = bind_string(realm, text, result);
	if (status != 0)
		return status;

	/* Succeeded: the text is reported. */
	return 0;
}

/* Finds the body element whose attributes the document's colors are (NULL: none, or a frameset). */
static struct dom_element *
document_color_body(
	struct dom_document *document)
{
	struct dom_element *body;
	int matches;

	/* The body element of the document. */
	body = document_body_element(document);
	if (body == NULL)
		return NULL;

	/* A frameset carries none. */
	matches = dom_element_is(&body->node, DOM_NS_HTML, DOM_TAG_BODY);
	if (!matches)
		return NULL;

	/* Succeeded: an HTML body carries them. */
	return body;
}

/* Reports a color attribute of the body, "" without the body or the attribute. */
static int
document_color_get(
	struct vm_realm *realm,
	vm_value this_value,
	const char *attribute,
	vm_value *result)
{
	struct dom_document *document;
	struct dom_element *body;
	struct vm_string *value;
	int status;

	/* The document and its body. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;
	body = document_color_body(document);

	/* The attribute, when both exist. */
	value = NULL;
	if (body != NULL)
		value = dom_attribute_ascii(body, attribute);
	if (value != NULL) {
		*result = vm_value_cell(value);
		return 0;
	}

	/* Succeeded: nothing to reflect reads as empty. */
	status = bind_string(realm, "", result);
	if (status != 0)
		return status;
	return 0;
}

/* Writes a color attribute of the body; null writes "", and a document without the body keeps nothing. */
static int
document_color_set(
	struct vm_realm *realm,
	vm_value this_value,
	const char *attribute,
	const vm_value *args,
	unsigned count)
{
	struct dom_document *document;
	struct dom_element *body;
	struct vm_string *string;
	vm_value value;
	size_t mark;
	int status;

	/* The document. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);

	/* The text is converted before the body is looked for, as the script may change the tree meanwhile. */
	value = js_argument(args, count, 0);
	if (value == VM_VALUE_NULL) {
		status = bind_string(realm, "", &value);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}
	status = bind_to_string(realm, value, &string);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The body's attribute. */
	body = document_color_body(document);
	if (body == NULL)
		return vm_pin_return(realm->heap, mark, 0);
	status = bind_reflection_write(realm, body, attribute, vm_value_cell(string));
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the attribute is written. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Reports the body's bgcolor attribute (bgColor). */
static int
document_bg_color_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The body's attribute. */
	status = document_color_get(realm, this_value, "bgcolor", result);
	if (status != 0)
		return status;

	/* Succeeded: the color is reported. */
	return 0;
}

/* Writes the body's bgcolor attribute (bgColor). */
static int
document_bg_color_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The body's attribute. */
	status = document_color_set(realm, this_value, "bgcolor", args, count);
	if (status != 0)
		return status;

	/* Succeeded: the setter reports nothing. */
	*result = VM_VALUE_UNDEFINED;
	return 0;
}

/* Reports the body's text attribute (fgColor). */
static int
document_fg_color_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The body's attribute. */
	status = document_color_get(realm, this_value, "text", result);
	if (status != 0)
		return status;

	/* Succeeded: the color is reported. */
	return 0;
}

/* Writes the body's text attribute (fgColor). */
static int
document_fg_color_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The body's attribute. */
	status = document_color_set(realm, this_value, "text", args, count);
	if (status != 0)
		return status;

	/* Succeeded: the setter reports nothing. */
	*result = VM_VALUE_UNDEFINED;
	return 0;
}

/* Reports the body's link attribute (linkColor). */
static int
document_link_color_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The body's attribute. */
	status = document_color_get(realm, this_value, "link", result);
	if (status != 0)
		return status;

	/* Succeeded: the color is reported. */
	return 0;
}

/* Writes the body's link attribute (linkColor). */
static int
document_link_color_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The body's attribute. */
	status = document_color_set(realm, this_value, "link", args, count);
	if (status != 0)
		return status;

	/* Succeeded: the setter reports nothing. */
	*result = VM_VALUE_UNDEFINED;
	return 0;
}

/* Reports the body's vlink attribute (vlinkColor). */
static int
document_vlink_color_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The body's attribute. */
	status = document_color_get(realm, this_value, "vlink", result);
	if (status != 0)
		return status;

	/* Succeeded: the color is reported. */
	return 0;
}

/* Writes the body's vlink attribute (vlinkColor). */
static int
document_vlink_color_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The body's attribute. */
	status = document_color_set(realm, this_value, "vlink", args, count);
	if (status != 0)
		return status;

	/* Succeeded: the setter reports nothing. */
	*result = VM_VALUE_UNDEFINED;
	return 0;
}

/* Reports the body's alink attribute (alinkColor). */
static int
document_alink_color_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The body's attribute. */
	status = document_color_get(realm, this_value, "alink", result);
	if (status != 0)
		return status;

	/* Succeeded: the color is reported. */
	return 0;
}

/* Writes the body's alink attribute (alinkColor). */
static int
document_alink_color_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The body's attribute. */
	status = document_color_set(realm, this_value, "alink", args, count);
	if (status != 0)
		return status;

	/* Succeeded: the setter reports nothing. */
	*result = VM_VALUE_UNDEFINED;
	return 0;
}

/* Does nothing, as the standard says of clear, captureEvents and releaseEvents. */
static int
document_obsolete_nothing(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The receiver must still be a document. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;

	/* Succeeded: nothing changes. */
	*result = VM_VALUE_UNDEFINED;
	return 0;
}

/* Makes a text node or a comment of the document with a string's characters. */
static int
document_create_character_data(
	struct vm_realm *realm,
	vm_value this_value,
	int type,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_document *document;
	struct dom_node *node;
	struct vm_string *string;
	struct vm_cell *node_root;
	struct wb_units units;
	int status;

	/* The document and the characters. */
	status = document_this(realm, this_value, &document);
	if (status != 0)
		return status;
	status = bind_to_string(realm, js_argument(args, count, 0), &string);
	if (status != 0)
		return status;
	wb_units_init(&units);
	status = vm_string_append_units(string, &units);
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}

	/* The node. */
	if (type == DOM_TEXT) {
		node = dom_text_create(document, units.data, units.length);
	} else {
		node = dom_comment_create(document, units.data, units.length);
	}

	/* The characters are in the node now. */
	wb_units_release(&units);
	if (node == NULL)
		return ENOMEM;
	node_root = &node->cell;
	status = vm_heap_add_root(document->heap, &node_root);
	if (status != 0)
		return status;

	/* Its object. */
	status = bind_wrap(bind_window_of(realm), node, result);
	vm_heap_remove_root(document->heap, &node_root);
	if (status != 0)
		return status;

	/* Succeeded: the node is made. */
	return 0;
}
