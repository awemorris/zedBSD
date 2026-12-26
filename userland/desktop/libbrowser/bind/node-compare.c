/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The members of Node that compare two trees and that look a namespace up
 * (isEqualNode, isSameNode, lookupPrefix, lookupNamespaceURI and
 * isDefaultNamespace), as the DOM standard defines "equals", "locate a
 * namespace" and "locate a namespace prefix".
 */

#include "bind/internal.h"

#include <stdio.h>
#include <string.h>

/*
 * A namespace as an element or an attribute holds it: the string it kept, or
 * a built-in class without one.  No namespace is the class DOM_NS_NONE with
 * no string.
 */
struct compare_namespace {
	int ns;
	struct vm_string *uri;
};

static int compare_argument(struct vm_realm *realm, const vm_value *args, unsigned count, const char *operation, vm_value *value);
static int compare_node_argument(struct vm_realm *realm, const vm_value *args, unsigned count, const char *operation, struct dom_node **other);
static int compare_string_argument(struct vm_realm *realm, const vm_value *args, unsigned count, const char *operation, struct vm_string **string);
static int compare_same_namespace(int first_ns, const struct vm_string *first_uri, int second_ns, const struct vm_string *second_uri);
static int compare_same_text(const struct vm_string *first, const struct vm_string *second);
static int compare_attributes(struct dom_element *first, struct dom_element *second);
static int compare_alone(struct dom_node *first, struct dom_node *second);
static int compare_equals(struct dom_node *first, struct dom_node *second);
static struct dom_element *compare_parent_element(struct dom_node *node);
static struct dom_element *compare_lookup_start(struct dom_node *node);
static int compare_declares(struct dom_attribute *attribute, const struct vm_string *prefix);
static void compare_locate_namespace(struct dom_element *element, const struct vm_string *prefix, struct compare_namespace *found);
static struct vm_string *compare_locate_prefix(struct dom_element *element, const struct vm_string *uri);

/*
 * Reports whether another node is equal to this one (isEqualNode): false for
 * null, and a TypeError for a value that is no node.
 */
int
bind_node_is_equal(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_node *other;
	int equal;
	int status;

	/* The node. */
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;

	/* The other node, or nothing. */
	status = compare_node_argument(realm, args, count, "isEqualNode", &other);
	if (status != 0)
		return status;

	/* null is equal to no node. */
	equal = 0;
	if (other != NULL)
		equal = compare_equals(node, other);

	/* Succeeded: the answer is reported. */
	*result = vm_value_boolean(equal);
	return 0;
}

/*
 * Reports whether another node is this one (isSameNode): false for null, and
 * a TypeError for a value that is no node.
 */
int
bind_node_is_same(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_node *other;
	int same;
	int status;

	/* The node. */
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;

	/* The other node, or nothing. */
	status = compare_node_argument(realm, args, count, "isSameNode", &other);
	if (status != 0)
		return status;

	/* Only the node itself. */
	same = 0;
	if (other == node)
		same = 1;

	/* Succeeded: the answer is reported. */
	*result = vm_value_boolean(same);
	return 0;
}

/*
 * Reports the prefix an ancestor or the node itself gives a namespace
 * (lookupPrefix), or null.
 */
int
bind_node_lookup_prefix(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_element *start;
	struct vm_string *uri;
	struct vm_string *prefix;
	int status;

	/* The node, and the namespace asked for. */
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;
	status = compare_string_argument(realm, args, count, "lookupPrefix", &uri);
	if (status != 0)
		return status;

	/* No namespace has no prefix. */
	*result = VM_VALUE_NULL;
	if (uri == NULL)
		return 0;

	/* The element the search starts at, which a node may not have. */
	start = compare_lookup_start(node);
	if (start == NULL)
		return 0;

	/* The prefix, or null when none declares the namespace. */
	prefix = compare_locate_prefix(start, uri);
	if (prefix != NULL)
		*result = vm_value_cell(prefix);

	/* Succeeded: the answer is reported. */
	return 0;
}

/*
 * Reports the namespace a prefix (null for the default one) has at the node
 * (lookupNamespaceURI), or null.
 */
int
bind_node_lookup_namespace_uri(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_element *start;
	struct vm_string *prefix;
	struct compare_namespace found;
	const char *builtin;
	int status;

	/* The node, and the prefix asked for. */
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;
	status = compare_string_argument(realm, args, count, "lookupNamespaceURI", &prefix);
	if (status != 0)
		return status;

	/* A node with no element to search has no namespace. */
	*result = VM_VALUE_NULL;
	start = compare_lookup_start(node);
	if (start == NULL)
		return 0;

	/* The namespace the prefix names. */
	compare_locate_namespace(start, prefix, &found);
	if (found.uri != NULL) {
		*result = vm_value_cell(found.uri);
		return 0;
	}

	/* A built-in class is told by its URI, and none by null. */
	builtin = dom_namespace_uri_ascii(found.ns);
	if (builtin == NULL)
		return 0;
	status = bind_string(realm, builtin, result);
	if (status != 0)
		return status;

	/* Succeeded: the answer is reported. */
	return 0;
}

/*
 * Reports whether a namespace (null and "" for none) is the default one at the
 * node (isDefaultNamespace).
 */
int
bind_node_is_default_namespace(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_element *start;
	struct vm_string *uri;
	struct compare_namespace found;
	int matches;
	int status;

	/* The node, and the namespace asked about. */
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;
	status = compare_string_argument(realm, args, count, "isDefaultNamespace", &uri);
	if (status != 0)
		return status;

	/* The default namespace of a node without an element is none. */
	found.ns = DOM_NS_NONE;
	found.uri = NULL;
	start = compare_lookup_start(node);
	if (start != NULL)
		compare_locate_namespace(start, NULL, &found);

	/* A null namespace matches no namespace, and a string the namespace it spells. */
	matches = 0;
	if (uri == NULL) {
		if (found.ns == DOM_NS_NONE && found.uri == NULL)
			matches = 1;
	} else {
		matches = bind_namespace_is(found.ns, found.uri, uri);
	}

	/* Succeeded: the answer is reported. */
	*result = vm_value_boolean(matches);
	return 0;
}

/*
 * Tells whether the namespace an element or attribute holds (its string, or
 * else its class) is the one a string spells.
 */
int
bind_namespace_is(
	int ns,
	const struct vm_string *uri,
	const struct vm_string *string)
{
	const char *builtin;
	int same;

	/* A namespace that kept its string is compared with it. */
	if (uri != NULL) {
		same = vm_string_equal(uri, string);
		return same;
	}

	/* A built-in class is compared with its URI; no namespace spells nothing. */
	builtin = dom_namespace_uri_ascii(ns);
	if (builtin == NULL)
		return 0;
	same = vm_string_equal_ascii(string, builtin);
	return same;
}

/* Takes the one required argument of an operation, which the message of a missing one names. */
static int
compare_argument(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	const char *operation,
	vm_value *value)
{
	char message[128];
	int status;

	/* A missing argument is a TypeError of the operation. */
	if (count == 0) {
		snprintf(message, sizeof(message), "Failed to execute '%s' on 'Node': 1 argument required, but only 0 present.", operation);
		status = vm_throw_type_error(realm, message);
		return status;
	}

	/* Succeeded: the argument is the first. */
	*value = args[0];
	return 0;
}

/* Takes the node argument of a comparison: NULL for null and undefined, a TypeError for a value that is no node. */
static int
compare_node_argument(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	const char *operation,
	struct dom_node **other)
{
	char message[128];
	vm_value value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);

	/* The value, which must be there. */
	status = compare_argument(realm, args, count, operation, &value);
	if (status != 0) {
		vm_pin_leave(realm->heap, mark);
		return status;
	}

	/* null and undefined stand for no node. */
	*other = NULL;
	if (value == VM_VALUE_NULL || value == VM_VALUE_UNDEFINED) {
		vm_pin_leave(realm->heap, mark);
		return 0;
	}

	/* A node, or the error of another kind of value. */
	*other = bind_node_of(value);
	if (*other == NULL) {
		snprintf(message, sizeof(message), "Failed to execute '%s' on 'Node': parameter 1 is not of type 'Node'.", operation);
		status = vm_throw_type_error(realm, message);
		vm_pin_leave(realm->heap, mark);
		return status;
	}

	/* Succeeded: the node is found. */
	vm_pin_leave(realm->heap, mark);
	return 0;
}

/* Takes the nullable string argument of a lookup: NULL for null, undefined and "". */
static int
compare_string_argument(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	const char *operation,
	struct vm_string **string)
{
	vm_value value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);

	/* The value, which must be there. */
	status = compare_argument(realm, args, count, operation, &value);
	if (status != 0) {
		vm_pin_leave(realm->heap, mark);
		return status;
	}

	/* null and undefined are no string. */
	*string = NULL;
	if (value == VM_VALUE_NULL || value == VM_VALUE_UNDEFINED) {
		vm_pin_leave(realm->heap, mark);
		return 0;
	}

	/* Any other value is converted, and an empty string stands for null too. */
	status = bind_to_string(realm, value, string);
	if (status != 0) {
		vm_pin_leave(realm->heap, mark);
		return status;
	}
	if ((*string)->length == 0)
		*string = NULL;

	/* Succeeded: the string is converted. */
	vm_pin_leave(realm->heap, mark);
	return 0;
}

/* Tells whether two namespaces, each as it is held, are the same. */
static int
compare_same_namespace(
	int first_ns,
	const struct vm_string *first_uri,
	int second_ns,
	const struct vm_string *second_uri)
{
	int same;

	/* A string on either side decides by its spelling. */
	if (first_uri != NULL) {
		same = bind_namespace_is(second_ns, second_uri, first_uri);
		return same;
	}

	/* The same, the other way round. */
	if (second_uri != NULL) {
		same = bind_namespace_is(first_ns, NULL, second_uri);
		return same;
	}

	/* Two built-in classes are the same class. */
	if (first_ns != second_ns)
		return 0;
	return 1;
}

/* Tells whether two strings that may be absent are both absent or both equal. */
static int
compare_same_text(
	const struct vm_string *first,
	const struct vm_string *second)
{
	int same;

	/* An absent string equals only an absent one. */
	if (first == NULL || second == NULL) {
		if (first == second)
			return 1;
		return 0;
	}

	/* Both present strings are compared by their characters. */
	same = vm_string_equal(first, second);
	return same;
}

/* Tells whether every attribute of one element is on the other with the same namespace, local name and value, in any order. */
static int
compare_attributes(
	struct dom_element *first,
	struct dom_element *second)
{
	const struct dom_attribute *attribute;
	const struct dom_attribute *candidate;
	size_t index;
	size_t other;
	int same;

	/* The counts must agree, so that a match of each of one is a match of all. */
	if (first->attribute_count != second->attribute_count)
		return 0;

	/* Each attribute of the first is looked for on the second. */
	for (index = 0; index < first->attribute_count; index++) {
		attribute = &first->attributes[index];
		for (other = 0; other < second->attribute_count; other++) {
			candidate = &second->attributes[other];
			same = compare_same_text(attribute->name, candidate->name);
			if (!same)
				continue;
			same = compare_same_namespace(attribute->ns, attribute->namespace_uri, candidate->ns, candidate->namespace_uri);
			if (!same)
				continue;
			same = compare_same_text(attribute->value, candidate->value);
			if (same)
				break;
		}

		/* One without a partner makes the elements different. */
		if (other == second->attribute_count)
			return 0;
	}

	/* Succeeded: the attributes agree. */
	return 1;
}

/* Tells whether two nodes are equal by themselves, without their children. */
static int
compare_alone(
	struct dom_node *first,
	struct dom_node *second)
{
	struct dom_element *first_element;
	struct dom_element *second_element;
	struct dom_doctype *first_doctype;
	struct dom_doctype *second_doctype;
	struct dom_character_data *first_data;
	struct dom_character_data *second_data;
	struct dom_attribute *first_record;
	struct dom_attribute *second_record;
	int same;

	/* The kinds differ, or no more is asked of them. */
	if (first->type != second->type)
		return 0;

	/* Each kind has its own parts. */
	switch (first->type) {
	case DOM_DOCUMENT_TYPE:
		first_doctype = (struct dom_doctype *)first;
		second_doctype = (struct dom_doctype *)second;
		same = compare_same_text(first_doctype->name, second_doctype->name);
		if (!same)
			return 0;
		same = compare_same_text(first_doctype->public_id, second_doctype->public_id);
		if (!same)
			return 0;
		same = compare_same_text(first_doctype->system_id, second_doctype->system_id);
		return same;
	case DOM_ELEMENT:
		first_element = (struct dom_element *)first;
		second_element = (struct dom_element *)second;
		same = compare_same_namespace(first_element->ns, first_element->namespace_uri, second_element->ns, second_element->namespace_uri);
		if (!same)
			return 0;
		same = compare_same_text(first_element->prefix, second_element->prefix);
		if (!same)
			return 0;
		same = compare_same_text(first_element->local_name, second_element->local_name);
		if (!same)
			return 0;
		same = compare_attributes(first_element, second_element);
		return same;
	case DOM_ATTRIBUTE:
		first_record = dom_attr_record((struct dom_attr *)first);
		second_record = dom_attr_record((struct dom_attr *)second);
		same = compare_same_namespace(first_record->ns, first_record->namespace_uri, second_record->ns, second_record->namespace_uri);
		if (!same)
			return 0;
		same = compare_same_text(first_record->name, second_record->name);
		if (!same)
			return 0;
		same = compare_same_text(first_record->value, second_record->value);
		return same;
	case DOM_PROCESSING_INSTRUCTION:
	case DOM_TEXT:
	case DOM_CDATA_SECTION:
	case DOM_COMMENT:
		first_data = (struct dom_character_data *)first;
		second_data = (struct dom_character_data *)second;
		if (first->type == DOM_PROCESSING_INSTRUCTION) {
			same = compare_same_text(first_data->target, second_data->target);
			if (!same)
				return 0;
		}

		/* The characters themselves. */
		if (first_data->data.length != second_data->data.length)
			return 0;
		if (first_data->data.length == 0)
			return 1;
		same = memcmp(first_data->data.data, second_data->data.data, first_data->data.length * sizeof(uint16_t));
		if (same != 0)
			return 0;
		return 1;
	default:
		break;
	}

	/* Succeeded: documents and fragments have no parts of their own. */
	return 1;
}

/* Tells whether two trees are equal, walking them together in preorder without recursion. */
static int
compare_equals(
	struct dom_node *first,
	struct dom_node *second)
{
	struct dom_node *left;
	struct dom_node *right;
	int same;

	/* Both walks start at the roots and move the same way. */
	left = first;
	right = second;
	for (;;) {
		same = compare_alone(left, right);
		if (!same)
			return 0;

		/* Down, when both have children. */
		if (left->first_child != NULL) {
			if (right->first_child == NULL)
				return 0;
			left = left->first_child;
			right = right->first_child;
			continue;
		}

		/* The first tree has no children here, so the second may have none. */
		if (right->first_child != NULL)
			return 0;

		/* Up while the last child of a parent is finished, which both walks must agree on. */
		while (left != first && left->next == NULL) {
			if (right->next != NULL)
				return 0;
			left = left->parent;
			right = right->parent;
		}

		/* Back at the root: every node matched. */
		if (left == first)
			return 1;

		/* Over to the next sibling of both. */
		if (right->next == NULL)
			return 0;
		left = left->next;
		right = right->next;
	}
}

/* Reports the parent of a node when it is an element, or NULL. */
static struct dom_element *
compare_parent_element(
	struct dom_node *node)
{
	struct dom_node *parent;

	/* Only an element parent is followed. */
	parent = node->parent;
	if (parent == NULL || parent->type != DOM_ELEMENT)
		return NULL;

	/* Succeeded: the parent element. */
	return (struct dom_element *)parent;
}

/* Reports the element a namespace search from a node starts at, or NULL when it has none. */
static struct dom_element *
compare_lookup_start(
	struct dom_node *node)
{
	struct dom_attr *attr;
	struct dom_node *child;
	struct dom_element *element;

	/* Each kind of node looks somewhere of its own. */
	switch (node->type) {
	case DOM_ELEMENT:
		return (struct dom_element *)node;
	case DOM_DOCUMENT:
		for (child = node->first_child; child != NULL; child = child->next) {
			if (child->type == DOM_ELEMENT)
				break;
		}

		/* The document element, if there is one. */
		return (struct dom_element *)child;
	case DOM_DOCUMENT_TYPE:
	case DOM_DOCUMENT_FRAGMENT:
		return NULL;
	case DOM_ATTRIBUTE:
		attr = (struct dom_attr *)node;
		return attr->owner;
	default:
		break;
	}

	/* Succeeded: any other node looks from its parent element. */
	element = compare_parent_element(node);
	return element;
}

/* Tells whether an attribute declares the namespace of a prefix: xmlns:prefix, or xmlns when the prefix is null. */
static int
compare_declares(
	struct dom_attribute *attribute,
	const struct vm_string *prefix)
{
	struct vm_string *written;
	const char *fixed;
	const char *xmlns_uri;
	int declares;
	int same;

	/* Only attributes of the XMLNS namespace declare namespaces. */
	declares = 0;
	if (attribute->namespace_uri != NULL) {
		xmlns_uri = dom_namespace_uri_ascii(DOM_NS_XMLNS);
		declares = vm_string_equal_ascii(attribute->namespace_uri, xmlns_uri);
	} else if (attribute->ns == DOM_NS_XMLNS) {
		declares = 1;
	}

	/* Another attribute declares nothing. */
	if (!declares)
		return 0;

	/* The default one is written "xmlns" without a prefix. */
	dom_attribute_prefix(attribute, &written, &fixed);
	if (prefix == NULL) {
		if (written != NULL || fixed != NULL)
			return 0;
		same = vm_string_equal_ascii(attribute->name, "xmlns");
		return same;
	}

	/* A named one is written "xmlns:prefix". */
	same = 0;
	if (written != NULL) {
		same = vm_string_equal_ascii(written, "xmlns");
	} else if (fixed != NULL) {
		if (strcmp(fixed, "xmlns") == 0)
			same = 1;
	}

	/* The local name must then be the prefix. */
	if (!same)
		return 0;
	same = vm_string_equal(attribute->name, prefix);
	return same;
}

/* Locates the namespace a prefix (NULL for the default) has at an element (DOM's "locate a namespace"). */
static void
compare_locate_namespace(
	struct dom_element *element,
	const struct vm_string *prefix,
	struct compare_namespace *found)
{
	struct dom_attribute *attribute;
	size_t index;
	int same;
	int declares;

	/* No namespace until one is found. */
	found->ns = DOM_NS_NONE;
	found->uri = NULL;

	/* The two prefixes XML fixes. */
	if (prefix != NULL) {
		same = vm_string_equal_ascii(prefix, "xml");
		if (same) {
			found->ns = DOM_NS_XML;
			return;
		}

		/* The declaring prefix itself. */
		same = vm_string_equal_ascii(prefix, "xmlns");
		if (same) {
			found->ns = DOM_NS_XMLNS;
			return;
		}
	}

	/* The element and then its ancestor elements. */
	while (element != NULL) {
		/* The element's own namespace, when its prefix is the one asked for. */
		if (element->ns != DOM_NS_NONE || element->namespace_uri != NULL) {
			same = compare_same_text(element->prefix, prefix);
			if (same) {
				found->ns = element->ns;
				found->uri = element->namespace_uri;
				return;
			}
		}

		/* A declaration on the element, whose empty value declares none. */
		for (index = 0; index < element->attribute_count; index++) {
			attribute = &element->attributes[index];
			declares = compare_declares(attribute, prefix);
			if (!declares)
				continue;
			if (attribute->value->length != 0)
				found->uri = attribute->value;
			return;
		}

		/* The parent element is searched next. */
		element = compare_parent_element(&element->node);
	}

	/* Succeeded: no element declares it. */
	return;
}

/* Locates the prefix a namespace has at an element (DOM's "locate a namespace prefix"), or NULL. */
static struct vm_string *
compare_locate_prefix(
	struct dom_element *element,
	const struct vm_string *uri)
{
	struct dom_attribute *attribute;
	struct vm_string *written;
	const char *fixed;
	size_t index;
	int same;
	int declaring;

	/* The element and then its ancestor elements. */
	while (element != NULL) {
		/* The element's own prefix, when its namespace is the one asked for. */
		if (element->prefix != NULL) {
			same = bind_namespace_is(element->ns, element->namespace_uri, uri);
			if (same)
				return element->prefix;
		}

		/* A declaration "xmlns:p" of the namespace names p. */
		for (index = 0; index < element->attribute_count; index++) {
			attribute = &element->attributes[index];
			dom_attribute_prefix(attribute, &written, &fixed);
			declaring = 0;
			if (written != NULL) {
				declaring = vm_string_equal_ascii(written, "xmlns");
			} else if (fixed != NULL) {
				if (strcmp(fixed, "xmlns") == 0)
					declaring = 1;
			}

			/* Another attribute names nothing. */
			if (!declaring)
				continue;
			same = vm_string_equal(attribute->value, uri);
			if (same)
				return attribute->name;
		}

		/* The parent element is searched next. */
		element = compare_parent_element(&element->node);
	}

	/* Succeeded: no prefix is found. */
	return NULL;
}
