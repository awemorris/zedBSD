/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* Exact native expanded attribute names retain URI identity independently of fast namespace classes. */

#include "dom/dom.h"

#include <errno.h>
#include <string.h>

/* Immutable process-lifetime URIs preserve the legacy parser's exact namespace classes. */
static const char *const attribute_uris[] = {
	NULL,
	"http://www.w3.org/1999/xhtml",
	"http://www.w3.org/2000/svg",
	"http://www.w3.org/1998/Math/MathML",
	"http://www.w3.org/1999/xlink",
	"http://www.w3.org/XML/1998/namespace",
	"http://www.w3.org/2000/xmlns/"
};

static int attribute_namespace_id(const struct vm_string *uri);
static int attribute_qualified_equal(const struct dom_attribute *attribute, const struct vm_string *qualified, int fold);

/*
 * Adds one already validated native attribute only when its actual expanded name is absent.
 */
int
dom_element_add_attribute_uri(
	struct dom_element *element,
	struct vm_string *uri,
	struct vm_string *prefix,
	struct vm_string *name,
	struct vm_string *value)
{
	struct dom_attribute *existing;
	int ns;
	int status;

	/* Invalid embedding arguments cannot publish an unusable native record. */
	if (element == NULL ||
	    name == NULL ||
	    value == NULL)
		return EINVAL;

	/* Namespace absence and the empty URI are the same expanded-name identity. */
	if (uri != NULL) {
		if (uri->length == 0)
			uri = NULL;
	}

	/* Prefix aliases cannot introduce two records for the same URI and local name. */
	existing = dom_element_find_attribute_uri(element, uri, name);
	if (existing != NULL)
		return EEXIST;

	/* Allocate the native attribute using its compatible parser namespace class. */
	ns = attribute_namespace_id(uri);
	status = dom_element_add_attribute(element, ns, prefix, name, value);
	if (status != 0)
		return status;

	/* The array growth and select-state update allocate no VM cells before this owned edge is published. */
	element->attributes[element->attribute_count - 1U].namespace_uri = uri;
	dom_node_barrier(&element->node, uri);

	/* Succeeded: classification, exact namespace and attribute strings share the owning element graph. */
	return 0;
}

/*
 * Finds one actual expanded attribute name by exact URI and local-name characters.
 */
struct dom_attribute *
dom_element_find_attribute_uri(
	const struct dom_element *element,
	const struct vm_string *uri,
	const struct vm_string *name)
{
	struct dom_attribute *attribute;
	size_t index;
	int ns;
	int same;

	/* Optional missing arguments cannot identify an actual attribute. */
	if (element == NULL || name == NULL)
		return NULL;

	/* Normalize empty namespace strings to the same absence used by insertion. */
	if (uri != NULL) {
		if (uri->length == 0)
			uri = NULL;
	}

	/* Classification narrows built-in lookups while exact strings distinguish all arbitrary namespaces. */
	ns = attribute_namespace_id(uri);
	for (index = 0; index < element->attribute_count; index++) {
		/* Skip parser classes which cannot denote the requested namespace. */
		attribute = &element->attributes[index];
		if (attribute->ns != ns)
			continue;

		/* Compare the local name before inspecting arbitrary namespace identities. */
		same = vm_string_equal(attribute->name, name);
		if (!same)
			continue;

		/* Ordinary parser attributes have implicit canonical identities for their built-in classes. */
		if (ns != DOM_NS_OTHER)
			return attribute;

		/* A foreign-class record without its exact URI cannot satisfy this lookup. */
		if (attribute->namespace_uri == NULL)
			continue;

		/* Distinguish foreign namespaces which share the parser's catch-all class. */
		same = vm_string_equal(attribute->namespace_uri, uri);
		if (same)
			return attribute;
	}

	/* Absent: no matching expanded name exists in the native ordered attribute array. */
	return NULL;
}

/* Classifies exact canonical namespace URIs without collapsing arbitrary identity. */
static int
attribute_namespace_id(
	const struct vm_string *uri)
{
	unsigned index;
	int same;

	/* Missing URI represents the absent namespace. */
	if (uri == NULL)
		return DOM_NS_NONE;

	/* Native built-in consumers continue to use their established exact classification. */
	for (index = DOM_NS_HTML; index <= DOM_NS_XMLNS; index++) {
		same = vm_string_equal_ascii(uri, attribute_uris[index]);
		if (same)
			return (int)index;
	}

	/* Succeeded: callers must compare the retained exact URI within this shared foreign class. */
	return DOM_NS_OTHER;
}

/*
 * Classifies a namespace URI: the DOM_NS_* class of a built-in one, or
 * DOM_NS_OTHER; NULL is no namespace.
 */
int
dom_namespace_id(
	const struct vm_string *uri)
{
	int ns;

	/* The same classification the attribute lookups use. */
	ns = attribute_namespace_id(uri);

	/* Succeeded: the class. */
	return ns;
}

/*
 * Reports the URI of a built-in namespace class, or NULL for none or for
 * the shared foreign class (whose URI only the attribute itself knows).
 */
const char *
dom_namespace_uri_ascii(
	int ns)
{
	/* Only the built-in classes have a fixed URI. */
	if (ns < DOM_NS_HTML || ns > DOM_NS_XMLNS)
		return NULL;

	/* Succeeded: the URI of the class. */
	return attribute_uris[ns];
}

/*
 * Finds the record that holds an Attr's attribute: the owner's while it is
 * on an element, its own otherwise.
 */
struct dom_attribute *
dom_attr_record(
	struct dom_attr *attr)
{
	size_t index;

	/* An Attr that is on no element holds its own. */
	if (attr->owner == NULL)
		return &attr->self;

	/* The owner's record that names this Attr. */
	for (index = 0; index < attr->owner->attribute_count; index++) {
		if (attr->owner->attributes[index].attr == attr)
			return &attr->owner->attributes[index];
	}

	/* The owner no longer lists it (it should): the Attr's own record stands. */
	return &attr->self;
}

/*
 * Reports the Attr of a record of an element, making it the first time.
 * The record may move while the Attr is made, so the caller takes it again
 * by index afterwards.
 */
int
dom_attr_of(
	struct dom_element *element,
	struct dom_attribute *record,
	struct dom_attr **attr)
{
	struct dom_attr *made;
	size_t index;

	/* A record keeps its Attr once it has one. */
	if (record->attr != NULL) {
		*attr = record->attr;
		return 0;
	}

	/* Makes the Attr, holding the record's names and value. */
	index = (size_t)(record - element->attributes);
	made = dom_attr_create(element->node.document, record->ns, record->namespace_uri, record->prefix, record->name, record->value);
	if (made == NULL)
		return ENOMEM;

	/* The record and the Attr refer to each other. */
	record = &element->attributes[index];
	record->attr = made;
	made->owner = element;
	dom_node_barrier(&element->node, made);
	*attr = made;

	/* Succeeded: the Attr stands for the record. */
	return 0;
}

/*
 * Gives an Attr a value, reporting the change when it is on an element.
 */
int
dom_attr_set_value(
	struct dom_attr *attr,
	struct vm_string *value)
{
	struct dom_attribute *record;
	int error;

	/* A free Attr just holds the value. */
	if (attr->owner == NULL) {
		attr->self.value = value;
		dom_node_barrier(&attr->node, value);
		return 0;
	}

	/* On an element, the record changes like any attribute does. */
	record = dom_attr_record(attr);
	error = dom_element_change_attribute(attr->owner, record, value);
	if (error != 0)
		return error;

	/* Succeeded: the value is set. */
	return 0;
}

/*
 * Tells the prefix an attribute is written with: its own, or else the one its
 * parser class implies (reported as an ASCII name through fixed).
 */
int
dom_attribute_prefix(
	const struct dom_attribute *attribute,
	struct vm_string **prefix,
	const char **fixed)
{
	/* No prefix by default. */
	*prefix = NULL;
	*fixed = NULL;

	/* No namespace has no prefix. */
	if (attribute->ns == DOM_NS_NONE)
		return 0;

	/* The attribute's own prefix comes first. */
	if (attribute->prefix != NULL && attribute->prefix->length != 0) {
		*prefix = attribute->prefix;
		return 0;
	}

	/* The prefix the built-in classes imply. */
	if (attribute->ns == DOM_NS_XML) {
		*fixed = "xml";
	} else if (attribute->ns == DOM_NS_XLINK) {
		*fixed = "xlink";
	} else if (attribute->ns == DOM_NS_XMLNS) {
		if (!vm_string_equal_ascii(attribute->name, "xmlns"))
			*fixed = "xmlns";
	}

	/* Succeeded: the prefix, if any, is reported. */
	return 0;
}

/*
 * Finds the first attribute, in the element's order, whose qualified name is
 * the one given (with ASCII upper case folded in the argument when asked).
 */
struct dom_attribute *
dom_element_find_attribute_qualified(
	const struct dom_element *element,
	const struct vm_string *qualified,
	int fold)
{
	size_t index;
	int same;

	/* Each attribute's qualified name is compared without making any string. */
	for (index = 0; index < element->attribute_count; index++) {
		same = attribute_qualified_equal(&element->attributes[index], qualified, fold);
		if (same)
			return &element->attributes[index];
	}

	/* The element has no such attribute. */
	return NULL;
}

/*
 * Finds the attribute with the same expanded name (namespace and local name)
 * as a record, which need not belong to the element.
 */
struct dom_attribute *
dom_element_find_attribute_same(
	const struct dom_element *element,
	const struct dom_attribute *identity)
{
	struct dom_attribute *attribute;
	size_t index;
	int same;

	/* An exact URI names a foreign namespace; the lookup distinguishes them. */
	if (identity->namespace_uri != NULL)
		return dom_element_find_attribute_uri(element, identity->namespace_uri, identity->name);

	/* Parser classes compare by class and local name. */
	for (index = 0; index < element->attribute_count; index++) {
		attribute = &element->attributes[index];
		if (attribute->ns != identity->ns)
			continue;
		same = vm_string_equal(attribute->name, identity->name);
		if (!same)
			continue;

		/* A foreign-class record with its own URI is another expanded name. */
		if (attribute->ns == DOM_NS_OTHER)
			continue;
		return attribute;
	}

	/* The element has no such attribute. */
	return NULL;
}

/*
 * Takes the attribute of a namespace and a local name off an element; nothing
 * happens when it has none.
 */
int
dom_element_remove_attribute_uri(
	struct dom_element *element,
	struct vm_string *uri,
	struct vm_string *name)
{
	struct dom_attribute *record;
	int error;

	/* Removing an absent attribute has no mutation to report. */
	record = dom_element_find_attribute_uri(element, uri, name);
	if (record == NULL)
		return 0;

	/* The record goes, and an Attr a script saw for it takes its value. */
	error = dom_element_remove_attribute_record(element, record);
	if (error != 0)
		return error;

	/* Succeeded: the attribute is absent. */
	return 0;
}

/* Tells whether an attribute's qualified name is the characters of a string. */
static int
attribute_qualified_equal(
	const struct dom_attribute *attribute,
	const struct vm_string *qualified,
	int fold)
{
	struct vm_string *prefix;
	const char *fixed;
	size_t position;
	size_t index;
	size_t length;
	uint16_t want;
	uint16_t have;

	/* The prefix the attribute is written with, if any. */
	dom_attribute_prefix(attribute, &prefix, &fixed);
	position = 0;

	/* The prefix and its colon come first. */
	if (fixed != NULL) {
		length = strlen(fixed);
		if (qualified->length < length + 1U)
			return 0;
		for (index = 0; index < length; index++) {
			want = vm_string_at(qualified, index);
			if (fold && want >= 'A' && want <= 'Z')
				want = (uint16_t)(want + 0x20U);
			if (want != (uint16_t)fixed[index])
				return 0;
		}
		want = vm_string_at(qualified, length);
		if (want != ':')
			return 0;
		position = length + 1U;
	} else if (prefix != NULL) {
		if (qualified->length < prefix->length + 1U)
			return 0;
		for (index = 0; index < prefix->length; index++) {
			want = vm_string_at(qualified, index);
			if (fold && want >= 'A' && want <= 'Z')
				want = (uint16_t)(want + 0x20U);
			have = vm_string_at(prefix, index);
			if (want != have)
				return 0;
		}
		want = vm_string_at(qualified, prefix->length);
		if (want != ':')
			return 0;
		position = prefix->length + 1U;
	}

	/* The local name is the rest, exactly. */
	if (qualified->length - position != attribute->name->length)
		return 0;
	for (index = 0; index < attribute->name->length; index++) {
		want = vm_string_at(qualified, position + index);
		if (fold && want >= 'A' && want <= 'Z')
			want = (uint16_t)(want + 0x20U);
		have = vm_string_at(attribute->name, index);
		if (want != have)
			return 0;
	}

	/* Succeeded: the qualified names are the same. */
	return 1;
}
