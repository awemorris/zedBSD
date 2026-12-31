/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The custom element registry each node is associated with.
 * https://dom.spec.whatwg.org/#element-custom-element-registry
 *
 * Most nodes keep nothing: an element or a shadow root without
 * DOM_NODE_REGISTRY_OWN has its document's window's global registry, or
 * null when the document has no window.  Only a node given another
 * registry, or null where the document has a global one, keeps its own,
 * so that making, copying and moving ordinary elements does nothing more
 * than test the flag.  The registry itself is a script object, which the
 * node keeps alive.
 */

#include "dom/dom.h"
#include "userland/desktop/portable.h"

#include <stdlib.h>
#include <string.h>

/*
 * Whether the environment asks for the scoped registries: -1 until it is
 * first asked, then 0 or 1 for the life of the program.  Any thread may be
 * the first to ask, so it is read and written through portable_atomic.
 */
static int registry_wanted = -1;

/*
 * Tells whether the environment variable BROWSER_SCOPED_REGISTRY is 1,
 * which alone shows scripts the members of scoped custom element
 * registries: they stay hidden until all of them are there.  The
 * environment is read at the first call.
 */
int
dom_registry_wanted(
	void)
{
	const char *text;
	int wanted;
	int differs;

	/* Read once. */
	wanted = portable_atomic_load(&registry_wanted, PORTABLE_RELAXED);
	if (wanted >= 0)
		return wanted;

	/* Only the value 1 asks for it. */
	wanted = 0;
	text = getenv("BROWSER_SCOPED_REGISTRY");
	if (text != NULL) {
		/* Compares the value with the one that shows the members. */
		differs = strcmp(text, "1");
		if (differs == 0)
			wanted = 1;
	}

	/* Keeps the answer. */
	portable_atomic_store(&registry_wanted, wanted, PORTABLE_RELAXED);

	/* Reports whether the members are shown. */
	return wanted;
}

/*
 * Gives the custom element registry of a document, an element or a shadow
 * root, or NULL for the null registry and for a node of another kind.
 */
struct vm_object *
dom_registry_of(
	const struct dom_node *node)
{
	const struct dom_element *element;
	const struct dom_shadow_root *root;
	const struct dom_document *document;
	struct vm_object *own;

	/* A document's registry is in its field. */
	if (node->type == DOM_DOCUMENT) {
		document = (const struct dom_document *)node;
		return document->registry;
	}

	/* Reads the registry an element or a shadow root holds of its own. */
	if (node->type == DOM_ELEMENT) {
		element = (const struct dom_element *)node;
		own = element->registry;
	} else {
		root = dom_shadow_of(node);
		if (root == NULL)
			return NULL;
		own = root->registry;
	}

	/* A node with a registry of its own answers with it, even when it is null. */
	if ((node->flags & DOM_NODE_REGISTRY_OWN) != 0U)
		return own;

	/* The others have their window's global registry, and a document without a window gives them none. */
	document = node->document;
	if (!document->registry_global)
		return NULL;

	/* Succeeded: the global registry of the document's window. */
	return document->registry;
}

/*
 * Gives a document, an element or a shadow root a registry of its own, which
 * may be NULL (the null registry).  With keep, the null registry stays with
 * the node wherever it moves.  The global registry of the node's window is
 * what an element or a shadow root without one of its own has, so it keeps
 * none, and follows the node to another document: a registry a node holds of
 * its own is always a scoped one.
 */
void
dom_registry_set(
	struct dom_node *node,
	struct vm_object *registry,
	int keep)
{
	struct dom_element *element;
	struct dom_shadow_root *root;
	struct dom_document *document;
	int global;

	/* The global registry of the node's window is left to the document. */
	global = 0;
	if (registry != NULL && node->type != DOM_DOCUMENT && node->document->registry_global && node->document->registry != NULL)
		global = vm_same_object(vm_value_cell(node->document->registry), vm_value_cell(registry));
	if (global)
		registry = NULL;

	/* Stores the registry where the node's kind holds it. */
	if (node->type == DOM_ELEMENT) {
		element = (struct dom_element *)node;
		element->registry = registry;
	} else if (node->type == DOM_DOCUMENT) {
		document = (struct dom_document *)node;
		document->registry = registry;
	} else {
		root = dom_shadow_of(node);
		if (root == NULL)
			return;
		root->registry = registry;
	}

	/* Marks that the node has a registry of its own, and whether it keeps a null one; the global one is no registry of its own. */
	node->flags &= ~(DOM_NODE_REGISTRY_OWN | DOM_NODE_REGISTRY_KEEP);
	if (!global)
		node->flags |= DOM_NODE_REGISTRY_OWN;
	if (keep && !global)
		node->flags |= DOM_NODE_REGISTRY_KEEP;

	/* The node's heap remembers that the node holds the object. */
	dom_node_barrier(node, registry);
}

/*
 * Gives a node that is about to be adopted into another document the registry
 * it has there (DOM's adopting steps).  It is called before the node's
 * document changes, after the node's parent has been given its own, and
 * allocates nothing.
 *
 * A scoped registry and a kept null one stay with the node, and the global
 * one is that of the new document.  A node with the null registry takes the
 * new document's global one when it is a shadow root or stands at the top of
 * what is adopted (or right in a document fragment); under an element or a
 * shadow root it takes its parent's when that is a global one, and keeps the
 * null registry otherwise.
 */
void
dom_registry_adopt(
	struct dom_node *node)
{
	struct dom_element *element;
	struct dom_shadow_root *root;
	const struct dom_shadow_root *parent_root;
	struct dom_node *parent;
	struct vm_object **field;
	int under;

	/* Only elements and shadow roots have registries. */
	if (node->type == DOM_ELEMENT) {
		element = (struct dom_element *)node;
		field = &element->registry;
	} else {
		root = dom_shadow_of(node);
		if (root == NULL)
			return;
		field = &root->registry;
	}

	/* A scoped registry and a kept null one go with the node. */
	if ((node->flags & DOM_NODE_REGISTRY_OWN) != 0U) {
		if (*field != NULL || (node->flags & DOM_NODE_REGISTRY_KEEP) != 0U)
			return;
	} else if (node->document->registry_global) {
		/* The global registry: the node goes on keeping none, and has the new document's. */
		return;
	}

	/* The node has the null registry.  An element under an element or a shadow root looks at that. */
	parent = node->parent;
	under = 0;
	if (node->type == DOM_ELEMENT && parent != NULL) {
		parent_root = dom_shadow_of(parent);
		if (parent->type == DOM_ELEMENT || parent_root != NULL)
			under = 1;
	}

	/* Under one with a scoped or the null registry, it keeps the null registry. */
	if (under && (parent->flags & DOM_NODE_REGISTRY_OWN) != 0U) {
		dom_registry_set(node, NULL, 0);
		return;
	}

	/* Everywhere else it holds none, which gives it the new document's global one, or null without a window. */
	node->flags &= ~(DOM_NODE_REGISTRY_OWN | DOM_NODE_REGISTRY_KEEP);
	*field = NULL;
}

/*
 * Gives an element or a shadow root the registry of the node it is built
 * under: a scoped or the null one of parent's own, else none of its own,
 * which gives it its document's global one.  The null registry it takes is
 * not kept.  Nothing is done, and nothing allocated, when neither holds one.
 */
void
dom_registry_inherit(
	struct dom_node *node,
	const struct dom_node *parent)
{
	struct dom_element *element;
	struct dom_shadow_root *root;
	struct vm_object *own;

	/* Most nodes have none of their own, and nothing to take. */
	if (((node->flags | parent->flags) & DOM_NODE_REGISTRY_OWN) == 0U)
		return;

	/* A parent with a registry of its own gives it, the null one too. */
	if ((parent->flags & DOM_NODE_REGISTRY_OWN) != 0U) {
		own = dom_registry_of(parent);
		dom_registry_set(node, own, 0);
		return;
	}

	/* The node gives up its own, which the parent does not have. */
	if (node->type == DOM_ELEMENT) {
		element = (struct dom_element *)node;
		element->registry = NULL;
	} else {
		root = dom_shadow_of(node);
		if (root == NULL)
			return;
		root->registry = NULL;
	}
	node->flags &= ~(DOM_NODE_REGISTRY_OWN | DOM_NODE_REGISTRY_KEEP);
}

/*
 * Gives an element a parser made the registry of the node it is built under.
 * One whose tag named the customelementregistry attribute (named) has the
 * null registry instead, and keeps it wherever it moves.
 */
void
dom_registry_parsed(
	struct dom_element *element,
	const struct dom_node *parent,
	int named)
{
	/* The registry of the place it is built. */
	dom_registry_inherit(&element->node, parent);

	/* The attribute takes it away again. */
	if (named)
		dom_registry_set(&element->node, NULL, 1);
}
