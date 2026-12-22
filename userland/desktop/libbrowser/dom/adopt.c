/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* Checked adoption changes current Document ownership without replacing native nodes or wrappers. */

#include "dom/dom.h"

#include <errno.h>

static int adopt_prepare(struct dom_document *document, struct dom_node *node);
static int adopt_tree(struct dom_document *document, struct dom_node *node);
static struct dom_node *adopt_next(struct dom_node *root, struct dom_node *node);

/* How far the walk has gone through an element's parts when it comes back to it. */
enum adopt_stage {
	ADOPT_AFTER_CHILDREN,
	ADOPT_AFTER_CONTENT,
	ADOPT_AFTER_SHADOW
};

/*
 * Adopts a native subtree into a same-heap Document after validating its complete graph.
 * Original pre-removal notifications run before any current Document changes.
 */
int
dom_adopt(
	struct dom_document *document,
	struct dom_node *node)
{
	struct dom_document *origin;
	int status;

	/* Invalid native arguments cannot create a partial ownership change. */
	if (document == NULL || node == NULL)
		return EINVAL;

	/* Native heaps cannot share collectible cells, and Document nodes cannot be adopted. */
	if (node->document->heap != document->heap || node->type == DOM_DOCUMENT)
		return EINVAL;

	/* Every part of a node's graph shares its Document, so within that Document adoption only takes the node out of its parent. */
	if (node->document == document) {
		dom_remove(node);
		return 0;
	}

	/* All subtree heap checks and prospective registry allocations precede unlinking. */
	status = adopt_prepare(document, node);
	if (status != 0)
		return status;

	/*
	 * Original Document observers repair references while every old link still exists.  What the origin keeps for
	 * its layouts made before stops being its own (the nodes go on in another Document's trees): it lets all go.
	 */
	origin = node->document;
	if (origin->keep_removed)
		dom_kept_lose(origin);
	dom_remove(node);

	/* A rootless subtree leaves its Document without a removal, so cached collections over it must still go stale. */
	origin->generation++;
	origin->quiet_generation++;
	origin->shape_generation++;
	origin->listed_generation++;

	/* The subtree may bring shadow trees with it. */
	if (origin->shadow_attached)
		document->shadow_attached = 1;

	/* Transfers the prepared subtree without replacing its native identities. */
	status = adopt_tree(document, node);
	if (status != 0)
		return status;

	/* Succeeded: nodes and rooted weak iterator subscriptions belong to the current Document. */
	return 0;
}

/*
 * Reports the node after node in root's graph, or NULL after the last: a
 * node, then its children, then a template's contents, then a shadow tree.
 * The walk uses the links alone, so its depth costs no stack.
 */
static struct dom_node *
adopt_next(
	struct dom_node *root,
	struct dom_node *node)
{
	struct dom_element *element;
	struct dom_element *host;
	enum adopt_stage stage;

	/* Children come first. */
	if (node->first_child != NULL)
		return node->first_child;

	/* The node has no children left to visit. */
	stage = ADOPT_AFTER_CHILDREN;
	for (;;) {
		/* An element's contents follow its children, and its shadow tree follows both. */
		if (node->type == DOM_ELEMENT) {
			element = (struct dom_element *)node;
			if (stage == ADOPT_AFTER_CHILDREN && element->content != NULL)
				return element->content;
			if (stage != ADOPT_AFTER_SHADOW && element->shadow_root != NULL)
				return element->shadow_root;
		}

		/* The node is finished: the walk ends at the root, or goes on to the next sibling. */
		if (node == root)
			return NULL;
		if (node->next != NULL)
			return node->next;

		/* A parent's children are finished. */
		if (node->parent != NULL) {
			node = node->parent;
			stage = ADOPT_AFTER_CHILDREN;
			continue;
		}

		/* A template's contents or a shadow root goes back to its host. */
		host = dom_fragment_host(node);
		if (host == NULL)
			return NULL;
		stage = ADOPT_AFTER_SHADOW;
		if (host->content == node)
			stage = ADOPT_AFTER_CONTENT;
		node = &host->node;
	}
}

/* Validates descendants and preallocates a destination registry without changing DOM links. */
static int
adopt_prepare(
	struct dom_document *document,
	struct dom_node *node)
{
	struct dom_node *walk;
	int status;

	for (walk = node; walk != NULL; walk = adopt_next(node, walk)) {
		/* Native heaps cannot share collectible cells, and Document nodes cannot be adopted. */
		if (walk->document->heap != document->heap || walk->type == DOM_DOCUMENT)
			return EINVAL;

		/* A possible iterator migration performs its only allocation before the first removal. */
		if (walk->document != document && walk->document->removals != NULL) {
			status = dom_removal_prepare(document);
			if (status != 0)
				return status;
		}
	}

	/* Succeeded: committing this graph needs no later registry allocation. */
	return 0;
}

/* Transfers weak rooted tokens and changes the node Document without invoking script or GC. */
static int
adopt_tree(
	struct dom_document *document,
	struct dom_node *node)
{
	struct dom_node *walk;
	struct dom_element *element;
	size_t index;
	int status;

	for (walk = node; walk != NULL; walk = adopt_next(node, walk)) {
		/* Native wrappers and cache identities remain intact while their current owner changes. */
		if (walk->document != document) {
			status = dom_removal_move_root(walk, document);
			if (status != 0)
				return status;

			/* Publish the owner only after all subscriptions follow the destination. */
			walk->document = document;
		}

		/* An Attr a script saw for an attribute belongs to the element's Document. */
		if (walk->type == DOM_ELEMENT) {
			element = (struct dom_element *)walk;
			for (index = 0; index < element->attribute_count; index++) {
				if (element->attributes[index].attr != NULL)
					element->attributes[index].attr->node.document = document;
			}
		}
	}

	/* Succeeded: this node and its complete existing content graph use the destination Document. */
	return 0;
}
