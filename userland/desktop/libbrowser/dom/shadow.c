/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Slots: which element of a shadow tree a node of its host takes the
 * place of.
 * https://dom.spec.whatwg.org/#concept-slotable
 */

#include "dom/dom.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* How deep shadow trees are walked into when the blocking element is looked for. */
#define SHADOW_MODAL_DEPTH_MAX	64U

static void adopted_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static void shadow_modal_walk(struct dom_node *root, unsigned depth, struct dom_element **modal, struct dom_element **fullscreen);

/* The list of the sheets a root adopted. */
static const struct vm_cell_type adopted_type = { "adopted-sheets", adopted_trace, NULL, VM_CELL_SIZED | VM_CELL_FIXED };

/* Tells whether a string is the empty one (an absent slot name is the same). */
static int
shadow_name_empty(
	const struct vm_string *name)
{
	return name == NULL || name->length == 0;
}

/* Tells whether two slot names are the same. */
static int
shadow_name_equal(
	const struct vm_string *a,
	const struct vm_string *b)
{
	if (shadow_name_empty(a) || shadow_name_empty(b))
		return shadow_name_empty(a) && shadow_name_empty(b);
	return vm_string_equal(a, b);
}

/* Reports the slot name a slot element of a shadow tree has (its name attribute). */
static const struct vm_string *
shadow_slot_element_name(
	const struct dom_element *slot)
{
	/* Read by its characters: the lanes of a parallel layout ask too, and the table of atoms is not theirs to look into. */
	return dom_attribute_ascii(slot, "name");
}

/* The field that holds the slot assign() gave an element or a text to (NULL for a node that is neither). */
static struct dom_element **
shadow_manual_field(
	const struct dom_node *node)
{
	if (node->type == DOM_ELEMENT)
		return &((struct dom_element *)node)->manual_slot;
	if (node->type == DOM_TEXT || node->type == DOM_CDATA_SECTION)
		return &((struct dom_character_data *)node)->manual_slot;
	return NULL;
}

/*
 * The slot of a host's shadow tree a child of the host goes to, or NULL: the one assign() gave it when the tree
 * assigns by hand (and the slot is still in it), otherwise the first slot with the child's slot name.
 */
static struct dom_element *
shadow_slot_for(
	const struct dom_element *host,
	const struct dom_node *node)
{
	struct dom_element **field;

	if (!dom_shadow_of(host->shadow_root)->slot_manual)
		return dom_slot_first(host->shadow_root, dom_slot_name(node), NULL);
	field = shadow_manual_field(node);
	if (field == NULL || *field == NULL || dom_tree_root(&(*field)->node) != host->shadow_root)
		return NULL;
	return *field;
}

/*
 * Reports the name of the slot a node of a host asks for: the slot
 * attribute of an element, and the default (NULL) for text.
 */
const struct vm_string *
dom_slot_name(
	const struct dom_node *node)
{
	/* Text asks for the default. */
	if (node->type != DOM_ELEMENT)
		return NULL;

	/* Read by its characters, as a slot's name is. */
	return dom_attribute_ascii((const struct dom_element *)node, "slot");
}

/*
 * Finds the first slot of a shadow tree (in tree order) with a name,
 * stopping at nothing; skip is a node whose subtree is not searched.
 */
struct dom_element *
dom_slot_first(
	const struct dom_node *shadow,
	const struct vm_string *name,
	const struct dom_node *skip)
{
	const struct dom_node *node;

	/* Walks the shadow tree iteratively in preorder so deep trees use O(1) stack. */
	node = shadow->first_child;
	while (node != NULL) {
		if (node != skip && node->type == DOM_ELEMENT) {
			if (dom_element_is(node, DOM_NS_HTML, DOM_TAG_SLOT) &&
			    shadow_name_equal(shadow_slot_element_name((const struct dom_element *)node), name))
				return (struct dom_element *)node;
			if (node->first_child != NULL) {
				node = node->first_child;
				continue;
			}
		}

		/* Advances to the next sibling, ascending ancestors without leaving shadow. */
		while (node != shadow && node->next == NULL)
			node = node->parent;
		if (node == shadow)
			break;
		node = node->next;
	}
	return NULL;
}

/*
 * Reports the slot a node of a host is assigned to, or NULL: the first
 * slot of the host's shadow tree with the node's slot name.
 */
struct dom_element *
dom_slot_of(
	const struct dom_node *node)
{
	const struct dom_element *host;

	if (node->parent == NULL || node->parent->type != DOM_ELEMENT)
		return NULL;
	if (node->type != DOM_ELEMENT && node->type != DOM_TEXT)
		return NULL;
	host = (const struct dom_element *)node->parent;
	if (host->shadow_root == NULL)
		return NULL;
	return shadow_slot_for(host, node);
}

/* Tells whether a slot of a shadow tree is the one the nodes of its name are assigned to (the first with that name). */
int
dom_slot_is_first(
	const struct dom_element *slot)
{
	const struct dom_node *root;

	root = dom_tree_root(&slot->node);
	if (root == NULL || dom_shadow_of(root) == NULL)
		return 0;
	return dom_slot_first(root, shadow_slot_element_name(slot), NULL) == slot;
}

/*
 * Tells whether a node of a host asks for a slot's name (the node is assigned to the slot when the slot is the
 * first with that name, dom_slot_is_first); it only compares the names.
 */
int
dom_slot_assignable(
	const struct dom_element *slot,
	const struct dom_node *node)
{
	if (node->type != DOM_ELEMENT && node->type != DOM_TEXT)
		return 0;
	return shadow_name_equal(shadow_slot_element_name(slot), dom_slot_name(node));
}

/* Tells whether a node of a host is assigned to a slot of its shadow tree. */
int
dom_assigned_to(
	const struct dom_element *slot,
	const struct dom_node *node)
{
	return dom_slot_of(node) == slot;
}

/*
 * Reports the node of a slot's host after a node (the first for NULL) that is assigned to the slot, or NULL: the
 * DOM standard's find slottables, one node at a time.  A slot outside a shadow tree has none.
 */
struct dom_node *
dom_slot_next_assigned(
	const struct dom_element *slot,
	const struct dom_node *after)
{
	struct dom_shadow_root *shadow;
	struct dom_node *node;
	size_t index;

	shadow = dom_shadow_of(dom_tree_root(&slot->node));
	if (shadow == NULL)
		return NULL;

	/* Assigned by hand: the slot's own list, in its order, those that are the host's children. */
	if (shadow->slot_manual) {
		index = 0;
		if (after != NULL) {
			while (index < slot->manual_count && slot->manual_nodes[index] != after)
				index++;
			index++;
		}
		for (; index < slot->manual_count; index++) {
			if (slot->manual_nodes[index]->parent == &shadow->host->node)
				return slot->manual_nodes[index];
		}
		return NULL;
	}

	node = after != NULL ? after->next : shadow->host->node.first_child;
	for (; node != NULL; node = node->next) {
		if (dom_slot_of(node) == slot)
			return node;
	}
	return NULL;
}

/* Tells the document that a slot's assigned nodes changed (the DOM standard's signal a slot change). */
static void
shadow_slot_signal(
	struct dom_element *slot)
{
	struct dom_document *document;

	document = slot->node.document;
	if (document->slot_changed != NULL)
		document->slot_changed(document, slot);
}

/*
 * Assigns a slot's nodes again (the DOM standard's assign slottables): a slot whose assigned nodes differ
 * from the ones it had is signalled.
 */
static void
shadow_slot_assign(
	struct dom_element *slot)
{
	const struct dom_node **nodes;
	const struct dom_node *node;
	size_t count;
	size_t index;
	int same;

	/* The nodes assigned now, compared with the ones remembered. */
	count = 0;
	same = 1;
	for (node = dom_slot_next_assigned(slot, NULL); node != NULL; node = dom_slot_next_assigned(slot, node)) {
		if (count >= slot->slot_node_count || slot->slot_nodes[count] != node)
			same = 0;
		count++;
	}
	if (same && count == slot->slot_node_count)
		return;

	/* The new list is remembered; when memory runs out none is, and the next change is signalled again. */
	free(slot->slot_nodes);
	slot->slot_nodes = NULL;
	slot->slot_node_count = 0;
	if (count != 0) {
		nodes = malloc(count * sizeof(*nodes));
		if (nodes != NULL) {
			index = 0;
			for (node = dom_slot_next_assigned(slot, NULL); node != NULL && index < count; node = dom_slot_next_assigned(slot, node))
				nodes[index++] = node;
			slot->slot_nodes = nodes;
			slot->slot_node_count = index;
		}
	}
	shadow_slot_signal(slot);
}

/* Assigns the nodes of every slot of a subtree (root included) again, in tree order (assign slottables for a tree). */
static void
shadow_assign_tree(
	struct dom_node *root)
{
	struct dom_node *node;

	node = root;
	while (node != NULL) {
		if (dom_element_is(node, DOM_NS_HTML, DOM_TAG_SLOT))
			shadow_slot_assign((struct dom_element *)node);

		/* The next node in tree order, without leaving the subtree. */
		if (node->first_child != NULL) {
			node = node->first_child;
			continue;
		}
		while (node != root && node->next == NULL)
			node = node->parent;
		node = node == root ? NULL : node->next;
	}
}

/* Tells whether a subtree (its root included) holds a slot element. */
static int
shadow_has_slot(
	const struct dom_node *root)
{
	const struct dom_node *node;

	node = root;
	while (node != NULL) {
		if (dom_element_is(node, DOM_NS_HTML, DOM_TAG_SLOT))
			return 1;
		if (node->first_child != NULL) {
			node = node->first_child;
			continue;
		}
		while (node != root && node->next == NULL)
			node = node->parent;
		node = node == root ? NULL : node->next;
	}
	return 0;
}

/* Reports the host a node is a child of, or NULL. */
static struct dom_element *
shadow_host_of_parent(
	struct dom_node *parent)
{
	struct dom_element *element;

	if (parent == NULL || parent->type != DOM_ELEMENT)
		return NULL;
	element = (struct dom_element *)parent;
	return element->shadow_root != NULL ? element : NULL;
}

/*
 * HTMLSlotElement.assign(): gives a slot these nodes (elements and texts), in this order, taking each from the slot
 * that had it, and assigns the slots of the slot's shadow tree again.  Returns zero or ENOMEM.
 * https://html.spec.whatwg.org/multipage/scripting.html#dom-slot-assign
 */
int
dom_slot_assign(
	struct dom_element *slot,
	struct dom_node *const *nodes,
	size_t count)
{
	struct dom_node **kept;
	struct dom_element **field;
	struct dom_shadow_root *shadow;
	struct dom_shadow_root *other;
	struct dom_element *previous;
	struct dom_node *root;
	size_t kept_count;
	size_t index;
	size_t from;
	size_t to;

	/* The new list's room first, so that nothing changes when there is none. */
	kept = NULL;
	if (count != 0) {
		kept = malloc(count * sizeof(*kept));
		if (kept == NULL)
			return ENOMEM;
	}

	/* The nodes the slot had lose it. */
	for (index = 0; index < slot->manual_count; index++)
		*shadow_manual_field(slot->manual_nodes[index]) = NULL;
	free(slot->manual_nodes);
	slot->manual_nodes = NULL;
	slot->manual_count = 0;

	/* Each node is taken from its slot, and is the slot's once however often it was named. */
	root = dom_tree_root(&slot->node);
	kept_count = 0;
	for (index = 0; index < count; index++) {
		field = shadow_manual_field(nodes[index]);
		previous = *field;
		if (previous == slot)
			continue;
		if (previous != NULL) {
			to = 0;
			for (from = 0; from < previous->manual_count; from++) {
				if (previous->manual_nodes[from] != nodes[index])
					previous->manual_nodes[to++] = previous->manual_nodes[from];
			}
			previous->manual_count = to;

			/* Another shadow tree that showed it is out of date. */
			other = dom_shadow_of(dom_tree_root(&previous->node));
			if (other != NULL && &other->node != root)
				dom_note_change(&other->host->node, DOM_CHANGE_SHADOW, NULL, NULL);
		}
		*field = slot;
		dom_node_barrier(nodes[index], slot);
		kept[kept_count++] = nodes[index];
		dom_node_barrier(&slot->node, nodes[index]);
	}
	slot->manual_nodes = kept;
	slot->manual_count = kept_count;

	/* The slots of the tree take their nodes again, and what the host shows is laid out anew. */
	shadow = dom_shadow_of(root);
	if (shadow == NULL)
		return 0;
	shadow_assign_tree(root);
	if (shadow->slot_manual)
		dom_note_change(&shadow->host->node, DOM_CHANGE_SHADOW, NULL, NULL);

	/* Succeeded: the slot holds the nodes. */
	return 0;
}

/* Signals a slot of a shadow tree whose fallback content changed while nothing is assigned to it. */
static void
shadow_fallback_changed(
	struct dom_node *parent)
{
	struct dom_element *slot;

	if (!dom_element_is(parent, DOM_NS_HTML, DOM_TAG_SLOT))
		return;
	slot = (struct dom_element *)parent;
	if (dom_shadow_of(dom_tree_root(parent)) == NULL)
		return;
	if (dom_slot_next_assigned(slot, NULL) == NULL)
		shadow_slot_signal(slot);
}

/* Assigns slots again after a node was inserted into parent (the slot steps of the DOM standard's insert). */
void
dom_slots_inserted(
	struct dom_node *parent,
	struct dom_node *child)
{
	struct dom_element *host;
	struct dom_element *slot;
	struct dom_node *root;

	/* A node put into a host joins its slot. */
	host = shadow_host_of_parent(parent);
	if (host != NULL) {
		slot = dom_slot_of(child);
		if (slot != NULL)
			shadow_slot_assign(slot);
	}

	/* A node put into an empty slot of a shadow tree changes what it shows. */
	shadow_fallback_changed(parent);

	/* Slots that come into a shadow tree take the nodes of their names. */
	root = dom_tree_root_changing(parent);
	if (dom_shadow_of(root) == NULL)
		return;
	if (!shadow_has_slot(child))
		return;
	shadow_assign_tree(root);
}

/* Assigns slots again after a node was taken out of parent (the slot steps of the DOM standard's remove). */
void
dom_slots_removed(
	struct dom_node *parent,
	struct dom_node *child)
{
	struct dom_element *host;
	struct dom_element *slot;
	struct dom_node *root;

	/* A node taken from a host leaves the slot it was assigned to. */
	host = shadow_host_of_parent(parent);
	if (host != NULL && (child->type == DOM_ELEMENT || child->type == DOM_TEXT)) {
		slot = shadow_slot_for(host, child);
		if (slot != NULL)
			shadow_slot_assign(slot);
	}

	/* A node taken from an empty slot of a shadow tree changes what it shows. */
	shadow_fallback_changed(parent);

	/* The slots that leave lose their nodes (first, as other browsers do), and the slots that stay may take them. */
	root = dom_tree_root(parent);
	if (dom_shadow_of(root) == NULL)
		return;
	if (!shadow_has_slot(child))
		return;
	shadow_assign_tree(child);
	shadow_assign_tree(root);
}

/* Assigns slots again after an element's slot attribute or a slot's name changed. */
void
dom_slots_attribute_changed(
	struct dom_element *element,
	int ns,
	const struct vm_string *name)
{
	struct dom_element *host;
	struct dom_node *root;

	if (ns != DOM_NS_NONE)
		return;
	if (vm_string_equal_ascii(name, "slot")) {
		host = shadow_host_of_parent(element->node.parent);
		if (host != NULL)
			shadow_assign_tree(host->shadow_root);
	}
	if (vm_string_equal_ascii(name, "name") && dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_SLOT)) {
		root = dom_tree_root(&element->node);
		if (dom_shadow_of(root) != NULL)
			shadow_assign_tree(root);
	}
}

/*
 * Reports the parent of a node in the flat tree: the host for the child of a shadow root, the slot
 * for a node assigned to one, and the ordinary parent otherwise.
 */
struct dom_node *
dom_flat_parent(
	const struct dom_node *node)
{
	struct dom_element *slot;
	struct dom_node *parent;

	parent = node->parent;
	if (parent == NULL)
		return NULL;
	if (dom_shadow_of(parent) != NULL)
		return &dom_shadow_of(parent)->host->node;
	if (parent->type == DOM_ELEMENT && ((struct dom_element *)parent)->shadow_root != NULL) {
		slot = dom_slot_of(node);
		if (slot != NULL)
			return &slot->node;
	}
	return parent;
}

/*
 * Reports the parent of a node in the flat tree as dom_flat_parent does, but none for a node the flat tree leaves
 * out: a child of a host that no slot takes, and a child of a slot that shows the nodes assigned to it instead.
 */
struct dom_node *
dom_flat_parent_assigned(
	const struct dom_node *node)
{
	struct dom_node *parent;

	parent = node->parent;
	if (parent == NULL)
		return NULL;
	if (parent->type == DOM_ELEMENT && ((struct dom_element *)parent)->shadow_root != NULL && dom_slot_of(node) == NULL)
		return NULL;
	if (dom_element_is(parent, DOM_NS_HTML, DOM_TAG_SLOT) && dom_slot_next_assigned((struct dom_element *)parent, NULL) != NULL)
		return NULL;
	return dom_flat_parent(node);
}

/*
 * Tells whether an element is in the top layer as a modal dialog or a fullscreen element, which blocks what is
 * outside it.
 */
int
dom_element_top_modal(
	const struct dom_element *element)
{
	/* Out of the top layer it blocks nothing. */
	if (element->popover_open == 0)
		return 0;

	/* Succeeded: a modal dialog or a fullscreen element, not a popover. */
	return element->dialog_modal != 0 || element->fullscreen == 1;
}

/*
 * Reports the element that blocks a document: the modal dialog on top of the top layer, or else the fullscreen
 * element on top (NULL: none).  A fullscreen document element is not in the top layer and blocks nothing.
 */
struct dom_element *
dom_document_modal(
	struct dom_document *document)
{
	struct dom_element *modal;
	struct dom_element *fullscreen;

	/* Nothing ever blocked this document. */
	if (document->modal_opened == 0)
		return NULL;

	/* The answer found while nothing changed since. */
	if (document->modal_known != 0 && document->modal_generation == document->generation)
		return document->modal;

	/* The highest modal dialog, and the highest fullscreen element, of the document's trees. */
	modal = NULL;
	fullscreen = NULL;
	shadow_modal_walk(&document->node, 0U, &modal, &fullscreen);
	if (modal == NULL)
		modal = fullscreen;

	/* None blocks any more: nothing is looked for until an element takes its place in the top layer again. */
	if (modal == NULL) {
		document->modal_opened = 0;
		document->modal = NULL;
		document->modal_known = 0;
		return NULL;
	}

	/* Remembered for this generation. */
	document->modal = modal;
	document->modal_generation = document->generation;
	document->modal_known = 1;

	/* Succeeded: the element that blocks, or none. */
	return modal;
}

/*
 * Tells whether an element is inert: it or an element around it (in the flat tree) has the inert attribute, or a
 * modal dialog or fullscreen element blocks the document and it is not inside it.  An inert attribute outside
 * the blocking element does not reach into it.
 */
int
dom_element_inert(
	const struct dom_element *element)
{
	const struct dom_element *each;
	const struct dom_element *modal;
	const struct dom_node *node;
	const struct vm_string *attribute;

	/* What blocks the document. */
	modal = dom_document_modal(element->node.document);

	/* From the element up to the root. */
	for (node = &element->node; node != NULL; node = dom_flat_parent(node)) {
		if (node->type != DOM_ELEMENT)
			continue;
		each = (const struct dom_element *)node;

		/* An HTML element's own inert attribute (the blocking element's too). */
		if (each->ns == DOM_NS_HTML) {
			attribute = dom_attribute_ascii((struct dom_element *)each, "inert");
			if (attribute != NULL)
				return 1;
		}

		/* Inside the blocking element nothing above reaches. */
		if (each == modal)
			return 0;
	}

	/* Succeeded: outside a blocking element it is inert, and else it is not. */
	return modal != NULL;
}

/*
 * Reports the parent of a node in the path of an event: the slot a node is assigned to, the host of a
 * shadow root (but not for an event that is not composed, at the root of the tree of its first target),
 * and the parent otherwise.
 */
struct dom_node *
dom_event_parent(
	const struct dom_node *node,
	const struct dom_node *origin,
	int composed)
{
	struct dom_element *slot;
	struct dom_shadow_root *shadow;

	shadow = dom_shadow_of(node);
	if (shadow != NULL) {
		if (!composed && node == dom_tree_root(origin))
			return NULL;
		return &shadow->host->node;
	}
	slot = dom_slot_of(node);
	if (slot != NULL)
		return &slot->node;
	return node->parent;
}

/* Tells whether a is a shadow-including inclusive ancestor of b. */
int
dom_shadow_including_ancestor(
	const struct dom_node *a,
	const struct dom_node *b)
{
	while (b != NULL) {
		if (b == a)
			return 1;
		if (b->parent != NULL)
			b = b->parent;
		else
			b = dom_shadow_of(b) != NULL ? &dom_shadow_of(b)->host->node : NULL;
	}
	return 0;
}

/*
 * Retargets a against b: a, or the host of a's tree, repeated while the root of that tree is a shadow
 * root that is not a shadow-including inclusive ancestor of b.
 */
struct dom_node *
dom_retarget(
	struct dom_node *a,
	const struct dom_node *b)
{
	struct dom_node *root;

	for (;;) {
		root = dom_tree_root(a);
		if (dom_shadow_of(root) == NULL || dom_shadow_including_ancestor(root, b))
			return a;
		a = &dom_shadow_of(root)->host->node;
	}
}

/*
 * Reports the node after a node in shadow-including tree order within root's subtree (a host's shadow root comes
 * after the host and before its children), or NULL at its end.
 */
struct dom_node *
dom_shadow_following(
	const struct dom_node *node,
	const struct dom_node *root)
{
	const struct dom_node *walk;
	struct dom_shadow_root *shadow;

	/* A host's shadow root comes next, then a node's first child. */
	if (node->type == DOM_ELEMENT && ((const struct dom_element *)node)->shadow_root != NULL)
		return ((const struct dom_element *)node)->shadow_root;
	if (node->first_child != NULL)
		return node->first_child;

	/* Otherwise the next sibling of the node or of its nearest ancestor below root; a finished shadow tree goes on to its host's children. */
	walk = node;
	while (walk != NULL && walk != root) {
		if (walk->next != NULL)
			return walk->next;
		if (walk->parent != NULL) {
			walk = walk->parent;
			continue;
		}
		shadow = dom_shadow_of(walk);
		if (shadow == NULL)
			return NULL;
		walk = &shadow->host->node;
		if (walk->first_child != NULL)
			return walk->first_child;
	}

	/* The subtree is done. */
	return NULL;
}

/* Tells what dom_is_connected does, for the code that runs at each change of a tree (dom_tree_root_changing). */
int
dom_is_connected_changing(
	const struct dom_node *node)
{
	const struct dom_node *root;
	const struct dom_element *host;

	/* Up to the root of the tree, and on from the host of a shadow root. */
	root = dom_tree_root_changing(node);
	for (host = dom_shadow_host(root); host != NULL; host = dom_shadow_host(root))
		root = dom_tree_root_changing(&host->node);

	/* The tree is the document's. */
	if (root == &node->document->node)
		return 1;

	/* It is another one. */
	return 0;
}

/* Tells whether a node is in its document's shadow-including tree. */
int
dom_is_connected(
	const struct dom_node *node)
{
	while (node != NULL) {
		if (node == &node->document->node)
			return 1;
		if (node->parent != NULL)
			node = node->parent;
		else
			node = dom_shadow_of(node) != NULL ? &dom_shadow_of(node)->host->node : NULL;
	}
	return 0;
}

/* Reports the constructed sheets a document or shadow root adopted, or NULL when it has none. */
const struct dom_adopted *
dom_adopted_sheets(
	const struct dom_node *root)
{
	const struct dom_shadow_root *shadow;

	shadow = dom_shadow_of(root);
	if (shadow != NULL)
		return shadow->adopted;
	if (root->type == DOM_DOCUMENT)
		return ((const struct dom_document *)root)->adopted;
	return NULL;
}

/*
 * Sets the style elements of the constructed sheets a document or shadow
 * root adopts, in the order they apply in.  The root only refers to them:
 * other roots may adopt the same ones.  The caller keeps the root and the
 * elements alive.  Returns 0, or ENOMEM with the root as it was.
 */
int
dom_adopted_set(
	struct dom_node *root,
	struct dom_element *const *elements,
	size_t count)
{
	struct dom_shadow_root *shadow;
	struct dom_adopted *adopted;
	const struct dom_adopted *before;
	size_t index;

	/* Only a document and a shadow root adopt sheets. */
	shadow = dom_shadow_of(root);
	if (shadow == NULL && root->type != DOM_DOCUMENT)
		return 0;

	/* The same sheets again change nothing. */
	before = dom_adopted_sheets(root);
	if (before == NULL && count == 0)
		return 0;
	if (before != NULL && before->count == count && memcmp(before->elements, elements, count * sizeof(elements[0])) == 0)
		return 0;

	/* Every sheet adopted is remembered as such: its later edits reach trees that are not told apart (bind_style_sheet_note). */
	for (index = 0; index < count; index++)
		elements[index]->sheet_adopted = 1;

	/* The new list. */
	adopted = NULL;
	if (count != 0) {
		adopted = vm_heap_alloc(root->document->heap, &adopted_type, sizeof(*adopted) + count * sizeof(elements[0]));
		if (adopted == NULL)
			return ENOMEM;
		memcpy(adopted->elements, elements, count * sizeof(elements[0]));
		adopted->count = count;
	}

	/* It takes the place of the old one. */
	if (shadow != NULL)
		shadow->adopted = adopted;
	else
		((struct dom_document *)root)->adopted = adopted;
	dom_node_barrier(root, adopted);

	/*
	 * The styles are to be made with it.  A shadow root's set is told wherever its tree is (a tree outside the document is
	 * stamped); the Document's own when the Document is told of changes.
	 */
	if (shadow != NULL)
		dom_note_change(root, DOM_CHANGE_SHADOW_SHEETS, NULL, NULL);
	else if (dom_is_connected(root))
		dom_note_change(&root->document->node, DOM_CHANGE_SHEETS, NULL, NULL);

	/* Succeeded: the root has the sheets. */
	return 0;
}

/* Marks the style elements of the sheets a root adopted. */
static void
adopted_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct dom_adopted *adopted;
	size_t index;

	adopted = (struct dom_adopted *)cell;
	for (index = 0; index < adopted->count; index++)
		vm_visit_fixed(visitor, &adopted->elements[index]->node.cell);
}

/*
 * Walks a tree of the document, shadow trees included, keeping the highest modal dialog and the highest
 * fullscreen element of the top layer.
 */
static void
shadow_modal_walk(
	struct dom_node *root,
	unsigned depth,
	struct dom_element **modal,
	struct dom_element **fullscreen)
{
	struct dom_element *element;
	struct dom_node *node;
	int blocks;

	/* Each node below the root, in tree order. */
	node = root;
	while (node != NULL) {
		if (node->type == DOM_ELEMENT) {
			element = (struct dom_element *)node;
			blocks = dom_element_top_modal(element);

			/* The highest modal dialog. */
			if (blocks && element->dialog_modal != 0) {
				if (*modal == NULL || element->popover_open > (*modal)->popover_open)
					*modal = element;
			}

			/* The highest fullscreen element. */
			if (blocks && element->fullscreen == 1) {
				if (*fullscreen == NULL || element->popover_open > (*fullscreen)->popover_open)
					*fullscreen = element;
			}

			/* The element's shadow tree. */
			if (element->shadow_root != NULL && depth < SHADOW_MODAL_DEPTH_MAX)
				shadow_modal_walk(element->shadow_root, depth + 1U, modal, fullscreen);
		}

		/* The next node: a child, or the next one after this subtree. */
		if (node->first_child != NULL) {
			node = node->first_child;
			continue;
		}
		while (node != root && node->next == NULL)
			node = node->parent;
		node = node == root ? NULL : node->next;
	}
}

/* The attributes of the ARIA element reflections, numbered as the references are. */
const char *
dom_aria_attribute(
	unsigned kind)
{
	static const char *const names[DOM_ARIA_REFERENCE_COUNT] = {
		"aria-activedescendant", "aria-controls", "aria-describedby", "aria-details",
		"aria-errormessage", "aria-flowto", "aria-labelledby", "aria-actions"
	};

	return names[kind];
}

/* The elements a script set for an ARIA attribute of an element, or NULL when it set none since the attribute was last written. */
const struct dom_aria_reference *
dom_aria_reference_of(
	const struct dom_element *element,
	unsigned kind)
{
	const struct dom_aria_reference *reference;

	for (reference = element->aria_references; reference != NULL; reference = reference->next) {
		if (reference->kind == kind)
			return reference;
	}
	return NULL;
}

/* Keeps the elements set for an ARIA attribute, in place of those kept before.  Returns zero or ENOMEM. */
int
dom_aria_reference_set(
	struct dom_element *element,
	unsigned kind,
	struct dom_element *const *elements,
	size_t count)
{
	struct dom_aria_reference *reference;
	size_t index;

	/* The new record first, so that nothing changes when there is no memory. */
	reference = calloc(1, sizeof(*reference));
	if (reference == NULL)
		return ENOMEM;
	reference->kind = kind;
	if (count != 0) {
		reference->elements = malloc(count * sizeof(*reference->elements));
		if (reference->elements == NULL) {
			free(reference);
			return ENOMEM;
		}
		memcpy(reference->elements, elements, count * sizeof(*reference->elements));
		reference->count = count;
	}

	dom_aria_reference_drop(element, kind);
	reference->next = element->aria_references;
	element->aria_references = reference;
	for (index = 0; index < count; index++)
		dom_node_barrier(&element->node, elements[index]);

	/* Succeeded: the elements are kept. */
	return 0;
}

/* Drops the elements kept for an ARIA attribute. */
void
dom_aria_reference_drop(
	struct dom_element *element,
	unsigned kind)
{
	struct dom_aria_reference **link;
	struct dom_aria_reference *reference;

	for (link = &element->aria_references; *link != NULL; link = &(*link)->next) {
		reference = *link;
		if (reference->kind != kind)
			continue;
		*link = reference->next;
		free(reference->elements);
		free(reference);
		return;
	}
}

/* Drops the elements set for an ARIA attribute that was written or removed. */
void
dom_aria_attribute_changed(
	struct dom_element *element,
	int ns,
	const struct vm_string *name)
{
	unsigned kind;

	if (ns != DOM_NS_NONE || element->aria_references == NULL)
		return;
	for (kind = 0; kind < DOM_ARIA_REFERENCE_COUNT; kind++) {
		if (vm_string_equal_ascii(name, dom_aria_attribute(kind))) {
			dom_aria_reference_drop(element, kind);
			return;
		}
	}
}

/*
 * Tells whether an element set for an ARIA attribute may be given back: it is below one of the element's
 * shadow-including ancestors, so that no element of a deeper shadow tree shows.
 * https://html.spec.whatwg.org/multipage/common-dom-interfaces.html#attr-associated-element
 */
int
dom_aria_visible(
	const struct dom_element *element,
	const struct dom_element *target)
{
	const struct dom_node *target_root;
	const struct dom_node *node;
	const struct dom_node *root;
	const struct dom_element *host;

	target_root = dom_tree_root(&target->node);
	node = &element->node;
	for (;;) {
		root = dom_tree_root(node);
		if (root == target_root && root != &element->node && &target->node != root)
			return 1;
		host = dom_shadow_host(root);
		if (host == NULL)
			return 0;
		node = &host->node;
	}
}

/*
 * The first element of a tree (root included), in tree order, whose ID is the characters start to end of a value,
 * or NULL; an empty ID is no element's.
 */
struct dom_element *
dom_tree_element_by_id(
	const struct dom_node *root,
	const struct vm_string *value,
	size_t start,
	size_t end)
{
	const struct dom_node *node;
	const struct vm_string *id;
	struct dom_element *first;
	size_t index;
	int several;
	int told;

	if (start >= end)
		return NULL;

	/* The document's table of ids tells for its own tree. */
	if (root->type == DOM_DOCUMENT) {
		told = dom_lookup_id_below(root, value, start, end, &first, &several);
		if (told)
			return first;
	}

	/* A walk of another tree. */
	node = root;
	while (node != NULL) {
		if (node->type == DOM_ELEMENT) {
			id = dom_attribute_ascii((const struct dom_element *)node, "id");
			if (id != NULL && id->length == end - start) {
				for (index = 0; index < id->length; index++) {
					if (vm_string_at(id, index) != vm_string_at(value, start + index))
						break;
				}
				if (index == id->length)
					return (struct dom_element *)node;
			}
		}

		/* The next node in tree order, without leaving the tree. */
		if (node->first_child != NULL) {
			node = node->first_child;
			continue;
		}
		while (node != root && node->next == NULL)
			node = node->parent;
		node = node == root ? NULL : node->next;
	}
	return NULL;
}
