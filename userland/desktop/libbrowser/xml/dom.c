/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Copies complete validated XML records into actual owning native DOM without resource or script effects.
 */

#include "xml/dom.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* One conversion keeps its owning Document, pending node and fixed name/value strings. */
struct xml_projection {
	struct vm_heap *heap;
	struct dom_document *document;
	struct dom_node *pending;
	struct vm_string *strings[4];
};

/* Immutable process-lifetime URIs identify the exact namespaces with native built-in classifications. */
static const char *const projection_uris[] = {
	NULL,
	"http://www.w3.org/1999/xhtml",
	"http://www.w3.org/2000/svg",
	"http://www.w3.org/1998/Math/MathML",
	"http://www.w3.org/1999/xlink",
	"http://www.w3.org/XML/1998/namespace",
	"http://www.w3.org/2000/xmlns/"
};

static int projection_tree(struct xml_projection *projection, const struct xml_document *model);
static int projection_node(struct xml_projection *projection, struct dom_document *owner, const struct xml_node *source, struct dom_node **created);
static int projection_element(struct xml_projection *projection, struct dom_document *owner, const struct xml_node *source, struct dom_node **created);
static void projection_registry(struct dom_element *element, const struct dom_node *parent);
static int projection_attributes(struct xml_projection *projection, struct dom_element *element, const struct xml_attribute *source);
static int projection_string(struct xml_projection *projection, struct xml_units input, int atom, int optional, unsigned slot, struct vm_string **created);
static int projection_namespace(const struct vm_string *uri);
static void projection_visit(struct vm_visitor *visitor, void *context);

/*
 * Publishes a complete owning native XML Document only after every actual record is copied.
 */
int
xml_document_project(
	struct vm_heap *heap,
	const struct xml_document *model,
	enum dom_document_content content,
	struct dom_document **created)
{
	struct xml_projection projection;
	unsigned index;
	int error;

	/* Invalid embedding arguments cannot create or publish a partially converted Document. */
	if (created == NULL)
		return EINVAL;

	/* Failed projection cannot leave the caller holding a partially converted Document. */
	*created = NULL;

	/* Both allocation storage and a complete source model are required for projection. */
	if (heap == NULL || model == NULL)
		return EINVAL;

	/* Only declared XML processing kinds use this strict native model projection. */
	if (content != DOM_CONTENT_XML &&
	    content != DOM_CONTENT_XHTML &&
	    content != DOM_CONTENT_SVG)
		return EINVAL;

	/* A completed model must have an actual Document root with at least one child. */
	if (model->node.type != XML_DOCUMENT || model->node.first_child == NULL)
		return EINVAL;

	/* Every nullable owner and temporary slot is registered before the first VM allocation. */
	projection.heap = heap;
	projection.document = NULL;
	projection.pending = NULL;
	for (index = 0; index < 4U; index++)
		projection.strings[index] = NULL;
	error = vm_root_add(heap, projection_visit, &projection, VM_ROOT_FIXED_ONLY);
	if (error != 0)
		return error;

	/* This initially unpublished Document owns every connected native node built during conversion. */
	projection.document = dom_document_create(heap);
	if (projection.document == NULL) {
		vm_root_remove(heap, projection_visit, &projection);
		return ENOMEM;
	}

	/* Caller response policy supplies the content kind; root namespace never invents MIME metadata. */
	projection.document->content = content;
	projection.document->xml_standalone = model->standalone.length == 3U && model->standalone.data[0] == 'y';
	if (model->encoding.length != 0) {
		projection.document->xml_encoding = vm_string_fixed_units(heap, model->encoding.data, model->encoding.length);
		if (projection.document->xml_encoding == NULL) {
			vm_root_remove(heap, projection_visit, &projection);
			return ENOMEM;
		}
		vm_heap_barrier(heap, &projection.document->node.cell, projection.document->xml_encoding);
	}

	/* Copy every model record while the newly created native Document remains precisely rooted. */
	error = projection_tree(&projection, model);
	if (error != 0) {
		vm_root_remove(heap, projection_visit, &projection);
		return error;
	}

	/* The complete graph needs no parser input or arena storage after publication. */
	*created = projection.document;
	vm_root_remove(heap, projection_visit, &projection);

	/* Succeeded: caller takes native ownership without an intervening allocation or activation effect. */
	return 0;
}

/* Walks actual source preorder and corresponding native parents without C recursion or a truncating depth cap. */
static int
projection_tree(
	struct xml_projection *projection,
	const struct xml_document *model)
{
	const struct xml_node *source;
	struct dom_node *parent;
	struct dom_node *node;
	struct dom_element *element;
	struct dom_element *host;
	unsigned index;
	int error;

	/* The two parent positions always refer to the same actual ancestor in the source and copied graph. */
	source = model->node.first_child;
	parent = &projection->document->node;
	while (source != NULL) {
		/* Reuse only temporary slots; the connected graph remains rooted through its Document. */
		projection->pending = NULL;
		for (index = 0; index < 4U; index++)
			projection->strings[index] = NULL;

		/* Create one complete unlinked native record before adding it to the protected owner graph. */
		error = projection_node(projection, parent->document, source, &node);
		if (error != 0)
			return error;

		/* Protect the newly allocated record until its native parent owns the connected edge. */
		projection->pending = node;
		dom_append_child(parent, node);
		if (node->type == DOM_ELEMENT)
			projection_registry((struct dom_element *)node, parent);

		/* Actual child edges descend into the complete newly linked native parent (or an HTML template's content fragment). */
		if (source->first_child != NULL) {
			source = source->first_child;
			parent = node;
			if (node->type == DOM_ELEMENT) {
				element = (struct dom_element *)node;
				if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_TEMPLATE && element->content != NULL)
					parent = element->content;
			}
			continue;
		}

		/* Completed last-child branches ascend until the next actual sibling or Document boundary. */
		while (source->next == NULL && source->parent != &model->node) {
			source = source->parent;
			host = dom_fragment_host(parent);
			if (host != NULL) {
				parent = host->node.parent;
			} else {
				parent = parent->parent;
			}
		}

		/* The next actual sibling shares this same retained native parent. */
		source = source->next;
	}

	/* Succeeded: every real model record has exactly one corresponding native record. */
	return 0;
}

/*
 * Gives a copied element the custom element registry of the node it was put
 * under, as the HTML parser does: an HTML element with the
 * customelementregistry attribute has the null one.
 */
static void
projection_registry(
	struct dom_element *element,
	const struct dom_node *parent)
{
	const struct vm_string *attribute;
	int named;
	int wanted;

	/* Only an HTML element's attributes are looked at. */
	named = 0;
	if (element->ns == DOM_NS_HTML && element->attribute_count != 0U) {
		wanted = dom_registry_wanted();
		if (wanted) {
			attribute = dom_attribute_ascii(element, "customelementregistry");
			named = attribute != NULL;
		}
	}

	/* The registry of the place, unless the attribute names the null one. */
	dom_registry_parsed(element, parent, named);
}

/* Copies one actual node while preserving its exact character kind and immutable PI target. */
static int
projection_node(
	struct xml_projection *projection,
	struct dom_document *owner,
	const struct xml_node *source,
	struct dom_node **created)
{
	struct vm_string *target;
	struct vm_string *public_id;
	struct vm_string *system_id;
	struct dom_node *node;
	int error;

	/* Element names and attributes have separate checked temporary string ownership. */
	*created = NULL;
	if (source->type == XML_ELEMENT) {
		error = projection_element(projection, owner, source, created);
		return error;
	}

	/* The native factories copy caller-owned C data; model storage remains valid throughout this call. */
	node = NULL;
	switch (source->type) {
	case XML_TEXT:
		/* Copy normalized model text into the native Document's own character storage. */
		node = dom_text_create(owner, source->value.data, source->value.length);
		break;
	case XML_COMMENT:
		/* Preserve comments as native records without borrowing their parser arena. */
		node = dom_comment_create(owner, source->value.data, source->value.length);
		break;
	case XML_CDATA:
		/* The CDATA factory validates this strict character kind before creating native storage. */
		error = dom_cdata_create(owner, source->value.data, source->value.length, &node);
		if (error != 0)
			return error;
		break;
	case XML_PI:
		/* Retain the immutable instruction target before allocating the native instruction node. */
		error = projection_string(projection, source->name, 0, 0, 0, &target);
		if (error != 0)
			return error;

		/* Copy the instruction body while its independently allocated target is rooted. */
		error = dom_pi_create(owner, target, source->value.data, source->value.length, &node);
		if (error != 0)
			return error;
		break;
	case XML_DOCTYPE:
		/* Retain the DOCTYPE name and identifiers before allocating the native DOCTYPE node. */
		error = projection_string(projection, source->name, 0, 0, 0, &target);
		if (error != 0)
			return error;
		error = projection_string(projection, source->prefix, 0, 0, 1, &public_id);
		if (error != 0)
			return error;
		error = projection_string(projection, source->local, 0, 0, 2, &system_id);
		if (error != 0)
			return error;
		node = dom_doctype_create(owner, target, public_id, system_id);
		break;
	default:
		return EINVAL;
	}

	/* Failed native allocation cannot publish a successful partial model projection. */
	if (node == NULL)
		return ENOMEM;

	/* Publish only a complete independently owned native character record. */
	*created = node;

	/* Succeeded: no native character buffer or target string borrows model data. */
	return 0;
}

/* Copies actual element identity before attributing its complete native expanded-name records. */
static int
projection_element(
	struct xml_projection *projection,
	struct dom_document *owner,
	const struct xml_node *source,
	struct dom_node **created)
{
	struct dom_element *element;
	struct vm_string *local;
	struct vm_string *prefix;
	struct vm_string *uri;
	int ns;
	int error;

	/* Temporary name strings survive all subsequent allocating conversions and native node creation. */
	error = projection_string(projection, source->local, 1, 0, 0, &local);

	/* Copy the optional prefix only when the required local name was retained successfully. */
	if (error == 0)
		error = projection_string(projection, source->prefix, 1, 1, 1, &prefix);

	/* Preserve the actual namespace URI independently of canonical prefix aliases. */
	if (error == 0)
		error = projection_string(projection, source->uri, 0, 1, 2, &uri);
	if (error != 0)
		return error;

	/* Allocate the native element only after all of its expanded-name strings are rooted. */
	ns = projection_namespace(uri);
	element = dom_element_create(owner, ns, local, prefix);
	if (element == NULL)
		return ENOMEM;

	/* The complete unlinked native element owns its names and URI before any attribute VM allocation. */
	projection->pending = &element->node;
	element->namespace_uri = uri;

	/* Attribute allocation can now collect without losing the complete pending element. */
	error = projection_attributes(projection, element, source->attributes);
	if (error != 0)
		return error;

	/* An HTML template element owns an inert DocumentFragment for its parsed children. */
	if (ns == DOM_NS_HTML && element->tag == DOM_TAG_TEMPLATE) {
		element->content = dom_template_content_create(element);
		if (element->content == NULL)
			return ENOMEM;
		dom_node_barrier(&element->node, element->content);
	}

	/* Expose the native element only after its full attribute list has been copied. */
	*created = &element->node;

	/* Succeeded: all actual source attributes belong to this complete pending native element. */
	return 0;
}

/* Copies every normalized attribute using actual URI/local expanded identity rather than prefix aliases. */
static int
projection_attributes(
	struct xml_projection *projection,
	struct dom_element *element,
	const struct xml_attribute *source)
{
	struct vm_string *local;
	struct vm_string *prefix;
	struct vm_string *uri;
	struct vm_string *value;
	int error;

	/* Pending element ownership protects each earlier attribute while temporary slots are reused. */
	while (source != NULL) {
		/* Retain the required local name before copying this attribute's remaining identity. */
		error = projection_string(projection, source->local, 1, 0, 0, &local);

		/* An optional prefix preserves the source spelling without defining namespace identity. */
		if (error == 0)
			error = projection_string(projection, source->prefix, 1, 1, 1, &prefix);

		/* The copied URI supplies the exact native expanded-name namespace. */
		if (error == 0)
			error = projection_string(projection, source->uri, 0, 1, 2, &uri);

		/* Copy the complete normalized value after every name component is retained. */
		if (error == 0)
			error = projection_string(projection, source->value, 0, 0, 3, &value);
		if (error != 0)
			return error;

		/* Link this fully prepared attribute using the ordinary native ownership path. */
		error = dom_element_add_attribute_uri(element, uri, prefix, local, value);
		if (error != 0)
			return error;

		/* Earlier linked attributes stay reachable while the next model record reuses temporary slots. */
		source = source->next;
	}

	/* Succeeded: namespace declarations and ordinary attributes preserve source order and exact values. */
	return 0;
}

/* Copies one model view into an atom or fixed VM string, retaining it before the next allocation. */
static int
projection_string(
	struct xml_projection *projection,
	struct xml_units input,
	int atom,
	int optional,
	unsigned slot,
	struct vm_string **created)
{
	struct vm_string *string;

	/* Missing prefix/namespace is distinct from a required empty attribute or character string. */
	*created = NULL;
	projection->strings[slot] = NULL;
	if (optional && input.length == 0)
		return 0;

	/* Atomize names while making fixed storage for values and namespace URIs so DOM pointers stay valid. */
	if (atom) {
		string = vm_atom_from_units(projection->heap, input.data, input.length);
	} else {
		string = vm_string_fixed_units(projection->heap, input.data, input.length);
	}

	/* Every allocating string operation has explicit failure and precise temporary ownership. */
	if (string == NULL)
		return ENOMEM;

	/* Protect the independent copy before any subsequent native allocation can collect it. */
	projection->strings[slot] = string;
	*created = string;

	/* Succeeded: the copied string is independent of the parser model lifetime. */
	return 0;
}

/* Resolves only exact canonical URI characters to native fast namespace classification. */
static int
projection_namespace(
	const struct vm_string *uri)
{
	unsigned index;
	int same;

	/* Absent namespace remains distinct from every nonempty URI. */
	if (uri == NULL)
		return DOM_NS_NONE;

	/* Compare every built-in namespace by exact retained URI text rather than prefix spelling. */
	for (index = DOM_NS_HTML; index <= DOM_NS_XMLNS; index++) {
		same = vm_string_equal_ascii(uri, projection_uris[index]);
		if (same)
			return (int)index;
	}

	/* Succeeded: exact retained URI distinguishes arbitrary namespaces within this shared class. */
	return DOM_NS_OTHER;
}

/* Visits the fixed DOM nodes and strings held during XML projection. */
static void
projection_visit(
	struct vm_visitor *visitor,
	void *context)
{
	struct xml_projection *projection;
	unsigned index;

	/* Every slot holds either NULL, a fixed DOM node, an atom or a fixed string. */
	projection = context;
	vm_visit_fixed(visitor, projection->document);
	vm_visit_fixed(visitor, projection->pending);
	for (index = 0; index < 4U; index++)
		vm_visit_fixed(visitor, projection->strings[index]);
}

/* Builds an actual error graph whose text records the strict parser's original offset and status. */
int
xml_document_error(
	struct vm_heap *heap,
	const struct xml_error *failure,
	const char *uri,
	enum dom_document_content content,
	struct dom_document **document)
{
	struct dom_document *made;
	struct dom_element *element;
	struct dom_node *text;
	struct vm_string *name;
	struct vm_cell *root;
	struct wb_units units;
	char message[96];
	int length;
	int error;

	/* Prepares nullable ownership before any native construction. */
	*document = NULL;
	root = NULL;
	wb_units_init(&units);
	error = vm_heap_add_root(heap, &root);
	if (error != 0)
		return error;

	/* Creates an error owner without any recovered original child. */
	made = dom_document_create(heap);
	if (made == NULL) {
		error = ENOMEM;
		goto release_graph;
	}

	/* Roots the owner before allocating its error element. */
	root = &made->node.cell;
	made->content = content;
	name = vm_atom_from_ascii(heap, "parsererror");
	if (name == NULL) {
		error = ENOMEM;
		goto release_graph;
	}

	/* Constructs the private error element in the actual native graph. */
	element = dom_element_create(made, DOM_NS_OTHER, name, NULL);
	if (element == NULL) {
		error = ENOMEM;
		goto release_graph;
	}

	/* The rooted Document owns the element before its exact URI is allocated. */
	dom_append_child(&made->node, &element->node);
	element->namespace_uri = vm_string_fixed_utf8(heap, uri, strlen(uri));
	if (element->namespace_uri == NULL) {
		error = ENOMEM;
		goto release_graph;
	}
	dom_node_barrier(&element->node, element->namespace_uri);

	/* Embeds the strict parser's status and offset independently of resource identity. */
	length = snprintf(message, sizeof(message), "XML parse error %d at UTF16 offset %lu", failure->status, (unsigned long)failure->offset);
	if (length < 0) {
		error = EIO;
		goto release_graph;
	}

	/* Refuses any truncation before the reported length can exceed stored bytes. */
	if ((size_t)length >= sizeof(message)) {
		error = EOVERFLOW;
		goto release_graph;
	}

	/* Copies only the actual formatted bytes into temporary UTF-16 storage. */
	if (length > 0) {
		error = wb_utf8_to_units((const unsigned char *)message, (size_t)length, &units);
		if (error != 0)
			goto release_graph;
	}

	/* Creates the native text before publishing the complete error graph. */
	text = dom_text_create(made, units.data, units.length);
	if (text == NULL) {
		error = ENOMEM;
		goto release_graph;
	}

	/* Publishes no original script or recovered partial tree. */
	dom_append_child(&element->node, text);
	*document = made;

release_graph:
	/* Releases temporary representation and root ownership on either outcome. */
	wb_units_release(&units);
	vm_heap_remove_root(heap, &root);
	if (error != 0)
		return error;

	/* Succeeded: the caller receives only the complete private error graph. */
	return 0;
}
