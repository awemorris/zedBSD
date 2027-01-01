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

	/* A node's graph follows its Document (a template's contents are of its owner document), so within that Document adoption only takes the node out of its parent. */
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

	/* It may bring foreignObject elements. */
	if (origin->svg_foreign_seen)
		document->svg_foreign_seen = 1;

	/* Or marquees. */
	if (origin->marquee_seen)
		document->marquee_seen = 1;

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
	struct dom_document *owner;
	int has_template;
	int to_document;
	int to_owner;
	int status;

	has_template = 0;
	to_document = 0;
	to_owner = 0;
	for (walk = node; walk != NULL; walk = adopt_next(node, walk)) {
		/* Native heaps cannot share collectible cells, and Document nodes cannot be adopted. */
		if (walk->document->heap != document->heap || walk->type == DOM_DOCUMENT)
			return EINVAL;

		/* A template's contents go to the destination's template contents owner document. */
		if (walk->type == DOM_ELEMENT && ((struct dom_element *)walk)->content != NULL)
			has_template = 1;

		/* A possible iterator migration needs the registry of the Document it goes to, which is known only after the walk. */
		if (walk->document->removals != NULL) {
			to_owner = 1;
			if (walk->document != document)
				to_document = 1;
		}
	}

	/* The owner document is made now: nothing after the unlinking may allocate. */
	if (has_template) {
		owner = dom_template_owner(document);
		if (owner == NULL)
			return ENOMEM;
		if (to_owner) {
			status = dom_removal_prepare(owner);
			if (status != 0)
				return status;
		}
	}
	if (to_document) {
		status = dom_removal_prepare(document);
		if (status != 0)
			return status;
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
	struct dom_shadow_root *shadow;
	size_t index;
	int status;
	int related;
	struct dom_document *target;
	struct dom_element *host;
	uint32_t flags;

	for (walk = node; walk != NULL; walk = adopt_next(node, walk)) {
		/* A node goes where its parent went (the walk visits a parent first); a template's contents go to its template's owner document. */
		target = document;
		if (walk != node && walk->parent != NULL) {
			target = walk->parent->document;
		} else if (walk != node) {
			host = dom_fragment_host(walk);
			target = host->node.document;
			/* The owner document was made in adopt_prepare, so this allocates nothing. */
			if (host->content == walk)
				target = dom_template_owner(target);
		}

		/* Native wrappers and cache identities remain intact while their current owner changes. */
		if (walk->document != target) {
			/* Neither Document knows a root any more, and the new one has the observers that watch the node. */
			walk->document->root_below = NULL;
			walk->document->root_above = NULL;
			target->root_below = NULL;
			target->root_above = NULL;
			if (walk->observers != NULL)
				target->mutation_watched = 1;

			/* The tokens that are rooted in it. */
			status = dom_removal_move_root(walk, target);
			if (status != 0)
				return status;

			/* An element that waits for a custom element definition is counted by its new Document. */
			if (walk->type == DOM_ELEMENT) {
				dom_custom_count((struct dom_element *)walk, walk->document, 0);
				dom_custom_count((struct dom_element *)walk, target, 1);

				/* Its URLs are resolved again against the base URL of the new Document (the adopting steps). */
				((struct dom_element *)walk)->url_epoch = target->url_epoch;

				/* The numbers of the parser's forms are the old Document's. */
				((struct dom_element *)walk)->parser_form = 0;

				/* The picture an <img> took in the old Document is asked of the policies of the new one. */
				((struct dom_element *)walk)->image_ungoverned = 0;

				/* Style and link policy flags belong to the previous document and are re-evaluated on insertion. */
				walk->flags &= ~(uint32_t)(DOM_NODE_LINK_LOADED | DOM_NODE_STYLE_REFUSED | DOM_NODE_STYLE_PENDING);
				dom_element_reset_link_judge((struct dom_element *)walk);
				dom_element_reset_style_imports((struct dom_element *)walk);

				/* An image moving to another Document is scanned again when inserted into a live tree. */
				if (dom_element_is(walk, DOM_NS_HTML, DOM_TAG_IMG) || dom_element_is(walk, DOM_NS_SVG, DOM_TAG_IMAGE))
					dom_node_propagate_flags(walk, DOM_NODE_IMAGE_PENDING);
			}

			/* Adopting a shadow root to an unrelated Document clears its adoptedStyleSheets (template documents stay linked to their owner). */
			if (walk->type == DOM_DOCUMENT_FRAGMENT) {
				host = dom_shadow_host(walk);
				if (host != NULL) {
					shadow = (struct dom_shadow_root *)walk;
					related = walk->document->template_owner == target || target->template_owner == walk->document;
					if (shadow->adopted != NULL && !related) {
						shadow->adopted = NULL;
						shadow->sheets_stamp = dom_sheets_stamp_new();
					}
				}
			}

			/* A registry of the node's or its parent's own decides which one the node has in the new Document. */
			flags = walk->flags;
			if (walk->parent != NULL)
				flags |= walk->parent->flags;
			if ((flags & DOM_NODE_REGISTRY_OWN) != 0U)
				dom_registry_adopt(walk);

			/* Publish the owner only after all subscriptions follow the destination. */
			walk->document = target;
			dom_node_barrier(walk, target);
		}

		/* An Attr a script saw for an attribute belongs to the element's Document. */
		if (walk->type == DOM_ELEMENT) {
			element = (struct dom_element *)walk;

			/* A shadow tree goes with its host. */
			if (element->shadow_root != NULL) {
				target->shadow_attached = 1;

				/* Its sheets' url() values are of the new Document from now on: the engines that kept them take them anew. */
				((struct dom_shadow_root *)element->shadow_root)->sheets_stamp = dom_sheets_stamp_new();
			}
			if (element->ns == DOM_NS_SVG && element->tag == DOM_TAG_FOREIGNOBJECT)
				target->svg_foreign_seen = 1;
			if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_MARQUEE)
				target->marquee_seen = 1;
			for (index = 0; index < element->attribute_count; index++) {
				if (element->attributes[index].attr != NULL) {
					element->attributes[index].attr->node.document = target;
					dom_node_barrier(&element->attributes[index].attr->node, target);
				}
				if (element->attributes[index].ns == DOM_NS_NONE && vm_string_equal_ascii(element->attributes[index].name, "form"))
					target->form_named_seen = 1;
			}
		}
	}

	/* Succeeded: this node and its complete existing content graph use the destination Document. */
	return 0;
}
