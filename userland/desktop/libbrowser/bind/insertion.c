/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Validates ordinary DOM insertion without moving nodes or notifying hosts.
 */

#include "bind/internal.h"

#include <errno.h>
#include <stdio.h>

static int insertion_document(struct vm_realm *realm, const struct dom_node *parent, const struct dom_node *node, const struct dom_node *reference, const struct dom_node *replaced, int replace_all);
static int insertion_validate(struct vm_realm *realm, const char *operation, struct dom_node *parent, struct dom_node *node, struct dom_node *reference, const struct dom_node *replaced, int replace_all);
static struct dom_node *insertion_shadow_root(const struct dom_node *node);
static int insertion_move_refused(struct vm_realm *realm, const struct dom_node *parent, const char *name, const char *text);

/*
 * Validates ordinary insertion while retaining all current Document children.
 */
int
bind_validate_insert(
	struct vm_realm *realm,
	struct dom_node *parent,
	struct dom_node *node,
	struct dom_node *reference)
{
	int error;

	/* Ordinary insertion excludes no existing child from Document constraints. */
	error = insertion_validate(realm,
	    reference != NULL ? "insertBefore" : "appendChild",
	    parent, node, reference, NULL, 0);
	if (error != 0)
		return error;

	/* Succeeded: the existing tree admits this insertion. */
	return 0;
}

/*
 * Validates replacement while excluding every child that replace-all removes.
 */
int
bind_validate_replace_all(
	struct vm_realm *realm,
	struct dom_node *parent,
	struct dom_node *node)
{
	int error;

	/* Only existing Document children are excluded; incoming fragment constraints remain. */
	error = insertion_validate(realm, "replaceChildren", parent, node, NULL, NULL, 1);
	if (error != 0)
		return error;

	/* Succeeded: replacing every existing child preserves the hierarchy. */
	return 0;
}

/*
 * Validates the replacement of one child, which the structure of a Document
 * does not count among the children that constrain the incoming node.
 */
int
bind_validate_replace(
	struct vm_realm *realm,
	struct dom_node *parent,
	struct dom_node *node,
	struct dom_node *child)
{
	int error;

	/* The incoming node goes where the child is, and the child leaves the count. */
	error = insertion_validate(realm, "replaceChild", parent, node, child, child, 0);
	if (error != 0)
		return error;

	/* Succeeded: replacing the child preserves the hierarchy. */
	return 0;
}

/*
 * Names the interface of a parent in the messages of moveBefore().
 */
const char *
bind_move_interface(
	const struct dom_node *parent)
{
	/* A shadow root is a DocumentFragment here. */
	if (parent->type == DOM_DOCUMENT)
		return "Document";
	if (parent->type == DOM_DOCUMENT_FRAGMENT)
		return "DocumentFragment";

	/* Succeeded: any other parent is an element. */
	return "Element";
}

/*
 * Checks the move of a node inside its tree (moveBefore), in the order the DOM
 * Standard names its refusals; nothing is changed.  The parent is an Element, a
 * Document or a DocumentFragment.
 */
int
bind_validate_move(
	struct vm_realm *realm,
	struct dom_node *parent,
	struct dom_node *node,
	struct dom_node *reference)
{
	static const char invalid[] = "State-preserving atomic move cannot be performed on nodes participating in an invalid hierarchy.";
	const struct dom_node *child;
	struct dom_node *parent_root;
	struct dom_node *node_root;
	int ancestor;
	int error;

	/* The node and the parent are of one tree, shadow trees counted with their hosts. */
	parent_root = insertion_shadow_root(parent);
	node_root = insertion_shadow_root(node);
	if (node->document != parent->document || node_root != parent_root) {
		error = insertion_move_refused(realm, parent, "HierarchyRequestError", invalid);
		return error;
	}

	/* A node cannot go into itself or into what it holds. */
	ancestor = dom_is_host_including_inclusive_ancestor(node, parent);
	if (ancestor) {
		error = insertion_move_refused(realm, parent, "HierarchyRequestError", "The new child element contains the parent.");
		return error;
	}

	/* The reference is a child of the parent. */
	if (reference != NULL && reference->parent != parent) {
		error = insertion_move_refused(realm, parent, "NotFoundError",
		    "The node before which the new node is to be inserted is not a child of this node.");
		return error;
	}

	/* Only elements and character data move. */
	if (node->type != DOM_ELEMENT &&
	    node->type != DOM_TEXT &&
	    node->type != DOM_CDATA_SECTION &&
	    node->type != DOM_COMMENT &&
	    node->type != DOM_PROCESSING_INSTRUCTION) {
		error = insertion_move_refused(realm, parent, "HierarchyRequestError", invalid);
		return error;
	}

	/* The rules of a Document's children apply to a Document parent only. */
	if (parent->type != DOM_DOCUMENT)
		return 0;

	/* A Document holds no text. */
	if (node->type == DOM_TEXT) {
		error = insertion_move_refused(realm, parent, "HierarchyRequestError",
		    "Nodes of type '#text' may not be inserted inside nodes of type '#document'.");
		return error;
	}
	if (node->type == DOM_CDATA_SECTION) {
		error = insertion_move_refused(realm, parent, "HierarchyRequestError",
		    "Nodes of type '#cdata-section' may not be inserted inside nodes of type '#document'.");
		return error;
	}
	if (node->type != DOM_ELEMENT)
		return 0;

	/* An element does not go before the doctype. */
	for (child = reference; child != NULL; child = child->next) {
		if (child->type == DOM_DOCUMENT_TYPE) {
			error = insertion_move_refused(realm, parent, "HierarchyRequestError", "Can't insert an element before a doctype.");
			return error;
		}
	}

	/* One element child only, the node itself counted when it is there already. */
	for (child = parent->first_child; child != NULL; child = child->next) {
		if (child->type == DOM_ELEMENT) {
			error = insertion_move_refused(realm, parent, "HierarchyRequestError", "Only one element on document allowed.");
			return error;
		}
	}

	/* Succeeded: the move keeps the hierarchy. */
	return 0;
}

/* Finds the root of a node's tree, going from shadow roots on to the trees of their hosts. */
static struct dom_node *
insertion_shadow_root(
	const struct dom_node *node)
{
	struct dom_shadow_root *shadow;
	struct dom_node *root;

	root = dom_tree_root(node);
	shadow = dom_shadow_of(root);
	while (shadow != NULL) {
		root = dom_tree_root(&shadow->host->node);
		shadow = dom_shadow_of(root);
	}
	return root;
}

/* Throws what refuses a moveBefore() call, naming the parent's interface. */
static int
insertion_move_refused(
	struct vm_realm *realm,
	const struct dom_node *parent,
	const char *name,
	const char *text)
{
	char message[224];
	int error;

	snprintf(message, sizeof(message), "Failed to execute 'moveBefore' on '%s': %s", bind_move_interface(parent), text);
	error = bind_throw_dom(realm, name, message);
	return error;
}

/* Checks common hierarchy constraints without changing any participating node. */
static int
insertion_validate(
	struct vm_realm *realm,
	const char *operation,
	struct dom_node *parent,
	struct dom_node *node,
	struct dom_node *reference,
	const struct dom_node *replaced,
	int replace_all)
{
	char message[224];
	int ancestor;
	int error;

	/* Invalid embedding inputs cannot be used to construct a script exception. */
	if (realm == NULL ||
	    parent == NULL ||
	    node == NULL)
		return EINVAL;

	/* Only the three container types can receive an ordinary child. */
	if (parent->type != DOM_DOCUMENT &&
	    parent->type != DOM_DOCUMENT_FRAGMENT &&
	    parent->type != DOM_ELEMENT) {
		error = bind_throw_dom(realm, "HierarchyRequestError", "The parent cannot have children.");
		return error;
	}

	/* Cycles, also through a shadow host or a template, are refused before testing whether the reference belongs to the parent. */
	ancestor = dom_is_host_including_inclusive_ancestor(node, parent);
	if (ancestor) {
		snprintf(message, sizeof(message),
		    "Failed to execute '%s' on 'Node': The new child element contains the parent.",
		    operation);
		error = bind_throw_dom(realm, "HierarchyRequestError", message);
		return error;
	}

	/* A foreign reference cannot identify an insertion position. */
	if (reference != NULL && reference->parent != parent) {
		if (replaced != NULL)
			snprintf(message, sizeof(message),
			    "Failed to execute '%s' on 'Node': The node to be replaced is not a child of this node.",
			    operation);
		else
			snprintf(message, sizeof(message),
			    "Failed to execute '%s' on 'Node': The node before which the new node is to be inserted is not a child of this node.",
			    operation);
		error = bind_throw_dom(realm, "NotFoundError", message);
		return error;
	}

	/* Only supported ordinary child types may enter a tree. */
	if (node->type != DOM_DOCUMENT_FRAGMENT &&
	    node->type != DOM_DOCUMENT_TYPE &&
	    node->type != DOM_ELEMENT &&
	    node->type != DOM_TEXT &&
	    node->type != DOM_CDATA_SECTION &&
	    node->type != DOM_PROCESSING_INSTRUCTION &&
	    node->type != DOM_COMMENT) {
		error = bind_throw_dom(realm, "HierarchyRequestError", "Nodes of this type cannot be inserted here.");
		return error;
	}

	/* A doctype belongs directly to a Document, never to an element or fragment. */
	if (node->type == DOM_DOCUMENT_TYPE && parent->type != DOM_DOCUMENT) {
		error = bind_throw_dom(realm, "HierarchyRequestError", "A doctype requires a Document parent.");
		return error;
	}

	/* Document child order and counts require validation of the whole incoming fragment. */
	if (parent->type == DOM_DOCUMENT) {
		error = insertion_document(realm, parent, node, reference, replaced, replace_all);
		if (error != 0)
			return error;
	}

	/* Succeeded: the insertion is valid, and every node remains in its original position. */
	return 0;
}

/* Checks incoming Document structure and optionally excludes all outgoing children. */
static int
insertion_document(
	struct vm_realm *realm,
	const struct dom_node *parent,
	const struct dom_node *node,
	const struct dom_node *reference,
	const struct dom_node *replaced,
	int replace_all)
{
	const struct dom_node *child;
	unsigned elements;
	int before_reference;
	int error;

	/* Even an empty Text node is forbidden directly beneath a Document. */
	if (node->type == DOM_TEXT || node->type == DOM_CDATA_SECTION) {
		error = bind_throw_dom(realm, "HierarchyRequestError", "A Document cannot contain Text children.");
		return error;
	}

	/* Comments have no effect on the Document's unique element and doctype constraints. */
	if (node->type == DOM_COMMENT || node->type == DOM_PROCESSING_INSTRUCTION)
		return 0;

	/* Refuse a complete fragment before its first child can be adopted or spliced. */
	if (node->type == DOM_DOCUMENT_FRAGMENT) {
		/* Count element children while rejecting text before any fragment child moves. */
		elements = 0;
		for (child = node->first_child;
		     child != NULL;
		     child = child->next) {
			/* Text is invalid regardless of its length or position among fragment children. */
			if (child->type == DOM_TEXT || child->type == DOM_CDATA_SECTION) {
				error = bind_throw_dom(realm, "HierarchyRequestError", "A Document fragment cannot insert Text here.");
				return error;
			}

			/* Stop at the second element so the bounded counter cannot overflow. */
			if (child->type == DOM_ELEMENT) {
				elements++;
				if (elements > 1U) {
					error = bind_throw_dom(realm, "HierarchyRequestError", "Only one Document element is allowed.");
					return error;
				}
			}
		}

		/* An empty or comment-only fragment introduces no constrained child. */
		if (elements == 0)
			return 0;
	}

	/* Replacement removes every current child, so none constrain the incoming node. */
	if (replace_all)
		return 0;

	/* An element must be unique and must not precede an existing doctype. */
	if (node->type == DOM_ELEMENT || node->type == DOM_DOCUMENT_FRAGMENT) {
		/* Inspect every existing child relative to the proposed element position. */
		before_reference = 1;
		for (child = parent->first_child;
		     child != NULL;
		     child = child->next) {
			/* The child that is replaced does not count; the children after it would follow the new element. */
			if (child == replaced) {
				before_reference = 0;
				continue;
			}

			/* The referenced child and all following children would follow the new element. */
			if (child == reference)
				before_reference = 0;

			/* No existing Document element is excluded from ordinary pre-insertion. */
			if (child->type == DOM_ELEMENT) {
				error = bind_throw_dom(realm, "HierarchyRequestError", "Only one Document element is allowed.");
				return error;
			}

			/* The existing doctype must remain before the new element. */
			if (!before_reference && child->type == DOM_DOCUMENT_TYPE) {
				error = bind_throw_dom(realm, "HierarchyRequestError", "The Document element must follow its doctype.");
				return error;
			}
		}

		/* Succeeded: this element or one-element fragment preserves Document structure. */
		return 0;
	}

	/* A doctype must be unique and must not follow an existing element. */
	before_reference = 1;
	for (child = parent->first_child;
	     child != NULL;
	     child = child->next) {
		/* The child that is replaced does not count; the children after it follow the new doctype. */
		if (child == replaced) {
			before_reference = 0;
			continue;
		}

		/* Appending keeps every existing child before the insertion position. */
		if (child == reference)
			before_reference = 0;

		/* Ordinary insertion cannot exclude the existing doctype, including node itself. */
		if (child->type == DOM_DOCUMENT_TYPE) {
			error = bind_throw_dom(realm, "HierarchyRequestError", "Only one Document doctype is allowed.");
			return error;
		}

		/* An element preceding the reference would precede the new doctype. */
		if (before_reference && child->type == DOM_ELEMENT) {
			error = bind_throw_dom(realm, "HierarchyRequestError", "The Document doctype must precede its element.");
			return error;
		}
	}

	/* Succeeded: the doctype remains unique and before the Document element. */
	return 0;
}
