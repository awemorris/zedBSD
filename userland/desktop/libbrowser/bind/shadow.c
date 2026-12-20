/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Shadow trees for scripts: Element.attachShadow() and shadowRoot, the
 * ShadowRoot interface, Node.getRootNode(), and Slottable's assignedSlot.
 * https://dom.spec.whatwg.org/#shadow-trees
 */

#include "bind/internal.h"

#include <errno.h>

static int shadow_this(struct vm_realm *realm, vm_value this_value, struct dom_shadow_root **root);
static int shadow_mode_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int shadow_host_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int shadow_delegates_focus_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int shadow_false_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int shadow_active_element_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int shadow_element_from_point(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int shadow_elements_from_point(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int shadow_slot_assignment_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* The attributes of ShadowRoot (the fragment's ParentNode ones are inherited). */
static const struct bind_attribute shadow_attributes[] = {
	{ "mode", shadow_mode_get, NULL },
	{ "host", shadow_host_get, NULL },
	{ "delegatesFocus", shadow_delegates_focus_get, NULL },
	{ "clonable", shadow_false_get, NULL },
	{ "serializable", shadow_false_get, NULL },
	{ "slotAssignment", shadow_slot_assignment_get, NULL },
	{ "innerHTML", bind_inner_html_get, bind_inner_html_set },
	{ "styleSheets", bind_cssom_shadow_sheets, NULL },
	{ "activeElement", shadow_active_element_get, NULL },
	{ NULL, NULL, NULL }
};

/* The operations of ShadowRoot. */
static const struct bind_operation shadow_operations[] = {
	{ "elementFromPoint", 2, shadow_element_from_point },
	{ "elementsFromPoint", 2, shadow_elements_from_point },
	{ NULL, 0, NULL }
};

/* The ShadowRoot interface. */
const struct bind_interface bind_shadow_root_interface = {
	"ShadowRoot", BIND_DOCUMENT_FRAGMENT, 0, NULL, shadow_attributes, shadow_operations, NULL
};

/* Finds the shadow root a method's this value stands for, throwing a TypeError otherwise. */
static int
shadow_this(
	struct vm_realm *realm,
	vm_value this_value,
	struct dom_shadow_root **root)
{
	struct dom_node *node;

	node = bind_node_of(this_value);
	*root = dom_shadow_of(node);
	if (*root == NULL)
		return bind_throw_illegal(realm);
	return 0;
}

/* Reports "open" or "closed" (mode). */
static int
shadow_mode_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_shadow_root *root;
	struct vm_string *text;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	status = shadow_this(realm, this_value, &root);
	if (status != 0)
		return status;
	text = vm_string_from_utf8(realm->heap, root->closed ? "closed" : "open", root->closed ? 6U : 4U);
	if (text == NULL)
		return ENOMEM;
	*result = vm_value_cell(text);
	return 0;
}

/*
 * Reports the element of the tree that has the focus, or the host of the shadow tree inside it that has it, or null
 * (activeElement): the focused element retargeted against the root, when the root is the root of what that gives.
 */
static int
shadow_active_element_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_shadow_root *root;
	struct bind_window *window;
	struct dom_element *element;
	struct dom_node *node;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	status = shadow_this(realm, this_value, &root);
	if (status != 0)
		return status;

	/* The focused element of the root's document, when the page keeps the focus of this window. */
	*result = VM_VALUE_NULL;
	window = bind_window_of(realm);
	if (window->host.focused == NULL || root->node.document == NULL)
		return 0;
	element = window->host.focused(window->host.context, root->node.document);
	if (element == NULL)
		return 0;

	/* Seen from the root: only one in its tree. */
	node = dom_retarget(&element->node, &root->node);
	if (dom_tree_root(node) != &root->node)
		return 0;
	return bind_wrap(window, node, result);
}

/* Reports the top element at a viewport point seen from the shadow root (elementFromPoint). */
static int
shadow_element_from_point(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_shadow_root *root;
	int status;

	status = shadow_this(realm, this_value, &root);
	if (status != 0)
		return status;
	return bind_elements_from_point(realm, &root->node, "elementFromPoint", "ShadowRoot", args, count, 0, result);
}

/* Reports the elements at a viewport point seen from the shadow root, from the top (elementsFromPoint). */
static int
shadow_elements_from_point(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_shadow_root *root;
	int status;

	status = shadow_this(realm, this_value, &root);
	if (status != 0)
		return status;
	return bind_elements_from_point(realm, &root->node, "elementsFromPoint", "ShadowRoot", args, count, 1, result);
}

/* Reports "named" (slotAssignment). */
static int
shadow_slot_assignment_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_shadow_root *root;
	struct vm_string *text;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	status = shadow_this(realm, this_value, &root);
	if (status != 0)
		return status;
	text = vm_string_from_utf8(realm->heap, root->slot_manual ? "manual" : "named", root->slot_manual ? 6U : 5U);
	if (text == NULL)
		return ENOMEM;
	*result = vm_value_cell(text);
	return 0;
}

/* Reports whether a focus asked of the host goes to an element of the tree (delegatesFocus). */
static int
shadow_delegates_focus_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_shadow_root *root;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	status = shadow_this(realm, this_value, &root);
	if (status != 0)
		return status;
	*result = vm_value_boolean(root->delegates_focus != 0);
	return 0;
}

/* Reports false (the flags no shadow root of this engine has). */
static int
shadow_false_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_shadow_root *root;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	status = shadow_this(realm, this_value, &root);
	if (status != 0)
		return status;
	*result = vm_value_boolean(0);
	return 0;
}

/* Reports the host element (host). */
static int
shadow_host_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_shadow_root *root;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	status = shadow_this(realm, this_value, &root);
	if (status != 0)
		return status;
	return bind_wrap(bind_window_of(realm), &root->host->node, result);
}

/*
 * Gives an element a shadow root ({ mode: "open" | "closed" }) and reports it.
 * https://dom.spec.whatwg.org/#dom-element-attachshadow
 */
int
bind_attach_shadow(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_shadow_root *root;
	struct vm_string *mode;
	vm_value value;
	int delegates_focus;
	int present;
	int closed;
	int status;

	/* The element. */
	node = bind_node_of(this_value);
	if (node == NULL || node->type != DOM_ELEMENT)
		return bind_throw_illegal(realm);

	/* The mode is required, and one of two words. */
	if (!vm_value_is_object(js_argument(args, count, 0)))
		return vm_throw_type_error(realm, "Failed to execute 'attachShadow' on 'Element': The provided value is not of type 'ShadowRootInit'.");
	/* The members in the dictionary's order: delegatesFocus, then mode. */
	status = bind_get_option(realm, js_argument(args, count, 0), "delegatesFocus", &present, &value);
	if (status != 0)
		return status;
	delegates_focus = vm_to_boolean(value);
	status = bind_get_option(realm, js_argument(args, count, 0), "mode", &present, &value);
	if (status != 0)
		return status;
	if (!present || value == VM_VALUE_UNDEFINED)
		return vm_throw_type_error(realm, "Failed to execute 'attachShadow' on 'Element': Required member is undefined.");
	status = bind_to_string(realm, value, &mode);
	if (status != 0)
		return status;
	if (vm_string_equal_ascii(mode, "open"))
		closed = 0;
	else if (vm_string_equal_ascii(mode, "closed"))
		closed = 1;
	else
		return vm_throw_type_error(realm, "Failed to execute 'attachShadow' on 'Element': The provided value is not a valid ShadowRootMode.");

	/* Not every element may host one, and one that has one cannot get another. */
	if (!dom_can_attach_shadow((struct dom_element *)node))
		return bind_throw_dom(realm, "NotSupportedError", "This element does not support attachShadow");
	root = dom_shadow_attach((struct dom_element *)node, closed, delegates_focus);
	if (root == NULL)
		return ENOMEM;
	return bind_wrap(bind_window_of(realm), &root->node, result);
}

/*
 * Reports the slot of an open shadow tree an element or text is assigned to, or null (assignedSlot).
 * https://dom.spec.whatwg.org/#dom-slotable-assignedslot
 */
int
bind_assigned_slot_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_element *slot;
	struct dom_element *host;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	node = bind_node_of(this_value);
	if (node == NULL || (node->type != DOM_ELEMENT && node->type != DOM_TEXT && node->type != DOM_CDATA_SECTION))
		return bind_throw_illegal(realm);
	*result = VM_VALUE_NULL;
	slot = dom_slot_of(node);
	if (slot == NULL)
		return 0;
	/* A slot of a closed tree stays hidden. */
	host = (struct dom_element *)node->parent;
	if (dom_shadow_of(host->shadow_root)->closed)
		return 0;
	return bind_wrap(bind_window_of(realm), &slot->node, result);
}

/* Reports the element's open shadow root, or null (shadowRoot). */
int
bind_shadow_root_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_element *element;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	node = bind_node_of(this_value);
	if (node == NULL || node->type != DOM_ELEMENT)
		return bind_throw_illegal(realm);
	element = (struct dom_element *)node;
	*result = VM_VALUE_NULL;
	if (element->shadow_root == NULL || dom_shadow_of(element->shadow_root)->closed)
		return 0;
	return bind_wrap(bind_window_of(realm), element->shadow_root, result);
}

/*
 * Reports the root of the tree a node is in; with { composed: true } a shadow root's host's root instead.
 * https://dom.spec.whatwg.org/#dom-node-getrootnode
 */
int
bind_get_root_node(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	vm_value value;
	int present;
	int composed;
	int status;

	node = bind_node_of(this_value);
	if (node == NULL)
		return bind_throw_illegal(realm);
	composed = 0;
	if (vm_value_is_object(js_argument(args, count, 0))) {
		status = bind_get_option(realm, js_argument(args, count, 0), "composed", &present, &value);
		if (status != 0)
			return status;
		composed = vm_to_boolean(value);
	}
	node = dom_tree_root(node);
	while (composed && dom_shadow_host(node) != NULL)
		node = dom_tree_root(&dom_shadow_host(node)->node);
	return bind_wrap(bind_window_of(realm), node, result);
}
