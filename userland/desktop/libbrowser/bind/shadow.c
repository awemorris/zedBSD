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
#include <stdlib.h>

static int shadow_this(struct vm_realm *realm, vm_value this_value, struct dom_shadow_root **root);
static int shadow_mode_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int shadow_host_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int shadow_delegates_focus_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int shadow_clonable_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int shadow_serializable_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int shadow_active_element_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int shadow_element_from_point(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int shadow_elements_from_point(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int shadow_slot_assignment_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int slot_assign(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int slot_assigned_nodes(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int slot_assigned_elements(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int slot_assigned(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result, int elements);
static int slot_append(struct bind_window *window, struct vm_object *array, const struct dom_element *slot, int flatten, int elements);
static int slot_append_node(struct bind_window *window, struct vm_object *array, struct dom_node *node, int flatten, int elements);

/* The attributes of ShadowRoot (the fragment's ParentNode ones are inherited). */
static const struct bind_attribute shadow_attributes[] = {
	{ "mode", shadow_mode_get, NULL },
	{ "host", shadow_host_get, NULL },
	{ "delegatesFocus", shadow_delegates_focus_get, NULL },
	{ "clonable", shadow_clonable_get, NULL },
	{ "serializable", shadow_serializable_get, NULL },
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
	{ "setHTMLUnsafe", 1, bind_set_html_unsafe },
	{ NULL, 0, NULL }
};

/* The ShadowRoot interface. */
const struct bind_interface bind_shadow_root_interface = {
	"ShadowRoot", BIND_DOCUMENT_FRAGMENT, 0, NULL, shadow_attributes, shadow_operations, NULL
};

/* The attributes of HTMLSlotElement. */
static const struct bind_attribute slot_attributes[] = {
	{ "name", bind_slot_name_get, bind_slot_name_set },
	{ NULL, NULL, NULL }
};

/* The operations of HTMLSlotElement. */
static const struct bind_operation slot_operations[] = {
	{ "assignedNodes", 0, slot_assigned_nodes },
	{ "assignedElements", 0, slot_assigned_elements },
	{ "assign", 0, slot_assign },
	{ NULL, 0, NULL }
};

/* The HTMLSlotElement interface. */
const struct bind_interface bind_html_slot_element_interface = {
	"HTMLSlotElement", BIND_HTML_ELEMENT, 0, NULL, slot_attributes, slot_operations, NULL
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

/* Reports whether cloning the host clones the tree (clonable). */
static int
shadow_clonable_get(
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
	*result = vm_value_boolean(root->clonable != 0);
	return 0;
}

/* Reports whether getHTML may serialize the tree (serializable). */
static int
shadow_serializable_get(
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
	*result = vm_value_boolean(root->serializable != 0);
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
 * A root the parser made from a declarative template is handed over once,
 * emptied, when the mode is the same.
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
	struct dom_element *element;
	struct dom_node *node;
	struct dom_shadow_root *root;
	struct vm_string *mode;
	vm_value value;
	int delegates_focus;
	int serializable;
	int clonable;
	int manual;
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

	/* Pins the option slot before reading members that may run getters and collect. */
	vm_pin_local(realm->heap, &value);

	/* The members in the dictionary's order: clonable, delegatesFocus, mode, serializable, then slotAssignment. */
	status = bind_get_option(realm, js_argument(args, count, 0), "clonable", &present, &value);
	if (status != 0)
		return status;
	clonable = vm_to_boolean(value);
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
	status = bind_get_option(realm, js_argument(args, count, 0), "serializable", &present, &value);
	if (status != 0)
		return status;
	serializable = vm_to_boolean(value);
	status = bind_get_option(realm, js_argument(args, count, 0), "slotAssignment", &present, &value);
	if (status != 0)
		return status;
	manual = 0;
	if (value != VM_VALUE_UNDEFINED) {
		status = bind_to_string(realm, value, &mode);
		if (status != 0)
			return status;
		if (vm_string_equal_ascii(mode, "manual"))
			manual = 1;
		else if (!vm_string_equal_ascii(mode, "named"))
			return vm_throw_type_error(realm, "Failed to execute 'attachShadow' on 'Element': The provided value is not a valid SlotAssignmentMode.");
	}

	/* A root the parser made is handed over once, emptied, when the mode is the same. */
	element = (struct dom_element *)node;
	if (element->shadow_root != NULL) {
		root = dom_shadow_of(element->shadow_root);
		if (root == NULL || !root->declarative || root->closed != closed)
			return bind_throw_dom(realm, "NotSupportedError", "Failed to execute 'attachShadow' on 'Element': Shadow root cannot be created on a host which already hosts a shadow tree.");
		status = bind_frames_unload(&root->node, 0);
		if (status != 0)
			return status;
		status = bind_replace_all(realm, &root->node, NULL);
		if (status != 0)
			return status;
		root->declarative = 0;
		return bind_wrap(bind_window_of(realm), &root->node, result);
	}

	/* Not every element may host one. */
	if (!dom_can_attach_shadow(element))
		return bind_throw_dom(realm, "NotSupportedError", "attachShadow is not supported on an element of this kind");
	root = dom_shadow_attach(element, closed, delegates_focus);
	if (root == NULL)
		return ENOMEM;
	root->clonable = clonable;
	root->serializable = serializable;
	root->slot_manual = manual;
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
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);

	node = bind_node_of(this_value);
	if (node == NULL) {
		status = bind_throw_illegal(realm);
		return vm_pin_return(realm->heap, mark, status);
	}
	composed = 0;
	if (vm_value_is_object(js_argument(args, count, 0))) {
		status = bind_get_option(realm, js_argument(args, count, 0), "composed", &present, &value);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		composed = vm_to_boolean(value);
	}
	node = dom_tree_root(node);
	while (composed && dom_shadow_host(node) != NULL)
		node = dom_tree_root(&dom_shadow_host(node)->node);
	status = bind_wrap(bind_window_of(realm), node, result);

	/* Gives the answer back. */
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * Gives the slot nodes by hand (assign): each argument an element or a text; a shadow tree with manual slot
 * assignment then shows them in that order.
 */
static int
slot_assign(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_node *given;
	struct dom_node **nodes;
	unsigned index;
	int status;

	node = bind_node_of(this_value);
	if (!dom_element_is(node, DOM_NS_HTML, DOM_TAG_SLOT))
		return bind_throw_illegal(realm);

	/* Every argument is checked before anything changes. */
	nodes = NULL;
	if (count != 0) {
		nodes = malloc(count * sizeof(*nodes));
		if (nodes == NULL)
			return ENOMEM;
	}
	for (index = 0; index < count; index++) {
		given = bind_node_of(args[index]);
		if (given == NULL || (given->type != DOM_ELEMENT && given->type != DOM_TEXT && given->type != DOM_CDATA_SECTION)) {
			free(nodes);
			return vm_throw_type_error(realm, "Failed to execute 'assign' on 'HTMLSlotElement': The provided value is not of type '(Element or Text)'.");
		}
		nodes[index] = given;
	}

	status = dom_slot_assign((struct dom_element *)node, nodes, count);
	free(nodes);
	if (status != 0)
		return status;
	*result = VM_VALUE_UNDEFINED;
	return 0;
}

/*
 * Reports the nodes assigned to a slot, or with { flatten: true } the nodes it shows through the slots
 * assigned to it and their fallback content (assignedNodes).
 * https://html.spec.whatwg.org/multipage/scripting.html#dom-slot-assignednodes
 */
static int
slot_assigned_nodes(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	return slot_assigned(realm, this_value, args, count, result, 0);
}

/* Reports the elements of assignedNodes (assignedElements). */
static int
slot_assigned_elements(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	return slot_assigned(realm, this_value, args, count, result, 1);
}

/* Makes the array of assignedNodes or assignedElements (elements set). */
static int
slot_assigned(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result,
	int elements)
{
	struct bind_window *window;
	struct dom_node *node;
	vm_value array;
	struct vm_cell *array_root;
	vm_value options;
	vm_value value;
	int present;
	int flatten;
	struct vm_object *made;
	size_t mark;
	int status;

	/* The slot. */
	node = bind_node_of(this_value);
	if (!dom_element_is(node, DOM_NS_HTML, DOM_TAG_SLOT))
		return bind_throw_illegal(realm);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &array);
	vm_pin_local(realm->heap, &value);

	/* The options: a dictionary, or undefined or null for the defaults. */
	flatten = 0;
	options = js_argument(args, count, 0);
	if (options != VM_VALUE_UNDEFINED && options != VM_VALUE_NULL) {
		if (!vm_value_is_object(options)) {
			status = vm_throw_type_error(realm, elements ?
			    "Failed to execute 'assignedElements' on 'HTMLSlotElement': The provided value is not of type 'AssignedNodesOptions'." :
			    "Failed to execute 'assignedNodes' on 'HTMLSlotElement': The provided value is not of type 'AssignedNodesOptions'.");
			return vm_pin_return(realm->heap, mark, status);
		}
		status = bind_get_option(realm, options, "flatten", &present, &value);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		flatten = present && vm_to_boolean(value);
	}

	/* A new array each time. */
	window = bind_window_of(realm);
	status = bind_array_create(realm, &made);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	array = vm_value_cell(made);
	array_root = vm_value_as_cell(array);
	status = vm_heap_add_root(realm->heap, &array_root);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = slot_append(window, vm_object_of(array), (struct dom_element *)node, flatten, elements);
	vm_heap_remove_root(realm->heap, &array_root);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	*result = array;
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Appends a slot's assigned nodes to an array; flattened, a slot of a shadow tree among them is replaced by
 * its own, and a slot with none by its fallback content (find flattened slottables).
 */
static int
slot_append(
	struct bind_window *window,
	struct vm_object *array,
	const struct dom_element *slot,
	int flatten,
	int elements)
{
	struct dom_node *node;
	vm_value array_value;
	size_t mark;
	int status;

	/* A slot outside a shadow tree has none, even flattened. */
	if (dom_shadow_of(dom_tree_root(&slot->node)) == NULL)
		return 0;
	node = dom_slot_next_assigned(slot, NULL);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(slot->node.document->heap);
	array_value = vm_value_cell(array);
	vm_pin_argument(slot->node.document->heap, &array_value);

	/* Flattened, a slot that has none shows its children that could be assigned. */
	if (node == NULL && flatten) {
		for (node = slot->node.first_child; node != NULL; node = node->next) {
			if (node->type != DOM_ELEMENT && node->type != DOM_TEXT)
				continue;
			status = slot_append_node(window, vm_object_of(array_value), node, flatten, elements);
			if (status != 0)
				return vm_pin_return(slot->node.document->heap, mark, status);
		}
		return vm_pin_return(slot->node.document->heap, mark, 0);
	}
	for (; node != NULL; node = dom_slot_next_assigned(slot, node)) {
		status = slot_append_node(window, vm_object_of(array_value), node, flatten, elements);
		if (status != 0)
			return vm_pin_return(slot->node.document->heap, mark, status);
	}
	return vm_pin_return(slot->node.document->heap, mark, 0);
}

/* Appends one node of a slot (a slot of a shadow tree in its place when flattened) to an array. */
static int
slot_append_node(
	struct bind_window *window,
	struct vm_object *array,
	struct dom_node *node,
	int flatten,
	int elements)
{
	if (flatten && dom_element_is(node, DOM_NS_HTML, DOM_TAG_SLOT) && dom_shadow_of(dom_tree_root(node)) != NULL)
		return slot_append(window, array, (struct dom_element *)node, flatten, elements);
	if (elements && node->type != DOM_ELEMENT)
		return 0;
	return bind_array_push_node(window, array, node);
}

/*
 * The native ariaElements() of the prelude: an element and the number of an
 * ARIA reflection.  Gives the elements its attribute names, or those a script
 * set that may be seen: an element or null for aria-activedescendant, an
 * array or null (no attribute) for the others.
 * https://html.spec.whatwg.org/multipage/common-dom-interfaces.html#reflecting-content-attributes-in-idl-attributes:element
 */
int
bind_aria_elements(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct dom_aria_reference *reference;
	const struct vm_string *value;
	struct bind_window *window;
	struct dom_element *element;
	struct dom_element *found;
	struct dom_node *node;
	struct dom_node *root;
	struct vm_object *array;
	struct vm_cell *array_root;
	uint32_t kind;
	size_t start;
	size_t end;
	size_t index;
	uint16_t unit;
	int status;

	UNUSED_PARAMETER(this_value);
	node = bind_node_of(js_argument(args, count, 0));
	kind = vm_value_is_int32(js_argument(args, count, 1)) ? (uint32_t)vm_value_as_int32(js_argument(args, count, 1)) : DOM_ARIA_REFERENCE_COUNT;
	if (node == NULL || node->type != DOM_ELEMENT || kind >= DOM_ARIA_REFERENCE_COUNT)
		return bind_throw_illegal(realm);
	element = (struct dom_element *)node;
	window = bind_window_of(realm);
	reference = dom_aria_reference_of(element, kind);
	value = dom_attribute_ascii(element, dom_aria_attribute(kind));
	root = dom_tree_root(node);

	/* The one element of aria-activedescendant. */
	if (kind == 0U) {
		found = NULL;
		if (reference != NULL) {
			if (reference->count != 0 && dom_aria_visible(element, reference->elements[0]))
				found = reference->elements[0];
		} else if (value != NULL) {
			found = dom_tree_element_by_id(root, value, 0, value->length);
		}
		return bind_wrap_or_null(window, found != NULL ? &found->node : NULL, result);
	}
	if (reference == NULL && value == NULL) {
		*result = VM_VALUE_NULL;
		return 0;
	}

	/* The array, held while the elements' objects are made. */
	status = bind_array_create(realm, &array);
	if (status != 0)
		return status;
	array_root = &array->cell;
	status = vm_heap_add_root(realm->heap, &array_root);
	if (status != 0)
		return status;
	if (reference != NULL) {
		/* Those set, in their order. */
		for (index = 0; status == 0 && index < reference->count; index++) {
			if (dom_aria_visible(element, reference->elements[index]))
				status = bind_array_push_node(window, (struct vm_object *)array_root, &reference->elements[index]->node);
		}
	} else {
		/* Those the attribute's IDs, separated by ASCII white space, name in the element's tree. */
		for (start = 0; status == 0 && start < value->length; start = end + 1U) {
			for (end = start; end < value->length; end++) {
				unit = vm_string_at(value, end);
				if (unit == ' ' || unit == '\t' || unit == '\n' || unit == '\f' || unit == '\r')
					break;
			}
			found = dom_tree_element_by_id(root, value, start, end);
			if (found != NULL)
				status = bind_array_push_node(window, (struct vm_object *)array_root, &found->node);
		}
	}
	if (status == 0)
		*result = vm_value_cell(array_root);
	vm_heap_remove_root(realm->heap, &array_root);
	return status;
}

/*
 * The native ariaSetElements() of the prelude: an element, the number of an
 * ARIA reflection, whether elements are set (dropped when not), and the
 * elements.
 */
int
bind_aria_set_elements(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element **elements;
	struct dom_node *node;
	struct dom_node *given;
	uint32_t kind;
	unsigned total;
	unsigned index;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	node = bind_node_of(js_argument(args, count, 0));
	kind = vm_value_is_int32(js_argument(args, count, 1)) ? (uint32_t)vm_value_as_int32(js_argument(args, count, 1)) : DOM_ARIA_REFERENCE_COUNT;
	if (node == NULL || node->type != DOM_ELEMENT || kind >= DOM_ARIA_REFERENCE_COUNT)
		return bind_throw_illegal(realm);
	if (!vm_to_boolean(js_argument(args, count, 2))) {
		dom_aria_reference_drop((struct dom_element *)node, kind);
		return 0;
	}

	total = count > 3U ? count - 3U : 0U;
	elements = NULL;
	if (total != 0) {
		elements = malloc(total * sizeof(*elements));
		if (elements == NULL)
			return ENOMEM;
	}
	for (index = 0; index < total; index++) {
		given = bind_node_of(args[index + 3U]);
		if (given == NULL || given->type != DOM_ELEMENT) {
			free(elements);
			return bind_throw_illegal(realm);
		}
		elements[index] = (struct dom_element *)given;
	}
	status = dom_aria_reference_set((struct dom_element *)node, kind, elements, total);
	free(elements);
	return status;
}
