/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The natives the prelude's custom-elements.js keeps the custom element
 * registry of a node with: the DOM holds which registry each node has
 * (dom/registry.c), and the registries themselves, with their definitions,
 * are the prelude's.
 */

#include "bind/internal.h"
#include "js/builtin.h"

static int registry_custom_registry(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int registry_set_custom_registry(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int registry_window_registry(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int registry_has_shadow(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int registry_scoped_registry(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int registry_initialize(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int registry_initialize_tree(struct dom_node *root, vm_value registry, struct wb_vector *found);
static int registry_import_node(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* The natives, put on the prelude's object of natives.  The table is constant for the life of the program. */
static const struct {
	const char *name;
	unsigned length;
	vm_native native;
} registry_natives[] = {
	{ "customRegistry", 1, registry_custom_registry },
	{ "setCustomRegistry", 2, registry_set_custom_registry },
	{ "windowRegistry", 1, registry_window_registry },
	{ "hasShadow", 1, registry_has_shadow },
	{ "scopedRegistry", 0, registry_scoped_registry },
	{ "registryInitialize", 2, registry_initialize },
	{ "importNode", 4, registry_import_node }
};

/*
 * Puts the natives of the custom element registries on the prelude's object
 * of natives.
 */
int
bind_custom_registry_install(
	struct vm_realm *realm,
	struct vm_object *natives)
{
	struct vm_function *function;
	size_t index;
	vm_value natives_value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	natives_value = vm_value_cell(natives);
	vm_pin_argument(realm->heap, &natives_value);

	/* Makes each native, as a method of the object. */
	for (index = 0; index < sizeof(registry_natives) / sizeof(registry_natives[0]); index++) {
		status = js_builtin_function(realm, registry_natives[index].name, registry_natives[index].length, registry_natives[index].native, NULL, &function);
		if (status == 0)
			status = js_builtin_value(realm, vm_object_of(natives_value), registry_natives[index].name, vm_value_cell(function), JS_BUILTIN_METHOD);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* Succeeded: installed. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* customRegistry(node): the registry of a document, an element or a shadow root, or null. */
static int
registry_custom_registry(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct vm_object *registry;

	UNUSED_PARAMETER(this_value);

	/* The node whose registry is asked for. */
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL)
		return vm_throw_type_error(realm, "Illegal invocation");

	/* Reports the null registry as null. */
	registry = dom_registry_of(node);
	if (registry == NULL) {
		*result = VM_VALUE_NULL;
		return 0;
	}

	/* Succeeded: the registry. */
	*result = vm_value_cell(registry);
	return 0;
}

/* setCustomRegistry(node, registry): gives an element or a shadow root a registry of its own, or the null registry (null). */
static int
registry_set_custom_registry(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct vm_object *registry;
	vm_value given;
	int is_object;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* Only a node takes a registry. */
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL)
		return 0;

	/* Null stands for the null registry, and anything but an object leaves the node as it is. */
	given = js_argument(args, count, 1);
	registry = NULL;
	is_object = vm_value_is_object(given);
	if (is_object)
		registry = vm_object_of(given);
	else if (given != VM_VALUE_NULL)
		return 0;

	/* Keeps the registry with the node. */
	dom_registry_set(node, registry, 0);

	/* Succeeded: the node has the registry. */
	return 0;
}

/* windowRegistry(registry): the window's global registry, which its document and the nodes without one of their own have. */
static int
registry_window_registry(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_document *document;
	vm_value given;
	int is_object;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The window of the prelude that asks, and the registry it made. */
	window = bind_window_of(realm);
	if (window == NULL || window->document == NULL)
		return 0;
	given = js_argument(args, count, 0);
	is_object = vm_value_is_object(given);
	if (!is_object)
		return 0;

	/* Keeps it with the document, which hands it to the nodes without a registry of their own. */
	document = window->document;
	document->registry = vm_object_of(given);
	document->registry_global = 1;
	dom_node_barrier(&document->node, document->registry);

	/* Succeeded: the window's registry is known to its document. */
	return 0;
}

/* hasShadow(element): whether the element has a shadow root, a closed one too. */
static int
registry_has_shadow(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_element *element;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_FALSE;

	/* Only an element has a shadow root. */
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_ELEMENT)
		return 0;

	/* Reports whether it has one. */
	element = (struct dom_element *)node;
	if (element->shadow_root != NULL)
		*result = VM_VALUE_TRUE;

	/* Succeeded: the answer is in the result. */
	return 0;
}

/* scopedRegistry(): whether scripts are shown the members of scoped registries (dom_registry_wanted). */
static int
registry_scoped_registry(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int wanted;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Reports what the environment asks for. */
	wanted = dom_registry_wanted();
	*result = VM_VALUE_FALSE;
	if (wanted)
		*result = VM_VALUE_TRUE;

	/* Succeeded: the answer is in the result. */
	return 0;
}

/*
 * registryInitialize(root, registry): CustomElementRegistry's initialize.
 * A document or a shadow root with the null registry, and the elements of
 * root's tree with it (not those of shadow trees), are given registry; returns
 * the elements of the tree that have it and that a definition may concern, in
 * tree order, in a new array.
 */
static int
registry_initialize(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_node *root;
	struct dom_node **items;
	struct vm_object *made;
	struct wb_vector found;
	vm_value given;
	vm_value array;
	size_t index;
	size_t mark;
	int is_object;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The node whose tree it is, and the registry. */
	root = bind_node_of(js_argument(args, count, 0));
	if (root == NULL)
		return vm_throw_type_error(realm, "Failed to execute 'initialize' on 'CustomElementRegistry': parameter 1 is not of type 'Node'.");
	given = js_argument(args, count, 1);
	is_object = vm_value_is_object(given);
	if (!is_object)
		return vm_throw_type_error(realm, "Illegal invocation");

	/* Everything is given the registry before anything is made, so the registry stays where it is read. */
	wb_vector_init(&found, sizeof(struct dom_node *));
	status = registry_initialize_tree(root, given, &found);

	/* Makes the array of the elements found. */
	mark = vm_pin_enter(realm->heap);
	array = VM_VALUE_UNDEFINED;
	vm_pin_local(realm->heap, &array);
	window = bind_window_of(realm);
	if (status == 0)
		status = bind_array_create(realm, &made);
	if (status == 0) {
		array = vm_value_cell(made);
		*result = array;
	}

	/* Their objects (the nodes themselves are held by the tree, which no script touches meanwhile). */
	items = found.items;
	for (index = 0; status == 0 && index < found.count; index++)
		status = bind_array_push_node(window, vm_object_of(array), items[index]);
	wb_vector_release(&found);

	/* Succeeded or failed: the status tells. */
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * Gives root and its elements with the null registry registry, and collects
 * into found the elements that have it and that a definition may concern.
 */
static int
registry_initialize_tree(
	struct dom_node *root,
	vm_value registry,
	struct wb_vector *found)
{
	struct dom_shadow_root *shadow;
	struct dom_node *node;
	struct vm_object *own;
	int concerns;
	int same;
	int status;

	/* A document or a shadow root with the null registry takes it. */
	shadow = dom_shadow_of(root);
	if (root->type == DOM_DOCUMENT || shadow != NULL) {
		own = dom_registry_of(root);
		if (own == NULL)
			dom_registry_set(root, vm_object_of(registry), 0);
	}

	/* The elements, root among them, in tree order. */
	node = root->type == DOM_ELEMENT ? root : root->first_child;
	while (node != NULL) {
		if (node->type == DOM_ELEMENT) {
			own = dom_registry_of(node);
			if (own == NULL) {
				dom_registry_set(node, vm_object_of(registry), 0);
				own = dom_registry_of(node);
			}

			/* Collects one that has the registry, which the caller upgrades. */
			same = own != NULL && vm_same_object(vm_value_cell(own), registry);
			concerns = bind_custom_concerns((const struct dom_element *)node, NULL);
			if (same && concerns) {
				status = wb_vector_push(found, &node);
				if (status != 0)
					return status;
			}
		}

		/* The next node in tree order: a first child, else a next sibling of the node or of an ancestor below root. */
		if (node->first_child != NULL) {
			node = node->first_child;
			continue;
		}
		while (node != root && node->next == NULL)
			node = node->parent;
		if (node == root)
			break;
		node = node->next;
	}

	/* Succeeded: every element of the tree was looked at. */
	return 0;
}

/*
 * importNode(document, node, deep, registry): Document's importNode given an
 * options object, whose customElementRegistry is what the nodes with the null
 * registry get (the document's own when it is undefined).
 */
static int
registry_import_node(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *target;
	struct dom_document *document;
	struct clone_registry registry;
	vm_value given;
	int deep;
	int is_object;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The document the copy is for. */
	target = bind_node_of(js_argument(args, count, 0));
	if (target == NULL || target->type != DOM_DOCUMENT) {
		status = bind_throw_illegal(realm);
		return status;
	}
	document = (struct dom_document *)target;

	/* The registry passed, or the document's own. */
	given = js_argument(args, count, 3);
	registry.fallback = VM_VALUE_NULL;
	registry.given = 1;
	is_object = vm_value_is_object(given);
	if (is_object)
		registry.fallback = given;
	else if (document->registry != NULL)
		registry.fallback = vm_value_cell(document->registry);

	/* Copies the node, descendants too when asked. */
	deep = vm_to_boolean(js_argument(args, count, 2));
	status = bind_document_import(realm, document, js_argument(args, count, 1), deep, &registry, result);
	if (status != 0)
		return status;

	/* Succeeded: the copy is in result. */
	return 0;
}
