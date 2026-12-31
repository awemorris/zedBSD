/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The HTML serialization of nodes: the HTML Standard's "serializing HTML
 * fragments", which innerHTML and outerHTML report.
 *
 * An element is written as its tag with its attributes (a value escaped
 * with &amp;, &nbsp;, &quot;, &lt; and &gt;), its children and its end tag;
 * a void element has no end tag, and a template's children are its
 * contents'.  A text node is written escaped (&amp;, &nbsp;, &lt;, &gt;),
 * except inside the elements whose content is raw text (style, script,
 * xmp, iframe, noembed, noframes, plaintext, and noscript when scripting
 * is enabled).  A comment is <!--data-->, a DOCTYPE <!DOCTYPE name>.
 *
 * getHTML() writes a shadow host's tree it asks for as a declarative shadow
 * root, a template before the host's own children.
 *
 * A tree is walked through its parent and sibling links alone, so that its
 * depth costs no stack.
 */

#include "dom/dom.h"

#include <errno.h>
#include <string.h>

/* The no-break space, which is written as &nbsp;. */
#define SERIALIZE_NBSP 0x00a0U

static int serialize_children(const struct dom_node *node, int scripting, const struct dom_serialize_shadows *shadows, struct wb_units *out);
static int serialize_tree(const struct dom_node *root, int scripting, const struct dom_serialize_shadows *shadows, struct wb_units *out);
static const struct dom_shadow_root *serialize_shadow_of(const struct dom_node *node, const struct dom_serialize_shadows *shadows);
static int serialize_shadow_start(const struct dom_shadow_root *shadow, struct wb_units *out);
static int serialize_registry_plain(const struct dom_shadow_root *shadow);
static const struct dom_node *serialize_first_child(const struct dom_node *node);
static const struct dom_node *serialize_parent(const struct dom_node *node, const struct dom_node *root);
static int serialize_start(const struct dom_node *node, int scripting, struct wb_units *out);
static int serialize_start_tag(const struct dom_element *element, struct wb_units *out);
static int serialize_end(const struct dom_node *node, struct wb_units *out);
static int serialize_tag_name(const struct dom_element *element, struct wb_units *out);
static int serialize_attribute_name(const struct dom_attribute *attribute, struct wb_units *out);
static int serialize_attribute(const struct dom_attribute *attribute, struct wb_units *out);
static int serialize_escaped(const struct vm_string *string, int attribute, struct wb_units *out);
static int serialize_units(const uint16_t *units, size_t length, int attribute, struct wb_units *out);
static int serialize_ascii(const char *ascii, struct wb_units *out);
static int serialize_string(const struct vm_string *string, struct wb_units *out);
static int serialize_is_lowercase(const struct vm_string *name);
static int serialize_is_raw_text(const struct dom_node *parent, int scripting);

/*
 * Writes a node's children as HTML for innerHTML.
 * Scripting says whether noscript's content is raw text.
 */
int
dom_serialize_children(
	const struct dom_node *node,
	int scripting,
	struct wb_units *out)
{
	/* No shadow tree is written. */
	return dom_serialize_html(node, scripting, NULL, out);
}

/*
 * Writes a node's children as HTML, after its shadow tree and with those of its
 * descendants that shadows asks for (getHTML), none when shadows is NULL.
 * https://html.spec.whatwg.org/multipage/parsing.html#html-fragment-serialisation-algorithm
 */
int
dom_serialize_html(
	const struct dom_node *node,
	int scripting,
	const struct dom_serialize_shadows *shadows,
	struct wb_units *out)
{
	const struct dom_shadow_root *shadow;
	int error;

	/* A void HTML element serializes no children in HTML fragments. */
	if (node->type == DOM_ELEMENT && dom_element_is_void((const struct dom_element *)node))
		return 0;

	/* The node's own shadow tree comes first. */
	shadow = serialize_shadow_of(node, shadows);
	if (shadow != NULL) {
		error = serialize_shadow_start(shadow, out);
		if (error != 0)
			return error;
		error = serialize_children(&shadow->node, scripting, shadows, out);
		if (error != 0)
			return error;
		error = serialize_ascii("</template>", out);
		if (error != 0)
			return error;
	}

	/* A template's children are its contents'. */
	if (node->type == DOM_ELEMENT && ((const struct dom_element *)node)->content != NULL) {
		error = serialize_children(((const struct dom_element *)node)->content, scripting, shadows, out);
		if (error != 0)
			return error;

		/* Succeeded: the template contents are written. */
		return 0;
	}

	/* Each child. */
	error = serialize_children(node, scripting, shadows, out);
	if (error != 0)
		return error;

	/* Succeeded: the children are written. */
	return 0;
}

/*
 * Writes a node and its descendants as HTML for outerHTML.
 * Treats the node as the only child of a fragment.
 */
int
dom_serialize_node(
	const struct dom_node *node,
	int scripting,
	struct wb_units *out)
{
	int error;

	/* The node with its descendants. */
	error = serialize_tree(node, scripting, NULL, out);
	if (error != 0)
		return error;

	/* Succeeded: the node is written. */
	return 0;
}

/*
 * Tells whether an element is one of HTML's void elements, which have no end tag.
 */
int
dom_element_is_void(
	const struct dom_element *element)
{
	int lowercase;

	/* Only lowercase HTML elements are void; serialization compares local names case-sensitively. */
	if (element->ns != DOM_NS_HTML)
		return 0;
	lowercase = serialize_is_lowercase(element->local_name);
	if (!lowercase)
		return 0;

	/* Chooses by the tag. */
	switch (element->tag) {
	case DOM_TAG_AREA:
	case DOM_TAG_BASE:
	case DOM_TAG_BASEFONT:
	case DOM_TAG_BGSOUND:
	case DOM_TAG_BR:
	case DOM_TAG_COL:
	case DOM_TAG_EMBED:
	case DOM_TAG_FRAME:
	case DOM_TAG_HR:
	case DOM_TAG_IMG:
	case DOM_TAG_INPUT:
	case DOM_TAG_KEYGEN:
	case DOM_TAG_LINK:
	case DOM_TAG_META:
	case DOM_TAG_PARAM:
	case DOM_TAG_SOURCE:
	case DOM_TAG_TRACK:
	case DOM_TAG_WBR:
		return 1;
	default:
		break;
	}

	/* Any other element has an end tag. */
	return 0;
}

/* Writes each child of a node. */
static int
serialize_children(
	const struct dom_node *node,
	int scripting,
	const struct dom_serialize_shadows *shadows,
	struct wb_units *out)
{
	const struct dom_node *child;
	int error;

	/* In order. */
	for (child = node->first_child; child != NULL; child = child->next) {
		error = serialize_tree(child, scripting, shadows, out);
		if (error != 0)
			return error;
	}

	/* Succeeded: every child is written. */
	return 0;
}

/*
 * Writes a node and its descendants in document order, walking the tree
 * through its links, which no script changes while it is written.
 */
static int
serialize_tree(
	const struct dom_node *root,
	int scripting,
	const struct dom_serialize_shadows *shadows,
	struct wb_units *out)
{
	const struct dom_shadow_root *shadow;
	const struct dom_node *node;
	const struct dom_node *child;
	int error;

	/* Each node from the root on, until the root is ended. */
	node = root;
	while (node != NULL) {
		/* Writes the markup that precedes the node's children. */
		error = serialize_start(node, scripting, out);
		if (error != 0)
			return error;

		/* A host's shadow tree asked for is written before its children. */
		shadow = serialize_shadow_of(node, shadows);
		if (shadow != NULL) {
			error = serialize_shadow_start(shadow, out);
			if (error != 0)
				return error;
			if (shadow->node.first_child != NULL) {
				node = shadow->node.first_child;
				continue;
			}
			error = serialize_ascii("</template>", out);
			if (error != 0)
				return error;
		}

		/* Goes down when there is a child to write. */
		child = serialize_first_child(node);
		if (child != NULL) {
			node = child;
			continue;
		}

		/* Ends the node and each ancestor it ends, then moves to the next sibling. */
		for (;;) {
			error = serialize_end(node, out);
			if (error != 0)
				return error;

			/* The walk ends with its root, whatever follows the root. */
			if (node == root) {
				node = NULL;
				break;
			}

			/* A sibling is written next, inside the same parent. */
			if (node->next != NULL) {
				node = node->next;
				break;
			}

			/* The last of a shadow tree ends the template, and the host's own children follow. */
			shadow = dom_shadow_of(node->parent);
			if (shadow != NULL) {
				error = serialize_ascii("</template>", out);
				if (error != 0)
					return error;
				node = &shadow->host->node;
				child = serialize_first_child(node);
				if (child != NULL) {
					node = child;
					break;
				}
				continue;
			}

			/* The last child ends its parent too. */
			node = serialize_parent(node, root);
		}
	}

	/* Succeeded: the root and its descendants are written. */
	return 0;
}

/* The shadow tree of a node that shadows asks to have written, or NULL. */
static const struct dom_shadow_root *
serialize_shadow_of(
	const struct dom_node *node,
	const struct dom_serialize_shadows *shadows)
{
	const struct dom_element *element;
	const struct dom_shadow_root *shadow;
	size_t index;

	if (shadows == NULL || node->type != DOM_ELEMENT)
		return NULL;
	element = (const struct dom_element *)node;
	shadow = dom_shadow_of(element->shadow_root);
	if (shadow == NULL)
		return NULL;
	if (shadows->serializable && shadow->serializable)
		return shadow;
	for (index = 0; index < shadows->root_count; index++) {
		if (shadows->roots[index] == &shadow->node)
			return shadow;
	}
	return NULL;
}

/* Writes the start tag of the template a shadow tree is written as, with the attributes that make it again. */
static int
serialize_shadow_start(
	const struct dom_shadow_root *shadow,
	struct wb_units *out)
{
	int error;
	int plain;

	error = serialize_ascii(shadow->closed ? "<template shadowrootmode=\"closed\"" : "<template shadowrootmode=\"open\"", out);
	if (error == 0 && shadow->delegates_focus)
		error = serialize_ascii(" shadowrootdelegatesfocus=\"\"", out);
	if (error == 0 && shadow->serializable)
		error = serialize_ascii(" shadowrootserializable=\"\"", out);
	if (error == 0 && shadow->clonable)
		error = serialize_ascii(" shadowrootclonable=\"\"", out);
	if (error == 0 && shadow->slot_manual)
		error = serialize_ascii(" shadowrootslotassignment=\"manual\"", out);

	/* A registry that a document read again would not give the root is named, last. */
	if (error == 0) {
		plain = serialize_registry_plain(shadow);
		if (!plain)
			error = serialize_ascii(" shadowrootcustomelementregistry=\"\"", out);
	}
	if (error == 0)
		error = serialize_ascii(">", out);
	return error;
}

/*
 * Whether a shadow root's custom element registry is the one the document
 * read again would give it: its document's and its own are both the null one,
 * or both the window's global one.
 */
static int
serialize_registry_plain(
	const struct dom_shadow_root *shadow)
{
	const struct dom_document *document;
	const struct vm_object *global;
	const struct vm_object *of_document;
	const struct vm_object *own;

	/* The two registries, and the global one of the document's window when it has one. */
	document = shadow->node.document;
	of_document = dom_registry_of(&document->node);
	own = dom_registry_of(&shadow->node);
	global = NULL;
	if (document->registry_global)
		global = document->registry;

	/* Both null, or both global. */
	if (of_document == NULL && own == NULL)
		return 1;
	return global != NULL && of_document == global && own == global;
}

/*
 * Reports the first node written inside a node: a template's first content,
 * else the first child, and none for a void element.
 */
static const struct dom_node *
serialize_first_child(
	const struct dom_node *node)
{
	const struct dom_element *element;
	int is_void;

	/* Only an element is void or has contents. */
	if (node->type != DOM_ELEMENT)
		return node->first_child;

	/* A void element ends with its start tag, children or not. */
	element = (const struct dom_element *)node;
	is_void = dom_element_is_void(element);
	if (is_void)
		return NULL;

	/* A template's children are its contents'. */
	if (element->content != NULL)
		return element->content->first_child;

	/* Any other element is written with its own children. */
	return node->first_child;
}

/*
 * Reports the node that a walk returns to after a node's last sibling: the
 * parent, or the template of the contents the node is in.
 */
static const struct dom_node *
serialize_parent(
	const struct dom_node *node,
	const struct dom_node *root)
{
	const struct dom_node *parent;
	const struct dom_element *host;

	/* A walk that began at a fragment ends there, not at its host. */
	parent = node->parent;
	if (parent == root)
		return parent;

	/* Contents the walk went into from their template lead back to it. */
	host = dom_fragment_host(parent);
	if (host != NULL)
		return &host->node;

	/* Any other parent is a node of the tree. */
	return parent;
}

/* Writes what one node of any kind has before its children. */
static int
serialize_start(
	const struct dom_node *node,
	int scripting,
	struct wb_units *out)
{
	const struct dom_character_data *data;
	const struct dom_doctype *doctype;
	int raw;
	int error;

	/* Chooses by the node's kind. */
	switch (node->type) {
	case DOM_ELEMENT:
		error = serialize_start_tag((const struct dom_element *)node, out);
		if (error != 0)
			return error;

		/* Succeeded: the start tag is written. */
		return 0;
	case DOM_TEXT:
	case DOM_CDATA_SECTION:
		/* Text, raw inside the raw text elements and escaped anywhere else. */
		data = (const struct dom_character_data *)node;
		raw = 0;
		if (node->parent != NULL)
			raw = serialize_is_raw_text(node->parent, scripting);

		/* Written by the parent's kind. */
		if (raw) {
			error = wb_units_append(out, data->data.data, data->data.length);
		} else {
			error = serialize_units(data->data.data, data->data.length, 0, out);
		}

		/* Rejects a failed raw or escaped append. */
		if (error != 0)
			return error;

		/* Succeeded: the text is written in its parent context. */
		return 0;
	case DOM_PROCESSING_INSTRUCTION:
		/* Retains the actual PI target and uninterpreted data. */
		data = (const struct dom_character_data *)node;

		/* Opens the instruction. */
		error = serialize_ascii("<?", out);
		if (error != 0)
			return error;

		/* Writes the target without escaping it. */
		error = serialize_string(data->target, out);
		if (error != 0)
			return error;

		/* Separates the target from its data. */
		error = serialize_ascii(" ", out);
		if (error != 0)
			return error;

		/* Copies the uninterpreted data. */
		error = wb_units_append(out, data->data.data, data->data.length);
		if (error != 0)
			return error;

		/* Closes the instruction. */
		error = serialize_ascii("?>", out);
		if (error != 0)
			return error;

		/* Succeeded: the instruction is written without descendants. */
		return 0;
	case DOM_COMMENT:
		/* Selects the comment's unescaped data. */
		data = (const struct dom_character_data *)node;

		/* Opens the comment. */
		error = serialize_ascii("<!--", out);
		if (error != 0)
			return error;

		/* Copies the data verbatim. */
		error = wb_units_append(out, data->data.data, data->data.length);
		if (error != 0)
			return error;

		/* Closes the comment. */
		error = serialize_ascii("-->", out);
		if (error != 0)
			return error;

		/* Succeeded: the comment is written. */
		return 0;
	case DOM_DOCUMENT_TYPE:
		/* Selects the DOCTYPE's name. */
		doctype = (const struct dom_doctype *)node;

		/* Opens the declaration. */
		error = serialize_ascii("<!DOCTYPE ", out);
		if (error != 0)
			return error;

		/* Copies the name without a namespace prefix. */
		error = serialize_string(doctype->name, out);
		if (error != 0)
			return error;

		/* Closes the declaration. */
		error = serialize_ascii(">", out);
		if (error != 0)
			return error;

		/* Succeeded: the DOCTYPE is written. */
		return 0;
	case DOM_ATTRIBUTE:
		/* An Attr is no node of a tree: it has no markup of its own to write. */
		return EINVAL;
	default:
		break;
	}

	/* Succeeded: a document or a fragment is only its children and has no markup of its own. */
	return 0;
}

/* Writes an element's start tag with its attributes. */
static int
serialize_start_tag(
	const struct dom_element *element,
	struct wb_units *out)
{
	size_t index;
	int error;

	/* Opens the start tag. */
	error = serialize_ascii("<", out);
	if (error != 0)
		return error;

	/* Writes the element name in the current namespace. */
	error = serialize_tag_name(element, out);
	if (error != 0)
		return error;

	/* Each attribute. */
	for (index = 0; index < element->attribute_count; index++) {
		error = serialize_attribute(&element->attributes[index], out);
		if (error != 0)
			return error;
	}

	/* The start tag ends. */
	error = serialize_ascii(">", out);
	if (error != 0)
		return error;

	/* Succeeded: the start tag is written. */
	return 0;
}

/* Writes what one node has after its children: the end tag of an element that is not void. */
static int
serialize_end(
	const struct dom_node *node,
	struct wb_units *out)
{
	const struct dom_element *element;
	int is_void;
	int error;

	/* Only an element has an end tag. */
	if (node->type != DOM_ELEMENT)
		return 0;

	/* A void element ended with its start tag. */
	element = (const struct dom_element *)node;
	is_void = dom_element_is_void(element);
	if (is_void)
		return 0;

	/* Opens the end tag. */
	error = serialize_ascii("</", out);
	if (error != 0)
		return error;

	/* Writes the element name in the current namespace. */
	error = serialize_tag_name(element, out);
	if (error != 0)
		return error;

	/* Closes the end tag. */
	error = serialize_ascii(">", out);
	if (error != 0)
		return error;

	/* Succeeded: the element is ended. */
	return 0;
}

/*
 * Writes an element's name in a tag: its local name, after its prefix
 * for an element of a namespace other than HTML's, SVG's and MathML's.
 */
static int
serialize_tag_name(
	const struct dom_element *element,
	struct wb_units *out)
{
	int prefixed;
	int error;

	/* Only an element of another namespace keeps its prefix. */
	prefixed = 0;
	if (element->prefix != NULL &&
	    element->ns != DOM_NS_HTML &&
	    element->ns != DOM_NS_SVG &&
	    element->ns != DOM_NS_MATHML)
		prefixed = 1;

	/* The prefix and its colon. */
	if (prefixed) {
		error = serialize_string(element->prefix, out);
		if (error != 0)
			return error;

		/* Separates the prefix from the local name. */
		error = serialize_ascii(":", out);
		if (error != 0)
			return error;
	}

	/* Writes the local name after any namespace prefix. */
	error = serialize_string(element->local_name, out);
	if (error != 0)
		return error;

	/* Succeeded: the requested units are written. */
	return 0;
}

/* Writes one attribute: a space, its serialized name, and its escaped value in double quotes. */
static int
serialize_attribute(
	const struct dom_attribute *attribute,
	struct wb_units *out)
{
	int error;

	/* Separates this attribute from the preceding tag content. */
	error = serialize_ascii(" ", out);
	if (error != 0)
		return error;

	/* Writes the namespace-qualified attribute name. */
	error = serialize_attribute_name(attribute, out);
	if (error != 0)
		return error;

	/* The value in double quotes. */
	error = serialize_ascii("=\"", out);
	if (error != 0)
		return error;

	/* Escapes the value in attribute context. */
	error = serialize_escaped(attribute->value, 1, out);
	if (error != 0)
		return error;

	/* Closes the quoted value. */
	error = serialize_ascii("\"", out);
	if (error != 0)
		return error;

	/* Succeeded: the attribute is written. */
	return 0;
}

/*
 * Writes an attribute's serialized name: its local name, after xml:,
 * xlink: or xmlns: for those namespaces (not for xmlns itself), or after
 * its own prefix for another namespace.
 */
static int
serialize_attribute_name(
	const struct dom_attribute *attribute,
	struct wb_units *out)
{
	int xmlns;
	int error;

	/* Whether the name is xmlns itself, which takes no prefix. */
	xmlns = vm_string_equal_ascii(attribute->name, "xmlns");

	/* The prefix by the namespace. */
	error = 0;
	if (attribute->ns == DOM_NS_XML) {
		error = serialize_ascii("xml:", out);
		if (error != 0)
			return error;
	} else if (attribute->ns == DOM_NS_XLINK) {
		error = serialize_ascii("xlink:", out);
		if (error != 0)
			return error;
	} else if (attribute->ns == DOM_NS_XMLNS && !xmlns) {
		error = serialize_ascii("xmlns:", out);
		if (error != 0)
			return error;
	} else if (attribute->ns != DOM_NS_NONE &&
		   attribute->ns != DOM_NS_XMLNS &&
		   attribute->prefix != NULL) {
		/* Another namespace's own prefix and its colon. */
		error = serialize_string(attribute->prefix, out);
		if (error != 0)
			return error;

		/* Separates the explicit prefix from the local name. */
		error = serialize_ascii(":", out);
		if (error != 0)
			return error;
	}

	/* Writes the local name after any namespace prefix. */
	error = serialize_string(attribute->name, out);
	if (error != 0)
		return error;

	/* Succeeded: the requested units are written. */
	return 0;
}

/* Writes a string escaped for text or for an attribute's value. */
static int
serialize_escaped(
	const struct vm_string *string,
	int attribute,
	struct wb_units *out)
{
	struct wb_units units;
	int error;

	/* The string's units. */
	wb_units_init(&units);
	error = vm_string_append_units(string, &units);
	if (error != 0) {
		wb_units_release(&units);
		return error;
	}

	/* Escapes the temporary units while preserving any partial output. */
	error = serialize_units(units.data, units.length, attribute, out);
	if (error != 0) {
		wb_units_release(&units);
		return error;
	}

	/* Releases the temporary representation after a successful copy. */
	wb_units_release(&units);

	/* Succeeded: the string is written. */
	return 0;
}

/*
 * Writes units escaped: & as &amp;, the no-break space as &nbsp;, < as
 * &lt; and > as &gt;, and in an attribute's value " as &quot;.
 */
static int
serialize_units(
	const uint16_t *units,
	size_t length,
	int attribute,
	struct wb_units *out)
{
	size_t index;
	size_t start;
	const char *entity;
	int error;

	/* Each run of characters that need nothing, then the entity of the one that ends it. */
	start = 0;
	for (index = 0; index < length; index++) {
		entity = NULL;
		if (units[index] == '&') {
			entity = "&amp;";
		} else if (units[index] == SERIALIZE_NBSP) {
			entity = "&nbsp;";
		} else if (units[index] == '<') {
			entity = "&lt;";
		} else if (units[index] == '>') {
			entity = "&gt;";
		} else if (units[index] == '"' && attribute) {
			entity = "&quot;";
		}

		/* A character that needs nothing continues the run. */
		if (entity == NULL)
			continue;

		/* The run before it, and the entity. */
		error = wb_units_append(out, units + start, index - start);
		if (error != 0)
			return error;

		/* Substitutes the entity for the character ending the run. */
		error = serialize_ascii(entity, out);
		if (error != 0)
			return error;

		/* Starts the next unchanged run after the escaped character. */
		start = index + 1U;
	}

	/* Appends the final unchanged run, when there is one (an empty text may have no array). */
	if (start < length) {
		error = wb_units_append(out, units + start, length - start);
		if (error != 0)
			return error;
	}

	/* Succeeded: the requested units are written. */
	return 0;
}

/* Appends ASCII characters. */
static int
serialize_ascii(
	const char *ascii,
	struct wb_units *out)
{
	uint16_t unit;
	size_t index;
	int error;

	/* Each character. */
	for (index = 0; ascii[index] != '\0'; index++) {
		unit = (uint16_t)(unsigned char)ascii[index];
		error = wb_units_append(out, &unit, 1);
		if (error != 0)
			return error;
	}

	/* Succeeded: the characters are appended. */
	return 0;
}

/* Appends a string's characters as they are. */
static int
serialize_string(
	const struct vm_string *string,
	struct wb_units *out)
{
	int error;

	/* The string's units. */
	error = vm_string_append_units(string, out);
	if (error != 0)
		return error;

	/* Succeeded: the string is appended. */
	return 0;
}

/* Tells whether a local name contains no ASCII uppercase letters. */
static int
serialize_is_lowercase(
	const struct vm_string *name)
{
	size_t index;
	uint16_t unit;

	/* Rejects a missing name or any ASCII uppercase letter. */
	if (name == NULL)
		return 0;
	for (index = 0U; index < name->length; index++) {
		unit = vm_string_at(name, index);
		if (unit >= 'A' && unit <= 'Z')
			return 0;
	}

	/* Reports that the name has no uppercase ASCII letters. */
	return 1;
}

/* Tells whether a node's text children are written raw (the node is an element whose content is raw text). */
static int
serialize_is_raw_text(
	const struct dom_node *parent,
	int scripting)
{
	const struct dom_element *element;
	int lowercase;

	/* Only HTML elements have raw text. */
	if (parent->type != DOM_ELEMENT)
		return 0;

	/* Checks the element namespace and exact lowercase local name before choosing raw-text rules. */
	element = (const struct dom_element *)parent;
	if (element->ns != DOM_NS_HTML)
		return 0;
	lowercase = serialize_is_lowercase(element->local_name);
	if (!lowercase)
		return 0;

	/* Chooses by the tag. */
	switch (element->tag) {
	case DOM_TAG_STYLE:
	case DOM_TAG_SCRIPT:
	case DOM_TAG_XMP:
	case DOM_TAG_IFRAME:
	case DOM_TAG_NOEMBED:
	case DOM_TAG_NOFRAMES:
	case DOM_TAG_PLAINTEXT:
		return 1;
	case DOM_TAG_NOSCRIPT:
		return scripting;
	default:
		break;
	}

	/* Any other element's text is escaped. */
	return 0;
}
