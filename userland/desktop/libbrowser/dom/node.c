/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The nodes of the DOM: making them, linking them into a tree and the
 * collector's view of them (what each refers to, and what each owns).
 */

#include "dom/dom.h"
#include "base/stats.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#if VM_HEAP_NEW
/* Every DOM node begins with the header and tied-object slot of a native body. */
_Static_assert(offsetof(struct dom_node, cell) == offsetof(struct vm_native, cell), "a DOM node begins with its cell header");
_Static_assert(offsetof(struct dom_node, native_object) == offsetof(struct vm_native, object), "a DOM node native_object matches struct vm_native.object");
#endif

static void node_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static void document_finalize(struct vm_heap *heap, struct vm_cell *cell);
static void element_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static void element_finalize(struct vm_heap *heap, struct vm_cell *cell);
static void character_data_finalize(struct vm_heap *heap, struct vm_cell *cell);
static void character_data_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static void character_data_tell(struct vm_heap *heap, size_t before, size_t after);
static void doctype_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static void attr_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static void template_content_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static void shadow_trace(struct vm_visitor *visitor, struct vm_cell *cell);
#if VM_HEAP_NEW
static void document_finalize_native(struct vm_heap *heap, struct vm_native *native);
static void element_finalize_native(struct vm_heap *heap, struct vm_native *native);
static void character_data_finalize_native(struct vm_heap *heap, struct vm_native *native);
static size_t character_data_external(const struct vm_native *native);

/* Base shared native body class for every DOM node kind. */
const struct vm_native_class dom_node_class = {
	{ "dom-node", node_trace, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	NULL,
	NULL,
	0U
};

/* A document, which refers to its children like any node; its finalizer unregisters it from the always-scanned list. */
static const struct vm_native_class document_class = {
	{ "document", node_trace, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	&dom_node_class,
	document_finalize_native,
	NULL,
	0U
};

/* A document fragment (a fragment being parsed or created by script). */
static const struct vm_native_class fragment_class = {
	{ "document-fragment", node_trace, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	&dom_node_class,
	NULL,
	NULL,
	0U
};

/* A template's contents fragment, which also refers to its host template element. */
static const struct vm_native_class template_content_class = {
	{ "template-content", template_content_trace, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	&dom_node_class,
	NULL,
	NULL,
	0U
};

/* A shadow root, which also refers to its host and adopted sheets. */
static const struct vm_native_class shadow_class = {
	{ "shadow-root", shadow_trace, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	&dom_node_class,
	NULL,
	NULL,
	0U
};

/* An element, which also refers to its names, attributes, template contents, media source and layout observers. */
static const struct vm_native_class element_class = {
	{ "element", element_trace, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	&dom_node_class,
	element_finalize_native,
	NULL,
	0U
};

/* A native character node owns its C data buffer, reports its external size, and traces its optional PI target. */
static const struct vm_native_class character_data_class = {
	{ "character-data", character_data_trace, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	&dom_node_class,
	character_data_finalize_native,
	character_data_external,
	0U
};

/* A DOCTYPE node, which also refers to its strings. */
static const struct vm_native_class doctype_class = {
	{ "document-type", doctype_trace, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	&dom_node_class,
	NULL,
	NULL,
	0U
};

/* An Attr, which also refers to its owner element and its names and value. */
static const struct vm_native_class attr_class = {
	{ "attr", attr_trace, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	&dom_node_class,
	NULL,
	NULL,
	0U
};
#else
/* A document, which refers to its children like any node; its finalizer is eager (no lazy sweep), as it edits the heap's list of the cells scanned always. */
static const struct vm_cell_type document_type = { "document", node_trace, document_finalize, VM_CELL_PRETENURE };

/* A document fragment (a template's contents, a fragment being parsed). */
static const struct vm_cell_type fragment_type = { "document-fragment", node_trace, NULL, VM_CELL_PRETENURE };
static const struct vm_cell_type template_content_type = { "template-content", template_content_trace, NULL, VM_CELL_PRETENURE };

/* A shadow root, which also refers to its host. */
static const struct vm_cell_type shadow_type = { "shadow-root", shadow_trace, NULL, VM_CELL_PRETENURE };

/* An element, which also refers to its names, attributes and template contents. */
static const struct vm_cell_type element_type = { "element", element_trace, element_finalize, VM_CELL_PRETENURE };

/* A native character node owns its C data buffer and traces its optional PI target. */
static const struct vm_cell_type character_data_type = { "character-data", character_data_trace, character_data_finalize, VM_CELL_PRETENURE };

/* A DOCTYPE node, which also refers to its strings. */
static const struct vm_cell_type doctype_type = { "document-type", doctype_trace, NULL, VM_CELL_PRETENURE };

/* An Attr, which also refers to its owner element and its names and value. */
static const struct vm_cell_type attr_type = { "attr", attr_trace, NULL, VM_CELL_PRETENURE };
#endif

static int node_is_style_element(const struct dom_node *node);
static void node_style_reset(struct dom_node *node);
static void node_style_text_changed(struct dom_node *node);
static void node_style_reset_tree(struct dom_node *root, int detaching);
static void node_note_text(struct dom_node *node, size_t old_length);
#if VM_HEAP_NEW
static struct dom_node *node_alloc(struct dom_document *document, const struct vm_native_class *node_class, size_t size, int node_type);
#else
static struct dom_node *node_alloc(struct dom_document *document, const struct vm_cell_type *type, size_t size, int node_type);
#endif
static struct dom_node *character_data_create(struct dom_document *document, int node_type, const uint16_t *units, size_t length);
static int node_set_attribute(struct dom_element *element, struct vm_string *name, struct vm_string *value, int *committed);
static int node_attribute_notify(struct dom_element *element, struct vm_string *name, int ns, struct vm_string *namespace_uri, struct vm_string *old_value);
static void node_attribute_changed(struct dom_element *element, int ns, const struct vm_string *name, const struct vm_string *old_value);
static void node_nonces_hide(struct dom_node *root);
static struct dom_attribute *node_nonce_attribute(const struct dom_element *element);
static int node_style_judge(struct dom_element *element);
static void node_note_url(struct dom_element *element, const struct vm_string *name);
static void node_keep(struct dom_document *document, const struct dom_node *parent, struct dom_node *child);

/*
 * The steps up to the root of a tree after which the document keeps it (dom_tree_root_changing), and how far above the
 * node the walk began at the node is that it is kept for.
 */
#define NODE_ROOT_FAR	16U
#define NODE_ROOT_BEHIND	8U

/*
 * The most subtrees, nodes in them and character units of their text (held outside the heap) a document keeps for
 * the layouts made before (more are lost: kept_lost).
 */
#define NODE_KEPT_MAX 4096U
#define NODE_KEPT_NODES_MAX 16384U
#define NODE_KEPT_UNITS_MAX 4194304U

/*
 * The serial of the last node taken out of any document's tree, and of the last loss of kept subtrees.  It only
 * increases, for the life of the program; any thread takes one with an atomic increment.
 */
static uint64_t node_detach_serial;

/*
 * Makes an empty document in a heap, in no-quirks mode.
 */
struct dom_document *
dom_document_create(
	struct vm_heap *heap)
{
	struct dom_document *document;

	/* Allocates the document's cell. */
#if VM_HEAP_NEW
	document = (struct dom_document *)(void *)vm_native_new(heap, &document_class, sizeof(*document));
#else
	document = vm_heap_alloc(heap, &document_type, sizeof(*document));
#endif
	if (document == NULL)
		return NULL;

	/* Every collection of the young cells traces the document whole, so the stores into it take no barrier. */
	if (vm_heap_scan_always(heap, &document->node.cell) != 0)
		return NULL;

	/* The document is its own document. */
	document->node.type = DOM_DOCUMENT;
	document->node.document = document;
	document->heap = heap;
	document->quirks = DOM_NO_QUIRKS;
	document->content = DOM_CONTENT_HTML;
	document->character_set = 0;

	/* A binding owner installs mutation notification only after attaching its Window. */
	document->attribute_changed = NULL;

	/* Succeeded: the document is empty. */
	return document;
}

/*
 * Makes an element of a namespace with a local name (an atom) and, for
 * foreign content, a prefix.
 */
struct dom_element *
dom_element_create(
	struct dom_document *document,
	int ns,
	struct vm_string *local_name,
	struct vm_string *prefix)
{
	struct dom_element *element;
	struct wb_units lower;
	uint16_t unit;
	size_t index;
	int error;

	/* Allocates the element's cell. */
#if VM_HEAP_NEW
	element = (struct dom_element *)node_alloc(document, &element_class, sizeof(*element), DOM_ELEMENT);
#else
	element = (struct dom_element *)node_alloc(document, &element_type, sizeof(*element), DOM_ELEMENT);
#endif
	if (element == NULL)
		return NULL;
	wb_stats_memory_add(WB_MEMORY_DOM, (int64_t)sizeof(*element));

	/* Records the names, and when the element was made. */
	element->local_name = local_name;
	element->prefix = prefix;
	element->ns = (uint16_t)ns;
	element->created = document->generation;
	element->url_epoch = document->url_epoch;

	/* Finds the tag number (HTML tags require exact lowercase; SVG names like foreignObject fold). */
	wb_units_init(&lower);
	error = wb_units_reserve(&lower, local_name->length);
	if (error == 0) {
		for (index = 0; index < local_name->length; index++) {
			unit = vm_string_at(local_name, index);
			if (ns != DOM_NS_HTML && unit >= 'A' && unit <= 'Z')
				unit = (uint16_t)(unit + 0x20U);
			lower.data[index] = unit;
		}

		/* The name is complete; its tag number is looked up. */
		lower.length = local_name->length;
		element->tag = (uint16_t)dom_tag_lookup(lower.data, lower.length);
	}

	/* Frees the folded copy. */
	wb_units_release(&lower);

	/* An SVG foreignObject is noted for the document (its svgs' boxes are looked into only then). */
	if (ns == DOM_NS_SVG && element->tag == DOM_TAG_FOREIGNOBJECT)
		document->svg_foreign_seen = 1;

	/* So is a marquee (the page looks for marquees to move only then). */
	if (ns == DOM_NS_HTML && element->tag == DOM_TAG_MARQUEE)
		document->marquee_seen = 1;

	/* Marks elements whose subtrees need option, image or inline-style maintenance on mutation. */
	if (ns == DOM_NS_HTML && element->tag == DOM_TAG_OPTION)
		element->node.flags |= DOM_NODE_HAS_OPTION;
	if ((ns == DOM_NS_HTML && element->tag == DOM_TAG_IMG) || (ns == DOM_NS_SVG && element->tag == DOM_TAG_IMAGE))
		element->node.flags |= DOM_NODE_IMAGE_PENDING;
	if (((ns == DOM_NS_HTML || ns == DOM_NS_SVG) && element->tag == DOM_TAG_STYLE) ||
	    (ns == DOM_NS_HTML && element->tag == DOM_TAG_LINK))
		element->node.flags |= DOM_NODE_HAS_STYLE;
	if (ns == DOM_NS_HTML && element->tag == DOM_TAG_DETAILS)
		element->node.flags |= DOM_NODE_HAS_DETAILS;

	/* An element that waits for a custom element definition is counted. */
	dom_custom_count(element, document, 1);

	/* A document with a registry of its own gives it to the elements it makes. */
	if ((document->node.flags & DOM_NODE_REGISTRY_OWN) != 0U)
		dom_registry_set(&element->node, document->registry, 0);

	/* Succeeded: the element is detached and has no attributes. */
	return element;
}

/*
 * Makes a text node holding length units.
 */
struct dom_node *
dom_text_create(
	struct dom_document *document,
	const uint16_t *units,
	size_t length)
{
	struct dom_node *node;

	/* Makes a character data node of the text kind. */
	node = character_data_create(document, DOM_TEXT, units, length);
	if (node == NULL)
		return NULL;

	/* Succeeded: the text is detached. */
	return node;
}

/*
 * Makes a comment node holding length units.
 */
struct dom_node *
dom_comment_create(
	struct dom_document *document,
	const uint16_t *units,
	size_t length)
{
	struct dom_node *node;

	/* Makes a character data node of the comment kind. */
	node = character_data_create(document, DOM_COMMENT, units, length);
	if (node == NULL)
		return NULL;

	/* Succeeded: the comment is detached. */
	return node;
}

/*
 * Makes a DOCTYPE node.
 */
struct dom_node *
dom_doctype_create(
	struct dom_document *document,
	struct vm_string *name,
	struct vm_string *public_id,
	struct vm_string *system_id)
{
	struct dom_doctype *doctype;
	struct vm_cell *roots[3];
	unsigned index;
	unsigned registered;
	int error;

	/* A collector during node allocation must retain all supplied identifiers. */
	roots[0] = &name->cell;
	roots[1] = &public_id->cell;
	roots[2] = &system_id->cell;
	doctype = NULL;
	registered = 0;
	error = 0;
	for (index = 0; index < 3U; index++) {
		error = vm_heap_add_root(document->heap, &roots[index]);
		if (error != 0)
			goto cleanup;
		registered++;
	}

	/* Allocates the node's cell. */
#if VM_HEAP_NEW
	doctype = (struct dom_doctype *)node_alloc(document, &doctype_class, sizeof(*doctype), DOM_DOCUMENT_TYPE);
#else
	doctype = (struct dom_doctype *)node_alloc(document, &doctype_type, sizeof(*doctype), DOM_DOCUMENT_TYPE);
#endif
	if (doctype == NULL) {
		error = ENOMEM;
		goto cleanup;
	}

	/* Records the name and the identifiers. */
	doctype->name = name;
	doctype->public_id = public_id;
	doctype->system_id = system_id;

cleanup:
	/* The completed node traces its identifiers after these temporary roots leave. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(document->heap, &roots[registered]);
	}

	/* A failed root registration or node allocation publishes no DocumentType. */
	if (error != 0)
		return NULL;

	/* Succeeded: the DOCTYPE is detached. */
	return &doctype->node;
}

/*
 * Makes an empty document fragment.
 */
struct dom_node *
dom_fragment_create(
	struct dom_document *document)
{
	struct dom_node *fragment;

	/* Allocates the fragment's cell. */
#if VM_HEAP_NEW
	fragment = node_alloc(document, &fragment_class, sizeof(*fragment), DOM_DOCUMENT_FRAGMENT);
#else
	fragment = node_alloc(document, &fragment_type, sizeof(*fragment), DOM_DOCUMENT_FRAGMENT);
#endif
	if (fragment == NULL)
		return NULL;

	/* Succeeded: the fragment is empty. */
	return fragment;
}

/*
 * Reports the document the contents of a document's templates are of (the
 * appropriate template contents owner document), making it the first time:
 * a document with no view, of the same kind, that is its own.  NULL when
 * memory ran out.
 */
struct dom_document *
dom_template_owner(
	struct dom_document *document)
{
	struct dom_document *owner;

	/* Such a document, or one that has it already. */
	if (document->template_inert)
		return document;
	if (document->template_owner != NULL)
		return document->template_owner;

	/* A new one, which takes the binding's hooks but not the page's. */
	owner = dom_document_create(document->heap);
	if (owner == NULL)
		return NULL;
	owner->template_inert = 1;
	owner->content = document->content == DOM_CONTENT_HTML ? DOM_CONTENT_HTML : DOM_CONTENT_XML;
	document->template_owner = owner;
	dom_document_hooks_follow(document);
	return owner;
}

/*
 * Gives the document its templates' contents are of the binding's hooks the
 * document has now (prototypes, view, attribute mutation, slot signals, context), as it takes them
 * after it may have made that one.  A document with none has nothing to do.
 */
void
dom_document_hooks_follow(
	struct dom_document *document)
{
	struct dom_document *owner;

	/* Only a document that made one has one to follow it. */
	owner = document->template_owner;
	if (owner == NULL)
		return;
	owner->binding_prototypes = document->binding_prototypes;
	owner->attribute_changed = document->attribute_changed;
	owner->style_admitted = document->style_admitted;
	owner->color_sanitize = document->color_sanitize;
	owner->style_elem_governed = document->style_elem_governed;
	owner->script_texts_kept = document->script_texts_kept;
	owner->slot_changed = document->slot_changed;
	owner->context = document->context;
	owner->template_view = document->view;
}

/*
 * Makes the empty contents of a template element.
 */
struct dom_node *
dom_template_content_create(
	struct dom_element *host)
{
	struct dom_template_content *content;
	struct dom_document *owner;
	struct vm_cell *host_root;
	int error;

	/* The host stays alive while the contents are allocated. */
	host_root = &host->node.cell;
	error = vm_heap_add_root(host->node.document->heap, &host_root);
	if (error != 0)
		return NULL;
	owner = dom_template_owner(host->node.document);
	content = NULL;
	if (owner != NULL) {
#if VM_HEAP_NEW
		content = (struct dom_template_content *)node_alloc(owner, &template_content_class, sizeof(*content), DOM_DOCUMENT_FRAGMENT);
#else
		content = (struct dom_template_content *)node_alloc(owner, &template_content_type, sizeof(*content), DOM_DOCUMENT_FRAGMENT);
#endif
	}
	vm_heap_remove_root(host->node.document->heap, &host_root);
	if (content == NULL)
		return NULL;

	/* Succeeded: the contents belong to their template. */
	content->host = host;
	return &content->node;
}

/*
 * Makes an Attr that is on no element: the name (an atom), prefix, namespace
 * and value are those the attribute will have.
 */
struct dom_attr *
dom_attr_create(
	struct dom_document *document,
	int ns,
	struct vm_string *namespace_uri,
	struct vm_string *prefix,
	struct vm_string *name,
	struct vm_string *value)
{
	struct dom_attr *attr;
	struct vm_cell *roots[4];
	unsigned index;
	unsigned registered;
	int error;

	/* A collector during the allocation must retain every string the Attr will hold. */
	roots[0] = &name->cell;
	roots[1] = &value->cell;
	roots[2] = NULL;
	roots[3] = NULL;
	if (prefix != NULL)
		roots[2] = &prefix->cell;
	if (namespace_uri != NULL)
		roots[3] = &namespace_uri->cell;
	registered = 0;
	error = 0;
	for (index = 0; index < 4U; index++) {
		error = vm_heap_add_root(document->heap, &roots[index]);
		if (error != 0)
			break;
		registered++;
	}

	/* Allocates the node's cell. */
	attr = NULL;
	if (error == 0) {
#if VM_HEAP_NEW
		attr = (struct dom_attr *)node_alloc(document, &attr_class, sizeof(*attr), DOM_ATTRIBUTE);
#else
		attr = (struct dom_attr *)node_alloc(document, &attr_type, sizeof(*attr), DOM_ATTRIBUTE);
#endif
	}

	/* Records what the attribute is, while it belongs to no element. */
	if (attr != NULL) {
		attr->owner = NULL;
		attr->self.name = name;
		attr->self.prefix = prefix;
		attr->self.value = value;
		attr->self.namespace_uri = namespace_uri;
		attr->self.ns = ns;
		attr->self.attr = NULL;
	}

	/* The completed node traces the strings after these temporary roots leave. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(document->heap, &roots[registered]);
	}

	/* Succeeded (or failed to allocate: NULL). */
	return attr;
}

/*
 * Appends a node as the last child of parent, taking it from where it was.
 */
void
dom_append_child(
	struct dom_node *parent,
	struct dom_node *child)
{
	/* Inserting before nothing appends. */
	dom_insert_before(parent, child, NULL);
}

/*
 * The write barrier after the links around a child changed, while its own
 * links still name its neighbours: each of the four may have gained one of
 * the others.
 */
static void
node_link_barrier(
	struct dom_node *parent,
	struct dom_node *child)
{
	struct vm_heap *heap;

	/* The child names its parent and neighbours, and the parent one of them. */
	heap = parent->document->heap;
	vm_heap_barrier(heap, &child->cell, parent);
	vm_heap_barrier(heap, &parent->cell, child);
	if (child->previous != NULL) {
		vm_heap_barrier(heap, &child->cell, child->previous);
		vm_heap_barrier(heap, &child->previous->cell, child);
	}
	if (child->next != NULL) {
		vm_heap_barrier(heap, &child->cell, child->next);
		vm_heap_barrier(heap, &child->next->cell, child);
	}
}

/*
 * Inserts a node into parent before reference (at the end when reference
 * is NULL), taking it from where it was.
 */
void
dom_insert_before(
	struct dom_node *parent,
	struct dom_node *child,
	struct dom_node *reference)
{
	/* A node that has a parent leaves it first. */
	if (child->parent != NULL)
		dom_remove(child);

	/* Links the node between reference's previous sibling and reference. */
	dom_tree_root_forget(parent->document, child);
	child->parent = parent;
	child->next = reference;
	if (reference != NULL) {
		child->previous = reference->previous;
		reference->previous = child;
	} else {
		child->previous = parent->last_child;
		parent->last_child = child;
	}

	/* The node before it now leads to it, or it is the first child. */
	if (child->previous != NULL) {
		child->previous->next = child;
	} else {
		parent->first_child = child;
	}
	node_link_barrier(parent, child);
	dom_node_propagate_flags(parent, child->flags & DOM_NODE_SUBTREE_MASK);
	dom_changes_linked(child);

	/* A child-list change or new connection retires current inline source identities. */
	node_style_reset(parent);
	node_style_reset_tree(child, 0);

	/* The nonces of a document whose policy a header gave are out of its attributes before anything sees the insertion. */
	if (parent->document->nonce_hidden != NULL && !parent->document->moving && dom_is_connected(parent))
		node_nonces_hide(child);

	/* Repair live boundaries before any option, layout or host observer sees the insertion. */
	dom_insertion_notify(parent->document, child);
	if (parent->document->inserted != NULL && !parent->document->moving)
		parent->document->inserted(parent->document->inserted_context, child);

	/* Reconcile option owners after the complete incoming subtree has its final links. */
	dom_select_tree_changed(child);

	/* The tree changed: the document's style and layout are out of date. */
	dom_note_change(parent, DOM_CHANGE_CHILDREN, child, NULL);

	/* The slots the node goes into or holds are assigned again. */
	dom_slots_inserted(parent, child);
}

/*
 * Hides the nonces of a document a header gave a Content-Security-Policy: those of its elements now, and those of
 * every element connected to it later.  A style sheet or a script that reads the attribute finds it empty; the nonce
 * property and the policies read the nonce kept beside it.  Returns 0, or ENOMEM.
 */
int
dom_nonces_hide(
	struct dom_document *document)
{
	/* Once is enough. */
	if (document->nonce_hidden != NULL)
		return 0;

	/* The value the attributes take, made here so that an insertion allocates nothing. */
	document->nonce_hidden = vm_atom_from_ascii(document->heap, "");
	if (document->nonce_hidden == NULL)
		return ENOMEM;
	dom_node_barrier(&document->node, document->nonce_hidden);

	/* The elements a parser inserted before the policies were known. */
	node_nonces_hide(&document->node);
	return 0;
}

/* Moves the nonce of every HTML, SVG and MathML element of a connected subtree out of its attribute.  No change of an attribute is told. */
static void
node_nonces_hide(
	struct dom_node *root)
{
	struct dom_attribute *attribute;
	struct dom_element *element;
	struct dom_node *node;

	for (node = root; node != NULL; node = dom_shadow_following(node, root)) {
		if (node->type != DOM_ELEMENT)
			continue;
		element = (struct dom_element *)node;
		if (element->ns != DOM_NS_HTML && element->ns != DOM_NS_SVG && element->ns != DOM_NS_MATHML)
			continue;
		attribute = node_nonce_attribute(element);
		if (attribute == NULL || attribute->value->length == 0U)
			continue;

		/* A nonce its property was given stays. */
		if (element->nonce == NULL) {
			element->nonce = attribute->value;
			dom_node_barrier(node, element->nonce);
		}
		attribute->value = node->document->nonce_hidden;
		dom_node_barrier(node, attribute->value);
	}
}

/* Gives an element's nonce: the one kept beside its attribute, else the attribute's value (NULL: it has none). */
struct vm_string *
dom_element_nonce(
	const struct dom_element *element)
{
	const struct dom_attribute *attribute;

	if (element->nonce != NULL)
		return element->nonce;
	attribute = node_nonce_attribute(element);
	if (attribute == NULL)
		return NULL;
	return attribute->value;
}

/* Finds an element's nonce attribute (NULL: it has none). */
static struct dom_attribute *
node_nonce_attribute(
	const struct dom_element *element)
{
	struct dom_attribute *attribute;
	size_t index;
	int same;

	for (index = 0; index < element->attribute_count; index++) {
		attribute = &element->attributes[index];
		if (attribute->ns != DOM_NS_NONE)
			continue;
		same = vm_string_equal_ascii(attribute->name, "nonce");
		if (same)
			return attribute;
	}

	/* None. */
	return NULL;
}

/*
 * Moves a node inside its tree, before reference (NULL for the end; node
 * itself stands for its next sibling), without taking it out of its document.
 * The caller has checked that the move keeps the hierarchy.  What the node holds
 * stays as it is (child documents, focus, the top layer, scroll offsets,
 * animations and the marks of what has been read), while live ranges and node
 * iterators, the table of names, slots, the owners of options and the styles
 * are repaired as for a removal and an insertion.
 */
void
dom_move_before(
	struct dom_node *parent,
	struct dom_node *child,
	struct dom_node *reference)
{
	struct dom_document *document;
	int moving;

	/* A node moved before itself goes before its next sibling. */
	if (reference == child)
		reference = child->next;

	/* The removal and the insertion know they are one move; a caller that set the mark keeps it. */
	document = parent->document;
	moving = document->moving;
	document->moving = 1;
	dom_insert_before(parent, child, reference);
	document->moving = moving;
}

/*
 * Marks node and its ancestors with subtree-presence flags (DOM_NODE_HAS_OPTION,
 * DOM_NODE_IMAGE_PENDING, DOM_NODE_HAS_STYLE, DOM_NODE_HAS_DETAILS), stopping
 * as soon as an ancestor already carries every requested bit.
 * DOM_NODE_IMAGE_PENDING also crosses shadow roots to their hosts because image
 * insertion walks in shadow-including tree order.
 */
void
dom_node_propagate_flags(
	struct dom_node *node,
	uint32_t bits)
{
	struct dom_node *walk;
	struct dom_shadow_root *shadow;
	uint32_t tree_bits;

	/* Ordinary tree-order presence flags stop at shadow boundaries. */
	tree_bits = bits & (DOM_NODE_HAS_OPTION | DOM_NODE_HAS_STYLE | DOM_NODE_HAS_DETAILS);
	if (tree_bits != 0U) {
		for (walk = node; walk != NULL && (walk->flags & tree_bits) != tree_bits; walk = walk->parent)
			walk->flags |= tree_bits;
	}

	/* Shadow-including pending-image flag crosses shadow roots to their hosts. */
	if ((bits & DOM_NODE_IMAGE_PENDING) != 0U) {
		walk = node;
		while (walk != NULL && (walk->flags & DOM_NODE_IMAGE_PENDING) == 0U) {
			walk->flags |= DOM_NODE_IMAGE_PENDING;
			if (walk->parent != NULL) {
				walk = walk->parent;
			} else {
				shadow = dom_shadow_of(walk);
				walk = shadow != NULL ? &shadow->host->node : NULL;
			}
		}
	}
}

/*
 * Takes a node out of its parent (nothing happens when it has none).
 */
void
dom_remove(
	struct dom_node *child)
{
	struct dom_node *parent;
	struct dom_node *next;

	/* A detached node stays as it is. */
	parent = child->parent;
	if (parent == NULL)
		return;

	/* A layout made before may hold it: the document keeps it while asked to (a moving node stays in the tree). */
	if (parent->document->keep_removed && !parent->document->moving)
		node_keep(parent->document, parent, child);

	/* A node taken out of a template's contents stays of their inert document. */
	if (dom_template_inert(parent) && !parent->document->moving)
		child->flags |= DOM_NODE_TEMPLATE_INERT;

	/* Repairs weak traversal positions while every original DOM link remains available. */
	dom_removal_notify(child->document, child);

	/* Retires any child browsing contexts before their connection disappears (a moving node keeps them). */
	if (child->document->removed != NULL && !child->document->moving)
		child->document->removed(child->document, child);

	/* Joins its neighbours, or moves the parent's ends past it. */
	dom_changes_unlinking(child);
	next = child->next;
	if (child->previous != NULL) {
		child->previous->next = child->next;
	} else {
		parent->first_child = child->next;
	}

	/* The node after it now follows the node before it, or the node before it is the last child. */
	if (child->next != NULL) {
		child->next->previous = child->previous;
	} else {
		parent->last_child = child->previous;
	}
	node_link_barrier(parent, child);

	/* The node is detached. */
	dom_tree_root_forget(parent->document, child);
	child->parent = NULL;
	child->previous = NULL;
	child->next = NULL;

	/* A control the parser gave to a form that did not go out with it has none from now on (a moving node keeps it). */
	if (parent->document->parser_forms != 0U && !parent->document->moving)
		dom_form_parser_leaves(child);

	/* Removed styles and their old parent's child-list changes retire current source identities (a moving node is not read again). */
	node_style_reset(parent);
	node_style_reset_tree(child, !parent->document->moving);

	/* Repair old and new option owners after the complete removed subtree is detached; a moving one is repaired once it is in. */
	if (!parent->document->moving)
		dom_select_tree_changed(child);

	/* The tree changed: the document's style and layout are out of date (the child's place told while it is recorded). */
	parent->document->removing = child;
	parent->document->removing_next = next;
	dom_note_change(parent, DOM_CHANGE_CHILDREN, child, NULL);
	parent->document->removing = NULL;
	parent->document->removing_next = NULL;

	/* The slots the node leaves or holds are assigned again. */
	dom_slots_removed(parent, child);
}

/*
 * Keeps a node a parent loses for the layouts made before, when one may hold it: the parent is in the document's
 * trees, or in a subtree the document keeps.  More than the document may keep are lost (kept_lost).
 */
static void
node_keep(
	struct dom_document *document,
	const struct dom_node *parent,
	struct dom_node *child)
{
	const struct dom_element *element;
	const struct dom_node *walk;
	struct dom_kept *grown;
	size_t nodes;
	size_t units;
	size_t room;
	int heavy;

	/* Up the shadow-including ancestors, to the document or a kept subtree. */
	walk = parent;
	while (walk != NULL && (walk->flags & DOM_NODE_KEPT) == 0U && walk != &document->node) {
		if (walk->parent != NULL)
			walk = walk->parent;
		else
			walk = dom_shadow_of(walk) != NULL ? &dom_shadow_of(walk)->host->node : NULL;
	}
	if (walk == NULL)
		return;

	/*
	 * The nodes it holds and the units of their text, counted no further than the budget left; an element that
	 * holds more outside the heap (a canvas, an image, a media element or a plugin) is not kept.
	 */
	nodes = 0;
	units = 0;
	heavy = 0;
	walk = child;
	while (walk != NULL && !heavy && document->kept_nodes + nodes <= NODE_KEPT_NODES_MAX &&
	    document->kept_units + units <= NODE_KEPT_UNITS_MAX) {
		nodes++;
		if (walk->type == DOM_TEXT || walk->type == DOM_CDATA_SECTION || walk->type == DOM_COMMENT ||
		    walk->type == DOM_PROCESSING_INSTRUCTION)
			units += ((const struct dom_character_data *)walk)->data.capacity;
		if (walk->type == DOM_ELEMENT) {
			element = (const struct dom_element *)walk;
			if (element->ns == DOM_NS_HTML && (element->tag == DOM_TAG_CANVAS || element->tag == DOM_TAG_IMG ||
			    element->tag == DOM_TAG_VIDEO || element->tag == DOM_TAG_AUDIO || element->tag == DOM_TAG_OBJECT ||
			    element->tag == DOM_TAG_EMBED))
				heavy = 1;
			if (element->ns == DOM_NS_SVG && element->tag == DOM_TAG_IMAGE)
				heavy = 1;
		}
		if (walk->first_child != NULL) {
			walk = walk->first_child;
			continue;
		}
		while (walk != child && walk->next == NULL)
			walk = walk->parent;
		walk = walk == child ? NULL : walk->next;
	}

	/* Room for one more within the budget; none left loses them all (the layouts begun before are no longer read). */
	if (heavy || document->kept_nodes + nodes > NODE_KEPT_NODES_MAX || document->kept_units + units > NODE_KEPT_UNITS_MAX) {
		dom_kept_lose(document);
		return;
	}
	if (document->kept_count == document->kept_room) {
		room = document->kept_room != 0 ? document->kept_room * 2U : 16U;
		grown = NULL;
		if (room <= NODE_KEPT_MAX)
			grown = realloc(document->kept, room * sizeof(*grown));
		if (grown == NULL) {
			dom_kept_lose(document);
			return;
		}
		document->kept = grown;
		document->kept_room = room;
	}
	document->kept[document->kept_count].node = child;
	document->kept[document->kept_count].serial = portable_atomic_add_fetch(&node_detach_serial, 1U, PORTABLE_RELAXED);
	document->kept[document->kept_count].nodes = nodes;
	document->kept[document->kept_count].units = units;
	document->kept_count++;
	document->kept_nodes += nodes;
	document->kept_units += units;
	child->flags |= DOM_NODE_KEPT;
}

/* The serial of the last node any document kept or lost (a layout begun now holds none taken out later). */
uint64_t
dom_detach_serial(void)
{
	return portable_atomic_load(&node_detach_serial, PORTABLE_RELAXED);
}

/* Keeps the subtrees taken out of a document's trees from now on (on), or stops and lets all it kept go (off). */
void
dom_keep_removed(
	struct dom_document *document,
	int on)
{
	document->keep_removed = on;
	if (!on) {
		document->kept_count = 0;
		document->kept_nodes = 0;
		document->kept_units = 0;
	}
}

/*
 * Lets go of all a document kept and stops keeping: the layouts begun before may no longer be read (kept_lost), and
 * one begun later keeps again (dom_keep_removed).
 */
void
dom_kept_lose(
	struct dom_document *document)
{
	document->kept_lost = portable_atomic_add_fetch(&node_detach_serial, 1U, PORTABLE_RELAXED);
	dom_keep_removed(document, 0);
}

/* Lets go of the subtrees a document kept that went out at a serial or before it. */
void
dom_kept_release(
	struct dom_document *document,
	uint64_t serial)
{
	size_t index;

	index = 0;
	while (index < document->kept_count && document->kept[index].serial <= serial) {
		document->kept_nodes -= document->kept[index].nodes;
		document->kept_units -= document->kept[index].units;
		index++;
	}
	if (index == 0)
		return;
	memmove(document->kept, document->kept + index, (document->kept_count - index) * sizeof(*document->kept));
	document->kept_count -= index;
}

/*
 * Appends characters to a text or comment node.
 */
int
dom_text_append(
	struct dom_node *node,
	const uint16_t *units,
	size_t length)
{
	struct dom_character_data *text;
	size_t previous_length;
	size_t previous_capacity;
	int error;

	/* Appends to the node's buffer. */
	text = (struct dom_character_data *)node;
	previous_length = text->data.length;
	previous_capacity = text->data.capacity;
	error = wb_units_append(&text->data, units, length);
	character_data_tell(node->document->heap, previous_capacity, text->data.capacity);
	if (error != 0)
		return error;

	/* Appending preserves equal endpoints while shifting only points beyond the replaced interval. */
	dom_data_notify(node->document, node, previous_length, 0, length);

	/* CharacterData changes retire a parent style element's sheet and invalidate layout. */
	node_style_text_changed(node);
	node_note_text(node, previous_length);

	/* Succeeded: the node holds the characters. */
	return 0;
}

/*
 * Adds an attribute to an element (the caller checks it is not a
 * duplicate).
 */
int
dom_element_add_attribute(
	struct dom_element *element,
	int ns,
	struct vm_string *prefix,
	struct vm_string *name,
	struct vm_string *value)
{
	struct dom_attribute *attributes;
	struct dom_attribute *attribute;
	size_t capacity;
	int is_style;
	int is_form;
	int listed;

	/* Grows the array when it is full. */
	if (element->attribute_count == element->attribute_capacity) {
		if (element->attribute_capacity > SIZE_MAX / 2U)
			return ENOMEM;
		capacity = element->attribute_capacity * 2U;
		if (capacity < 4U)
			capacity = 4U;
		if (capacity > SIZE_MAX / sizeof(*attributes))
			return ENOMEM;

		/* Moves the attributes to larger storage. */
		attributes = realloc(element->attributes, capacity * sizeof(*attributes));
		if (attributes == NULL)
			return ENOMEM;

		/* Publishes the larger array. */
		element->attributes = attributes;
		element->attribute_capacity = capacity;
	}

	/* The element keeps the value for long, so an old string serves it. */
	value = vm_string_tenure(element->node.document->heap, value);

	/* Fills the next place. */
	attribute = &element->attributes[element->attribute_count];
	attribute->name = name;
	attribute->prefix = prefix;
	attribute->value = value;
	attribute->namespace_uri = NULL;
	attribute->ns = ns;
	attribute->attr = NULL;
	element->attribute_count++;
	dom_attribute_barrier(&element->node, attribute);

	/* A control may name its form by an id from now on, and is no longer the form's the parser gave it to. */
	is_form = ns == DOM_NS_NONE && vm_string_equal_ascii(name, "form");
	if (is_form) {
		element->node.document->form_named_seen = 1;
		listed = dom_form_listed(element);
		if (listed)
			element->parser_form = 0U;
	}

	/* No-namespace additions outside a CSSOM update replace any prior precise inline model. */
	if (ns == DOM_NS_NONE &&
	    !element->inline_style_updating) {
		is_style = vm_string_equal_ascii(name, "style");
		if (is_style)
			element->inline_style_source = NULL;
	}

	/* A source URL the element names is resolved against the base URL of now. */
	if (ns == DOM_NS_NONE)
		node_note_url(element, name);

	/* Gaining an async attribute turns a script's force-async state off. */
	if (ns == DOM_NS_NONE &&
	    element->ns == DOM_NS_HTML &&
	    element->tag == DOM_TAG_SCRIPT &&
	    vm_string_equal_ascii(name, "async"))
		element->node.flags |= DOM_NODE_SCRIPT_ORDERED;

	/* Only no-namespace content attributes affect native select selectedness. */
	if (ns == DOM_NS_NONE)
		dom_select_attribute_changed(element, name, 0, 1);

	/* The attributes changed: the document's style is out of date (unless no style can see the attribute). */
	node_attribute_changed(element, ns, name, dom_attribute_absent);

	/* Succeeded: the attribute is the element's last. */
	return 0;
}

/*
 * Finds an element's attribute by namespace and local name (an atom).
 */
struct dom_attribute *
dom_element_find_attribute(
	const struct dom_element *element,
	int ns,
	const struct vm_string *name)
{
	size_t index;

	/* Arbitrary URI identity cannot be recovered from the shared foreign classification alone. */
	if (ns == DOM_NS_OTHER)
		return NULL;

	/* Compares each attribute's name and namespace. */
	for (index = 0; index < element->attribute_count; index++) {
		/* Atoms compare by pointer. */
		if (element->attributes[index].name == name && element->attributes[index].ns == ns)
			return &element->attributes[index];
	}

	/* The element has no such attribute. */
	return NULL;
}

/*
 * Tells whether a node is an element of a namespace with a tag.
 */
int
dom_element_is(
	const struct dom_node *node,
	int ns,
	int tag)
{
	const struct dom_element *element;

	/* Only elements have tags. */
	if (node == NULL || node->type != DOM_ELEMENT)
		return 0;

	/* Compares the namespace and the tag. */
	element = (const struct dom_element *)node;
	if (element->ns != ns || element->tag != tag)
		return 0;

	/* The element matches. */
	return 1;
}


/*
 * Tells whether a cell is a node of the DOM (of any kind).
 */
int
dom_is_node(
	const struct vm_cell *cell)
{
	/* The node types are the cell types of this file. */
#if VM_HEAP_NEW
	if (cell->type == &document_class.cell)
		return 1;
	if (cell->type == &fragment_class.cell)
		return 1;
	if (cell->type == &template_content_class.cell)
		return 1;
	if (cell->type == &shadow_class.cell)
		return 1;
	if (cell->type == &element_class.cell)
		return 1;
	if (cell->type == &character_data_class.cell)
		return 1;
	if (cell->type == &doctype_class.cell)
		return 1;
	if (cell->type == &attr_class.cell)
		return 1;
#else
	if (cell->type == &document_type)
		return 1;
	if (cell->type == &fragment_type)
		return 1;
	if (cell->type == &template_content_type)
		return 1;
	if (cell->type == &shadow_type)
		return 1;
	if (cell->type == &element_type)
		return 1;
	if (cell->type == &character_data_type)
		return 1;
	if (cell->type == &doctype_type)
		return 1;
	if (cell->type == &attr_type)
		return 1;
#endif

	/* Another kind of cell. */
	return 0;
}

#if VM_HEAP_NEW
/*
 * Registers a layout observer on an element so the element keeps the observer
 * alive and detaches it upon finalization.
 */
int
dom_element_watch_layout(
	struct dom_element *element,
	struct vm_cell *observer,
	void (*detach)(struct vm_cell *observer, struct dom_element *element))
{
	struct vm_cell **observers;
	size_t capacity;
	size_t index;

	/* Rejects missing element or observer arguments. */
	if (element == NULL || observer == NULL)
		return EINVAL;

	/* Updates the detach hook without duplicating an observer already watching this element. */
	for (index = 0; index < element->layout_observer_count; index++) {
		if (element->layout_observers[index] == observer) {
			element->layout_observer_detach = detach;
			return 0;
		}
	}

	/* Grows the observer list when it is full. */
	if (element->layout_observer_count == element->layout_observer_capacity) {
		if (element->layout_observer_capacity > SIZE_MAX / 2U)
			return ENOMEM;
		capacity = element->layout_observer_capacity * 2U;
		if (capacity < 4U)
			capacity = 4U;
		if (capacity > SIZE_MAX / sizeof(*observers))
			return ENOMEM;

		/* Moves the observer list to larger storage. */
		observers = realloc(element->layout_observers, capacity * sizeof(*observers));
		if (observers == NULL)
			return ENOMEM;

		/* Publishes the larger list. */
		element->layout_observers = observers;
		element->layout_observer_capacity = capacity;
	}

	/* Appends the observer and records the detach callback for element finalization. */
	element->layout_observers[element->layout_observer_count] = observer;
	element->layout_observer_count++;
	element->layout_observer_detach = detach;

	/* Succeeded: the element retains the observer until unwatched or finalized. */
	return 0;
}

/*
 * Removes a layout observer from an element's retention list.
 */
void
dom_element_unwatch_layout(
	struct dom_element *element,
	const struct vm_cell *observer)
{
	size_t index;
	size_t last;

	/* Nothing to remove when the element has no registered observers. */
	if (element == NULL || observer == NULL || element->layout_observer_count == 0U)
		return;

	/* Finds the observer from the end and closes the gap with the last entry. */
	index = element->layout_observer_count;
	while (index > 0U) {
		index--;
		if (element->layout_observers[index] == observer) {
			last = element->layout_observer_count - 1U;
			element->layout_observers[index] = element->layout_observers[last];
			element->layout_observers[last] = NULL;
			element->layout_observer_count = last;
			return;
		}
	}
}
#endif

/*
 * Sets an element's attribute of no namespace (name is an atom), adding
 * it when the element does not have it.
 */
int
dom_element_set_attribute(
	struct dom_element *element,
	struct vm_string *name,
	struct vm_string *value)
{
	int committed;
	int status;

	/* Ordinary attribute assignment shares the same commit and notification path as CSSOM. */
	status = node_set_attribute(element, name, value, &committed);
	if (status != 0)
		return status;

	/* Succeeded: the caller sees the committed ordinary attribute assignment. */
	return 0;
}

/*
 * Commits canonical inline text while preserving the exact specified declaration source.
 * A failed notification keeps a committed model; failure before commit restores its former source.
 */
int
dom_element_set_style_attribute(
	struct dom_element *element,
	struct vm_string *source,
	struct vm_string *value)
{
	struct vm_heap *heap;
	struct vm_string *old_source;
	struct vm_string *name;
	struct dom_attribute *attribute;
	struct vm_cell *roots[5];
	unsigned index;
	unsigned registered;
	int updating;
	int committed;
	int redeclared;
	int kept_text;
	int kept_declarations;
	int status;

	/* Bare native callers retain the owner and both fresh strings before key creation can collect. */
	heap = element->node.document->heap;
	old_source = element->inline_style_source;
	roots[0] = &element->node.cell;
	roots[1] = &source->cell;
	roots[2] = &value->cell;
	roots[3] = NULL;
	roots[4] = NULL;
	if (old_source != NULL)
		roots[3] = &old_source->cell;
	registered = 0;
	for (index = 0; index < 5U; index++) {
		status = vm_heap_add_root(heap, &roots[index]);
		if (status != 0)
			goto cleanup;

		/* Only successful root registrations belong to cleanup. */
		registered++;
	}

	/* The style key is owned before native mutation can allocate observer records. */
	name = vm_atom_from_ascii(heap, "style");
	if (name == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Declarations kept apart from the attribute's text (a policy refused it) may be replaced while the text stays the same. */
	redeclared = 0;
	attribute = dom_element_find_attribute(element, DOM_NS_NONE, name);
	if (old_source != NULL && attribute != NULL) {
		kept_text = vm_string_equal(attribute->value, value);
		kept_declarations = vm_string_equal(old_source, source);
		if (kept_text && !kept_declarations)
			redeclared = 1;
	}

	/* The source is authoritative before the attribute hook observes the new serialized text. */
	roots[4] = &name->cell;
	updating = element->inline_style_updating;
	element->inline_style_source = source;
	dom_node_barrier(&element->node, source);
	element->inline_style_updating = 1;
	status = node_set_attribute(element, name, value, &committed);
	element->inline_style_updating = updating;

	/* The same text does not show that the declarations changed: it is told here. */
	if (committed && redeclared)
		node_attribute_changed(element, DOM_NS_NONE, name, value);

	/* Reentrant committed CSSOM changes own their later source; only an uncommitted failure restores the old model. */
	if (!committed) {
		element->inline_style_source = old_source;
		dom_node_barrier(&element->node, old_source);
	}

cleanup:
	/* No native frame keeps a retired source or a registry slot after return. */
	while (registered != 0U) {
		registered--;
		vm_heap_remove_root(heap, &roots[registered]);
	}

	/* Preserve the actual allocation or post-commit notification error. */
	if (status != 0)
		return status;

	/* Succeeded: precise native declaration state and canonical DOM text were published together. */
	return 0;
}

/*
 * Removes an element's attribute of no namespace (name is an atom);
 * nothing happens when it has none.
 */
int
dom_element_remove_attribute(
	struct dom_element *element,
	struct vm_string *name)
{
	struct dom_attribute *attribute;
	int error;

	/* Removing an absent attribute has no mutation to report. */
	attribute = dom_element_find_attribute(element, DOM_NS_NONE, name);
	if (attribute == NULL)
		return 0;

	/* The record goes, and an Attr a script saw for it takes its value. */
	error = dom_element_remove_attribute_record(element, attribute);
	if (error != 0)
		return error;

	/* Succeeded: the attribute is absent and its prior value was reported. */
	return 0;
}

/*
 * Takes one record (of any namespace) off an element.  An Attr a script
 * saw for it becomes a free one that keeps the value.
 */
int
dom_element_remove_attribute_record(
	struct dom_element *element,
	struct dom_attribute *record)
{
	struct dom_attr *attr;
	struct vm_string *old_name;
	struct vm_string *old_value;
	struct vm_string *old_uri;
	size_t index;
	size_t after;
	int old_ns;
	int error;

	/* The retired strings are borrowed only until the hook establishes its temporary roots. */
	old_name = record->name;
	old_value = record->value;
	old_uri = record->namespace_uri;
	old_ns = record->ns;

	/* A saved Attr stops belonging to the element and keeps what the record held. */
	attr = record->attr;
	if (attr != NULL) {
		attr->self = *record;
		attr->self.attr = NULL;
		attr->owner = NULL;
		dom_attribute_barrier(&attr->node, &attr->self);
	}

	/* Preserve a range input's current value before removing min, max, or step. */
	if (old_ns == DOM_NS_NONE) {
		error = dom_input_range_before_attribute(element, old_name);
		if (error != 0)
			return error;
	}

	/* Array compaction and select-state updates allocate no VM cells before the hook roots these snapshots. */
	index = (size_t)(record - element->attributes);
	after = element->attribute_count - index - 1U;
	memmove(&element->attributes[index], &element->attributes[index + 1U], after * sizeof(*record));
	element->attribute_count--;
	if (old_ns == DOM_NS_NONE) {
		dom_input_range_after_attribute(element, old_name);
		if (vm_string_equal_ascii(old_name, "style"))
			element->inline_style_cache = NULL;
		dom_select_attribute_changed(element, old_name, 1, 0);
	}
	node_attribute_changed(element, old_ns, old_name, old_value);

	/* The retired strings are borrowed only until the hook establishes its temporary roots. */
	error = node_attribute_notify(element, old_name, old_ns, old_uri, old_value);
	if (error != 0)
		return error;

	/* Succeeded: the attribute is absent and its prior value was reported. */
	return 0;
}

/*
 * Gives an existing record a new value, and reports the change.
 */
int
dom_element_change_attribute(
	struct dom_element *element,
	struct dom_attribute *record,
	struct vm_string *value)
{
	struct vm_string *name;
	struct vm_string *uri;
	struct vm_string *old_value;
	int ns;
	int error;

	/* The element keeps the value for long, so an old string serves it. */
	value = vm_string_tenure(element->node.document->heap, value);

	/* These native value, select-state and generation updates allocate no VM cells. */
	name = record->name;
	uri = record->namespace_uri;
	ns = record->ns;
	old_value = record->value;
	if (ns == DOM_NS_NONE) {
		error = dom_input_range_before_attribute(element, name);
		if (error != 0)
			return error;
	}
	record->value = value;
	dom_node_barrier(&element->node, value);
	if (ns == DOM_NS_NONE) {
		dom_input_range_after_attribute(element, name);
		dom_select_attribute_changed(element, name, 1, 1);
	}
	node_attribute_changed(element, ns, name, old_value);

	/* The retired value is borrowed only until the hook establishes its temporary roots. */
	error = node_attribute_notify(element, name, ns, uri, old_value);
	if (error != 0)
		return error;

	/* Succeeded: the record holds the value and every observer heard of it. */
	return 0;
}

/*
 * Tells the owner of an element's document of an attribute the element was
 * made with, before it is inserted, as of one it gained (the steps an
 * element runs when an attribute is appended to it): a parser calls it for
 * the attributes whose steps do more than style.
 */
int
dom_element_attribute_made(
	struct dom_element *element,
	struct dom_attribute *record)
{
	return node_attribute_notify(element, record->name, record->ns, record->namespace_uri, NULL);
}

/*
 * Releases any cached stylesheet request judgment attached to a <link> element.
 */
void
dom_element_reset_link_judge(
	struct dom_element *element)
{
	/* Nothing to release when no cached judgment is attached. */
	if (element == NULL || element->link_sheet_judge == NULL)
		return;
	if (element->link_sheet_judge_free != NULL)
		element->link_sheet_judge_free(element->link_sheet_judge);
	element->link_sheet_judge = NULL;
	element->link_sheet_judge_free = NULL;
}

/*
 * Releases any cached @import entries attached to a <style> or edited <link> element.
 */
void
dom_element_reset_style_imports(
	struct dom_element *element)
{
	/* Nothing to release when no cached @import table is attached. */
	if (element == NULL || element->style_imports == NULL)
		return;
	if (element->style_imports_free != NULL)
		element->style_imports_free(element->style_imports);
	element->style_imports = NULL;
	element->style_imports_free = NULL;
}

/*
 * Asks the policy of an element's document about the style attribute it was
 * made with: a parser calls it once the element has all its attributes.  A
 * document under no policy, and an element with no style attribute, ask
 * nothing.
 */
int
dom_element_style_made(
	struct dom_element *element)
{
	struct vm_string *name;
	struct dom_attribute *attribute;
	struct vm_cell *element_root;
	int error;

	/* A document under no policy gives every style attribute its declarations. */
	if (element->node.document->style_admitted == NULL)
		return 0;

	/* The element is detached while the key is made and the policy is asked. */
	element_root = &element->node.cell;
	error = vm_heap_add_root(element->node.document->heap, &element_root);
	if (error != 0)
		return error;

	/* Only an element that has the attribute is judged. */
	name = vm_atom_from_ascii(element->node.document->heap, "style");
	if (name == NULL) {
		error = ENOMEM;
	} else {
		attribute = dom_element_find_attribute(element, DOM_NS_NONE, name);
		if (attribute != NULL)
			error = node_style_judge(element);
	}
	vm_heap_remove_root(element->node.document->heap, &element_root);

	/* Reports a failure (memory). */
	if (error != 0)
		return error;

	/* Succeeded: the declarations are what the policy let the element have. */
	return 0;
}

/*
 * Reports the text of an element's style declarations: what a refusal or a
 * script's own style change kept apart from the attribute, or the attribute's
 * value, or NULL when it has neither.
 */
const struct vm_string *
dom_element_style_text(
	const struct dom_element *element)
{
	size_t index;
	int is_style;

	/* The declarations kept apart from the attribute come first. */
	if (element->inline_style_source != NULL)
		return element->inline_style_source;

	/* Otherwise the attribute's text is the declarations. */
	for (index = 0; index < element->attribute_count; index++) {
		if (element->attributes[index].ns != DOM_NS_NONE)
			continue;
		is_style = vm_string_equal_ascii(element->attributes[index].name, "style");
		if (is_style)
			return element->attributes[index].value;
	}

	/* None: the element declares nothing of its own. */
	return NULL;
}

/*
 * Puts an Attr on an element (DOM's "set an attribute"): the attribute of the
 * same name that the element has leaves it, and that one's Attr is reported
 * through replaced (NULL when the element had none).
 */
int
dom_element_attach_attr(
	struct dom_element *element,
	struct dom_attr *attr,
	struct dom_attr **replaced)
{
	struct dom_attribute *existing;
	struct dom_attribute *record;
	struct dom_attr *old;
	struct vm_string *old_value;
	size_t index;
	int error;

	/* An Attr that is on another element cannot also be on this one. */
	*replaced = NULL;
	if (attr->owner != NULL) {
		if (attr->owner != element)
			return EBUSY;

		/* Setting it on its own element is no change. */
		*replaced = attr;
		return 0;
	}

	/* The element follows the Document the Attr is made in. */
	attr->node.document = element->node.document;
	dom_node_barrier(&attr->node, attr->node.document);

	/* The attribute that has the same expanded name is the one that leaves. */
	existing = dom_element_find_attribute_same(element, &attr->self);
	if (existing != NULL) {
		/* The Attr for the leaving record is made first, since that can fail. */
		index = (size_t)(existing - element->attributes);
		error = dom_attr_of(element, existing, &old);
		if (error != 0)
			return error;

		/* The record is taken again, since the allocation may have come between. */
		existing = &element->attributes[index];

		/* Preserve a range input's current value before detaching old or replacing min, max, or step. */
		if (existing->ns == DOM_NS_NONE) {
			error = dom_input_range_before_attribute(element, existing->name);
			if (error != 0)
				return error;
		}

		old_value = existing->value;
		old->self = *existing;
		old->self.attr = NULL;
		old->owner = NULL;
		dom_attribute_barrier(&old->node, &old->self);

		/* The record becomes the new Attr's. */
		*existing = attr->self;
		existing->attr = attr;
		attr->owner = element;
		dom_attribute_barrier(&element->node, existing);
		dom_node_barrier(&attr->node, element);
		if (existing->ns == DOM_NS_NONE) {
			dom_input_range_after_attribute(element, existing->name);
			dom_select_attribute_changed(element, existing->name, 1, 1);
		}
		node_attribute_changed(element, existing->ns, existing->name, old_value);
		*replaced = old;
		error = node_attribute_notify(element, existing->name, existing->ns, existing->namespace_uri, old_value);
		if (error != 0)
			return error;

		/* Succeeded: the new Attr is on the element. */
		return 0;
	}

	/* Preserve a range input's current value before adding a new min, max, or step Attr. */
	if (attr->self.ns == DOM_NS_NONE) {
		error = dom_input_range_before_attribute(element, attr->self.name);
		if (error != 0)
			return error;
	}

	/* A new attribute is the element's last. */
	error = dom_element_add_attribute(element, attr->self.ns, attr->self.prefix, attr->self.name, attr->self.value);
	if (error != 0)
		return error;
	record = &element->attributes[element->attribute_count - 1U];
	record->namespace_uri = attr->self.namespace_uri;
	record->attr = attr;
	attr->owner = element;
	dom_attribute_barrier(&element->node, record);
	dom_node_barrier(&attr->node, element);
	if (record->ns == DOM_NS_NONE)
		dom_input_range_after_attribute(element, record->name);

	/* The addition is reported, with no earlier value. */
	error = node_attribute_notify(element, record->name, record->ns, record->namespace_uri, NULL);
	if (error != 0)
		return error;

	/* Succeeded: the new Attr is on the element. */
	return 0;
}

/*
 * Sets the attribute of a namespace (NULL or empty for none) and a local
 * name (an atom), adding it with the prefix when the element does not have it.
 */
int
dom_element_set_attribute_uri(
	struct dom_element *element,
	struct vm_string *uri,
	struct vm_string *prefix,
	struct vm_string *name,
	struct vm_string *value)
{
	struct dom_attribute *record;
	int error;

	/* Namespace absence and the empty URI are the same expanded-name identity. */
	if (uri != NULL) {
		if (uri->length == 0)
			uri = NULL;
	}

	/* An existing attribute keeps its prefix and takes only the value. */
	record = dom_element_find_attribute_uri(element, uri, name);
	if (record != NULL) {
		error = dom_element_change_attribute(element, record, value);
		if (error != 0)
			return error;
		return 0;
	}

	/* Otherwise the attribute is added, and the addition reported. */
	if (uri == NULL) {
		error = dom_input_range_before_attribute(element, name);
		if (error != 0)
			return error;
	}
	error = dom_element_add_attribute_uri(element, uri, prefix, name, value);
	if (error != 0)
		return error;
	record = &element->attributes[element->attribute_count - 1U];
	error = node_attribute_notify(element, record->name, record->ns, record->namespace_uri, NULL);
	if (error != 0)
		return error;

	/* Succeeded: the attribute is set. */
	return 0;
}

/*
 * Replaces the characters of a text or comment node.
 */
int
dom_text_set(
	struct dom_node *node,
	const uint16_t *units,
	size_t length)
{
	struct dom_character_data *text;
	struct wb_units replacement;
	struct wb_units previous;
	size_t previous_length;
	int error;
	int same;
	int diff;
	int style_parent;

	/* Checks whether the replacement matches the existing characters. */
	text = (struct dom_character_data *)node;
	same = 0;
	if (text->data.length == length) {
		if (length == 0) {
			same = 1;
		} else {
			diff = memcmp(text->data.data, units, length * sizeof(uint16_t));
			if (diff == 0)
				same = 1;
		}
	}

	/* Skips buffer swap and layout invalidation when text is unchanged outside a style element. */
	if (same) {
		style_parent = node_is_style_element(node->parent);
		if (!style_parent) {
			dom_data_notify(node->document, node, 0, length, length);

			/* Succeeded: observers and live ranges were notified without dirtying layout. */
			return 0;
		}
	}

	/* Prepare an independent buffer so failed or aliased input cannot discard the old characters. */
	wb_units_init(&replacement);
	error = wb_units_append(&replacement, units, length);
	if (error != 0) {
		wb_units_release(&replacement);
		return error;
	}

	/* Publish complete characters before pure repair observes the native replacement. */
	previous = text->data;
	previous_length = previous.length;
	text->data = replacement;
	character_data_tell(node->document->heap, previous.capacity, replacement.capacity);
	dom_data_notify(node->document, node, 0, previous_length, length);
	wb_units_release(&previous);

	/* CharacterData changes retire a parent style element's sheet and invalidate layout. */
	node_style_text_changed(node);
	node_note_text(node, previous_length);

	/* Succeeded: the node holds the new text. */
	return 0;
}

/*
 * Deletes a CharacterData suffix without allocating or discarding the retained prefix.
 */
int
dom_text_truncate(
	struct dom_node *node,
	size_t length)
{
	struct dom_character_data *text;
	size_t previous_length;
	int character_data;

	/* Invalid native types cannot expose a CharacterData buffer. */
	character_data = dom_is_character_data(node);
	if (!character_data)
		return EINVAL;

	/* A suffix deletion cannot extend the old data or publish an invalid length. */
	text = (struct dom_character_data *)node;
	previous_length = text->data.length;
	if (length > previous_length)
		return EINVAL;

	/* Commit the retained prefix before native repair observes the deleted interval. */
	text->data.length = length;
	dom_data_notify(node->document, node, length, previous_length - length, 0);

	/* CharacterData replacement runs the actual parent's style child-change lifecycle. */
	node_style_text_changed(node);
	node_note_text(node, previous_length);

	/* Succeeded: the original buffer retains its prefix and all live offsets are repaired. */
	return 0;
}

/*
 * Replaces a checked native CharacterData interval with complete atomic UTF16 data.
 *
 * Pure deletion retains the original buffer and needs no allocation.
 */
int
dom_text_replace(
	struct dom_node *node,
	size_t offset,
	size_t count,
	const uint16_t *units,
	size_t length)
{
	struct dom_character_data *text;
	struct wb_units replacement;
	struct wb_units previous;
	size_t retained;
	size_t suffix;
	size_t total;
	int character_data;
	int same;
	int diff;
	int style_parent;

	/* Invalid native kinds cannot expose or modify CharacterData storage. */
	character_data = dom_is_character_data(node);
	if (!character_data)
		return EINVAL;

	/* Nonempty replacement data must have an actual readable source. */
	if (length != 0 && units == NULL)
		return EINVAL;

	/* Bounds are checked before subtraction or interval clamping can overflow. */
	text = (struct dom_character_data *)node;
	if (offset > text->data.length)
		return EINVAL;

	/* Oversized counts delete only the actual remaining suffix. */
	retained = text->data.length - offset;
	if (count > retained)
		count = retained;
	suffix = retained - count;
	retained = text->data.length - count;

	/* Checks whether the replaced interval matches the existing characters. */
	same = 0;
	if (count == length) {
		if (length == 0) {
			same = 1;
		} else {
			diff = memcmp(text->data.data + offset, units, length * sizeof(uint16_t));
			if (diff == 0)
				same = 1;
		}
	}

	/* Skips buffer swap and layout invalidation when text is unchanged outside a style element. */
	if (same) {
		style_parent = node_is_style_element(node->parent);
		if (!style_parent) {
			dom_data_notify(node->document, node, offset, count, length);

			/* Succeeded: observers and live ranges were notified without dirtying layout. */
			return 0;
		}
	}

	/* Replacement size overflow cannot read the supplied input or change the old data. */
	if (length > SIZE_MAX - retained)
		return ENOMEM;
	total = retained + length;

	/* Pure deletion cannot fail after native content extraction has moved earlier siblings. */
	if (length == 0) {
		/* Empty suffixes avoid pointer arithmetic on an empty native buffer. */
		if (suffix != 0) {
			memmove(text->data.data + offset,
				text->data.data + offset + count,
				suffix * sizeof(uint16_t));
		}

		/* Complete retained data is visible before weak native endpoint repair. */
		text->data.length = total;
		dom_data_notify(node->document, node, offset, count, 0);

		/* CharacterData replacement runs the actual parent's style child-change lifecycle. */
		node_style_text_changed(node);
		node_note_text(node, retained + count);

		/* Succeeded: prefix and shifted suffix remain in the original owned buffer. */
		return 0;
	}

	/* Exact byte bounds avoid geometric capacity rounding beyond representable storage. */
	if (total > SIZE_MAX / sizeof(uint16_t))
		return ENOMEM;

	/* Allocate exactly the complete independent buffer before reading any aliased input. */
	wb_units_init(&replacement);
	replacement.data = malloc(total * sizeof(uint16_t));
	if (replacement.data == NULL)
		return ENOMEM;

	/* Exact capacity describes owned storage without an unchecked doubling operation. */
	replacement.capacity = total;

	/* A nonempty prefix belongs to the unchanged original buffer until publication. */
	if (offset != 0)
		memcpy(replacement.data, text->data.data, offset * sizeof(uint16_t));

	/* Replacement units may alias any part of the still-owned original data. */
	memcpy(replacement.data + offset, units, length * sizeof(uint16_t));

	/* Only a nonempty retained suffix needs source or destination pointer arithmetic. */
	if (suffix != 0) {
		memcpy(replacement.data + offset + length,
			text->data.data + offset + count,
			suffix * sizeof(uint16_t));
	}

	/* Publish complete data before optional callbacks inspect repaired native points. */
	replacement.length = total;
	previous = text->data;
	text->data = replacement;
	character_data_tell(node->document->heap, previous.capacity, replacement.capacity);
	dom_data_notify(node->document, node, offset, count, length);
	wb_units_release(&previous);

	/* CharacterData replacement runs the actual parent's style child-change lifecycle. */
	node_style_text_changed(node);
	node_note_text(node, retained + count);

	/* Succeeded: the new owned buffer contains prefix, replacement and retained suffix. */
	return 0;
}

/*
 * Tells whether ancestor is node or one of node's host-including ancestors:
 * from a root the walk goes on to the host of a shadow root or of a
 * template's contents.
 */
int
dom_is_host_including_inclusive_ancestor(
	const struct dom_node *ancestor,
	const struct dom_node *node)
{
	const struct dom_node *walk;
	const struct dom_element *host;

	/* Without a child, a shadow root and a template's contents nothing is below it. */
	if (ancestor->first_child == NULL) {
		if (ancestor->type != DOM_ELEMENT)
			return ancestor == node;
		host = (const struct dom_element *)ancestor;
		if (host->shadow_root == NULL && host->content == NULL)
			return ancestor == node;
	}

	/* Walks up, crossing from a fragment root to its host. */
	walk = node;
	while (walk != NULL) {
		if (walk == ancestor)
			return 1;
		if (walk->parent != NULL) {
			walk = walk->parent;
			continue;
		}
		host = dom_fragment_host(walk);
		if (host == NULL)
			return 0;
		walk = &host->node;
	}

	/* The ancestor is not on the way up. */
	return 0;
}

/*
 * Tells whether ancestor is node or one of node's ancestors.
 */
int
dom_is_inclusive_ancestor(
	const struct dom_node *ancestor,
	const struct dom_node *node)
{
	const struct dom_node *walk;

	/* Walks up from the node to its root. */
	for (walk = node; walk != NULL; walk = walk->parent) {
		if (walk == ancestor)
			return 1;
	}

	/* The ancestor is not on the way up. */
	return 0;
}

#if VM_HEAP_NEW
/* Releases native resources owned by a dead document body. */
static void
document_finalize_native(
	struct vm_heap *heap,
	struct vm_native *native)
{
	/* Delegates to the document finalizer shared with the legacy collector. */
	document_finalize(heap, &native->cell);
}
#endif

/* Releases C registry ownership without accessing already finalized GC subscribers. */
static void
document_finalize(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct dom_document *document;

	/* The heap stops tracing the document whole; subscription tokens independently keep their C registry alive until their cleanup. */
	vm_heap_scan_always_remove(heap, cell);
	document = (struct dom_document *)cell;

	/* The last chance of a PDF file the document shows to be let go (the window or the page did it before, if they could). */
	if (document->pdf_release != NULL)
		document->pdf_release(document);

	dom_removal_release(document);
	dom_lookup_release(document);
	free(document->kept);
	document->kept = NULL;

	/* Succeeded: this Document no longer owns a removal registry. */
	return;
}

/* Records a change of a node's characters, with the length they had (whether its parent was empty, for :empty). */
static void
node_note_text(
	struct dom_node *node,
	size_t old_length)
{
	struct dom_document *document;

	document = node->document;
	document->text_changing = node;
	document->text_was_empty = old_length == 0;
	dom_note_change(node, DOM_CHANGE_TEXT, NULL, NULL);
	document->text_changing = NULL;
}

/* Tells whether a node is an HTML or SVG style element that owns an inline sheet. */
static int
node_is_style_element(
	const struct dom_node *node)
{
	const struct dom_element *element;

	/* A null parent or non-element cannot own an inline sheet. */
	if (node == NULL || node->type != DOM_ELEMENT)
		return 0;

	element = (const struct dom_element *)node;

	/* Only HTML and SVG style elements own an inline sheet. */
	if ((element->ns == DOM_NS_HTML || element->ns == DOM_NS_SVG) && element->tag == DOM_TAG_STYLE)
		return 1;

	/* Any other element is not an inline style owner. */
	return 0;
}

/* Clears only the opaque current source identity of a genuine HTML style element. */
static void
node_style_reset(
	struct dom_node *node)
{
	struct dom_element *element;
	int style_element;

	/* Only HTML and SVG style elements own an inline sheet. */
	style_element = node_is_style_element(node);
	if (!style_element)
		return;

	/* DOM owns no CSS model storage and therefore never finalizes a retired binding state. */
	element = (struct dom_element *)node;
	element->style_sheet = NULL;

	/* Succeeded: any current inline source can be rebuilt without affecting saved old handles. */
	return;
}

/* Retires a parent style element's inline sheet when any direct CharacterData child changes. */
static void
node_style_text_changed(
	struct dom_node *node)
{
	if (!node_is_style_element(node->parent))
		return;
	node_style_reset(node->parent);
	if (node->type == DOM_COMMENT)
		dom_note_change(node->parent, DOM_CHANGE_CHILDREN, node, NULL);
}

/* Retires style identities across a changed connected subtree without allocation or recursion. */
static void
node_style_reset_tree(
	struct dom_node *root,
	int detaching)
{
	struct dom_node *walk;
	struct dom_node *child;
	struct dom_element *element;
	int is_style;

	/* Skips subtrees that contain no style or link elements. */
	if ((root->flags & DOM_NODE_HAS_STYLE) == 0U)
		return;

	/* Visit only branches that contain style or link elements. */
	walk = root;
	while (walk != NULL) {
		node_style_reset(walk);

		/* Clears per-connection style and link policy state when detaching from a tree. */
		if (walk->type == DOM_ELEMENT) {
			element = (struct dom_element *)walk;
			is_style = node_is_style_element(walk);
			if (detaching && is_style) {
				walk->flags &= ~(uint32_t)(DOM_NODE_LINK_LOADED | DOM_NODE_STYLE_REFUSED | DOM_NODE_STYLE_PENDING);
				dom_element_reset_style_imports(element);
			}
			if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_LINK) {
				/* A link's sheet is made again once the link is in a document again. */
				element->style_sheet = NULL;
				if (detaching) {
					walk->flags &= ~(uint32_t)DOM_NODE_LINK_LOADED;
					dom_element_reset_link_judge(element);
					dom_element_reset_style_imports(element);
				}
			}
		}

		/* Descend into the first marked child. */
		child = walk->first_child;
		while (child != NULL && (child->flags & DOM_NODE_HAS_STYLE) == 0U)
			child = child->next;
		if (child != NULL) {
			walk = child;
			continue;
		}

		/* Ascend within this subtree to the next marked sibling. */
		child = NULL;
		while (walk != root) {
			child = walk->next;
			while (child != NULL && (child->flags & DOM_NODE_HAS_STYLE) == 0U)
				child = child->next;
			if (child != NULL)
				break;
			walk = walk->parent;
		}
		walk = child;
	}

	/* Succeeded: all actual style descendants lost their previous current association. */
	return;
}

/* Marks the nodes a node is linked to. */
static void
node_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct dom_node *node;
	size_t index;

	/* Marks the script's object for the node and its listeners. */
	node = (struct dom_node *)cell;
	if (node->wrapper != NULL)
		VM_HEAP_VISIT_FIELD(visitor->heap, node->wrapper);
	vm_heap_visit(visitor->heap, &node->listeners);

	/* Registered mutation observers live and die with the node they watch. */
	vm_heap_visit(visitor->heap, &node->observers);

	/* Cached live children must preserve identity even without a saved script list. */
	VM_HEAP_VISIT_FIELD(visitor->heap, node->children_collection);
	VM_HEAP_VISIT_FIELD(visitor->heap, node->child_nodes_collection);

	/* Marks the document, the parent, the neighbours and the children's ends. */
	if (node->document != NULL)
		vm_visit_fixed(visitor, &node->document->node.cell);

	/* Script-created Documents retain cached binding objects without raw Window owners. */
	if (node->type == DOM_DOCUMENT) {
		/* The realm it belongs to: the document alone marks it, as its fields are found by its own trace. */
		vm_heap_visit(visitor->heap, &node->document->context);

		/* The subtrees it keeps for the layouts made before. */
		for (index = 0; index < node->document->kept_count; index++)
			vm_visit_fixed(visitor, &node->document->kept[index].node->cell);

		/* Loaded metadata survives with any node retaining its owning Document. */
		VM_HEAP_VISIT_FIELD(visitor->heap, node->document->resource_url);
		VM_HEAP_VISIT_FIELD(visitor->heap, node->document->resource_mime);
		VM_HEAP_VISIT_FIELD(visitor->heap, node->document->fallback_base);
		VM_HEAP_VISIT_FIELD(visitor->heap, node->document->blank_url);
		VM_HEAP_VISIT_FIELD(visitor->heap, node->document->xml_encoding);
		VM_HEAP_VISIT_FIELD(visitor->heap, node->document->referrer);
		VM_HEAP_VISIT_FIELD(visitor->heap, node->document->nonce_hidden);
		VM_HEAP_VISIT_FIELD(visitor->heap, node->document->target);

		/* The box of all the pages of a PDF file the document shows. */
		VM_HEAP_VISIT_FIELD(visitor->heap, node->document->pdf_box);

		/* Both fields are cells whose traces preserve prototype and implementation graphs. */
		VM_HEAP_VISIT_FIELD(visitor->heap, node->document->binding_prototypes);
		if (node->document->template_owner != NULL)
			vm_visit_fixed(visitor, &node->document->template_owner->node.cell);

		/* SameObject caching must survive a collection between getter observations. */
		VM_HEAP_VISIT_FIELD(visitor->heap, node->document->implementation);

		/* Document links is another SameObject cache with a traced rooted query. */
		VM_HEAP_VISIT_FIELD(visitor->heap, node->document->links_collection);

		/* The anchors, embeds and applets lists keep their identity the same way. */
		VM_HEAP_VISIT_FIELD(visitor->heap, node->document->anchors_collection);
		VM_HEAP_VISIT_FIELD(visitor->heap, node->document->embeds_collection);
		VM_HEAP_VISIT_FIELD(visitor->heap, node->document->applets_collection);

		/* Form collection identity survives while the Document remains reachable. */
		VM_HEAP_VISIT_FIELD(visitor->heap, node->document->forms_collection);

		/* Image collection identity participates in the same collectible Document cache graph. */
		VM_HEAP_VISIT_FIELD(visitor->heap, node->document->images_collection);

		/* Script collection identity is kept the same way as the image collection's. */
		VM_HEAP_VISIT_FIELD(visitor->heap, node->document->scripts_collection);

		/* The all collection's identity is kept the same way. */
		VM_HEAP_VISIT_FIELD(visitor->heap, node->document->all_collection);

		/* A Document alone preserves its current live stylesheet query identity. */
		VM_HEAP_VISIT_FIELD(visitor->heap, node->document->style_sheets);
		VM_HEAP_VISIT_FIELD(visitor->heap, node->document->adopted);
		VM_HEAP_VISIT_FIELD(visitor->heap, node->document->font_set);
		vm_heap_visit(visitor->heap, &node->document->font_ready);
		vm_heap_visit(visitor->heap, &node->document->font_started);

		/* The document's custom element registry lives as long as it does. */
		VM_HEAP_VISIT_FIELD(visitor->heap, node->document->registry);
	}

	/* Connected relatives retain the live tree around a saved node. */
	if (node->parent != NULL)
		vm_visit_fixed(visitor, &node->parent->cell);
	if (node->previous != NULL)
		vm_visit_fixed(visitor, &node->previous->cell);
	if (node->next != NULL)
		vm_visit_fixed(visitor, &node->next->cell);
	if (node->first_child != NULL)
		vm_visit_fixed(visitor, &node->first_child->cell);
	if (node->last_child != NULL)
		vm_visit_fixed(visitor, &node->last_child->cell);
}

/* Marks what an element refers to: its links, names, attributes and template contents. */
static void
element_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct dom_element *element;
	const struct dom_aria_reference *reference;
	size_t index;

	/* Marks the links every node has. */
	node_trace(visitor, cell);

	/* Marks the names and the template contents. */
	element = (struct dom_element *)cell;
	VM_HEAP_TRACE_FIELD(visitor->heap, element->local_name);
	if (element->prefix != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, element->prefix);

	/* Arbitrary script namespace URIs remain alive with their element graph. */
	if (element->namespace_uri != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, element->namespace_uri);

	/* Template and frame ownership remain independent of namespace identity. */
	if (element->content != NULL)
		vm_visit_fixed(visitor, &element->content->cell);
	if (element->shadow_root != NULL)
		vm_visit_fixed(visitor, &element->shadow_root->cell);
	if (element->child_context != NULL)
		vm_visit_fixed(visitor, element->child_context);

	/* Pending source identity is independent of the published child context. */
	if (element->child_source != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, element->child_source);
	if (element->child_attribute != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, element->child_attribute);
	if (element->object_data != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, element->object_data);
	if (element->child_navigation != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, element->child_navigation);
	if (element->frame_listeners != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, element->frame_listeners);
	if (element->frame_listeners_origin != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, element->frame_listeners_origin);

	/* The exact inline source remains live with its Element, independently of the rounded attribute. */
	if (element->inline_style_source != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, element->inline_style_source);
	if (element->inline_style_cache != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, element->inline_style_cache);
	if (element->nonce != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, element->nonce);

	/* A registry of the element's own lives as long as the element. */
	if (element->registry != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, element->registry);

	/* A reachable native style element retains its current binding-owned source model. */
	if (element->style_sheet != NULL)
		vm_visit_fixed(visitor, element->style_sheet);

	/* An SVG element retains the binding's records of its reflected attributes. */
	if (element->svg_reflect != NULL)
		vm_visit_fixed(visitor, element->svg_reflect);

	/* A canvas retains its 2D context, which owns its picture. */
	if (element->canvas_context != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, element->canvas_context);

	/* A frame element keeps the target name of its browsing context. */
	if (element->frame_name != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, element->frame_name);

	/* An output keeps the default value a script's setting of its value saved. */
	if (element->output_default != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, element->output_default);

	/* A custom element keeps the names of the states :state() matches. */
	if (element->custom_states != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, element->custom_states);

	/* A script keeps the text that was judged or parsed. */
	if (element->script_text != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, element->script_text);

	/* A frame element keeps the window proxy its scripts were given. */
	if (element->frame_proxy != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, element->frame_proxy);
	if (element->frame_window != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, element->frame_window);

	/* The elements a script set for ARIA attributes. */
	for (reference = element->aria_references; reference != NULL; reference = reference->next) {
		for (index = 0; index < reference->count; index++)
			vm_visit_fixed(visitor, &reference->elements[index]->node.cell);
	}

	/* The token lists a script asked for. */
	for (index = 0; index < DOM_TOKEN_LISTS; index++) {
		if (element->token_lists[index] != NULL)
			VM_HEAP_TRACE_FIELD(visitor->heap, element->token_lists[index]);
	}

	/* The declaration of its style and the map of its data-* attributes a script asked for. */
	if (element->style_declaration != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, element->style_declaration);
	if (element->dataset_map != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, element->dataset_map);

	/* A slot keeps the nodes assign() gave it, and an element the slot it was given to. */
	for (index = 0; index < element->manual_count; index++)
		vm_visit_fixed(visitor, &element->manual_nodes[index]->cell);
	if (element->manual_slot != NULL)
		vm_visit_fixed(visitor, &element->manual_slot->node.cell);

	/* A popover shown keeps the element that showed it. */
	if (element->popover_invoker != NULL)
		vm_visit_fixed(visitor, &element->popover_invoker->node.cell);

	/* A form and a fieldset keep their cached live controls list across collection. */
	if (element->controls_collection != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, element->controls_collection);

	/* A control keeps the list of its labels a script asked for. */
	if (element->control != NULL && element->control->labels_collection != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, element->control->labels_collection);

	/* A file input keeps the list of its chosen files. */
	if (element->control != NULL && element->control->files != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, element->control->files);

	/* A form's past names keep their names and elements. */
	if (element->past_names != NULL) {
		for (index = 0; index < element->past_names->count; index++) {
			VM_HEAP_TRACE_FIELD(visitor->heap, element->past_names->entries[index].name);
			vm_visit_fixed(visitor, &element->past_names->entries[index].element->node.cell);
		}

		/* The members of its last list, which may have left it since. */
		for (index = 0; index < element->past_names->member_count; index++)
			vm_visit_fixed(visitor, &element->past_names->members[index]->node.cell);

		/* The Document the list is of, so that no other takes its address while the list names it. */
		if (element->past_names->members_document != NULL)
			vm_visit_fixed(visitor, &element->past_names->members_document->node.cell);
	}
	if (element->attributes_collection != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, element->attributes_collection);

	/* The cached current select remains valid during option-owner reconciliation. */
	if (element->option_select != NULL)
		vm_visit_fixed(visitor, &element->option_select->cell);
	if (element->select_selected != NULL)
		vm_visit_fixed(visitor, &element->select_selected->cell);

	/* Native select caches survive while the actual select alone remains reachable. */
	if (element->options_collection != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, element->options_collection);

	/* Table collection caches survive when only their native root remains reachable. */
	if (element->bodies_collection != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, element->bodies_collection);
	if (element->rows_collection != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, element->rows_collection);
	if (element->cells_collection != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, element->cells_collection);

	/* Marks each attribute's strings. */
	for (index = 0; index < element->attribute_count; index++) {
		VM_HEAP_TRACE_FIELD(visitor->heap, element->attributes[index].name);
		VM_HEAP_TRACE_FIELD(visitor->heap, element->attributes[index].value);
		if (element->attributes[index].prefix != NULL)
			VM_HEAP_TRACE_FIELD(visitor->heap, element->attributes[index].prefix);
		if (element->attributes[index].namespace_uri != NULL)
			VM_HEAP_TRACE_FIELD(visitor->heap, element->attributes[index].namespace_uri);

		/* An Attr a script has seen lives as long as the element does. */
		if (element->attributes[index].attr != NULL)
			vm_visit_fixed(visitor, &element->attributes[index].attr->node.cell);
	}
#if VM_HEAP_NEW

	/* Keeps the <source> child a media record's choice last passed alive with this element. */
	if (element->media_source != NULL)
		vm_visit_fixed(visitor, &element->media_source->cell);

	/* Keeps every layout observer watching this element alive with it. */
	for (index = 0; index < element->layout_observer_count; index++)
		vm_visit_fixed(visitor, element->layout_observers[index]);
#endif
}

/* Marks what an Attr refers to: its owner and the strings of its own record. */
static void
attr_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct dom_attr *attr;

	/* Marks the links every node has. */
	node_trace(visitor, cell);

	/* The owner element, while the Attr is on one. */
	attr = (struct dom_attr *)cell;
	if (attr->owner != NULL)
		vm_visit_fixed(visitor, &attr->owner->node.cell);

	/* The strings of the Attr's own record. */
	if (attr->self.name != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, attr->self.name);
	if (attr->self.value != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, attr->self.value);
	if (attr->self.prefix != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, attr->self.prefix);
	if (attr->self.namespace_uri != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, attr->self.namespace_uri);
}

#if VM_HEAP_NEW
/* Releases native resources owned by a dead element body. */
static void
element_finalize_native(
	struct vm_heap *heap,
	struct vm_native *native)
{
	/* Delegates to the element finalizer shared with the legacy collector. */
	element_finalize(heap, &native->cell);
}
#endif

/* Frees the attribute array of a dead element. */
static void
element_finalize(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct dom_element *element;
#if VM_HEAP_NEW
	struct vm_cell **layout_observers;
	void (*layout_detach)(struct vm_cell *observer, struct dom_element *element);
	void (*media_lost)(void *record);
	void *media_record;
	size_t layout_count;
#endif
	unsigned index;

	UNUSED_PARAMETER(heap);

	/* The strings are cells of their own; only the array and a control's state are the element's. */
	element = (struct dom_element *)cell;
#if VM_HEAP_NEW

	/* Tells an attached media record that this element died before releasing storage. */
	if (element->media_lost != NULL) {
		media_lost = element->media_lost;
		media_record = element->media_record;
		element->media_lost = NULL;
		element->media_record = NULL;
		element->media_source = NULL;
		media_lost(media_record);
	}

	/* Detaches every layout observer still watching this element and frees the retention list. */
	if (element->layout_observers != NULL) {
		layout_observers = element->layout_observers;
		layout_count = element->layout_observer_count;
		layout_detach = element->layout_observer_detach;
		element->layout_observers = NULL;
		element->layout_observer_count = 0U;
		element->layout_observer_capacity = 0U;
		element->layout_observer_detach = NULL;
		if (layout_detach != NULL) {
			/* Notifies each observer so it drops its reference to this element. */
			for (index = 0; index < layout_count; index++)
				layout_detach(layout_observers[index], element);
		}

		/* Releases the element's layout observer retention table. */
		free(layout_observers);
	}
#endif

	/* Frees the element's owned attribute array and auxiliary C records. */
	free(element->attributes);
	free(element->child_initiator);
	free(element->child_referrer);
	free(element->child_rules);
	free(element->child_post);
	free(element->child_shape);
	free(element->frame_blank);
	free(element->frame_source);
	if (element->frame_session_free != NULL)
		element->frame_session_free(element->frame_session);
	dom_element_reset_link_judge(element);
	dom_element_reset_style_imports(element);
	free(element->transitions);
	free(element->slot_nodes);
	free(element->manual_nodes);
	for (index = 0; index < DOM_ARIA_REFERENCE_COUNT; index++)
		dom_aria_reference_drop(element, index);
	if (element->past_names != NULL) {
		free(element->past_names->entries);
		free(element->past_names->members);
		free(element->past_names);
	}
	dom_control_free(element);
	wb_stats_memory_add(WB_MEMORY_DOM, -(int64_t)sizeof(*element));
}

/* Marks actual character-node ownership and the optional ProcessingInstruction target. */
static void
character_data_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct dom_character_data *data;

	/* Ordinary node links retain the actual owner and connected tree. */
	node_trace(visitor, cell);
	data = (struct dom_character_data *)cell;
	if (data->target != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, data->target);

	/* A text keeps the slot it was given to. */
	if (data->manual_slot != NULL)
		vm_visit_fixed(visitor, &data->manual_slot->node.cell);

	/* Succeeded: the target has no independent permanent root. */
	return;
}

#if VM_HEAP_NEW
/* Releases the character buffer owned by a dead character-data body. */
static void
character_data_finalize_native(
	struct vm_heap *heap,
	struct vm_native *native)
{
	/* Delegates to the character-data finalizer shared with the legacy collector. */
	character_data_finalize(heap, &native->cell);
}

/* Reports the external UTF-16 buffer capacity owned by a character-data body. */
static size_t
character_data_external(
	const struct vm_native *native)
{
	const struct dom_character_data *text;

	/* Counts the allocated UTF-16 storage held outside the heap. */
	text = (const struct dom_character_data *)(const void *)native;
	return text->data.capacity * sizeof(uint16_t);
}
#endif

/* Frees the C character buffer of a dead Text, CDATA, Comment or PI node. */
static void
character_data_finalize(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct dom_character_data *text;

	/* Frees the buffer. */
	text = (struct dom_character_data *)cell;
	character_data_tell(heap, text->data.capacity, 0);
	wb_units_release(&text->data);
	wb_stats_memory_add(WB_MEMORY_DOM, -(int64_t)sizeof(*text));
}

/*
 * Tells the heap that a node's buffer, which is outside it, went from room for
 * before characters to room for after: the texts a page takes out of its
 * document are freed by a collection, which their bytes bring nearer.
 */
static void
character_data_tell(
	struct vm_heap *heap,
	size_t before,
	size_t after)
{
	/* Most changes fit in the room there is. */
	if (before == after)
		return;

	/* The difference, more or fewer. */
	if (after > before)
		vm_heap_external(heap, (ptrdiff_t)((after - before) * sizeof(uint16_t)));
	else
		vm_heap_external(heap, -(ptrdiff_t)((before - after) * sizeof(uint16_t)));
}

/* Marks what a shadow root refers to: its links and its host. */
static void
shadow_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct dom_shadow_root *root;

	/* Marks the links every node has. */
	node_trace(visitor, cell);

	/* Marks the host. */
	root = (struct dom_shadow_root *)cell;
	if (root->host != NULL)
		vm_visit_fixed(visitor, &root->host->node.cell);
	if (root->style_sheets != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, root->style_sheets);
	if (root->registry != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, root->registry);
	if (root->adopted != NULL)
		vm_visit_fixed(visitor, &root->adopted->cell);
}

/* Marks what a template's contents refer to: its links and its template. */
static void
template_content_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct dom_template_content *content;

	/* Marks the links every node has. */
	node_trace(visitor, cell);

	/* Marks the template, which script may have dropped while keeping the contents. */
	content = (struct dom_template_content *)cell;
	if (content->host != NULL)
		vm_visit_fixed(visitor, &content->host->node.cell);
}

/* Reports the template or shadow host of a fragment root, or NULL for another node. */
struct dom_element *
dom_fragment_host(
	const struct dom_node *node)
{
	const struct dom_template_content *content;

	if (node == NULL || node->type != DOM_DOCUMENT_FRAGMENT)
		return NULL;
#if VM_HEAP_NEW
	if (node->cell.type == &template_content_class.cell) {
#else
	if (node->cell.type == &template_content_type) {
#endif
		content = (const struct dom_template_content *)node;
		return content->host;
	}
	return dom_shadow_host(node);
}

/*
 * Gives an element a shadow root, or returns NULL when memory runs out.
 */
struct dom_shadow_root *
dom_shadow_attach(
	struct dom_element *host,
	int closed,
	int delegates_focus)
{
	struct dom_shadow_root *root;
	struct vm_cell *host_root;
	int error;

	/* The host stays alive while the root is allocated. */
	host_root = &host->node.cell;
	error = vm_heap_add_root(host->node.document->heap, &host_root);
	if (error != 0)
		return NULL;
#if VM_HEAP_NEW
	root = (struct dom_shadow_root *)node_alloc(host->node.document, &shadow_class, sizeof(*root), DOM_DOCUMENT_FRAGMENT);
#else
	root = (struct dom_shadow_root *)node_alloc(host->node.document, &shadow_type, sizeof(*root), DOM_DOCUMENT_FRAGMENT);
#endif
	vm_heap_remove_root(host->node.document->heap, &host_root);
	if (root == NULL)
		return NULL;

	/* The root belongs to its host. */
	root->host = host;
	root->closed = closed;
	root->delegates_focus = delegates_focus;
	root->sheets_stamp = dom_sheets_stamp_new();
	host->shadow_root = &root->node;
	dom_node_barrier(&host->node, root);

	/* A document with a registry of its own gives it to the shadow roots it makes. */
	if ((host->node.document->node.flags & DOM_NODE_REGISTRY_OWN) != 0U)
		dom_registry_set(&root->node, host->node.document->registry, 0);

	/* The document knows it has shadow trees, and the host is drawn anew. */
	host->node.document->shadow_attached = 1;
	dom_note_change(&host->node, DOM_CHANGE_SHADOW, NULL, NULL);

	/* Succeeded: the host has its shadow tree. */
	return root;
}

/* Reports the shadow root a node is, or NULL when it is another kind of node. */
struct dom_shadow_root *
dom_shadow_of(
	const struct dom_node *node)
{
#if VM_HEAP_NEW
	if (node == NULL || node->type != DOM_DOCUMENT_FRAGMENT || node->cell.type != &shadow_class.cell)
		return NULL;
#else
	if (node == NULL || node->type != DOM_DOCUMENT_FRAGMENT || node->cell.type != &shadow_type)
		return NULL;
#endif
	return (struct dom_shadow_root *)node;
}

/* Reports the host of a shadow root node, or NULL for another node. */
struct dom_element *
dom_shadow_host(
	const struct dom_node *node)
{
	const struct dom_shadow_root *root;

	root = dom_shadow_of(node);
	if (root == NULL)
		return NULL;
	return root->host;
}

/* Reports the root of the tree a node is in: the node itself when it has no parent. */
struct dom_node *
dom_tree_root(
	const struct dom_node *node)
{
	while (node->parent != NULL)
		node = node->parent;
	return (struct dom_node *)node;
}

/*
 * Reports the root of the tree a node is in as dom_tree_root does, for the
 * code that runs at each change of a tree.
 *
 * It keeps in the document what a long walk up found, so that a script that
 * makes a tree deeper node by node does not walk all of it at each of them.
 * Only the thread that may change the trees calls it: one that reads beside
 * others uses dom_tree_root.
 */
struct dom_node *
dom_tree_root_changing(
	const struct dom_node *node)
{
	struct dom_document *document;
	const struct dom_node *walk;
	const struct dom_node *behind;
	struct dom_node *root;
	size_t steps;

	/* Up to the root, or to the node whose root is known. */
	document = node->document;
	behind = node;
	walk = node;
	steps = 0;
	while (walk->parent != NULL && walk != document->root_below) {
		walk = walk->parent;
		steps++;

		/* Another node follows a few behind. */
		if (steps > NODE_ROOT_BEHIND)
			behind = behind->parent;
	}

	/* The walk ended at a node that is in the same tree as the root that is known. */
	root = (struct dom_node *)walk;
	if (walk->parent != NULL)
		root = document->root_above;

	/* The next walks begin near this node, above or below it: what is kept is a little way up. */
	if (steps > NODE_ROOT_FAR) {
		document->root_below = behind;
		document->root_above = root;
	}

	/* The root of the tree as it is now. */
	return root;
}

/*
 * Forgets the root a document keeps, when child, which is linked to a parent
 * or taken from it now, may be the node that it is the root of or one above
 * that.
 */
void
dom_tree_root_forget(
	struct dom_document *document,
	const struct dom_node *child)
{
	/* A node without children is above no other. */
	if (child->first_child == NULL && child != document->root_below)
		return;

	/* The next long walk finds one again. */
	document->root_below = NULL;
	document->root_above = NULL;
}

/*
 * Keeps at most one HTML details element of a name group open: those of one
 * tree (a shadow tree is one of its own) whose name attributes have the same
 * value, which is not empty.  With others, the open details closes any other
 * of its group that is open; without, details closes itself when another of
 * its group is open.  Returns zero or the error the attribute's removal
 * reports.
 */
int
dom_details_exclusive(
	struct dom_element *details,
	int others)
{
	const struct vm_string *name;
	const struct vm_string *other_name;
	struct dom_element *other;
	struct dom_element *closing;
	struct dom_node *root;
	struct dom_node *walk;
	size_t index;

	/* Only an open details with a name that is not empty is in a group. */
	name = dom_attribute_ascii(details, "name");
	if (name == NULL || name->length == 0U || dom_attribute_ascii(details, "open") == NULL)
		return 0;

	/* The first other open details of the group, in tree order (there is at most one). */
	other = NULL;
	root = dom_tree_root(&details->node);
	for (walk = root; walk != NULL && other == NULL; ) {
		if (walk != &details->node && dom_element_is(walk, DOM_NS_HTML, DOM_TAG_DETAILS)) {
			other_name = dom_attribute_ascii((struct dom_element *)walk, "name");
			if (other_name != NULL && vm_string_equal(name, other_name) &&
			    dom_attribute_ascii((struct dom_element *)walk, "open") != NULL)
				other = (struct dom_element *)walk;
		}

		/* The next node in tree order within the root. */
		if (walk->first_child != NULL) {
			walk = walk->first_child;
			continue;
		}
		while (walk != NULL && walk != root && walk->next == NULL)
			walk = walk->parent;
		walk = walk == NULL || walk == root ? NULL : walk->next;
	}
	if (other == NULL)
		return 0;

	/* The one that closes loses its open attribute, as a script's removal would take it. */
	closing = others ? other : details;
	for (index = 0; index < closing->attribute_count; index++) {
		if (closing->attributes[index].ns == DOM_NS_NONE && vm_string_equal_ascii(closing->attributes[index].name, "open"))
			return dom_element_remove_attribute_record(closing, &closing->attributes[index]);
	}
	return 0;
}

/*
 * Tells whether a node is of a template's inert contents document: it is
 * marked so, or its shadow-including root is a template's contents.
 */
int
dom_template_inert(
	const struct dom_node *node)
{
	const struct dom_node *root;
	const struct dom_element *host;

	/* A node marked when it went into or out of a template's contents. */
	if ((node->flags & DOM_NODE_TEMPLATE_INERT) != 0)
		return 1;

	/* Otherwise its shadow-including root tells: a template's contents are the fragment roots that are not shadow roots. */
	root = dom_tree_root(node);
	for (host = dom_shadow_host(root); host != NULL; host = dom_shadow_host(root))
		root = dom_tree_root(&host->node);
	return (root->flags & DOM_NODE_TEMPLATE_INERT) != 0 || dom_fragment_host(root) != NULL;
}

/* Tells whether an element may host a shadow tree (HTML elements other than the few that must not). */
int
dom_can_attach_shadow(
	const struct dom_element *element)
{
	size_t index;

	if (element->node.type != DOM_ELEMENT || element->ns != DOM_NS_HTML || element->shadow_root != NULL)
		return 0;
	switch (element->tag) {
	case DOM_TAG_ARTICLE:
	case DOM_TAG_ASIDE:
	case DOM_TAG_BLOCKQUOTE:
	case DOM_TAG_BODY:
	case DOM_TAG_DIV:
	case DOM_TAG_FOOTER:
	case DOM_TAG_H1:
	case DOM_TAG_H2:
	case DOM_TAG_H3:
	case DOM_TAG_H4:
	case DOM_TAG_H5:
	case DOM_TAG_H6:
	case DOM_TAG_HEADER:
	case DOM_TAG_MAIN:
	case DOM_TAG_NAV:
	case DOM_TAG_P:
	case DOM_TAG_SECTION:
	case DOM_TAG_SPAN:
		return 1;
	case DOM_TAG_UNKNOWN:
		/* A custom element's name has a hyphen. */
		for (index = 0; index < element->local_name->length; index++) {
			if (vm_string_at(element->local_name, index) == '-')
				return 1;
		}
		return 0;
	default:
		return 0;
	}
}

/* Marks what a DOCTYPE refers to: its links and strings. */
static void
doctype_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct dom_doctype *doctype;

	/* Marks the links every node has. */
	node_trace(visitor, cell);

	/* Marks the strings. */
	doctype = (struct dom_doctype *)cell;
	VM_HEAP_VISIT_FIELD(visitor->heap, doctype->name);
	VM_HEAP_VISIT_FIELD(visitor->heap, doctype->public_id);
	VM_HEAP_VISIT_FIELD(visitor->heap, doctype->system_id);
}

/* Allocates a node of a kind in its document's heap. */
#if VM_HEAP_NEW
static struct dom_node *
node_alloc(
	struct dom_document *document,
	const struct vm_native_class *node_class,
	size_t size,
	int node_type)
{
	struct dom_node *node;

	/* Allocates the shared native body cell, zeroed. */
	node = (struct dom_node *)(void *)vm_native_new(document->heap, node_class, size);
	if (node == NULL)
		return NULL;

	/* Records the kind and the document. */
	node->type = (uint16_t)node_type;
	node->document = document;

	/* Succeeded: the node is detached. */
	return node;
}
#else
static struct dom_node *
node_alloc(
	struct dom_document *document,
	const struct vm_cell_type *type,
	size_t size,
	int node_type)
{
	struct dom_node *node;

	/* Allocates the cell, zeroed. */
	node = vm_heap_alloc(document->heap, type, size);
	if (node == NULL)
		return NULL;

	/* Records the kind and the document. */
	node->type = (uint16_t)node_type;
	node->document = document;

	/* Succeeded: the node is detached. */
	return node;
}
#endif

/* Makes a text or comment node holding length units. */
static struct dom_node *
character_data_create(
	struct dom_document *document,
	int node_type,
	const uint16_t *units,
	size_t length)
{
	struct dom_character_data *text;
	int error;

	/* Allocates the node's cell. */
#if VM_HEAP_NEW
	text = (struct dom_character_data *)node_alloc(document, &character_data_class, sizeof(*text), node_type);
#else
	text = (struct dom_character_data *)node_alloc(document, &character_data_type, sizeof(*text), node_type);
#endif
	if (text == NULL)
		return NULL;
	wb_stats_memory_add(WB_MEMORY_DOM, (int64_t)sizeof(*text));

	/* Copies the characters into the node's buffer (an empty node owns no buffer). */
	wb_units_init(&text->data);
	error = wb_units_append(&text->data, units, length);
	if (error != 0)
		return NULL;
	character_data_tell(document->heap, 0, text->data.capacity);

	/* Succeeded: the node is detached. */
	return &text->node;
}

/* Assign one ordinary no-namespace attribute and report publication separately from notification success. */
static int
node_set_attribute(
	struct dom_element *element,
	struct vm_string *name,
	struct vm_string *value,
	int *committed)
{
	struct dom_attribute *attribute;
	struct vm_string *old_value;
	int error;

	/* Preserve a range input's current value before min, max, or step changes. */
	error = dom_input_range_before_attribute(element, name);
	if (error != 0)
		return error;

	/* Existing attributes lend their retired value until the notification hook roots it. */
	*committed = 0;
	old_value = NULL;
	attribute = dom_element_find_attribute(element, DOM_NS_NONE, name);
	if (attribute != NULL) {
		/* The element keeps the value for long, so an old string serves it. */
		value = vm_string_tenure(element->node.document->heap, value);

		/* These native value, select-state and generation updates allocate no VM cells. */
		old_value = attribute->value;
		name = attribute->name;
		attribute->value = value;
		dom_node_barrier(&element->node, value);
		dom_input_range_after_attribute(element, name);
		dom_select_attribute_changed(element, name, 1, 1);
		if (vm_string_equal(old_value, value)) {
			/* The same value again: no style or layout can differ, so only the quiet generation grows. */
			element->node.document->generation++;
			element->node.document->quiet_generation++;
		} else {
			node_attribute_changed(element, DOM_NS_NONE, name, old_value);
		}
	} else {
		/* Append publishes all native attribute edges before any notification can allocate. */
		error = dom_element_add_attribute(element, DOM_NS_NONE, NULL, name, value);
		if (error != 0)
			return error;
		dom_input_range_after_attribute(element, name);
	}

	/* Publish commit before notifications can fail or reenter the declaration model. */
	*committed = 1;

	/* The ordinary commit is complete, including a same-value assignment. */
	error = node_attribute_notify(element, name, DOM_NS_NONE, NULL, old_value);
	if (error != 0)
		return error;

	/* Succeeded: the attribute and every interested observer see the committed change. */
	return 0;
}

/*
 * Stamps an element with the document's url_epoch when an attribute of no namespace that holds a URL it shows is set: src, data,
 * or style (not CSSOM's own commit of it, which keeps the URLs it was given).
 */
static void
node_note_url(
	struct dom_element *element,
	const struct vm_string *name)
{
	/* The attributes whose URLs are resolved when they are set. */
	if (vm_string_equal_ascii(name, "src") ||
	    vm_string_equal_ascii(name, "data") ||
	    (vm_string_equal_ascii(name, "style") && !element->inline_style_updating))
		element->url_epoch = element->node.document->url_epoch;
}

/* Delivers committed ordinary attribute snapshots through an opaque binding-owner hook. */
static int
node_attribute_notify(
	struct dom_element *element,
	struct vm_string *name,
	int ns,
	struct vm_string *namespace_uri,
	struct vm_string *old_value)
{
	struct dom_document *document;
	struct dom_attribute *attribute;
	struct vm_cell *element_root;
	int error;
	int is_style;
	int same;
	int matches;
	int judge;
	int retype;
	int old_type;
	int rooted;

	/* External style changes reparse even when the exact serialized string object is assigned again. */
	is_style = 0;
	if (ns == DOM_NS_NONE)
		is_style = vm_string_equal_ascii(name, "style");

	/* A document under a policy keeps the declarations of before until the policy has been asked about the new text. */
	document = element->node.document;
	judge = 0;
	if (is_style &&
	    !element->inline_style_updating) {
		attribute = dom_element_find_attribute(element, DOM_NS_NONE, name);
		same = 0;
		if (attribute != NULL && old_value != NULL)
			same = vm_string_equal(old_value, attribute->value);

		/* A removal takes the declarations with it, as does a document under no policy; the same text again is not asked about. */
		if (document->style_admitted == NULL || attribute == NULL) {
			/* Declarations kept apart from the same text change back with it, which the text does not show. */
			if (same && element->inline_style_source != NULL) {
				matches = vm_string_equal(element->inline_style_source, attribute->value);
				if (!matches)
					node_attribute_changed(element, DOM_NS_NONE, name, old_value);
			}
			element->inline_style_source = NULL;
		} else if (!same) {
			if (element->inline_style_source == NULL && old_value != NULL) {
				element->inline_style_source = old_value;
				dom_node_barrier(&element->node, old_value);
			}
			judge = 1;
		}
	}

	/* A source URL the element names is resolved against the base URL of now. */
	if (ns == DOM_NS_NONE)
		node_note_url(element, name);

	/* An input's new type is followed up once the observers heard of it; the type before is taken now, as the hook may change one again. */
	retype = 0;
	if (ns == DOM_NS_NONE && element->ns == DOM_NS_HTML && element->tag == DOM_TAG_INPUT)
		retype = vm_string_equal_ascii(name, "type");
	old_type = document->input_type_before;

	/* The element is used after the hook and after the policy is asked, whoever holds it. */
	element_root = &element->node.cell;
	rooted = judge || retype;
	if (rooted) {
		error = vm_heap_add_root(document->heap, &element_root);
		if (error != 0)
			return error;
	}

	/* Parser and standalone Documents have no attached notification owner.  The hook must root every borrowed snapshot before performing a VM allocation. */
	error = 0;
	if (document->attribute_changed != NULL)
		error = document->attribute_changed(document, element, name, ns, namespace_uri, old_value);

	/* The policy is asked last: it makes VM cells, and the borrowed snapshots are no longer needed. */
	if (judge && error == 0)
		error = node_style_judge(element);
	if (retype && error == 0)
		error = dom_input_type_changed(element, old_type);
	if (rooted)
		vm_heap_remove_root(document->heap, &element_root);
	if (error != 0)
		return error;

	/* Succeeded: all interested owner registrations accepted this change. */
	return 0;
}

/*
 * Asks the policy of the element's document about the text of its style
 * attribute, which it has: admitted, the declarations follow the attribute;
 * refused, they stay what they were, or nothing when there were none.
 */
static int
node_style_judge(
	struct dom_element *element)
{
	struct dom_document *document;
	struct dom_attribute *attribute;
	struct vm_string *name;
	struct vm_string *empty;
	struct vm_cell *element_root;
	int admitted;
	int error;

	/* A document that left its policy asks nothing (the hook may have changed it). */
	document = element->node.document;
	if (document->style_admitted == NULL) {
		element->inline_style_source = NULL;
		return 0;
	}

	/* The parser's copies and foreign elements are not held by their callers. */
	element_root = &element->node.cell;
	error = vm_heap_add_root(document->heap, &element_root);
	if (error != 0)
		return error;

	/* The attribute's text is what is asked about (its record holds the string). */
	error = 0;
	admitted = 1;
	name = vm_atom_from_ascii(document->heap, "style");
	if (name == NULL) {
		error = ENOMEM;
		goto cleanup;
	}
	attribute = dom_element_find_attribute(element, DOM_NS_NONE, name);
	if (attribute == NULL)
		goto cleanup;
	error = document->style_admitted(document, element, attribute->value, &admitted);
	if (error != 0)
		goto cleanup;

	/* Admitted, the attribute's text is the declarations. */
	if (admitted) {
		element->inline_style_source = NULL;
		goto cleanup;
	}

	/* Refused with nothing declared before: the element declares nothing. */
	if (element->inline_style_source == NULL) {
		empty = vm_atom_from_ascii(document->heap, "");
		if (empty == NULL) {
			error = ENOMEM;
			goto cleanup;
		}
		element->inline_style_source = empty;
		dom_node_barrier(&element->node, empty);
	}

cleanup:
	vm_heap_remove_root(document->heap, &element_root);

	/* Reports a failure (memory). */
	if (error != 0)
		return error;

	/* Succeeded: the declarations are settled. */
	return 0;
}

/*
 * Counts a change to an element's attribute in its document's generation,
 * and in the quiet part of it when the attribute is a data-* one of no
 * namespace that the page says no style sheet names (which is not recorded
 * as a change); any other is recorded (dom_note_change), with the value
 * the attribute had (dom_attribute_absent for none).
 */
static void
node_attribute_changed(
	struct dom_element *element,
	int ns,
	const struct vm_string *name,
	const struct vm_string *old_value)
{
	static const char prefix[] = "data-";
	struct dom_document *document;
	size_t index;
	uint16_t unit;
	int styled;
	int quiet;

	/* A nonce attribute set or removed is the element's nonce from now on. */
	if (element->nonce != NULL && ns == DOM_NS_NONE && vm_string_equal_ascii(name, "nonce"))
		element->nonce = NULL;

	/* A slot attribute moves its element to another slot; a slot's name takes other nodes. */
	dom_slots_attribute_changed(element, ns, name);

	/* An ARIA attribute written again drops the elements set for it. */
	dom_aria_attribute_changed(element, ns, name);

	/* Only a data-* attribute of no namespace on a page that can tell can be quiet. */
	document = element->node.document;
	quiet = document->attribute_styled != NULL && ns == DOM_NS_NONE && name->length > sizeof(prefix) - 1U;

	/* The prefix, as HTML's attribute names have it. */
	for (index = 0; quiet && index < sizeof(prefix) - 1U; index++) {
		unit = vm_string_at(name, index);
		if (unit != (uint16_t)prefix[index])
			quiet = 0;
	}

	/* One that a style sheet names, or that the element's own style attribute may read with attr(), may change a style. */
	if (quiet) {
		styled = document->attribute_styled(document->attribute_styled_context, element, name);
		if (styled)
			quiet = 0;
	}

	/* The change is one no style can see: the generation grows, and so does its quiet part, and nothing else is recorded. */
	if (quiet) {
		document->generation++;
		document->quiet_generation++;
		return;
	}

	/* Every other change makes the document's generation grow and is recorded. */
	dom_note_attribute_change(element, ns, name, old_value);
}
