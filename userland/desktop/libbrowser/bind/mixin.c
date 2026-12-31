/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The DOM's mixins, whose members several interfaces share: ParentNode
 * (children, the first and last element child, append and prepend),
 * ChildNode (remove), NonDocumentTypeChildNode (the element siblings),
 * and the getElementsBy* methods of Document and Element.
 */

#include "bind/internal.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static int mixin_element_link(struct vm_realm *realm, struct dom_node *node, vm_value *result);

/*
 * Reports a parent's first element child (firstElementChild).
 */
int
bind_first_element_child_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_element *first;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The node. */
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;

	/* Its first element child, or null. */
	first = bind_first_element_child(node);
	status = mixin_element_link(realm, (struct dom_node *)first, result);
	if (status != 0)
		return status;

	/* Succeeded: the child is reported. */
	return 0;
}

/*
 * Reports a parent's last element child (lastElementChild).
 */
int
bind_last_element_child_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_node *child;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The node. */
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;

	/* The last child that is an element. */
	for (child = node->last_child; child != NULL; child = child->previous) {
		if (child->type == DOM_ELEMENT)
			break;
	}

	/* The child, or null. */
	status = mixin_element_link(realm, child, result);
	if (status != 0)
		return status;

	/* Succeeded: the child is reported. */
	return 0;
}

/*
 * Reports how many element children a parent has (childElementCount).
 */
int
bind_child_element_count(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_node *child;
	int32_t elements;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The node. */
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;

	/* Counts the element children. */
	elements = 0;
	for (child = node->first_child; child != NULL; child = child->next) {
		if (child->type == DOM_ELEMENT)
			elements++;
	}

	/* Succeeded: the count is reported. */
	*result = vm_value_int32(elements);
	return 0;
}

/*
 * Appends nodes and strings (as text) to a parent's children (append).
 */
int
bind_append(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_converted converted;
	struct dom_node *node;
	int status;

	/* The parent. */
	*result = VM_VALUE_UNDEFINED;
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;

	/* The arguments become one node, which goes at the end. */
	status = bind_convert_nodes(realm, node, args, count, &converted);
	if (status != 0)
		return status;
	status = bind_insert(realm, node, converted.node, NULL);
	bind_converted_nodes_release(&converted);
	if (status != 0)
		return status;

	/* Succeeded: the nodes are appended. */
	return 0;
}

/*
 * Inserts nodes and strings (as text) before a parent's first child
 * (prepend).
 */
int
bind_prepend(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_converted converted;
	struct dom_node *node;
	struct vm_cell *reference_root;
	int status;

	/* The parent. */
	*result = VM_VALUE_UNDEFINED;
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;

	/* The arguments become one node, which goes before what is the first child once they are converted. */
	status = bind_convert_nodes(realm, node, args, count, &converted);
	if (status != 0)
		return status;
	reference_root = NULL;
	if (node->first_child != NULL)
		reference_root = &node->first_child->cell;
	status = vm_heap_add_root(realm->heap, &reference_root);
	if (status != 0) {
		bind_converted_nodes_release(&converted);
		return status;
	}
	status = bind_insert(realm, node, converted.node, node->first_child);
	vm_heap_remove_root(realm->heap, &reference_root);
	bind_converted_nodes_release(&converted);
	if (status != 0)
		return status;

	/* Succeeded: the nodes are prepended. */
	return 0;
}

/*
 * Replaces every child after converting and validating the complete argument list.
 * Temporary native roots preserve converted text and detached nodes across allocations.
 */
int
bind_replace_children(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_converted converted;
	struct dom_node *parent;
	int status;

	/* Only ParentNode receivers can provide the destination Document and heap. */
	*result = VM_VALUE_UNDEFINED;
	status = bind_this_node(realm, this_value, &parent);
	if (status != 0)
		return status;

	/* Borrowing this method does not add ParentNode to CharacterData or DocumentType. */
	if (parent->type != DOM_ELEMENT &&
	    parent->type != DOM_DOCUMENT &&
	    parent->type != DOM_DOCUMENT_FRAGMENT) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* The frames in the children that go are unloaded first, before anything is converted. */
	status = bind_frames_unload(parent, 0);
	if (status != 0)
		return status;

	/* The arguments become one node, and an invalid replacement leaves every child in place. */
	status = bind_convert_nodes(realm, parent, args, count, &converted);
	if (status != 0)
		return status;
	status = bind_validate_replace_all(realm, parent, converted.node);
	if (status == 0)
		status = bind_replace_all(realm, parent, converted.node);
	bind_converted_nodes_release(&converted);
	if (status != 0)
		return status;

	/* Succeeded: the destination contains the converted replacement children. */
	return 0;
}

/*
 * Moves a node inside the tree of an Element, a Document or a
 * DocumentFragment, keeping its state (moveBefore).
 */
int
bind_move_before(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *parent;
	struct dom_node *node;
	struct dom_node *reference;
	const char *interface_name;
	char message[128];
	int status;

	/* Only the receivers that have children. */
	*result = VM_VALUE_UNDEFINED;
	status = bind_this_node(realm, this_value, &parent);
	if (status != 0)
		return status;
	if (parent->type != DOM_ELEMENT &&
	    parent->type != DOM_DOCUMENT &&
	    parent->type != DOM_DOCUMENT_FRAGMENT) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Both arguments are required. */
	interface_name = bind_move_interface(parent);
	if (count < 2U) {
		snprintf(message, sizeof(message),
		    "Failed to execute 'moveBefore' on '%s': 2 arguments required, but only %u present.",
		    interface_name, count);
		status = vm_throw_type_error(realm, message);
		return status;
	}

	/* The node to move. */
	node = bind_node_of(args[0]);
	if (node == NULL) {
		snprintf(message, sizeof(message), "Failed to execute 'moveBefore' on '%s': parameter 1 is not of type 'Node'.", interface_name);
		status = vm_throw_type_error(realm, message);
		return status;
	}

	/* The reference child: null (or undefined) is the end. */
	reference = NULL;
	if (args[1] != VM_VALUE_NULL && args[1] != VM_VALUE_UNDEFINED) {
		reference = bind_node_of(args[1]);
		if (reference == NULL) {
			snprintf(message, sizeof(message), "Failed to execute 'moveBefore' on '%s': parameter 2 is not of type 'Node'.", interface_name);
			status = vm_throw_type_error(realm, message);
			return status;
		}
	}

	/* The move. */
	status = bind_move(realm, parent, node, reference);
	if (status != 0)
		return status;

	/* Succeeded: the node is in its new place. */
	return 0;
}

/*
 * Removes a node from its parent (remove).
 */
int
bind_remove(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_node *node;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The node. */
	*result = VM_VALUE_UNDEFINED;
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;

	/* The frames in it are unloaded before it goes. */
	status = bind_frames_unload(node, 1);
	if (status != 0)
		return status;

	/* Out of its parent, if it has one. */
	window = bind_window_of(realm);
	status = bind_remove_node(window, node);
	if (status != 0)
		return status;

	/* Succeeded: the node is detached. */
	return 0;
}

/* Where ChildNode's before, after and replaceWith put the nodes of their arguments. */
enum mixin_place {
	MIXIN_BEFORE,
	MIXIN_AFTER,
	MIXIN_REPLACE
};

/* Reports the nearest sibling of node, toward its previous or its next, that is not among the arguments. */
static struct dom_node *
mixin_viable_sibling(
	struct dom_node *node,
	int previous,
	const vm_value *args,
	unsigned count)
{
	struct dom_node *sibling;
	unsigned index;

	/* Each sibling is compared with the node of every argument. */
	sibling = previous ? node->previous : node->next;
	while (sibling != NULL) {
		for (index = 0; index < count; index++) {
			if (bind_node_of(args[index]) == sibling)
				break;
		}
		if (index == count)
			break;
		sibling = previous ? sibling->previous : sibling->next;
	}

	/* The sibling, or NULL at the end. */
	return sibling;
}

/*
 * Puts the nodes and strings (as text) of the arguments before a node,
 * after it, or in its place (ChildNode's before, after and replaceWith).
 * A node without a parent is left as it is.
 */
static int
mixin_place_nodes(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	enum mixin_place place,
	vm_value *result)
{
	struct bind_converted converted;
	struct dom_node *node;
	struct dom_node *parent;
	struct dom_node *viable;
	struct dom_node *reference;
	struct vm_cell *roots[2];
	struct vm_heap *heap;
	unsigned registered;
	int status;

	/* The node, and its parent; without one nothing happens. */
	*result = VM_VALUE_UNDEFINED;
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;
	parent = node->parent;
	if (parent == NULL)
		return 0;

	/* The sibling the nodes go next to is found before the arguments leave their places. */
	viable = mixin_viable_sibling(node, place == MIXIN_BEFORE, args, count);

	/* The parent and that sibling outlive the script that a conversion to a string can run. */
	heap = parent->document->heap;
	roots[0] = &parent->cell;
	roots[1] = viable != NULL ? &viable->cell : NULL;
	registered = 0;
	status = vm_heap_add_root(heap, &roots[0]);
	if (status == 0) {
		registered++;
		status = vm_heap_add_root(heap, &roots[1]);
		if (status == 0)
			registered++;
	}
	if (status != 0)
		goto cleanup;

	/* The arguments become one node. */
	status = bind_convert_nodes(realm, node, args, count, &converted);
	if (status != 0)
		goto cleanup;

	/* The node of the arguments takes the place of a node that is still the parent's child, unless it is that node itself. */
	if (place == MIXIN_REPLACE && node->parent == parent && converted.node != node) {
		status = bind_validate_replace(realm, parent, converted.node, node);
		if (status == 0)
			status = bind_frames_unload(node, 1);
		if (status == 0 && converted.node->parent != NULL)
			status = bind_frames_unload(converted.node, 1);
		if (status == 0 && node->parent != parent)
			status = bind_insert(realm, parent, converted.node, viable);
		else if (status == 0)
			status = bind_replace_child(realm, parent, converted.node, node);
		bind_converted_nodes_release(&converted);
		goto cleanup;
	}

	/* Otherwise it goes before the sibling found first: after it, for before. */
	reference = viable;
	if (place == MIXIN_BEFORE)
		reference = viable != NULL ? viable->next : parent->first_child;
	status = bind_insert(realm, parent, converted.node, reference);
	bind_converted_nodes_release(&converted);

cleanup:
	/* The roots go, whatever happened. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(heap, &roots[registered]);
	}
	return status;
}

/* Inserts nodes and strings (as text) before a node among its siblings (before). */
int
bind_before(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	return mixin_place_nodes(realm, this_value, args, count, MIXIN_BEFORE, result);
}

/* Inserts nodes and strings (as text) after a node among its siblings (after). */
int
bind_after(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	return mixin_place_nodes(realm, this_value, args, count, MIXIN_AFTER, result);
}

/* Replaces a node with nodes and strings (as text) (replaceWith). */
int
bind_replace_with(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	return mixin_place_nodes(realm, this_value, args, count, MIXIN_REPLACE, result);
}

/*
 * Reports the element before a node among its siblings
 * (previousElementSibling).
 */
int
bind_previous_element_sibling(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_node *sibling;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The node. */
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;

	/* The nearest previous sibling that is an element. */
	for (sibling = node->previous; sibling != NULL; sibling = sibling->previous) {
		if (sibling->type == DOM_ELEMENT)
			break;
	}

	/* The sibling, or null. */
	status = mixin_element_link(realm, sibling, result);
	if (status != 0)
		return status;

	/* Succeeded: the sibling is reported. */
	return 0;
}

/*
 * Reports the element after a node among its siblings
 * (nextElementSibling).
 */
int
bind_next_element_sibling(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_node *sibling;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The node. */
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;

	/* The nearest next sibling that is an element. */
	for (sibling = node->next; sibling != NULL; sibling = sibling->next) {
		if (sibling->type == DOM_ELEMENT)
			break;
	}

	/* The sibling, or null. */
	status = mixin_element_link(realm, sibling, result);
	if (status != 0)
		return status;

	/* Succeeded: the sibling is reported. */
	return 0;
}

/*
 * Reports the live collection of descendant elements with a qualified name,
 * or all of them for "*", in tree order (getElementsByTagName).
 */
int
bind_get_elements_by_tag_name(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *root;
	struct vm_string *name;
	struct vm_string *lower;
	struct vm_cell *roots[3];
	struct wb_units units;
	size_t pos;
	uint16_t unit;
	unsigned index;
	unsigned registered;
	int status;

	/* The root, and the name as it is and folded. */
	status = bind_this_node(realm, this_value, &root);
	if (status != 0)
		return status;

	/* The argument is required. */
	if (count == 0) {
		status = vm_throw_type_error(realm, root->type == DOM_ELEMENT ?
		    "Failed to execute 'getElementsByTagName' on 'Element': 1 argument required, but only 0 present." :
		    "Failed to execute 'getElementsByTagName' on 'Document': 1 argument required, but only 0 present.");
		return status;
	}

	/* Retain the query strings across the collection allocation. */
	roots[0] = NULL;
	if (realm->managed)
		roots[0] = &realm->cell;
	roots[1] = NULL;
	roots[2] = NULL;
	registered = 0;
	for (index = 0; index < 3U; index++) {
		status = vm_heap_add_root(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;

		/* Only acquired registrations belong to cleanup. */
		registered++;
	}

	/* Converts the tag name once, keeping both its exact and ASCII-folded atoms. */
	wb_units_init(&units);
	status = bind_value_to_units(realm, js_argument(args, count, 0), &units);
	if (status != 0) {
		wb_units_release(&units);
		goto cleanup;
	}
	name = vm_atom_from_units(realm->heap, units.data, units.length);
	if (name == NULL) {
		wb_units_release(&units);
		status = ENOMEM;
		goto cleanup;
	}
	roots[1] = &name->cell;

	/* Folds A to Z to a to z for HTML document matching. */
	for (pos = 0; pos < units.length; pos++) {
		unit = units.data[pos];
		if (unit >= 'A' && unit <= 'Z')
			units.data[pos] = (uint16_t)(unit + 0x20U);
	}
	lower = vm_atom_from_units(realm->heap, units.data, units.length);
	wb_units_release(&units);
	if (lower == NULL) {
		status = ENOMEM;
		goto cleanup;
	}
	roots[2] = &lower->cell;

	/* The collection looks at the tree each time it is read. */
	status = bind_collection_tag_name(realm, root, name, lower, result);

cleanup:
	/* No temporary query root outlives this native call. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* A failed conversion or allocation never reports a collection. */
	if (status != 0)
		return status;

	/* Succeeded: the caller owns the live collection. */
	return 0;
}

/*
 * Reports the live collection of descendant elements of a namespace and a
 * local name, either of which "*" stands for all of
 * (getElementsByTagNameNS).
 */
int
bind_get_elements_by_tag_name_ns(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *root;
	struct vm_string *space;
	struct vm_string *local;
	struct vm_cell *roots[3];
	struct wb_units units;
	const char *receiver;
	char message[160];
	vm_value value;
	unsigned index;
	unsigned registered;
	int status;

	/* The root. */
	status = bind_this_node(realm, this_value, &root);
	if (status != 0)
		return status;

	/* Both arguments are required. */
	if (count < 2U) {
		receiver = "Document";
		if (root->type == DOM_ELEMENT)
			receiver = "Element";
		snprintf(message, sizeof(message),
			 "Failed to execute 'getElementsByTagNameNS' on '%s': 2 arguments required, but only %u present.", receiver, count);
		status = vm_throw_type_error(realm, message);
		return status;
	}

	/* Retain the query strings across the collection allocation. */
	roots[0] = NULL;
	if (realm->managed)
		roots[0] = &realm->cell;
	roots[1] = NULL;
	roots[2] = NULL;
	registered = 0;
	for (index = 0; index < 3U; index++) {
		status = vm_heap_add_root(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;

		/* Only acquired registrations belong to cleanup. */
		registered++;
	}

	/* A null or undefined namespace is the empty one, which stands for no namespace. */
	value = args[0];
	if (value == VM_VALUE_NULL || value == VM_VALUE_UNDEFINED) {
		space = vm_atom_from_ascii(realm->heap, "");
		if (space == NULL) {
			status = ENOMEM;
			goto cleanup;
		}
	} else {
		wb_units_init(&units);
		status = bind_value_to_units(realm, value, &units);
		if (status != 0) {
			wb_units_release(&units);
			goto cleanup;
		}
		space = vm_atom_from_units(realm->heap, units.data, units.length);
		wb_units_release(&units);
		if (space == NULL) {
			status = ENOMEM;
			goto cleanup;
		}
	}

	/* The local name keeps its case. */
	roots[1] = &space->cell;
	wb_units_init(&units);
	status = bind_value_to_units(realm, args[1], &units);
	if (status != 0) {
		wb_units_release(&units);
		goto cleanup;
	}
	local = vm_atom_from_units(realm->heap, units.data, units.length);
	wb_units_release(&units);
	if (local == NULL) {
		status = ENOMEM;
		goto cleanup;
	}
	roots[2] = &local->cell;

	/* The collection looks at the tree each time it is read. */
	status = bind_collection_namespace_name(realm, root, local, space, result);

cleanup:
	/* No temporary query root outlives this native call. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* A failed conversion or allocation never reports a collection. */
	if (status != 0)
		return status;

	/* Succeeded: the caller owns the live collection. */
	return 0;
}

/*
 * Reports the live collection of descendant elements that have every class
 * of a space-separated list, in tree order (getElementsByClassName).
 */
int
bind_get_elements_by_class_name(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *root;
	struct vm_string *classes;
	vm_value names;
	struct vm_cell *roots[3];
	unsigned slot;
	unsigned registered;
	struct vm_object *made;
	size_t mark;
	int status;

	/* The root, and the class names. */
	status = bind_this_node(realm, this_value, &root);
	if (status != 0)
		return status;

	/* The argument is required. */
	if (count == 0) {
		status = vm_throw_type_error(realm, root->type == DOM_ELEMENT ?
		    "Failed to execute 'getElementsByClassName' on 'Element': 1 argument required, but only 0 present." :
		    "Failed to execute 'getElementsByClassName' on 'Document': 1 argument required, but only 0 present.");
		return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &names);

	/* Retain the fresh query string and token list. */
	roots[0] = NULL;
	if (realm->managed)
		roots[0] = &realm->cell;
	roots[1] = NULL;
	roots[2] = NULL;
	registered = 0;
	for (slot = 0; slot < 3U; slot++) {
		status = vm_heap_add_root(realm->heap, &roots[slot]);
		if (status != 0)
			goto cleanup;

		/* Cleanup owns only slots successfully registered. */
		registered++;
	}

	/* Tokenize the original string once, when the collection is made. */
	status = bind_to_string(realm, js_argument(args, count, 0), &classes);
	if (status != 0)
		goto cleanup;
	roots[1] = &classes->cell;
	status = bind_array_create(realm, &made);
	if (status != 0)
		goto cleanup;
	names = vm_value_cell(made);
	roots[2] = vm_value_as_cell(names);
	status = bind_split_classes(realm, classes, vm_object_of(names));
	if (status != 0)
		goto cleanup;

	/* No class names make a collection that stays empty. */
	status = bind_collection_class_name(realm, root, vm_object_of(names), result);

cleanup:
	/* Return no root that points into the native query frame. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* A failed token split or allocation cannot report a collection. */
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the caller owns the live collection. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Adds the atoms of the space-separated class names in a string to an
 * array (getElementsByClassName's names, and classList's tokens).
 */
int
bind_split_classes(
	struct vm_realm *realm,
	const struct vm_string *classes,
	struct vm_object *names)
{
	struct vm_string *atom;
	struct vm_cell *roots[2];
	struct wb_units units;
	size_t start;
	size_t index;
	uint16_t unit;
	unsigned slot;
	unsigned registered;
	int space;
	int units_ready;
	vm_value names_value;
	size_t mark;
	int status;

	/* The object in use: the caller may have one that was replaced. */
	names = vm_object_now(names);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	names_value = vm_value_cell(names);
	vm_pin_argument(realm->heap, &names_value);

	/* Keep the destination and each new atom alive until its property owns it. */
	roots[0] = vm_value_as_cell(names_value);
	roots[1] = NULL;
	registered = 0;
	units_ready = 0;
	for (slot = 0; slot < 2U; slot++) {
		status = vm_heap_add_root(realm->heap, &roots[slot]);
		if (status != 0)
			goto cleanup;

		/* Only acquired roots are released by the shared exit. */
		registered++;
	}

	/* The string's units. */
	wb_units_init(&units);
	units_ready = 1;
	status = vm_string_append_units(classes, &units);
	if (status != 0)
		goto cleanup;

	/* Cuts the units at ASCII whitespace; each piece is a name. */
	start = 0;
	for (index = 0; index <= units.length; index++) {
		/* The end of the string ends the last piece. */
		space = 1;
		if (index < units.length) {
			unit = units.data[index];
			space = 0;
			if (unit == 0x20U || unit == 0x09U || unit == 0x0aU || unit == 0x0cU || unit == 0x0dU)
				space = 1;
		}

		/* A character of a name goes on to the next. */
		if (!space)
			continue;

		/* A piece between two spaces is a name. */
		if (index > start) {
			atom = vm_atom_from_units(realm->heap, &units.data[start], index - start);
			if (atom == NULL) {
				status = ENOMEM;
				goto cleanup;
			}

			/* The new token remains owned until the destination array holds it. */
			roots[1] = &atom->cell;

			/* The name at the array's end. */
			status = vm_object_define(realm->heap, vm_object_of(names_value), vm_value_int32((int32_t)vm_object_now(vm_object_of(names_value))->length), vm_value_cell(atom), VM_PROPERTY_DEFAULT);
			if (status != 0)
				goto cleanup;
		}

		/* The next name starts after the space. */
		start = index + 1U;
	}

	/* The copied units are no longer needed after splitting. */
	status = 0;

cleanup:
	/* Native units exist only after their buffer initialization completed. */
	if (units_ready)
		wb_units_release(&units);

	/* Release only the native registrations acquired by this split. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* An allocation or property write failure leaves the list incomplete. */
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the names are in the array. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Captures one node or its current children with stable independent native roots. */
int
bind_node_snapshot_capture(
	struct dom_node *node,
	int children,
	struct bind_node_snapshot *snapshot)
{
	struct dom_node *child;
	size_t count;
	size_t index;
	int status;

	/* A single node is the default replacement sequence. */
	count = 1;
	if (children) {
		/* Count the existing child edges before allocating or registering any stable slot. */
		count = 0;
		for (child = node->first_child;
		     child != NULL;
		     child = child->next)
			count++;
	}

	/* An empty sequence has no native allocation or registration obligations. */
	snapshot->heap = node->document->heap;
	if (count == 0)
		return 0;

	/* The node-pointer view is borrowed by mutation-record construction. */
	snapshot->nodes = calloc(count, sizeof(*snapshot->nodes));
	if (snapshot->nodes == NULL)
		return ENOMEM;

	/* Root slots remain separate objects instead of aliasing differently typed node pointers. */
	snapshot->roots = calloc(count, sizeof(*snapshot->roots));
	if (snapshot->roots == NULL) {
		bind_node_snapshot_release(snapshot);
		return ENOMEM;
	}

	/* A children snapshot preserves tree order; a node snapshot has exactly one entry. */
	if (children) {
		/* Copy the still-connected children before removal can destroy their sibling chain. */
		index = 0;
		for (child = node->first_child;
		     child != NULL;
		     child = child->next) {
			snapshot->nodes[index] = child;
			snapshot->roots[index] = &child->cell;
			index++;
		}
	} else {
		snapshot->nodes[0] = node;
		snapshot->roots[0] = &node->cell;
	}

	/* Register every stable slot before the caller can detach even the first node. */
	snapshot->count = count;
	for (index = 0; index < count; index++) {
		status = vm_heap_add_root(snapshot->heap, &snapshot->roots[index]);
		if (status != 0) {
			bind_node_snapshot_release(snapshot);
			return status;
		}

		/* A failed later registration must release exactly this successful prefix. */
		snapshot->registered++;
	}

	/* Succeeded: every node remains independently owned until snapshot release. */
	return 0;
}

/* Releases a replacement snapshot, including partially initialized allocation failures. */
void
bind_node_snapshot_release(
	struct bind_node_snapshot *snapshot)
{
	/* Every registered slot leaves the heap before either native array can disappear. */
	while (snapshot->registered != 0) {
		snapshot->registered--;
		vm_heap_remove_root(snapshot->heap, &snapshot->roots[snapshot->registered]);
	}

	/* Both native arrays have independent allocation lifetimes. */
	free(snapshot->roots);
	free(snapshot->nodes);

	/* A released snapshot is safe to release again along the caller's common unwind path. */
	snapshot->roots = NULL;
	snapshot->nodes = NULL;
	snapshot->count = 0;

	/* Succeeded: no snapshot storage or registered ownership remains. */
	return;
}

/*
 * Adopts a node into the parent's Document and records the removal from its
 * original parent, ahead of any record for the later insertion.  A fragment
 * itself is not adopted: its children are, one by one, as they leave it.
 */
int
bind_adopt_with_removal(
	struct vm_realm *realm,
	struct dom_node *parent,
	struct dom_node *node)
{
	struct bind_window *source_window;
	struct dom_document *origin;
	struct dom_node *source;
	struct dom_node *previous;
	struct dom_node *next;
	struct dom_document *owner;
	struct vm_heap *heap;
	struct vm_cell *roots[4];
	unsigned registered;
	unsigned index;
	int status;

	/* Capture source ownership and boundaries before checked adoption changes any Document. */
	source = node->parent;
	origin = node->document;
	previous = node->previous;
	next = node->next;
	source_window = bind_window_of(realm);
	if (node->document->view != NULL)
		source_window = node->document->view;

	/*
	 * A fragment is not adopted: its children are, one by one, as they leave
	 * it to be inserted.  What could make that fail is checked here, before
	 * any of them leaves.
	 */
	if (node->type == DOM_DOCUMENT_FRAGMENT) {
		if (node->document->heap != parent->document->heap)
			return EINVAL;
		if (node->document == parent->document)
			return 0;

		/* A child with a template brings its contents to the owner document, made here, with the registry its tokens go to. */
		owner = dom_template_owner(parent->document);
		if (owner == NULL)
			return ENOMEM;
		if (node->document->removals != NULL || (node->document->template_owner != NULL && node->document->template_owner->removals != NULL)) {
			status = dom_removal_prepare(owner);
			if (status != 0)
				return status;
		}
		if (node->document->removals != NULL)
			return dom_removal_prepare(parent->document);
		return 0;
	}

	/* Detached nodes need no source record, but their Document ownership still changes. */
	if (source == NULL) {
		status = dom_adopt(parent->document, node);
		if (status == 0)
			status = bind_mutation_adopted(origin, node);
		if (status != 0)
			return status;

		/* Succeeded: the detached replacement belongs to the destination Document. */
		return 0;
	}

	/* Root the old parent, moved node and both boundaries through record construction. */
	heap = node->document->heap;
	memset(roots, 0, sizeof(roots));
	roots[0] = &source->cell;
	roots[1] = &node->cell;
	if (previous != NULL)
		roots[2] = &previous->cell;

	/* The following boundary can exist even when the moved node was the first child. */
	if (next != NULL)
		roots[3] = &next->cell;

	/* Publish the complete source ownership before adoption can detach its participants. */
	registered = 0;
	for (index = 0; index < 4U; index++) {
		status = vm_heap_add_root(heap, &roots[index]);
		if (status != 0)
			goto cleanup;

		/* Each successful registration has one matching unwind obligation. */
		registered++;
	}

	/* Native adoption preserves removal hooks, ranges and iterators before changing Documents. */
	status = dom_adopt(parent->document, node);
	if (status != 0)
		goto cleanup;

	/* Source observers receive this removal before the later target replacement record. */
	status = bind_environment_children_mutation(source_window, source, NULL, 0, &node, 1, previous, next);
	if (status != 0)
		goto cleanup;

	/* Its custom elements hear of the new Document after the removal. */
	status = bind_mutation_adopted(origin, node);
	if (status != 0)
		goto cleanup;

cleanup:
	/* Source ownership ends only after the record owns every boundary and removed node. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(heap, &roots[registered]);
	}

	/* Preserve adoption or record-publication failure after releasing native roots. */
	if (status != 0)
		return status;

	/* Succeeded: adoption and any original-parent removal record are complete. */
	return 0;
}

/*
 * Makes one node of the arguments of append, prepend and replaceChildren: the
 * node of a single argument, or a fragment that holds the nodes of all of
 * them (an empty one when there are none).  A node is taken as it is, and any
 * other value becomes a text node of its string.  Every node is rooted until
 * bind_converted_nodes_release; on failure nothing is left to release.
 */
int
bind_convert_nodes(
	struct vm_realm *realm,
	struct dom_node *parent,
	const vm_value *args,
	unsigned count,
	struct bind_converted *converted)
{
	struct dom_node *node;
	struct dom_node *fragment;
	struct vm_string *string;
	struct wb_units units;
	unsigned index;
	int status;

	/* The roots are kept in slots that do not move once they are registered. */
	memset(converted, 0, sizeof(*converted));
	converted->heap = parent->document->heap;
	if (count != 0) {
		converted->slots = calloc(count, sizeof(*converted->slots));
		if (converted->slots == NULL)
			return ENOMEM;
	}

	/* All string conversions finish before the nodes are put together, since a conversion can run script. */
	for (index = 0; index < count; index++) {
		/* A node stays what it is, and every other value uses ToString. */
		node = bind_node_of(args[index]);
		if (node == NULL) {
			status = bind_to_string(realm, args[index], &string);
			if (status != 0)
				goto failure;

			/* The units are copied before the text node is allocated. */
			wb_units_init(&units);
			status = vm_string_append_units(string, &units);
			if (status != 0) {
				wb_units_release(&units);
				goto failure;
			}

			/* The new text owns its copy, and the buffer can leave. */
			node = dom_text_create(parent->document, units.data, units.length);
			wb_units_release(&units);
			if (node == NULL) {
				status = ENOMEM;
				goto failure;
			}
		}

		/* The existing adoption implementation cannot transfer cells between independent heaps. */
		if (node->document->heap != converted->heap) {
			status = EINVAL;
			goto failure;
		}

		/* The node survives the later conversions and the allocations of the fragment. */
		converted->slots[index] = &node->cell;
		status = vm_heap_add_root(converted->heap, &converted->slots[index]);
		if (status != 0)
			goto failure;

		/* Each registered slot has one release, also for a node that is repeated. */
		converted->registered++;
	}

	/* A single argument is used as it is. */
	if (count == 1U) {
		converted->node = (struct dom_node *)converted->slots[0];
		return 0;
	}

	/* Any other number of arguments is put together in a fragment, in order. */
	fragment = dom_fragment_create(parent->document);
	if (fragment == NULL) {
		status = ENOMEM;
		goto failure;
	}
	converted->fragment = &fragment->cell;
	status = vm_heap_add_root(converted->heap, &converted->fragment);
	if (status != 0)
		goto failure;
	converted->fragment_registered = 1;
	converted->node = fragment;
	for (index = 0; index < count; index++) {
		node = (struct dom_node *)converted->slots[index];
		status = bind_insert(realm, fragment, node, NULL);
		if (status != 0)
			goto failure;
	}

	/* Succeeded: the fragment holds the nodes of the arguments. */
	return 0;

failure:
	/* Nothing registered stays behind. */
	bind_converted_nodes_release(converted);
	return status;
}

/* Releases the roots and the storage of converted nodes. */
void
bind_converted_nodes_release(
	struct bind_converted *converted)
{
	/* Every registered slot leaves the heap before its storage goes. */
	while (converted->registered != 0) {
		converted->registered--;
		vm_heap_remove_root(converted->heap, &converted->slots[converted->registered]);
	}
	if (converted->fragment_registered) {
		vm_heap_remove_root(converted->heap, &converted->fragment);
		converted->fragment_registered = 0;
	}
	free(converted->slots);
	converted->slots = NULL;
	converted->node = NULL;

	/* Succeeded: nothing is held. */
	return;
}

/* Reports an element that an attribute leads to, or null. */
static int
mixin_element_link(
	struct vm_realm *realm,
	struct dom_node *node,
	vm_value *result)
{
	struct bind_window *window;
	int status;

	/* The node's object, or null. */
	window = bind_window_of(realm);
	status = bind_wrap_or_null(window, node, result);
	if (status != 0)
		return status;

	/* Succeeded: the element is reported. */
	return 0;
}

/* Tells whether a qualified name matches using the owning Document's case policy. */
int
bind_qualified_name_matches(
	const struct dom_element *element,
	const struct vm_string *name,
	const struct vm_string *lower)
{
	const struct vm_string *requested;
	size_t index;
	size_t offset;
	uint16_t actual;
	uint16_t expected;
	int star;

	/* A wildcard includes every descendant Element irrespective of namespace. */
	star = vm_string_equal_ascii(name, "*");
	if (star)
		return 1;

	/* Only HTML elements within HTML Documents use the folded query spelling. */
	requested = name;
	if (element->ns == DOM_NS_HTML && element->node.document->content == DOM_CONTENT_HTML)
		requested = lower;

	/* The qualified name includes an optional prefix and its colon separator. */
	offset = 0;
	if (element->prefix != NULL) {
		offset = element->prefix->length + 1U;

		/* A different qualified-name length cannot match this element. */
		if (requested->length != offset + element->local_name->length)
			return 0;

		/* Prefixes participate in exact comparison rather than disappearing from queries. */
		for (index = 0; index < element->prefix->length; index++) {
			actual = vm_string_at(element->prefix, index);
			expected = vm_string_at(requested, index);
			if (actual != expected)
				return 0;
		}

		/* A prefix always occupies the slice before one literal namespace separator. */
		expected = vm_string_at(requested, offset - 1U);
		if (expected != ':')
			return 0;
	}

	/* Unprefixed and prefixed local slices must have exactly the same remaining length. */
	if (requested->length != offset + element->local_name->length)
		return 0;

	/* Compares UTF-16 code units without allocation or repeating user conversion. */
	for (index = 0; index < element->local_name->length; index++) {
		actual = vm_string_at(element->local_name, index);
		expected = vm_string_at(requested, offset + index);
		if (actual != expected)
			return 0;
	}

	/* Succeeded: every qualified-name code unit matches the selected spelling. */
	return 1;
}
