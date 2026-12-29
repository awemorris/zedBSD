/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Attr and NamedNodeMap: the objects a script sees for an element's
 * attributes, and the Element methods that take or give them.
 *
 * An Attr is a node (dom_attr) that a record of an element's attribute
 * refers to once a script has seen it, so the same attribute is always the
 * same object.  NamedNodeMap is one live platform object for each element:
 * its members are looked up in the element each time.
 */

#include "bind/internal.h"

#include <errno.h>
#include <string.h>

static int attr_this(struct vm_realm *realm, vm_value this_value, struct dom_attr **attr);
static int attr_namespace_uri_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int attr_prefix_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int attr_local_name_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int attr_name_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int attr_value_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int attr_value_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int attr_owner_element_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int attr_specified_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int attr_wrap_record(struct bind_window *window, struct dom_element *element, struct dom_attribute *record, struct dom_attr **attr, vm_value *value);
static int attr_qualified(struct vm_heap *heap, const struct dom_attribute *attribute, struct vm_string **qualified);
static int attr_element_this(struct vm_realm *realm, vm_value this_value, struct dom_element **element);
static int attr_argument(struct vm_realm *realm, vm_value value, struct dom_attr **attr);
static int attr_namespace_arguments(struct vm_realm *realm, const vm_value *args, unsigned count, struct vm_string **uri, struct vm_string **local);
static int attr_set_node(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, const char *prefix, vm_value *result);
static int attr_attach(struct vm_realm *realm, struct dom_element *element, struct dom_attr *attr, const char *prefix, vm_value *result);
static int attr_detach(struct vm_realm *realm, struct dom_element *element, struct dom_attribute *record, vm_value *result);
static int attr_find_or_null(struct vm_realm *realm, struct dom_element *element, struct dom_attribute *record, vm_value *result);
static int map_this(struct vm_realm *realm, vm_value this_value, struct dom_element **element);
static int map_get_own(struct vm_object *object, vm_value key, struct vm_property *property);
static int map_own_keys(struct vm_heap *heap, struct vm_object *object, struct wb_vector *keys);
static int map_define(struct vm_realm *realm, struct vm_object *object, vm_value key, const struct vm_descriptor *descriptor, int *handled, int *done);
static int map_delete(struct vm_heap *heap, struct vm_object *object, vm_value key, int *handled, int *deleted);
static int map_prevent_extensions(struct vm_object *object, int *allowed);
static int map_length_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int map_item(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int map_get_named_item(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int map_get_named_item_ns(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int map_set_named_item(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int map_set_named_item_ns(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int map_set_item(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, const char *prefix, vm_value *result);
static int map_remove_named_item(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int map_remove_named_item_ns(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* The members of an element's NamedNodeMap are virtual: they follow the element's current attributes. */
static const struct vm_native_operations map_native = {
	map_get_own,
	map_own_keys,
	map_define,
	map_delete,
	map_prevent_extensions, NULL, NULL
};

/*
 * The attributes of Attr.  The table is constant for the life of the
 * program.
 */
static const struct bind_attribute attr_attributes[] = {
	{ "namespaceURI", attr_namespace_uri_get, NULL },
	{ "prefix", attr_prefix_get, NULL },
	{ "localName", attr_local_name_get, NULL },
	{ "name", attr_name_get, NULL },
	{ "value", attr_value_get, attr_value_set },
	{ "ownerElement", attr_owner_element_get, NULL },
	{ "specified", attr_specified_get, NULL },
	{ NULL, NULL, NULL }
};

/*
 * The Attr interface.
 */
const struct bind_interface bind_attr_interface = {
	"Attr", BIND_NODE, 0, NULL, attr_attributes, NULL, NULL
};

/*
 * The attributes of NamedNodeMap.  The table is constant for the life of
 * the program.
 */
static const struct bind_attribute map_attributes[] = {
	{ "length", map_length_get, NULL },
	{ NULL, NULL, NULL }
};

/*
 * The operations of NamedNodeMap.  The table is constant for the life of
 * the program.
 */
static const struct bind_operation map_operations[] = {
	{ "item", 1, map_item },
	{ "getNamedItem", 1, map_get_named_item },
	{ "getNamedItemNS", 2, map_get_named_item_ns },
	{ "setNamedItem", 1, map_set_named_item },
	{ "setNamedItemNS", 1, map_set_named_item_ns },
	{ "removeNamedItem", 1, map_remove_named_item },
	{ "removeNamedItemNS", 2, map_remove_named_item_ns },
	{ NULL, 0, NULL }
};

/*
 * The NamedNodeMap interface (an element's attributes).
 */
const struct bind_interface bind_named_node_map_interface = {
	"NamedNodeMap", BIND_NO_PARENT, 0, NULL, map_attributes, map_operations, NULL
};

/*
 * Reports an element's NamedNodeMap, making it the first time: the same
 * object is reported for as long as the element lives.
 */
int
bind_named_node_map(
	struct vm_realm *realm,
	struct dom_element *element,
	vm_value *result)
{
	struct vm_object *wrapper;
	struct vm_object *prototype;
	struct vm_heap *heap;
	struct vm_cell *root;
	int status;

	/* The map keeps its object once it has one. */
	if (element->attributes_collection != NULL) {
		*result = vm_value_cell(element->attributes_collection);
		return 0;
	}

	/* The element survives the allocation of its map. */
	heap = element->node.document->heap;
	root = &element->node.cell;
	status = vm_heap_add_root(heap, &root);
	if (status != 0)
		return status;

	/* The prototype of the document's owning realm. */
	status = bind_interface_prototype(bind_window_of(realm), element->node.document, BIND_NAMED_NODE_MAP, &prototype);
	if (status != 0) {
		vm_heap_remove_root(heap, &root);
		return status;
	}

	/* The object stands for the element's attributes, and the element keeps it. */
	vm_heap_pretenure_begin(heap);
	wrapper = vm_object_create(heap, prototype);
	vm_heap_pretenure_end(heap);
	if (wrapper == NULL) {
		vm_heap_remove_root(heap, &root);
		return ENOMEM;
	}
	wrapper->kind = VM_KIND_PLATFORM;
	wrapper->internal = vm_value_cell(element);
	wrapper->native_operations = &map_native;
	element->attributes_collection = wrapper;
	dom_node_barrier(&element->node, wrapper);
	vm_heap_remove_root(heap, &root);

	/* Succeeded: the map is reported. */
	*result = vm_value_cell(wrapper);
	return 0;
}

/*
 * Makes the qualified name of an attribute: the prefix it is written with,
 * a colon and the local name.
 */
int
bind_attribute_qualified(
	struct vm_realm *realm,
	const struct dom_attribute *attribute,
	struct vm_string **qualified)
{
	int status;

	/* The name is made in the realm's heap. */
	status = attr_qualified(realm->heap, attribute, qualified);
	if (status != 0)
		return status;

	/* Succeeded: the name is made. */
	return 0;
}

/*
 * Tells whether a string is a valid attribute local name: not empty, and none
 * of ASCII white space, NUL, slash, equals or greater-than.
 */
int
bind_attribute_local_name_valid(
	const struct vm_string *name)
{
	size_t index;
	uint16_t unit;

	/* A name has at least one character. */
	if (name->length == 0)
		return 0;

	/* None of the characters the HTML syntax gives another meaning. */
	for (index = 0; index < name->length; index++) {
		unit = vm_string_at(name, index);
		if (unit == 0 ||
		    unit == '\t' ||
		    unit == '\n' ||
		    unit == '\f' ||
		    unit == '\r' ||
		    unit == ' ' ||
		    unit == '/' ||
		    unit == '=' ||
		    unit == '>')
			return 0;
	}

	/* Succeeded: the name is valid. */
	return 1;
}

/*
 * Reports the Attr of an element's attribute (getAttributeNode).
 */
int
bind_get_attribute_node(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct dom_attribute *record;
	struct vm_string *name;
	int status;

	/* The element and the name, which is required. */
	status = attr_element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	if (count < 1U) {
		status = vm_throw_type_error(realm, "getAttributeNode requires an argument.");
		return status;
	}
	status = bind_to_string(realm, args[0], &name);
	if (status != 0)
		return status;

	/* HTML elements in HTML documents match names in lower case. */
	record = dom_element_find_attribute_qualified(element, name,
	    element->ns == DOM_NS_HTML && element->node.document->content == DOM_CONTENT_HTML);

	/* Its Attr, or null. */
	status = attr_find_or_null(realm, element, record, result);
	if (status != 0)
		return status;

	/* Succeeded: the Attr is reported. */
	return 0;
}

/*
 * Reports the Attr of the attribute of a namespace and a local name (getAttributeNodeNS).
 */
int
bind_get_attribute_node_ns(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct dom_attribute *record;
	struct vm_string *uri;
	struct vm_string *local;
	int status;

	/* The element, the namespace and the local name. */
	status = attr_element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	status = attr_namespace_arguments(realm, args, count, &uri, &local);
	if (status != 0)
		return status;

	/* Its Attr, or null. */
	record = dom_element_find_attribute_uri(element, uri, local);
	status = attr_find_or_null(realm, element, record, result);
	if (status != 0)
		return status;

	/* Succeeded: the Attr is reported. */
	return 0;
}

/*
 * Puts an Attr on the element, and reports the one it replaced (setAttributeNode).
 */
int
bind_set_attribute_node(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The Attr goes on. */
	status = attr_set_node(realm, this_value, args, count, "Failed to execute 'setAttributeNode' on 'Element'", result);
	if (status != 0)
		return status;

	/* Succeeded: the Attr is on the element. */
	return 0;
}

/*
 * The same under its other name (setAttributeNodeNS), which its exceptions tell.
 */
int
bind_set_attribute_node_ns(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The Attr goes on. */
	status = attr_set_node(realm, this_value, args, count, "Failed to execute 'setAttributeNodeNS' on 'Element'", result);
	if (status != 0)
		return status;

	/* Succeeded: the Attr is on the element. */
	return 0;
}

/*
 * Takes an Attr off the element and reports it (removeAttributeNode).
 */
int
bind_remove_attribute_node(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct dom_attr *attr;
	int status;

	/* The element and the Attr, which is required. */
	status = attr_element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	if (count < 1U) {
		status = vm_throw_type_error(realm, "removeAttributeNode requires an argument.");
		return status;
	}
	status = attr_argument(realm, args[0], &attr);
	if (status != 0)
		return status;

	/* Only an Attr of this element can be taken off it. */
	if (attr->owner != element) {
		status = bind_throw_dom(realm, "NotFoundError",
		    "Failed to execute 'removeAttributeNode' on 'Element': The node provided is owned by another element.");
		return status;
	}

	/* The Attr leaves; it is the result, and it keeps its value. */
	status = attr_detach(realm, element, dom_attr_record(attr), result);
	if (status != 0)
		return status;

	/* Succeeded: the Attr is off the element. */
	return 0;
}

/*
 * Sets the attribute of a namespace and a qualified name (setAttributeNS).
 */
int
bind_set_attribute_ns(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_string *uri;
	struct vm_string *qualified;
	struct vm_string *value;
	struct vm_string *prefix;
	struct vm_string *local;
	struct vm_string *fixed_prefix;
	struct vm_string *fixed_local;
	struct vm_cell *roots[5];
	vm_value given;
	vm_value judged;
	vm_value held;
	vm_value string;
	size_t mark;
	unsigned registered;
	int is_trusted;
	int is_string;
	int equal;
	int kind;
	int ns;
	int status;

	/* The element and the three arguments the IDL requires. */
	*result = VM_VALUE_UNDEFINED;
	status = attr_element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	if (count < 3U) {
		status = vm_throw_type_error(realm, "setAttributeNS requires three arguments.");
		return status;
	}

	/* The namespace converts first (null, undefined and the empty string are none). */
	uri = NULL;
	given = args[0];
	if (given != VM_VALUE_NULL && given != VM_VALUE_UNDEFINED) {
		status = bind_to_string(realm, given, &uri);
		if (status != 0)
			return status;
		if (uri->length == 0)
			uri = NULL;
	}

	/* Each conversion keeps the earlier results alive. */
	memset(roots, 0, sizeof(roots));
	registered = 0;
	for (registered = 0; registered < 5U; registered++) {
		status = vm_heap_add_root(realm->heap, &roots[registered]);
		if (status != 0)
			goto cleanup;
	}
	if (uri != NULL)
		roots[0] = &uri->cell;
	status = bind_to_string(realm, args[1], &qualified);
	if (status != 0)
		goto cleanup;
	roots[1] = &qualified->cell;
	status = bind_to_string(realm, args[2], &value);
	if (status != 0)
		goto cleanup;
	roots[2] = &value->cell;

	/* The names are checked and split; the local name keeps its case. */
	status = bind_validate_and_extract(realm, uri, qualified, 2, &prefix, &local);
	if (status != 0)
		goto cleanup;

	/* Keeps the extracted prefix and local name fixed across the DOM mutation. */
	fixed_prefix = NULL;
	if (prefix != NULL) {
		fixed_prefix = vm_string_fix(realm->heap, vm_value_cell(prefix));
		if (fixed_prefix == NULL) {
			status = ENOMEM;
			goto cleanup;
		}
		roots[3] = &fixed_prefix->cell;
	}
	fixed_local = vm_string_fix(realm->heap, vm_value_cell(local));
	if (fixed_local == NULL) {
		status = ENOMEM;
		goto cleanup;
	}
	roots[4] = &fixed_local->cell;

	/*
	 * A document that requires trusted values judges what an attribute that takes one is given: a trusted value as it
	 * is, anything else by its string.  Script may run, so the namespace is taken from its root again after.
	 */
	ns = DOM_NS_NONE;
	if (uri != NULL) {
		ns = DOM_NS_OTHER;
		equal = vm_string_equal_ascii(uri, "http://www.w3.org/1999/xlink");
		if (equal)
			ns = DOM_NS_XLINK;
	}
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &judged);
	vm_pin_local(realm->heap, &held);
	held = args[2];
	judged = vm_value_cell(value);
	is_trusted = bind_trusted_value(held, &kind, &string);
	if (is_trusted)
		judged = held;
	status = bind_trusted_attribute(realm, element, ns, fixed_local, "Failed to execute 'setAttributeNS' on 'Element'", &judged);

	/* An attribute that takes a plain string leaves a trusted value as it is, and the converted string stands. */
	is_string = vm_value_is_string(judged);
	if (status == 0 && is_string) {
		value = (struct vm_string *)vm_value_as_cell(judged);
		roots[2] = &value->cell;
	}
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		goto cleanup;
	if (uri != NULL)
		uri = (struct vm_string *)roots[0];

	/* The attribute is set, or added with the prefix. */
	status = dom_element_set_attribute_uri(element, uri, fixed_prefix, fixed_local, value);

cleanup:
	/* No temporary root outlives this call. */
	while (registered != 0U) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}
	if (status != 0)
		return status;

	/* Succeeded: the attribute is set. */
	return 0;
}

/*
 * Removes the attribute of a namespace and a local name (removeAttributeNS).
 */
int
bind_remove_attribute_ns(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_string *uri;
	struct vm_string *local;
	struct vm_string *fixed_uri;
	struct vm_string *fixed_local;
	int status;

	/* The element, the namespace and the local name. */
	*result = VM_VALUE_UNDEFINED;
	status = attr_element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	status = attr_namespace_arguments(realm, args, count, &uri, &local);
	if (status != 0)
		return status;

	/* Ensures both names stay fixed across attribute removal and mutation observers. */
	fixed_uri = NULL;
	if (uri != NULL) {
		fixed_uri = vm_string_fix(realm->heap, vm_value_cell(uri));
		if (fixed_uri == NULL)
			return ENOMEM;
	}
	fixed_local = vm_string_fix(realm->heap, vm_value_cell(local));
	if (fixed_local == NULL)
		return ENOMEM;

	/* The attribute goes, if the element has it. */
	status = dom_element_remove_attribute_uri(element, fixed_uri, fixed_local);
	if (status != 0)
		return status;

	/* Succeeded: the element does not have the attribute. */
	return 0;
}

/* Finds the Attr a method was called on. */
static int
attr_this(
	struct vm_realm *realm,
	vm_value this_value,
	struct dom_attr **attr)
{
	struct dom_node *node;
	int status;

	/* The node, which must be an Attr. */
	node = bind_node_of(this_value);
	if (node == NULL || node->type != DOM_ATTRIBUTE) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the Attr is found. */
	*attr = (struct dom_attr *)node;
	return 0;
}

/* Reports the namespace URI of the attribute (namespaceURI), or null. */
static int
attr_namespace_uri_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_attr *attr;
	struct dom_attribute *record;
	const char *builtin;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The Attr and its record. */
	status = attr_this(realm, this_value, &attr);
	if (status != 0)
		return status;
	record = dom_attr_record(attr);

	/* The exact URI, or the one the parser's class implies. */
	*result = VM_VALUE_NULL;
	if (record->namespace_uri != NULL) {
		*result = vm_value_cell(record->namespace_uri);
		return 0;
	}
	builtin = dom_namespace_uri_ascii(record->ns);
	if (builtin != NULL) {
		status = bind_string(realm, builtin, result);
		if (status != 0)
			return status;
	}

	/* Succeeded: the namespace is reported. */
	return 0;
}

/* Reports the prefix of the attribute (prefix), or null. */
static int
attr_prefix_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_attr *attr;
	struct vm_string *prefix;
	const char *fixed;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The Attr and the prefix its record is written with. */
	status = attr_this(realm, this_value, &attr);
	if (status != 0)
		return status;
	dom_attribute_prefix(dom_attr_record(attr), &prefix, &fixed);

	/* The prefix, or null. */
	*result = VM_VALUE_NULL;
	if (prefix != NULL) {
		*result = vm_value_cell(prefix);
	} else if (fixed != NULL) {
		status = bind_string(realm, fixed, result);
		if (status != 0)
			return status;
	}

	/* Succeeded: the prefix is reported. */
	return 0;
}

/* Reports the local name of the attribute (localName). */
static int
attr_local_name_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_attr *attr;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The Attr. */
	status = attr_this(realm, this_value, &attr);
	if (status != 0)
		return status;

	/* Succeeded: the local name is reported. */
	*result = vm_value_cell(dom_attr_record(attr)->name);
	return 0;
}

/* Reports the qualified name of the attribute (name). */
static int
attr_name_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_attr *attr;
	struct vm_string *qualified;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The Attr. */
	status = attr_this(realm, this_value, &attr);
	if (status != 0)
		return status;

	/* Its qualified name. */
	status = bind_attribute_qualified(realm, dom_attr_record(attr), &qualified);
	if (status != 0)
		return status;

	/* Succeeded: the name is reported. */
	*result = vm_value_cell(qualified);
	return 0;
}

/* Reports the value of the attribute (value). */
static int
attr_value_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_attr *attr;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The Attr. */
	status = attr_this(realm, this_value, &attr);
	if (status != 0)
		return status;

	/* Succeeded: the value is reported. */
	*result = vm_value_cell(dom_attr_record(attr)->value);
	return 0;
}

/* Sets the value of the attribute (value), which the element it is on sees at once. */
static int
attr_value_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_attr *attr;
	struct vm_string *value;
	vm_value judged;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_argument(realm->heap, &this_value);

	/* The Attr and the new value. */
	*result = VM_VALUE_UNDEFINED;
	status = attr_this(realm, this_value, &attr);
	if (status != 0)
		return status;
	status = bind_to_string(realm, js_argument(args, count, 0), &value);
	if (status != 0)
		return status;

	/* The value of an Attr on an element is judged as that element's attribute; script may run. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &judged);
	judged = vm_value_cell(value);
	if (attr->owner != NULL)
		status = bind_trusted_attribute(realm, attr->owner, attr->self.ns, attr->self.name, "Failed to set the 'value' property on 'Attr'", &judged);

	/* The attribute takes it. */
	if (status == 0)
		status = dom_attr_set_value(attr, (struct vm_string *)vm_value_as_cell(judged));
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the value is set. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Reports the element the attribute is on (ownerElement), or null. */
static int
attr_owner_element_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_attr *attr;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The Attr. */
	status = attr_this(realm, this_value, &attr);
	if (status != 0)
		return status;

	/* An Attr on no element has no owner. */
	if (attr->owner == NULL) {
		*result = VM_VALUE_NULL;
		return 0;
	}

	/* Its element's object. */
	status = bind_wrap(bind_window_of(realm), &attr->owner->node, result);
	if (status != 0)
		return status;

	/* Succeeded: the element is reported. */
	return 0;
}

/* Reports true (specified): an attribute is always specified. */
static int
attr_specified_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_attr *attr;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The Attr. */
	status = attr_this(realm, this_value, &attr);
	if (status != 0)
		return status;

	/* Succeeded: always true. */
	*result = VM_VALUE_TRUE;
	return 0;
}

/* Reports the object of the Attr of a record, making the Attr and the object when needed. */
static int
attr_wrap_record(
	struct bind_window *window,
	struct dom_element *element,
	struct dom_attribute *record,
	struct dom_attr **attr,
	vm_value *value)
{
	struct dom_attr *made;
	int status;

	/* The Attr the record keeps. */
	status = dom_attr_of(element, record, &made);
	if (status != 0)
		return status;

	/* Its object. */
	status = bind_wrap(window, &made->node, value);
	if (status != 0)
		return status;

	/* Succeeded: the Attr and its object are found. */
	if (attr != NULL)
		*attr = made;
	return 0;
}

/* Reports the object of the Attr of a record that may not exist: null when it does not. */
static int
attr_find_or_null(
	struct vm_realm *realm,
	struct dom_element *element,
	struct dom_attribute *record,
	vm_value *result)
{
	int status;

	/* No attribute is null. */
	if (record == NULL) {
		*result = VM_VALUE_NULL;
		return 0;
	}

	/* Otherwise its Attr's object. */
	status = attr_wrap_record(bind_window_of(realm), element, record, NULL, result);
	if (status != 0)
		return status;

	/* Succeeded: the Attr is reported. */
	return 0;
}

/* Makes the qualified name of an attribute, with the prefix its serialization would give. */
static int
attr_qualified(
	struct vm_heap *heap,
	const struct dom_attribute *attribute,
	struct vm_string **qualified)
{
	struct vm_string *prefix;
	struct vm_string *joined;
	struct wb_units units;
	const char *fixed;
	size_t index;
	int status;

	/* The prefix the attribute is written with, if any. */
	dom_attribute_prefix(attribute, &prefix, &fixed);

	/* Without a prefix the local name is the qualified name. */
	if (fixed == NULL && prefix == NULL) {
		*qualified = attribute->name;
		return 0;
	}

	/* Joins the prefix, the colon and the local name in UTF-16 storage. */
	wb_units_init(&units);
	status = 0;
	if (fixed != NULL) {
		/* Appends each ASCII byte of the built-in prefix. */
		for (index = 0; fixed[index] != '\0'; index++) {
			status = wb_units_append_code_point(&units, (unsigned char)fixed[index]);
			if (status != 0)
				break;
		}
	} else {
		status = vm_string_append_units(prefix, &units);
	}
	if (status == 0)
		status = wb_units_append_code_point(&units, ':');
	if (status == 0)
		status = vm_string_append_units(attribute->name, &units);
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}

	/* Allocates a fixed string from the assembled qualified name. */
	joined = vm_string_fixed_units(heap, units.data, units.length);
	wb_units_release(&units);
	if (joined == NULL)
		return ENOMEM;

	/* Succeeded: the caller receives the qualified name. */
	*qualified = joined;
	return 0;
}

/* Finds the element a method was called on. */
static int
attr_element_this(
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

/* Finds the Attr an argument stands for, or throws a TypeError. */
static int
attr_argument(
	struct vm_realm *realm,
	vm_value value,
	struct dom_attr **attr)
{
	struct dom_node *node;
	int status;

	/* The node, which must be an Attr. */
	node = bind_node_of(value);
	if (node == NULL || node->type != DOM_ATTRIBUTE) {
		status = vm_throw_type_error(realm, "The argument is not of type 'Attr'.");
		return status;
	}

	/* Succeeded: the Attr is found. */
	*attr = (struct dom_attr *)node;
	return 0;
}

/*
 * Converts the two arguments of a method that names an attribute by a
 * namespace (null, undefined and the empty string are none) and a local name.
 * Nothing allocates after the conversions, so the results are used at once.
 */
static int
attr_namespace_arguments(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	struct vm_string **uri,
	struct vm_string **local)
{
	struct vm_cell *root;
	vm_value given;
	int status;

	/* Both arguments are required. */
	*uri = NULL;
	*local = NULL;
	if (count < 2U) {
		status = vm_throw_type_error(realm, "The method requires two arguments.");
		return status;
	}

	/* The namespace converts first. */
	given = args[0];
	if (given != VM_VALUE_NULL && given != VM_VALUE_UNDEFINED) {
		status = bind_to_string(realm, given, uri);
		if (status != 0)
			return status;
		if ((*uri)->length == 0)
			*uri = NULL;
	}

	/* It survives the conversion of the local name. */
	root = NULL;
	if (*uri != NULL)
		root = &(*uri)->cell;
	status = vm_heap_add_root(realm->heap, &root);
	if (status != 0)
		return status;
	status = bind_to_string(realm, args[1], local);
	vm_heap_remove_root(realm->heap, &root);
	if (status != 0)
		return status;

	/* Succeeded: both are converted. */
	return 0;
}

/* Puts the Attr given to the element of this_value and reports the one it replaced; prefix starts an exception of the document. */
static int
attr_set_node(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	const char *prefix,
	vm_value *result)
{
	struct dom_element *element;
	struct dom_attr *attr;
	int status;

	/* The element and the Attr, which is required. */
	status = attr_element_this(realm, this_value, &element);
	if (status != 0)
		return status;
	if (count < 1U) {
		status = vm_throw_type_error(realm, "setAttributeNode requires an argument.");
		return status;
	}
	status = attr_argument(realm, args[0], &attr);
	if (status != 0)
		return status;

	/* The Attr goes on, and the one it replaced comes back. */
	status = attr_attach(realm, element, attr, prefix, result);
	if (status != 0)
		return status;

	/* Succeeded: the Attr is on the element. */
	return 0;
}

/*
 * Puts an Attr on an element and reports the Attr it replaced (or null).
 * The replaced Attr is given its object before anything changes, since the
 * notifications that follow can collect an Attr nothing refers to.  A document
 * that requires trusted values judges the value first; prefix starts its
 * exception.
 */
static int
attr_attach(
	struct vm_realm *realm,
	struct dom_element *element,
	struct dom_attr *attr,
	const char *prefix,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_attribute *existing;
	struct dom_attr *replaced;
	struct vm_cell *old_root;
	vm_value old_value;
	vm_value judged;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &old_value);
	vm_pin_local(realm->heap, &judged);

	/* The Attr's value is judged as a string before it goes on; script may run. */
	judged = vm_value_cell(dom_attr_record(attr)->value);
	status = bind_trusted_attribute(realm, element, attr->self.ns, attr->self.name, prefix, &judged);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* An Attr on no element takes the string the judgement left; one on an element is left for the attach to refuse. */
	if (attr->owner == NULL) {
		status = dom_attr_set_value(attr, (struct vm_string *)vm_value_as_cell(judged));
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* The Attr that is to leave is wrapped and kept first. */
	window = bind_window_of(realm);
	old_root = NULL;
	if (attr->owner == NULL) {
		existing = dom_element_find_attribute_same(element, &attr->self);
		if (existing != NULL) {
			status = attr_wrap_record(window, element, existing, NULL, &old_value);
			if (status != 0)
				return vm_pin_return(realm->heap, mark, status);
			old_root = vm_value_as_cell(old_value);
		}
	}
	status = vm_heap_add_root(realm->heap, &old_root);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The Attr goes on. */
	replaced = NULL;
	status = dom_element_attach_attr(element, attr, &replaced);
	if (status == EBUSY) {
		status = bind_throw_dom(realm, "InUseAttributeError", "The attribute is already in use by another element.");
		vm_heap_remove_root(realm->heap, &old_root);
		return vm_pin_return(realm->heap, mark, status);
	}

	/* The Attr that left, or null. */
	if (status == 0) {
		*result = VM_VALUE_NULL;
		if (replaced != NULL)
			status = bind_wrap(window, &replaced->node, result);
	}
	vm_heap_remove_root(realm->heap, &old_root);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the Attr is on the element. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Takes a record off an element and reports its Attr, which keeps the value.
 * The Attr's object is made and kept before the removal's notifications.
 */
static int
attr_detach(
	struct vm_realm *realm,
	struct dom_element *element,
	struct dom_attribute *record,
	vm_value *result)
{
	struct dom_attr *attr;
	struct vm_cell *root;
	int status;

	/* The Attr and its object, which stay alive through the removal. */
	status = attr_wrap_record(bind_window_of(realm), element, record, &attr, result);
	if (status != 0)
		return status;
	root = vm_value_as_cell(*result);
	status = vm_heap_add_root(realm->heap, &root);
	if (status != 0)
		return status;

	/* The record goes. */
	status = dom_element_remove_attribute_record(element, dom_attr_record(attr));
	vm_heap_remove_root(realm->heap, &root);
	if (status != 0)
		return status;

	/* Succeeded: the Attr is off the element. */
	return 0;
}

/* Finds the element a NamedNodeMap method was called on. */
static int
map_this(
	struct vm_realm *realm,
	vm_value this_value,
	struct dom_element **element)
{
	struct vm_object *object;
	struct vm_cell *cell;
	int valid;
	int status;

	/* Only a map object made by this file can be the receiver. */
	valid = vm_value_is_object(this_value);
	if (!valid) {
		status = bind_throw_illegal(realm);
		return status;
	}
	object = vm_object_of(this_value);
	if (object->native_operations != &map_native) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Its element, whose cell the map holds. */
	valid = vm_value_is_cell(object->internal);
	if (!valid) {
		status = bind_throw_illegal(realm);
		return status;
	}
	cell = vm_value_as_cell(object->internal);
	if (!dom_is_node(cell) || ((struct dom_node *)cell)->type != DOM_ELEMENT) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the element is found. */
	*element = (struct dom_element *)cell;
	return 0;
}

/* Supplies the Attr at an index, and the Attr of a visible attribute name; nothing else. */
static int
map_get_own(
	struct vm_object *object,
	vm_value key,
	struct vm_property *property)
{
	struct vm_heap *heap;
	struct dom_element *element;
	struct dom_attribute *record;
	struct vm_string *name;
	vm_value object_value;
	uint32_t index;
	uint32_t attributes;
	size_t mark;
	int visible;
	int status;

	/* An index takes precedence; a missing one never falls through to the names. */
	object = vm_object_now(object);
	element = (struct dom_element *)vm_value_as_cell(object->internal);
	heap = element->node.document->heap;
	mark = vm_pin_enter(heap);
	object_value = vm_value_cell(object);
	vm_pin_argument(heap, &object_value);
	attributes = VM_PROPERTY_CONFIGURABLE;
	if (bind_legacy_index_key(key, &index)) {
		if ((size_t)index >= element->attribute_count)
			return vm_pin_return(heap, mark, 0);
		record = &element->attributes[index];
		attributes |= VM_PROPERTY_ENUMERABLE;
	} else {
		/* Symbols and other keys are ordinary expandos. */
		if (!vm_value_is_string(key))
			return vm_pin_return(heap, mark, 0);
		name = (struct vm_string *)vm_value_as_cell(key);
		if (name->length == 0)
			return vm_pin_return(heap, mark, 0);

		/* The first attribute whose qualified name this is (an HTML element folds the key's case). */
		record = dom_element_find_attribute_qualified(element, name,
		    element->ns == DOM_NS_HTML && element->node.document->content == DOM_CONTENT_HTML);
		if (record == NULL)
			return vm_pin_return(heap, mark, 0);

		/* A property of the object or its prototypes hides the name. */
		visible = bind_legacy_name_visible(heap, vm_object_of(object_value), key);
		if (visible <= 0)
			return vm_pin_return(heap, mark, visible);
	}

	/* The Attr and its object. */
	status = attr_wrap_record(NULL, element, record, NULL, &property->temporary);
	if (status != 0)
		return vm_pin_return(heap, mark, -status);
	property->holder = vm_object_of(object_value);
	property->value = &property->temporary;
	property->attributes = attributes;

	/* Succeeded: the descriptor owns its value until the caller consumes it. */
	return vm_pin_return(heap, mark, 1);
}

/* Lists the indices of the attributes, then their qualified names. */
static int
map_own_keys(
	struct vm_heap *heap,
	struct vm_object *object,
	struct wb_vector *keys)
{
	struct dom_element *element;
	struct vm_string *name;
	struct vm_cell *root;
	vm_value key;
	size_t index;
	size_t position;
	uint16_t unit;
	int fold;
	int skip;
	int visible;
	vm_value object_value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &key);
	object_value = vm_value_cell(object);
	vm_pin_argument(heap, &object_value);

	/* The indices come first. */
	element = (struct dom_element *)vm_value_as_cell(vm_object_now(vm_object_of(object_value))->internal);
	for (index = 0; index < element->attribute_count; index++) {
		key = vm_value_int32((int32_t)index);
		status = wb_vector_push(keys, &key);
		if (status != 0)
			return vm_pin_return(heap, mark, status);
	}

	/* Then each attribute's qualified name. */
	fold = element->ns == DOM_NS_HTML && element->node.document->content == DOM_CONTENT_HTML;
	for (index = 0; index < element->attribute_count; index++) {
		status = attr_qualified(heap, &element->attributes[index], &name);
		if (status != 0)
			return vm_pin_return(heap, mark, status);
		if (name->length == 0)
			continue;

		/* An HTML element's map does not answer to a name with upper case letters. */
		skip = 0;
		for (position = 0; fold && position < name->length; position++) {
			unit = vm_string_at(name, position);
			if (unit >= 'A' && unit <= 'Z')
				skip = 1;
		}
		if (skip)
			continue;

		/* The key is made while the name is kept alive. */
		root = &name->cell;
		status = vm_heap_add_root(heap, &root);
		if (status != 0)
			return vm_pin_return(heap, mark, status);
		status = vm_key_from_string(heap, name, &key);
		vm_heap_remove_root(heap, &root);
		if (status != 0)
			return vm_pin_return(heap, mark, status);

		/* A name that is a property of the object or its prototypes is not listed. */
		visible = bind_legacy_name_visible(heap, vm_object_of(object_value), key);
		if (visible < 0) {
			status = -visible;
			return vm_pin_return(heap, mark, status);
		}
		if (!visible)
			continue;

		/* The VM keeps the first of equal keys. */
		status = wb_vector_push(keys, &key);
		if (status != 0)
			return vm_pin_return(heap, mark, status);
	}

	/* Succeeded: ordinary strings and symbols are appended by the VM afterward. */
	return vm_pin_return(heap, mark, 0);
}

/* Refuses to define an index or a name that belongs to an attribute; expandos stay ordinary. */
static int
map_define(
	struct vm_realm *realm,
	struct vm_object *object,
	vm_value key,
	const struct vm_descriptor *descriptor,
	int *handled,
	int *done)
{
	struct dom_element *element;
	struct vm_property property;
	struct vm_string *name;
	uint32_t index;
	int found;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(descriptor);

	/* Every canonical index refuses a definition, even beyond the current list. */
	*handled = 0;
	*done = 0;
	if (bind_legacy_index_key(key, &index)) {
		*handled = 1;
		return 0;
	}

	/* An ordinary own expando stays independent of the attributes. */
	if (!vm_value_is_string(key))
		return 0;
	found = vm_object_get_own_ordinary(object, key, &property);
	if (found != 0)
		return 0;

	/* A name an attribute answers to has no setter. */
	element = (struct dom_element *)vm_value_as_cell(vm_object_now(object)->internal);
	name = (struct vm_string *)vm_value_as_cell(key);
	if (dom_element_find_attribute_qualified(element, name,
	    element->ns == DOM_NS_HTML && element->node.document->content == DOM_CONTENT_HTML) != NULL)
		*handled = 1;

	/* Succeeded: the VM tells a refusal from an ordinary definition. */
	return 0;
}

/* Keeps an index or a visible name that an attribute answers to; other keys delete as ordinary ones. */
static int
map_delete(
	struct vm_heap *heap,
	struct vm_object *object,
	vm_value key,
	int *handled,
	int *deleted)
{
	struct dom_element *element;
	struct vm_property property;
	uint32_t index;
	int found;

	UNUSED_PARAMETER(heap);

	/* A missing index deletes; a current one stays. */
	*handled = 1;
	*deleted = 1;
	element = (struct dom_element *)vm_value_as_cell(vm_object_now(object)->internal);
	if (bind_legacy_index_key(key, &index)) {
		if ((size_t)index < element->attribute_count)
			*deleted = 0;
		return 0;
	}

	/* A name an attribute currently answers to stays. */
	found = map_get_own(object, key, &property);
	if (found < 0)
		return -found;
	if (found != 0) {
		*deleted = 0;
		return 0;
	}

	/* Anything else is ordinary. */
	*handled = 0;

	/* Succeeded: the VM decides the rest. */
	return 0;
}

/* The map follows its element, so it cannot be sealed. */
static int
map_prevent_extensions(
	struct vm_object *object,
	int *allowed)
{
	UNUSED_PARAMETER(object);

	/* Refusal precedes every integrity operation's flag or descriptor mutation. */
	*allowed = 0;

	/* Succeeded: the VM sees the refusal. */
	return 0;
}

/* Reports how many attributes the element has (length). */
static int
map_length_get(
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
	status = map_this(realm, this_value, &element);
	if (status != 0)
		return status;

	/* Succeeded: the count is reported. */
	*result = vm_value_number((double)element->attribute_count);
	return 0;
}

/* Reports the Attr at an index, or null (item). */
static int
map_item(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	uint32_t index;
	int status;

	/* The element and the index, which is required. */
	status = map_this(realm, this_value, &element);
	if (status != 0)
		return status;
	if (count < 1U) {
		status = vm_throw_type_error(realm, "item requires an argument.");
		return status;
	}
	status = vm_to_uint32(realm, args[0], &index);
	if (status != 0)
		return status;

	/* An index beyond the attributes is null. */
	if ((size_t)index >= element->attribute_count) {
		*result = VM_VALUE_NULL;
		return 0;
	}

	/* The Attr. */
	status = attr_wrap_record(bind_window_of(realm), element, &element->attributes[index], NULL, result);
	if (status != 0)
		return status;

	/* Succeeded: the Attr is reported. */
	return 0;
}

/* Reports the Attr of a qualified name, or null (getNamedItem). */
static int
map_get_named_item(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct dom_attribute *record;
	struct vm_string *name;
	int status;

	/* The element and the name, which is required. */
	status = map_this(realm, this_value, &element);
	if (status != 0)
		return status;
	if (count < 1U) {
		status = vm_throw_type_error(realm, "getNamedItem requires an argument.");
		return status;
	}
	status = bind_to_string(realm, args[0], &name);
	if (status != 0)
		return status;

	/* HTML elements in HTML documents match names in lower case. */
	record = dom_element_find_attribute_qualified(element, name,
	    element->ns == DOM_NS_HTML && element->node.document->content == DOM_CONTENT_HTML);
	status = attr_find_or_null(realm, element, record, result);
	if (status != 0)
		return status;

	/* Succeeded: the Attr is reported. */
	return 0;
}

/* Reports the Attr of a namespace and a local name, or null (getNamedItemNS). */
static int
map_get_named_item_ns(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct dom_attribute *record;
	struct vm_string *uri;
	struct vm_string *local;
	int status;

	/* The element, the namespace and the local name. */
	status = map_this(realm, this_value, &element);
	if (status != 0)
		return status;
	status = attr_namespace_arguments(realm, args, count, &uri, &local);
	if (status != 0)
		return status;

	/* Its Attr, or null. */
	record = dom_element_find_attribute_uri(element, uri, local);
	status = attr_find_or_null(realm, element, record, result);
	if (status != 0)
		return status;

	/* Succeeded: the Attr is reported. */
	return 0;
}

/* Puts an Attr on the element and reports the one it replaced (setNamedItem). */
static int
map_set_named_item(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The Attr goes on. */
	status = map_set_item(realm, this_value, args, count, "Failed to execute 'setNamedItem' on 'NamedNodeMap'", result);
	if (status != 0)
		return status;

	/* Succeeded: the Attr is on the element. */
	return 0;
}

/* The same under its other name (setNamedItemNS), which its exceptions tell. */
static int
map_set_named_item_ns(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The Attr goes on. */
	status = map_set_item(realm, this_value, args, count, "Failed to execute 'setNamedItemNS' on 'NamedNodeMap'", result);
	if (status != 0)
		return status;

	/* Succeeded: the Attr is on the element. */
	return 0;
}

/* Puts the Attr given to the element of a NamedNodeMap and reports the one it replaced; prefix starts an exception of the document. */
static int
map_set_item(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	const char *prefix,
	vm_value *result)
{
	struct dom_element *element;
	struct dom_attr *attr;
	int status;

	/* The element and the Attr, which is required. */
	status = map_this(realm, this_value, &element);
	if (status != 0)
		return status;
	if (count < 1U) {
		status = vm_throw_type_error(realm, "setNamedItem requires an argument.");
		return status;
	}
	status = attr_argument(realm, args[0], &attr);
	if (status != 0)
		return status;

	/* The Attr goes on, and the one it replaced comes back. */
	status = attr_attach(realm, element, attr, prefix, result);
	if (status != 0)
		return status;

	/* Succeeded: the Attr is on the element. */
	return 0;
}

/* Takes the attribute of a qualified name off the element and reports its Attr (removeNamedItem). */
static int
map_remove_named_item(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct dom_attribute *record;
	struct vm_string *name;
	int status;

	/* The element and the name, which is required. */
	status = map_this(realm, this_value, &element);
	if (status != 0)
		return status;
	if (count < 1U) {
		status = vm_throw_type_error(realm, "removeNamedItem requires an argument.");
		return status;
	}
	status = bind_to_string(realm, args[0], &name);
	if (status != 0)
		return status;

	/* An attribute the element lacks cannot be removed. */
	record = dom_element_find_attribute_qualified(element, name,
	    element->ns == DOM_NS_HTML && element->node.document->content == DOM_CONTENT_HTML);
	if (record == NULL) {
		status = bind_throw_dom(realm, "NotFoundError", "The attribute was not found.");
		return status;
	}

	/* The Attr leaves and keeps its value. */
	status = attr_detach(realm, element, record, result);
	if (status != 0)
		return status;

	/* Succeeded: the Attr is off the element. */
	return 0;
}

/* Takes the attribute of a namespace and a local name off the element and reports its Attr (removeNamedItemNS). */
static int
map_remove_named_item_ns(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct dom_attribute *record;
	struct vm_string *uri;
	struct vm_string *local;
	int status;

	/* The element, the namespace and the local name. */
	status = map_this(realm, this_value, &element);
	if (status != 0)
		return status;
	status = attr_namespace_arguments(realm, args, count, &uri, &local);
	if (status != 0)
		return status;

	/* An attribute the element lacks cannot be removed. */
	record = dom_element_find_attribute_uri(element, uri, local);
	if (record == NULL) {
		status = bind_throw_dom(realm, "NotFoundError", "The attribute was not found.");
		return status;
	}

	/* The Attr leaves and keeps its value. */
	status = attr_detach(realm, element, record, result);
	if (status != 0)
		return status;

	/* Succeeded: the Attr is off the element. */
	return 0;
}
