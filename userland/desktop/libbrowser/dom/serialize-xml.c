/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The XML serialization of nodes: the W3C DOM Parsing "XML serialization",
 * which XMLSerializer reports and which innerHTML and outerHTML report in an
 * XML document.  It follows what Chromium writes where that differs from the
 * specification: a prefix bound again inside is not used for the outer
 * namespace, and a declaration an element already has is written again.
 *
 * An element is written with the prefix its namespace has in scope, or with
 * the declarations it needs.  Nothing is checked: a comment, a CDATA section
 * or a processing instruction is written as it is.
 *
 * A tree is walked through its parent and sibling links, and what an end tag
 * needs waits in a list of the open elements, so that the depth of the tree
 * costs no stack.
 */

#include "dom/dom.h"

#include <stdio.h>
#include <string.h>

/* The most characters of a prefix the serializer makes ("ns" and a number) or fixes ("xml"). */
#define XML_PREFIX_MADE 16

/*
 * A namespace: the class of a built-in one, or the class of any other with
 * its exact URI, which is read only for that class.
 */
struct xml_space {
	int ns;
	const struct vm_string *uri;
};

/*
 * The prefix a name is written with: one a node or a declaration gave, or
 * one the serializer made or fixed.  With neither there is no prefix.
 */
struct xml_prefix {
	const struct vm_string *string;
	char made[XML_PREFIX_MADE];
};

/* One declaration of a prefix in scope. */
struct xml_binding {
	struct xml_prefix prefix;
	struct xml_space space;
};

/* The default namespace an element declares by its own xmlns attribute, if it does. */
struct xml_default {
	int present;
	struct xml_space space;
};

/*
 * One element whose end tag is still to be written, kept while its
 * descendants are: the prefix its start tag took, the default namespace its
 * children inherit and the number of declarations in scope outside it.
 */
struct xml_open {
	struct xml_prefix prefix;
	struct xml_space inherited;
	size_t mark;
};

/*
 * The state of one serialization: where it writes, the prefix declarations
 * in scope (innermost last), the open elements (innermost last) and the
 * number of the next made prefix, which only grows over the whole tree.
 */
struct xml_writer {
	struct wb_units *out;
	struct wb_vector bindings;
	struct wb_vector open;
	unsigned next_prefix;
};

static int xml_node(struct xml_writer *writer, const struct dom_node *node, const struct xml_space *inherited);
static int xml_children(struct xml_writer *writer, const struct dom_node *node, const struct xml_space *inherited);
static int xml_tree(struct xml_writer *writer, const struct dom_node *root, const struct xml_space *inherited);
static const struct dom_node *xml_parent(const struct dom_node *node, const struct dom_node *root);
static const struct dom_node *xml_content(const struct dom_node *node);
static int xml_element(struct xml_writer *writer, const struct dom_element *element, const struct xml_space *inherited);
static int xml_end(struct xml_writer *writer, const struct dom_element *element);
static int xml_start_tag(struct xml_writer *writer, const struct dom_element *element, const struct xml_space *space, const struct xml_space *inherited, const struct xml_default *declared, struct xml_prefix *prefix, struct xml_space *child, int *drop_default);
static int xml_declarations(struct xml_writer *writer, const struct dom_element *element, struct xml_default *declared);
static int xml_element_declares(const struct dom_element *element, const struct vm_string *prefix);
static int xml_plain_declares(const struct vm_string *name, const struct vm_string *prefix);
static int xml_attributes(struct xml_writer *writer, const struct dom_element *element, int drop_default);
static int xml_attribute(struct xml_writer *writer, const struct dom_attribute *attribute, int drop_default);
static int xml_attribute_prefix(struct xml_writer *writer, const struct dom_attribute *attribute, const struct xml_space *space, struct xml_prefix *prefix);
static int xml_doctype(struct xml_writer *writer, const struct dom_doctype *doctype);
static void xml_element_space(const struct dom_element *element, struct xml_space *space);
static void xml_attribute_space(const struct dom_attribute *attribute, struct xml_space *space);
static void xml_value_space(const struct vm_string *value, struct xml_space *space);
static int xml_space_equal(const struct xml_space *left, const struct xml_space *right);
static int xml_prefix_for(struct xml_writer *writer, const struct xml_space *space, const struct vm_string *preferred, struct xml_prefix *prefix);
static int xml_prefix_declared(struct xml_writer *writer, const struct xml_prefix *prefix);
static int xml_prefix_equal(const struct xml_prefix *left, const struct xml_prefix *right);
static int xml_prefix_present(const struct xml_prefix *prefix);
static void xml_prefix_string(struct xml_prefix *prefix, const struct vm_string *string);
static void xml_prefix_make(struct xml_writer *writer, struct xml_prefix *prefix);
static int xml_push(struct xml_writer *writer, const struct xml_prefix *prefix, const struct xml_space *space);
static int xml_declaration(struct xml_writer *writer, const struct xml_prefix *prefix, const struct xml_space *space);
static int xml_name(struct xml_writer *writer, const struct xml_prefix *prefix, const struct vm_string *local);
static int xml_value(struct xml_writer *writer, const struct vm_string *value);
static int xml_escaped(struct xml_writer *writer, const uint16_t *units, size_t length, int attribute);
static int xml_ascii(struct xml_writer *writer, const char *ascii);
static int xml_string(struct xml_writer *writer, const struct vm_string *string);

/*
 * Writes a node as XML, or with self 0 only its children (a template's are
 * its contents').
 *
 * Returns 0 or ENOMEM.
 */
int
dom_serialize_xml(
	const struct dom_node *node,
	int self,
	struct wb_units *out)
{
	struct xml_writer writer;
	struct xml_space inherited;
	int error;

	/* No default namespace and no prefix are in scope at the start. */
	writer.out = out;
	writer.next_prefix = 1U;
	wb_vector_init(&writer.bindings, sizeof(struct xml_binding));
	wb_vector_init(&writer.open, sizeof(struct xml_open));
	inherited.ns = DOM_NS_NONE;
	inherited.uri = NULL;

	/* The node with its descendants, or its children alone. */
	if (self) {
		error = xml_tree(&writer, node, &inherited);
	} else {
		error = xml_children(&writer, xml_content(node), &inherited);
	}

	/* The declarations and the open elements are dropped whether the writing failed or not. */
	wb_vector_release(&writer.bindings);
	wb_vector_release(&writer.open);
	if (error != 0)
		return error;

	/* Succeeded: the markup is written. */
	return 0;
}

/* Writes what one node of any kind has before its children. */
static int
xml_node(
	struct xml_writer *writer,
	const struct dom_node *node,
	const struct xml_space *inherited)
{
	const struct dom_character_data *data;
	const struct dom_attribute *record;
	int error;

	/* Chooses by the node's kind. */
	switch (node->type) {
	case DOM_ELEMENT:
		error = xml_element(writer, (const struct dom_element *)node, inherited);
		if (error != 0)
			return error;

		/* Succeeded: the element is written, or open for its children. */
		return 0;
	case DOM_TEXT:
		/* A text node is escaped wherever it is, inside script and style too. */
		data = (const struct dom_character_data *)node;
		error = xml_escaped(writer, data->data.data, data->data.length, 0);
		if (error != 0)
			return error;

		/* Succeeded: the text is written. */
		return 0;
	case DOM_CDATA_SECTION:
		/* A CDATA section keeps its form and its characters. */
		data = (const struct dom_character_data *)node;

		/* Opens the section. */
		error = xml_ascii(writer, "<![CDATA[");
		if (error != 0)
			return error;

		/* Copies the data verbatim. */
		error = wb_units_append(writer->out, data->data.data, data->data.length);
		if (error != 0)
			return error;

		/* Closes the section. */
		error = xml_ascii(writer, "]]>");
		if (error != 0)
			return error;

		/* Succeeded: the section is written. */
		return 0;
	case DOM_PROCESSING_INSTRUCTION:
		/* Retains the target and the uninterpreted data. */
		data = (const struct dom_character_data *)node;

		/* Opens the instruction. */
		error = xml_ascii(writer, "<?");
		if (error != 0)
			return error;

		/* Writes the target. */
		error = xml_string(writer, data->target);
		if (error != 0)
			return error;

		/* Separates the target from its data, even an empty one. */
		error = xml_ascii(writer, " ");
		if (error != 0)
			return error;

		/* Copies the data verbatim. */
		error = wb_units_append(writer->out, data->data.data, data->data.length);
		if (error != 0)
			return error;

		/* Closes the instruction. */
		error = xml_ascii(writer, "?>");
		if (error != 0)
			return error;

		/* Succeeded: the instruction is written. */
		return 0;
	case DOM_COMMENT:
		/* Selects the comment's data. */
		data = (const struct dom_character_data *)node;

		/* Opens the comment. */
		error = xml_ascii(writer, "<!--");
		if (error != 0)
			return error;

		/* Copies the data verbatim. */
		error = wb_units_append(writer->out, data->data.data, data->data.length);
		if (error != 0)
			return error;

		/* Closes the comment. */
		error = xml_ascii(writer, "-->");
		if (error != 0)
			return error;

		/* Succeeded: the comment is written. */
		return 0;
	case DOM_DOCUMENT_TYPE:
		error = xml_doctype(writer, (const struct dom_doctype *)node);
		if (error != 0)
			return error;

		/* Succeeded: the declaration is written. */
		return 0;
	case DOM_ATTRIBUTE:
		/* An Attr on its own is its escaped value. */
		record = dom_attr_record((struct dom_attr *)node);
		error = xml_value(writer, record->value);
		if (error != 0)
			return error;

		/* Succeeded: the value is written. */
		return 0;
	default:
		break;
	}

	/* Succeeded: a document or a fragment is only its children and has no markup of its own. */
	return 0;
}

/* Writes each child of a node with its descendants. */
static int
xml_children(
	struct xml_writer *writer,
	const struct dom_node *node,
	const struct xml_space *inherited)
{
	const struct dom_node *child;
	int error;

	/* In order. */
	for (child = node->first_child; child != NULL; child = child->next) {
		error = xml_tree(writer, child, inherited);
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
xml_tree(
	struct xml_writer *writer,
	const struct dom_node *root,
	const struct xml_space *inherited)
{
	const struct dom_node *node;
	const struct dom_node *content;
	const struct xml_open *innermost;
	struct xml_space space;
	int error;

	/* Each node from the root on, until the root is ended. */
	node = root;
	while (node != NULL) {
		/* A node inherits what the innermost open element gives, copied before the list can move. */
		space = *inherited;
		if (writer->open.count > 0) {
			innermost = wb_vector_at(&writer->open, writer->open.count - 1U);
			space = innermost->inherited;
		}

		/* Writes the markup that precedes the node's children. */
		error = xml_node(writer, node, &space);
		if (error != 0)
			return error;

		/* Goes down to the children, or to a template's contents. */
		content = xml_content(node);
		if (content->first_child != NULL) {
			node = content->first_child;
			continue;
		}

		/* Ends each ancestor whose last child was written, up to the root. */
		while (node != root && node->next == NULL) {
			node = xml_parent(node, root);
			if (node->type == DOM_ELEMENT) {
				error = xml_end(writer, (const struct dom_element *)node);
				if (error != 0)
					return error;
			}
		}

		/* The walk ends with its root, whatever follows the root; else the sibling is next. */
		if (node == root) {
			node = NULL;
		} else {
			node = node->next;
		}
	}

	/* Succeeded: the root and its descendants are written. */
	return 0;
}

/*
 * Reports the node that a walk returns to after a node's last sibling: the
 * parent, or the template of the contents the node is in.
 */
static const struct dom_node *
xml_parent(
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

/* Reports the node whose children a node is written with: a template's contents, else itself. */
static const struct dom_node *
xml_content(
	const struct dom_node *node)
{
	const struct dom_element *element;

	/* Only an element has contents. */
	if (node->type != DOM_ELEMENT)
		return node;

	/* A template with contents is written with them. */
	element = (const struct dom_element *)node;
	if (element->content != NULL)
		return element->content;

	/* Any other element is written with its own children. */
	return node;
}

/*
 * Writes an element's start tag, and ends an element without children; one
 * with children is left open for the walk to end.
 */
static int
xml_element(
	struct xml_writer *writer,
	const struct dom_element *element,
	const struct xml_space *inherited)
{
	const struct dom_node *content;
	struct xml_space space;
	struct xml_space child;
	struct xml_default declared;
	struct xml_prefix prefix;
	struct xml_open opened;
	size_t mark;
	int drop_default;
	int is_void;
	int error;

	/* The declarations this element and its descendants add go when it ends. */
	mark = writer->bindings.count;
	xml_element_space(element, &space);

	/* The element's own declarations count for its name and for every attribute. */
	error = xml_declarations(writer, element, &declared);
	if (error != 0)
		return error;

	/* Writes the name and the declaration it needs. */
	error = xml_start_tag(writer, element, &space, inherited, &declared, &prefix, &child, &drop_default);
	if (error != 0)
		return error;

	/* Writes the attributes in their order. */
	error = xml_attributes(writer, element, drop_default);
	if (error != 0)
		return error;

	/* Without children the tag ends the element, by the namespace's form. */
	content = xml_content(&element->node);
	if (content->first_child == NULL) {
		is_void = 0;
		if (space.ns == DOM_NS_HTML)
			is_void = dom_element_is_void(element);

		/* A void element has a slash, another HTML one an end tag, others only the slash. */
		if (space.ns != DOM_NS_HTML) {
			error = xml_ascii(writer, "/>");
			if (error != 0)
				return error;
		} else if (is_void) {
			error = xml_ascii(writer, " />");
			if (error != 0)
				return error;
		} else {
			error = xml_ascii(writer, "></");
			if (error != 0)
				return error;

			/* The end tag takes the name the start tag took. */
			error = xml_name(writer, &prefix, element->local_name);
			if (error != 0)
				return error;

			/* Closes the end tag. */
			error = xml_ascii(writer, ">");
			if (error != 0)
				return error;
		}

		/* The element's declarations end with it. */
		while (writer->bindings.count > mark)
			wb_vector_pop(&writer->bindings);

		/* Succeeded: the empty element is written. */
		return 0;
	}

	/* The start tag ends. */
	error = xml_ascii(writer, ">");
	if (error != 0)
		return error;

	/* Keeps what the end tag and the children need until the walk comes back. */
	opened.prefix = prefix;
	opened.inherited = child;
	opened.mark = mark;
	error = wb_vector_push(&writer->open, &opened);
	if (error != 0)
		return error;

	/* Succeeded: the element is open. */
	return 0;
}

/* Writes the end tag of the innermost open element, which is the one given. */
static int
xml_end(
	struct xml_writer *writer,
	const struct dom_element *element)
{
	const struct xml_open *innermost;
	struct xml_open opened;
	int error;

	/* Takes the element's record off the list. */
	innermost = wb_vector_at(&writer->open, writer->open.count - 1U);
	opened = *innermost;
	wb_vector_pop(&writer->open);

	/* Opens the end tag. */
	error = xml_ascii(writer, "</");
	if (error != 0)
		return error;

	/* The end tag takes the name the start tag took. */
	error = xml_name(writer, &opened.prefix, element->local_name);
	if (error != 0)
		return error;

	/* Closes the end tag. */
	error = xml_ascii(writer, ">");
	if (error != 0)
		return error;

	/* The element's declarations end with it. */
	while (writer->bindings.count > opened.mark)
		wb_vector_pop(&writer->bindings);

	/* Succeeded: the element is ended. */
	return 0;
}

/*
 * Writes "<" and an element's name, with the namespace declaration it needs.
 * Reports the prefix it took, the default namespace its children inherit,
 * and whether its own xmlns attribute must not be written.
 */
static int
xml_start_tag(
	struct xml_writer *writer,
	const struct dom_element *element,
	const struct xml_space *space,
	const struct xml_space *inherited,
	const struct xml_default *declared,
	struct xml_prefix *prefix,
	struct xml_space *child,
	int *drop_default)
{
	struct xml_prefix own;
	int same;
	int found;
	int redeclared;
	int error;

	/* Nothing is prefixed or dropped until a case says so; children inherit what the element inherited. */
	xml_prefix_string(prefix, NULL);
	*child = *inherited;
	*drop_default = 0;

	/* Opens the start tag. */
	error = xml_ascii(writer, "<");
	if (error != 0)
		return error;

	/* In the inherited namespace the local name alone says it. */
	same = xml_space_equal(space, inherited);
	if (same) {
		/* The XML namespace keeps its fixed prefix. */
		if (space->ns == DOM_NS_XML)
			strcpy(prefix->made, "xml");

		/* A declaration of another default namespace must not be written. */
		if (declared->present) {
			same = xml_space_equal(&declared->space, space);
			if (!same)
				*drop_default = 1;
		}

		/* Writes the name. */
		error = xml_name(writer, prefix, element->local_name);
		if (error != 0)
			return error;

		/* Succeeded: the name is written without a declaration. */
		return 0;
	}

	/* The XML namespace is never declared. */
	if (space->ns == DOM_NS_XML) {
		strcpy(prefix->made, "xml");
		error = xml_name(writer, prefix, element->local_name);
		if (error != 0)
			return error;

		/* Succeeded: the reserved name is written. */
		return 0;
	}

	/* Whether the element's own xmlns attribute already says its namespace. */
	same = 0;
	if (declared->present)
		same = xml_space_equal(&declared->space, space);

	/* It then serves an element without a prefix before any prefix in scope does. */
	if (same && element->prefix == NULL) {
		*child = *space;
		error = xml_name(writer, prefix, element->local_name);
		if (error != 0)
			return error;

		/* Succeeded: the name is written, and the attribute declares its namespace. */
		return 0;
	}

	/* A prefix already in scope for the namespace serves the element. */
	found = xml_prefix_for(writer, space, element->prefix, prefix);
	if (found) {
		/* The children inherit the default the element declares, if it does. */
		if (declared->present)
			*child = declared->space;

		/* Writes the name under that prefix. */
		error = xml_name(writer, prefix, element->local_name);
		if (error != 0)
			return error;

		/* Succeeded: the name is written under the prefix in scope. */
		return 0;
	}

	/* A prefixed element declares its prefix, a new one if it declares that prefix for something else. */
	if (element->prefix != NULL) {
		xml_prefix_string(&own, element->prefix);
		redeclared = xml_element_declares(element, element->prefix);
		if (redeclared) {
			xml_prefix_make(writer, prefix);
		} else {
			*prefix = own;
		}

		/* The children inherit the default the element declares, if it does. */
		if (declared->present)
			*child = declared->space;

		/* Writes the name under the prefix. */
		error = xml_name(writer, prefix, element->local_name);
		if (error != 0)
			return error;

		/* Declares the prefix after the name. */
		error = xml_declaration(writer, prefix, space);
		if (error != 0)
			return error;

		/* The declaration is in scope from here. */
		error = xml_push(writer, prefix, space);
		if (error != 0)
			return error;

		/* Succeeded: the name and its declaration are written. */
		return 0;
	}

	/* An unprefixed element changes the default namespace, which its children inherit. */
	*child = *space;
	error = xml_name(writer, prefix, element->local_name);
	if (error != 0)
		return error;

	/* Declares the default namespace after the name, in place of any attribute. */
	error = xml_declaration(writer, prefix, space);
	if (error != 0)
		return error;

	/* The written declaration takes the place of the element's own. */
	*drop_default = 1;

	/* Succeeded: the name and the default namespace are written. */
	return 0;
}

/* Reads an element's namespace declarations: the default one is reported and each prefix is put in scope. */
static int
xml_declarations(
	struct xml_writer *writer,
	const struct dom_element *element,
	struct xml_default *declared)
{
	const struct dom_attribute *attribute;
	struct xml_space space;
	struct xml_space value;
	struct xml_prefix prefix;
	size_t index;
	int is_default;
	int error;

	/* No default is declared until an attribute says one. */
	declared->present = 0;
	declared->space.ns = DOM_NS_NONE;
	declared->space.uri = NULL;

	/* Each declaration, in order. */
	for (index = 0; index < element->attribute_count; index++) {
		attribute = &element->attributes[index];
		xml_attribute_space(attribute, &space);

		/* The value is the namespace declared. */
		xml_value_space(attribute->value, &value);

		/* An xmlns attribute declares the default one, in no namespace too, as HTML documents have it. */
		is_default = 0;
		if (attribute->prefix == NULL)
			is_default = vm_string_equal_ascii(attribute->name, "xmlns");
		if (is_default) {
			declared->present = 1;
			declared->space = value;
			continue;
		}

		/* Only the XMLNS namespace holds declarations of prefixes. */
		if (space.ns != DOM_NS_XMLNS)
			continue;

		/* A prefix is put in scope, even with an empty value. */
		xml_prefix_string(&prefix, attribute->name);
		error = xml_push(writer, &prefix, &value);
		if (error != 0)
			return error;
	}

	/* Succeeded: the declarations are read. */
	return 0;
}

/* Tells whether one of an element's own attributes declares a prefix, or reads as its declaration. */
static int
xml_element_declares(
	const struct dom_element *element,
	const struct vm_string *prefix)
{
	const struct dom_attribute *attribute;
	struct xml_space space;
	size_t index;
	int same;

	/* Each attribute that may be written as a declaration. */
	for (index = 0; index < element->attribute_count; index++) {
		attribute = &element->attributes[index];
		xml_attribute_space(attribute, &space);

		/* A declaration's prefix is its local name; an attribute of no namespace may be named like one. */
		same = 0;
		if (space.ns == DOM_NS_XMLNS && attribute->prefix != NULL) {
			same = vm_string_equal(attribute->name, prefix);
		} else if (space.ns == DOM_NS_NONE) {
			same = xml_plain_declares(attribute->name, prefix);
		}

		/* The prefix is taken on this element. */
		if (same)
			return 1;
	}

	/* None declares it. */
	return 0;
}

/* Tells whether a whole name is "xmlns:" and a prefix. */
static int
xml_plain_declares(
	const struct vm_string *name,
	const struct vm_string *prefix)
{
	static const char start[] = "xmlns:";
	size_t length;
	size_t index;
	uint16_t unit;
	uint16_t expected;

	/* The name is as long as both parts. */
	length = sizeof(start) - 1U;
	if (name->length != length + prefix->length)
		return 0;

	/* Compares the fixed part. */
	for (index = 0; index < length; index++) {
		unit = vm_string_at(name, index);
		if (unit != (uint16_t)start[index])
			return 0;
	}

	/* Compares the prefix. */
	for (index = 0; index < prefix->length; index++) {
		unit = vm_string_at(name, length + index);
		expected = vm_string_at(prefix, index);
		if (unit != expected)
			return 0;
	}

	/* Both parts match. */
	return 1;
}

/* Writes each attribute of an element. */
static int
xml_attributes(
	struct xml_writer *writer,
	const struct dom_element *element,
	int drop_default)
{
	size_t index;
	int error;

	/* In order. */
	for (index = 0; index < element->attribute_count; index++) {
		error = xml_attribute(writer, &element->attributes[index], drop_default);
		if (error != 0)
			return error;
	}

	/* Succeeded: every attribute is written. */
	return 0;
}

/* Writes one attribute, with the declaration its namespace needs. */
static int
xml_attribute(
	struct xml_writer *writer,
	const struct dom_attribute *attribute,
	int drop_default)
{
	struct xml_space space;
	struct xml_prefix prefix;
	int error;

	/* The attribute's namespace chooses how its name is written. */
	xml_attribute_space(attribute, &space);
	xml_prefix_string(&prefix, NULL);

	/* The default declaration an element's own declaration replaced is left out. */
	if (space.ns == DOM_NS_XMLNS && attribute->prefix == NULL && drop_default)
		return 0;

	/* A declaration of a prefix is written under xmlns, and the XML namespace under xml. */
	if (space.ns == DOM_NS_XMLNS && attribute->prefix != NULL) {
		strcpy(prefix.made, "xmlns");
	} else if (space.ns == DOM_NS_XML) {
		strcpy(prefix.made, "xml");
	} else if (space.ns != DOM_NS_NONE && space.ns != DOM_NS_XMLNS) {
		error = xml_attribute_prefix(writer, attribute, &space, &prefix);
		if (error != 0)
			return error;
	}

	/* Separates this attribute from the text before it. */
	error = xml_ascii(writer, " ");
	if (error != 0)
		return error;

	/* Writes the qualified name. */
	error = xml_name(writer, &prefix, attribute->name);
	if (error != 0)
		return error;

	/* Opens the quoted value. */
	error = xml_ascii(writer, "=\"");
	if (error != 0)
		return error;

	/* Writes the escaped value. */
	error = xml_value(writer, attribute->value);
	if (error != 0)
		return error;

	/* Closes the quoted value. */
	error = xml_ascii(writer, "\"");
	if (error != 0)
		return error;

	/* Succeeded: the attribute is written. */
	return 0;
}

/* Chooses the prefix of an attribute of another namespace, declaring it when none is in scope. */
static int
xml_attribute_prefix(
	struct xml_writer *writer,
	const struct dom_attribute *attribute,
	const struct xml_space *space,
	struct xml_prefix *prefix)
{
	struct xml_prefix own;
	int found;
	int declared;
	int error;

	/* A prefix in scope for the namespace serves. */
	found = xml_prefix_for(writer, space, attribute->prefix, prefix);
	if (found)
		return 0;

	/* The attribute's own prefix serves if nothing declares it, else a new one. */
	declared = 1;
	if (attribute->prefix != NULL) {
		xml_prefix_string(&own, attribute->prefix);
		declared = xml_prefix_declared(writer, &own);
		if (!declared)
			*prefix = own;
	}
	if (declared)
		xml_prefix_make(writer, prefix);

	/* Declares the prefix before the attribute. */
	error = xml_declaration(writer, prefix, space);
	if (error != 0)
		return error;

	/* The declaration is in scope from here. */
	error = xml_push(writer, prefix, space);
	if (error != 0)
		return error;

	/* Succeeded: the prefix is chosen. */
	return 0;
}

/* Writes a DOCTYPE with its identifiers, which are not escaped. */
static int
xml_doctype(
	struct xml_writer *writer,
	const struct dom_doctype *doctype)
{
	int error;

	/* A DOCTYPE without a name is not written. */
	if (doctype->name->length == 0)
		return 0;

	/* Opens the declaration. */
	error = xml_ascii(writer, "<!DOCTYPE ");
	if (error != 0)
		return error;

	/* Writes the name. */
	error = xml_string(writer, doctype->name);
	if (error != 0)
		return error;

	/* A public identifier, followed by the system one if there is one. */
	if (doctype->public_id->length != 0) {
		error = xml_ascii(writer, " PUBLIC \"");
		if (error != 0)
			return error;

		/* Copies the public identifier. */
		error = xml_string(writer, doctype->public_id);
		if (error != 0)
			return error;

		/* Closes its quotes. */
		error = xml_ascii(writer, "\"");
		if (error != 0)
			return error;
	} else if (doctype->system_id->length != 0) {
		error = xml_ascii(writer, " SYSTEM");
		if (error != 0)
			return error;
	}

	/* The system identifier. */
	if (doctype->system_id->length != 0) {
		error = xml_ascii(writer, " \"");
		if (error != 0)
			return error;

		/* Copies the system identifier. */
		error = xml_string(writer, doctype->system_id);
		if (error != 0)
			return error;

		/* Closes its quotes. */
		error = xml_ascii(writer, "\"");
		if (error != 0)
			return error;
	}

	/* Closes the declaration. */
	error = xml_ascii(writer, ">");
	if (error != 0)
		return error;

	/* Succeeded: the DOCTYPE is written. */
	return 0;
}

/* Reports an element's namespace. */
static void
xml_element_space(
	const struct dom_element *element,
	struct xml_space *space)
{
	/* An element made by the built-in parsers keeps only the class; a foreign class without a URI is no namespace. */
	if (element->namespace_uri == NULL) {
		space->ns = element->ns;
		space->uri = NULL;
		if (space->ns == DOM_NS_OTHER)
			space->ns = DOM_NS_NONE;
		return;
	}

	/* A script or XML one keeps the exact URI. */
	xml_value_space(element->namespace_uri, space);
}

/* Reports an attribute's namespace. */
static void
xml_attribute_space(
	const struct dom_attribute *attribute,
	struct xml_space *space)
{
	/* A built-in attribute keeps only the class; a foreign class without a URI is no namespace. */
	if (attribute->namespace_uri == NULL) {
		space->ns = attribute->ns;
		space->uri = NULL;
		if (space->ns == DOM_NS_OTHER)
			space->ns = DOM_NS_NONE;
		return;
	}

	/* A script or XML one keeps the exact URI. */
	xml_value_space(attribute->namespace_uri, space);
}

/* Reports the namespace a URI names; an empty one is no namespace. */
static void
xml_value_space(
	const struct vm_string *value,
	struct xml_space *space)
{
	/* An empty URI undeclares. */
	if (value->length == 0) {
		space->ns = DOM_NS_NONE;
		space->uri = NULL;
		return;
	}

	/* Any other URI is classified, and kept for the shared foreign class. */
	space->ns = dom_namespace_id(value);
	space->uri = value;
}

/* Tells whether two namespaces are the same one. */
static int
xml_space_equal(
	const struct xml_space *left,
	const struct xml_space *right)
{
	int same;

	/* Different classes differ. */
	if (left->ns != right->ns)
		return 0;

	/* Only the foreign class needs the URIs compared. */
	if (left->ns != DOM_NS_OTHER)
		return 1;

	/* Guards against a missing URI on either side. */
	if (left->uri == NULL || right->uri == NULL) {
		if (left->uri == right->uri)
			return 1;
		return 0;
	}

	/* Compares the exact URIs. */
	same = vm_string_equal(left->uri, right->uri);

	/* Reports whether the URIs match. */
	return same;
}

/*
 * Finds a prefix in scope for a namespace, whose innermost declaration still
 * names it: the preferred one if it is among them, else the innermost.
 */
static int
xml_prefix_for(
	struct xml_writer *writer,
	const struct xml_space *space,
	const struct vm_string *preferred,
	struct xml_prefix *prefix)
{
	const struct xml_binding *binding;
	const struct xml_binding *later;
	struct xml_prefix wanted;
	size_t index;
	size_t inner;
	int same;
	int preferable;
	int shadowed;
	int found;

	/* No namespace is never written with a prefix. */
	if (space->ns == DOM_NS_NONE)
		return 0;

	/* Looks from the innermost declaration out. */
	xml_prefix_string(&wanted, preferred);
	found = 0;
	for (index = writer->bindings.count; index > 0; index--) {
		binding = wb_vector_at(&writer->bindings, index - 1U);
		same = xml_space_equal(&binding->space, space);
		if (!same)
			continue;

		/* The preferred prefix is the only one that can take the place of one found. */
		preferable = 0;
		if (preferred != NULL)
			preferable = xml_prefix_equal(&binding->prefix, &wanted);
		if (found && !preferable)
			continue;

		/* A prefix declared again inside names something else there. */
		shadowed = 0;
		for (inner = index; inner < writer->bindings.count; inner++) {
			later = wb_vector_at(&writer->bindings, inner);
			same = xml_prefix_equal(&later->prefix, &binding->prefix);
			if (same) {
				shadowed = 1;
				break;
			}
		}
		if (shadowed)
			continue;

		/* The preferred prefix settles it, and so does the innermost one without a preference. */
		*prefix = binding->prefix;
		found = 1;
		if (preferable || preferred == NULL)
			return 1;
	}

	/* Reports whether one was found. */
	return found;
}

/* Tells whether any declaration in scope is of a prefix. */
static int
xml_prefix_declared(
	struct xml_writer *writer,
	const struct xml_prefix *prefix)
{
	const struct xml_binding *binding;
	size_t index;
	int same;

	/* Each declaration. */
	for (index = 0; index < writer->bindings.count; index++) {
		binding = wb_vector_at(&writer->bindings, index);
		same = xml_prefix_equal(&binding->prefix, prefix);
		if (same)
			return 1;
	}

	/* None declares it. */
	return 0;
}

/* Tells whether two prefixes are the same characters. */
static int
xml_prefix_equal(
	const struct xml_prefix *left,
	const struct xml_prefix *right)
{
	int same;
	int order;

	/* Two given strings are compared as strings. */
	if (left->string != NULL && right->string != NULL) {
		same = vm_string_equal(left->string, right->string);
		return same;
	}

	/* A given one against a made one. */
	if (left->string != NULL) {
		same = vm_string_equal_ascii(left->string, right->made);
		return same;
	}
	if (right->string != NULL) {
		same = vm_string_equal_ascii(right->string, left->made);
		return same;
	}

	/* Two made ones. */
	order = strcmp(left->made, right->made);
	if (order != 0)
		return 0;

	/* They are the same. */
	return 1;
}

/* Tells whether there is a prefix at all. */
static int
xml_prefix_present(
	const struct xml_prefix *prefix)
{
	/* A given one. */
	if (prefix->string != NULL)
		return 1;

	/* A made or fixed one. */
	if (prefix->made[0] != '\0')
		return 1;

	/* No prefix. */
	return 0;
}

/* Sets a prefix to a given string, or to none for NULL. */
static void
xml_prefix_string(
	struct xml_prefix *prefix,
	const struct vm_string *string)
{
	/* A given string leaves the made one empty. */
	prefix->string = string;
	prefix->made[0] = '\0';
}

/* Makes a prefix "nsN" that no declaration in scope has. */
static void
xml_prefix_make(
	struct xml_writer *writer,
	struct xml_prefix *prefix)
{
	int taken;

	/* Counts on until a free name comes. */
	prefix->string = NULL;
	do {
		snprintf(prefix->made, sizeof(prefix->made), "ns%u", writer->next_prefix);
		writer->next_prefix++;
		taken = xml_prefix_declared(writer, prefix);
	} while (taken);
}

/* Puts a prefix's declaration in scope. */
static int
xml_push(
	struct xml_writer *writer,
	const struct xml_prefix *prefix,
	const struct xml_space *space)
{
	struct xml_binding binding;
	int error;

	/* The declaration is copied, so a later push may move the earlier ones. */
	binding.prefix = *prefix;
	binding.space = *space;
	error = wb_vector_push(&writer->bindings, &binding);
	if (error != 0)
		return error;

	/* Succeeded: the prefix is in scope. */
	return 0;
}

/* Writes a namespace declaration: xmlns, or xmlns:prefix, with the URI escaped. */
static int
xml_declaration(
	struct xml_writer *writer,
	const struct xml_prefix *prefix,
	const struct xml_space *space)
{
	const char *fixed;
	int present;
	int error;

	/* Opens the declaration. */
	error = xml_ascii(writer, " xmlns");
	if (error != 0)
		return error;

	/* A prefixed one names its prefix. */
	present = xml_prefix_present(prefix);
	if (present) {
		error = xml_ascii(writer, ":");
		if (error != 0)
			return error;

		/* Writes the prefix itself. */
		if (prefix->string != NULL) {
			error = xml_string(writer, prefix->string);
		} else {
			error = xml_ascii(writer, prefix->made);
		}

		/* Rejects a failed append. */
		if (error != 0)
			return error;
	}

	/* Opens the quoted URI. */
	error = xml_ascii(writer, "=\"");
	if (error != 0)
		return error;

	/* The URI is the built-in one of the class or the exact one; no namespace is empty. */
	if (space->uri != NULL) {
		error = xml_value(writer, space->uri);
		if (error != 0)
			return error;
	} else {
		fixed = dom_namespace_uri_ascii(space->ns);
		if (fixed != NULL) {
			error = xml_ascii(writer, fixed);
			if (error != 0)
				return error;
		}
	}

	/* Closes the quoted URI. */
	error = xml_ascii(writer, "\"");
	if (error != 0)
		return error;

	/* Succeeded: the declaration is written. */
	return 0;
}

/* Writes a name: the prefix and a colon when there is one, then the local name. */
static int
xml_name(
	struct xml_writer *writer,
	const struct xml_prefix *prefix,
	const struct vm_string *local)
{
	int present;
	int error;

	/* The prefix and its colon. */
	present = xml_prefix_present(prefix);
	if (present) {
		if (prefix->string != NULL) {
			error = xml_string(writer, prefix->string);
		} else {
			error = xml_ascii(writer, prefix->made);
		}

		/* Rejects a failed append. */
		if (error != 0)
			return error;

		/* Separates the prefix from the local name. */
		error = xml_ascii(writer, ":");
		if (error != 0)
			return error;
	}

	/* Writes the local name. */
	error = xml_string(writer, local);
	if (error != 0)
		return error;

	/* Succeeded: the name is written. */
	return 0;
}

/* Writes a string escaped for an attribute's value. */
static int
xml_value(
	struct xml_writer *writer,
	const struct vm_string *value)
{
	struct wb_units units;
	int error;

	/* The string's units. */
	wb_units_init(&units);
	error = vm_string_append_units(value, &units);
	if (error != 0) {
		wb_units_release(&units);
		return error;
	}

	/* Escapes them into the output. */
	error = xml_escaped(writer, units.data, units.length, 1);
	wb_units_release(&units);
	if (error != 0)
		return error;

	/* Succeeded: the value is written. */
	return 0;
}

/*
 * Writes units escaped: & < and > always, and in an attribute's value " and
 * the tab, line feed and carriage return as numbers.
 */
static int
xml_escaped(
	struct xml_writer *writer,
	const uint16_t *units,
	size_t length,
	int attribute)
{
	const char *entity;
	size_t index;
	size_t start;
	int error;

	/* Each run of characters that need nothing, then the entity of the one that ends it. */
	start = 0;
	for (index = 0; index < length; index++) {
		entity = NULL;
		if (units[index] == '&') {
			entity = "&amp;";
		} else if (units[index] == '<') {
			entity = "&lt;";
		} else if (units[index] == '>') {
			entity = "&gt;";
		} else if (units[index] == '"' && attribute) {
			entity = "&quot;";
		} else if (units[index] == '\t' && attribute) {
			entity = "&#9;";
		} else if (units[index] == '\n' && attribute) {
			entity = "&#10;";
		} else if (units[index] == '\r' && attribute) {
			entity = "&#13;";
		}

		/* A character that needs nothing continues the run. */
		if (entity == NULL)
			continue;

		/* The run before it. */
		error = wb_units_append(writer->out, units + start, index - start);
		if (error != 0)
			return error;

		/* Substitutes the entity for the character ending the run. */
		error = xml_ascii(writer, entity);
		if (error != 0)
			return error;

		/* Starts the next unchanged run after the escaped character. */
		start = index + 1U;
	}

	/* Appends the final unchanged run, if any (no characters may come without an address). */
	if (start < length) {
		error = wb_units_append(writer->out, units + start, length - start);
		if (error != 0)
			return error;
	}

	/* Succeeded: the units are written. */
	return 0;
}

/* Appends ASCII characters. */
static int
xml_ascii(
	struct xml_writer *writer,
	const char *ascii)
{
	uint16_t unit;
	size_t index;
	int error;

	/* Each character. */
	for (index = 0; ascii[index] != '\0'; index++) {
		unit = (uint16_t)(unsigned char)ascii[index];
		error = wb_units_append(writer->out, &unit, 1);
		if (error != 0)
			return error;
	}

	/* Succeeded: the characters are appended. */
	return 0;
}

/* Appends a string's characters as they are. */
static int
xml_string(
	struct xml_writer *writer,
	const struct vm_string *string)
{
	int error;

	/* The string's units. */
	error = vm_string_append_units(string, writer->out);
	if (error != 0)
		return error;

	/* Succeeded: the string is appended. */
	return 0;
}
