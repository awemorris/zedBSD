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
 * the node wherever it moves.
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

	/* Marks that the node has a registry of its own, and whether it keeps a null one. */
	node->flags |= DOM_NODE_REGISTRY_OWN;
	node->flags &= ~DOM_NODE_REGISTRY_KEEP;
	if (keep)
		node->flags |= DOM_NODE_REGISTRY_KEEP;

	/* The node's heap remembers that the node holds the object. */
	dom_node_barrier(node, registry);
}
