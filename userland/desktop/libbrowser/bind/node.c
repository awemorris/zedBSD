/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Nodes for scripts: the one object each node gets (its wrapper), the
 * Node interface (the tree's links, textContent, and inserting, removing
 * and cloning nodes), and the helpers the other node interfaces share.
 *
 * Lists of nodes (childNodes, children, getElementsByTagName) are the DOM's
 * live collections (collection.c).
 */

#include "bind/internal.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

static int node_type_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int node_document_location(struct vm_heap *heap, struct vm_object *wrapper, struct vm_object *prototype);
static int node_name_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int node_value_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int node_value_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int node_text_content_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int node_text_content_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int node_script_text_content_set(struct vm_realm *realm, struct dom_node *node, vm_value value);
static int node_replace_children_text(struct vm_realm *realm, struct dom_node *node, const struct wb_units *units);
static int node_parent_node(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int node_parent_element(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int node_first_child(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int node_last_child(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int node_previous_sibling(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int node_next_sibling(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int node_owner_document(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int node_is_connected(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int node_append_child(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int node_insert_before(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int node_remove_child(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int node_replace_child(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int node_has_child_nodes(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int node_normalize(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int node_contains(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int node_compare_position(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int node_before(const struct dom_node *first, const struct dom_node *second);
static struct dom_node *node_position_place(struct dom_node *node, const struct dom_attr **attribute);
static int node_same_tree(const struct dom_node *first, const struct dom_node *second);
static int node_attribute_position(const struct dom_attr *other, const struct dom_attr *attribute);
static int node_clone(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int node_keep_document_interface(struct bind_window *window, struct dom_document *source, struct dom_document *copy);
static int node_link(struct vm_realm *realm, vm_value this_value, struct dom_node *linked, vm_value *result);
static int node_attr_value_set(struct vm_realm *realm, struct dom_node *node, const char *prefix, vm_value value);
static int node_details_inserted(struct dom_node *node);
static int node_notify_style_parent(struct dom_node *parent, int prior_removed);

/*
 * The attributes of Node.  The table is constant for the life of the
 * program.
 */
static const struct bind_attribute node_attributes[] = {
	{ "nodeType", node_type_get, NULL },
	{ "nodeName", node_name_get, NULL },
	{ "nodeValue", node_value_get, node_value_set },
	{ "textContent", node_text_content_get, node_text_content_set },
	{ "parentNode", node_parent_node, NULL },
	{ "parentElement", node_parent_element, NULL },
	{ "firstChild", node_first_child, NULL },
	{ "lastChild", node_last_child, NULL },
	{ "previousSibling", node_previous_sibling, NULL },
	{ "nextSibling", node_next_sibling, NULL },
	{ "ownerDocument", node_owner_document, NULL },
	{ "isConnected", node_is_connected, NULL },
	{ "childNodes", bind_child_nodes, NULL },
	{ NULL, NULL, NULL }
};

/*
 * The operations of Node.  The table is constant for the life of the
 * program.
 */
static const struct bind_operation node_operations[] = {
	{ "appendChild", 1, node_append_child },
	{ "insertBefore", 2, node_insert_before },
	{ "removeChild", 1, node_remove_child },
	{ "replaceChild", 2, node_replace_child },
	{ "hasChildNodes", 0, node_has_child_nodes },
	{ "contains", 1, node_contains },
	{ "compareDocumentPosition", 1, node_compare_position },
	{ "cloneNode", 0, node_clone },
	{ "getRootNode", 0, bind_get_root_node },
	{ "normalize", 0, node_normalize },
	{ "isEqualNode", 1, bind_node_is_equal },
	{ "isSameNode", 1, bind_node_is_same },
	{ "lookupPrefix", 1, bind_node_lookup_prefix },
	{ "lookupNamespaceURI", 1, bind_node_lookup_namespace_uri },
	{ "isDefaultNamespace", 1, bind_node_is_default_namespace },
	{ NULL, 0, NULL }
};

/*
 * The constants of Node: the node types.  The table is constant for the
 * life of the program.
 */
static const struct bind_constant node_constants[] = {
	{ "ELEMENT_NODE", 1 },
	{ "ATTRIBUTE_NODE", 2 },
	{ "TEXT_NODE", 3 },
	{ "CDATA_SECTION_NODE", 4 },
	{ "ENTITY_REFERENCE_NODE", 5 },
	{ "ENTITY_NODE", 6 },
	{ "PROCESSING_INSTRUCTION_NODE", 7 },
	{ "COMMENT_NODE", 8 },
	{ "DOCUMENT_NODE", 9 },
	{ "DOCUMENT_TYPE_NODE", 10 },
	{ "DOCUMENT_FRAGMENT_NODE", 11 },
	{ "NOTATION_NODE", 12 },
	{ "DOCUMENT_POSITION_DISCONNECTED", 0x01 },
	{ "DOCUMENT_POSITION_PRECEDING", 0x02 },
	{ "DOCUMENT_POSITION_FOLLOWING", 0x04 },
	{ "DOCUMENT_POSITION_CONTAINS", 0x08 },
	{ "DOCUMENT_POSITION_CONTAINED_BY", 0x10 },
	{ "DOCUMENT_POSITION_IMPLEMENTATION_SPECIFIC", 0x20 },
	{ NULL, 0 }
};

/*
 * The Node interface.
 */
const struct bind_interface bind_node_interface = {
	"Node", BIND_EVENT_TARGET, 0, NULL, node_attributes, node_operations, node_constants
};

/*
 * Reports the window whose realm makes a document's new objects: the document's own view, for a template's
 * contents that of the document they are for, and for a document a factory made (DOMImplementation, DOMParser)
 * the window whose prototypes it keeps (NULL: none of them, or that window is gone).
 */
struct bind_window *
bind_document_window(
	struct dom_document *document)
{
	struct vm_object *global;
	struct vm_realm *realm;
	vm_value entry;
	size_t mark;
	int status;

	/* A document with a view makes its objects in its own realm. */
	if (document->view != NULL)
		return document->view;

	/* A template's contents have none, and use the view of the document they are for. */
	if (document->template_view != NULL)
		return document->template_view;

	/* A factory's document has none either; its snapshot keeps, past the prototypes, the anchor of their window. */
	if (document->binding_prototypes == NULL)
		return NULL;

	/* Pins the slot that receives the window anchor across the lookup. */
	mark = vm_pin_enter(document->heap);
	vm_pin_local(document->heap, &entry);
	status = vm_object_get(document->heap, document->binding_prototypes, vm_value_int32(BIND_INTERFACES), &entry);
	if (status != 0 || !vm_value_is_object(entry)) {
		vm_pin_leave(document->heap, mark);
		return NULL;
	}
	global = vm_object_of(entry);
	if (!vm_value_is_cell(global->internal)) {
		vm_pin_leave(document->heap, mark);
		return NULL;
	}
	realm = (struct vm_realm *)vm_value_as_cell(global->internal);
	vm_pin_leave(document->heap, mark);

	/* Succeeded: the window of the anchor's realm (NULL once it released its host). */
	return bind_window_of(realm);
}

/*
 * Finds the prototype of an interface for the objects a document's nodes make:
 * the document's own snapshot when it has one, else its window's.
 */
int
bind_interface_prototype(
	struct bind_window *window,
	struct dom_document *document,
	int index,
	struct vm_object **prototype)
{
	struct bind_window *owner;
	vm_value snapshot;
	size_t mark;
	int status;

	/* A borrowed method still creates objects in the Document's owning realm; a template's contents, in that of the document they are for. */
	owner = bind_document_window(document);
	if (owner != NULL)
		window = owner;

	/* An interface of the surface table is numbered past the binding's: the document's owning window shares its surface table; only a detached factory snapshot falls back to the nearest binding ancestor. */
	if (index >= BIND_INTERFACES) {
		if (owner != NULL || (document->binding_prototypes == NULL && window != NULL)) {
			status = bind_surface_prototype(owner != NULL ? owner : window, (uint32_t)(index - BIND_INTERFACES), prototype);
			if (status != 0)
				return status;

			/* Succeeded: the surface interface's prototype is found. */
			return 0;
		}
		if (document->binding_prototypes != NULL) {
			status = bind_surface_bind_ancestor((uint32_t)(index - BIND_INTERFACES), &index);
			if (status != 0)
				return status;
		} else {
			return EINVAL;
		}
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(document->heap);
	vm_pin_local(document->heap, &snapshot);

	/* XML factory nodes use a traced snapshot even through another realm's method. */
	if (document->binding_prototypes != NULL) {
		status = vm_object_get(document->heap, document->binding_prototypes, vm_value_int32(index), &snapshot);
		if (status != 0)
			return vm_pin_return(document->heap, mark, status);

		/* Only the private snapshot's object entries can supply a native prototype. */
		if (snapshot == VM_VALUE_UNDEFINED)
			return vm_pin_return(document->heap, mark, EINVAL);

		/* The retained owning snapshot supplies this exact native interface prototype. */
		*prototype = vm_object_of(snapshot);
		return vm_pin_return(document->heap, mark, 0);
	}

	/* Ordinary parser nodes still require their existing live binding owner. */
	if (window == NULL)
		return vm_pin_return(document->heap, mark, EINVAL);

	/* Ordinary owning Windows expose the same interface table identities. */
	*prototype = window->prototypes[index];

	/* Succeeded: the prototype is found. */
	return vm_pin_return(document->heap, mark, 0);
}

/*
 * Reports the script's object for a node, making it the first time.
 */
int
bind_wrap(
	struct bind_window *window,
	struct dom_node *node,
	vm_value *value)
{
	vm_value wrapper;
	vm_value prototype;
	struct vm_heap *heap;
	struct vm_cell *node_root;
	int status;
	struct vm_object *made;
	size_t mark;
	int index;

	/* A node keeps its object once it has one. */
#if VM_HEAP_NEW
	if (node->native_object != VM_VALUE_EMPTY) {
		*value = vm_value_newest(node->native_object);
		return 0;
	}
#else
	if (node->wrapper != NULL) {
		*value = vm_value_cell(node->wrapper);
		return 0;
	}
#endif

	/* Callee ownership retains the actual node, target and Document through wrapper allocation. */
	heap = node->document->heap;
	node_root = &node->cell;
	status = vm_heap_add_root(heap, &node_root);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &prototype);
	vm_pin_local(heap, &wrapper);

	/* The object, with the prototype of the node's most specific interface. */
	index = bind_node_interface_index(node);
	status = bind_interface_prototype(window, node->document, index, &made);
	if (status != 0) {
		vm_heap_remove_root(heap, &node_root);
		return vm_pin_return(heap, mark, status);
	}
	prototype = vm_value_cell(made);

	/* Allocates in the shared owning heap without a raw Window lifetime dependency, among the old cells (the node keeps it for its own life). */
	vm_heap_pretenure_begin(heap);
	wrapper = vm_value_cell(vm_object_create(heap, vm_object_of(prototype)));
	vm_heap_pretenure_end(heap);
	if (wrapper == VM_VALUE_EMPTY) {
		vm_heap_remove_root(heap, &node_root);
		return vm_pin_return(heap, mark, ENOMEM);
	}

	/* It stands for the node, and the node keeps it. */
	vm_object_of(wrapper)->kind = VM_KIND_PLATFORM;
#if !VM_HEAP_NEW
	vm_object_of(wrapper)->internal = vm_value_cell(node);
#endif
	if (index == BIND_HTML_FORM_ELEMENT)
		vm_object_of(wrapper)->native_operations = &bind_form_native;
	if (index == BIND_HTML_SELECT_ELEMENT)
		vm_object_of(wrapper)->native_operations = &bind_select_native;

	/* A document's location is its own, which its names never hide. */
	if (index == BIND_HTML_DOCUMENT || index == BIND_XML_DOCUMENT) {
		status = node_document_location(heap, vm_object_of(wrapper), vm_object_of(prototype));
		if (status != 0) {
			vm_heap_remove_root(heap, &node_root);
			return vm_pin_return(heap, mark, status);
		}
	}

	/* An HTML document shows its names as properties, once an element with one has been in its tree (a page without any keeps its properties as plain ones). */
	if (index == BIND_HTML_DOCUMENT) {
		((struct dom_document *)node)->named_operations = &bind_document_named_native;
		if (((struct dom_document *)node)->named_seen)
			vm_object_now(vm_object_of(wrapper))->native_operations = &bind_document_named_native;
	}

#if VM_HEAP_NEW
	/* Ties the DOM node body to the newest wrapper object so each retains the other. */
	vm_native_tie(heap, (struct vm_native *)(void *)node, &vm_object_of(wrapper)->cell);
	node->wrapper = vm_object_of(wrapper);
	dom_node_barrier(node, node->wrapper);

	/* Succeeded: the value is the node's newest wrapper object. */
	*value = vm_value_newest(node->native_object);
#else
	node->wrapper = vm_object_of(wrapper);
	dom_node_barrier(node, vm_object_of(wrapper));

	/* Succeeded: the value is the node's object. */
	*value = wrapper;
#endif
	vm_heap_remove_root(heap, &node_root);
	return vm_pin_return(heap, mark, 0);
}

/*
 * Gives a document's new object its location as its own property, which
 * cannot be redefined or deleted ([LegacyUnforgeable]): the accessor its
 * prototype chain has.  Reports 0 (nothing when the chain has none), or
 * an errno value.
 */
static int
node_document_location(
	struct vm_heap *heap,
	struct vm_object *wrapper,
	struct vm_object *prototype)
{
	struct vm_property property;
	struct vm_cell *wrapper_root;
	vm_value key;
	int found;
	vm_value wrapper_value;
	size_t mark;
	int status;

	/* The object stays alive while its property is added. */
	wrapper_root = &vm_object_now(wrapper)->cell;
	status = vm_heap_add_root(heap, &wrapper_root);
	if (status != 0)
		return status;
	key = vm_key_from_ascii(heap, "location");
	if (key == VM_VALUE_EMPTY) {
		vm_heap_remove_root(heap, &wrapper_root);
		return ENOMEM;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(heap);
	wrapper_value = vm_value_cell(wrapper);
	vm_pin_argument(heap, &wrapper_value);

	/* The prototype's accessor, as the object's own one that stays. */
	status = 0;
	found = vm_object_find(heap, prototype, key, &property);
	if (found < 0)
		status = EINVAL;
	else if (found > 0 && (property.attributes & VM_PROPERTY_ACCESSOR) != 0)
		status = vm_object_define(heap, vm_object_of(wrapper_value), key, *property.value, VM_PROPERTY_ACCESSOR | VM_PROPERTY_ENUMERABLE);
	vm_heap_remove_root(heap, &wrapper_root);

	/* Gives the slots back. */
	vm_pin_leave(heap, mark);

	return status;
}

/*
 * Reports the script's object for a node, or null for no node.
 */
int
bind_wrap_or_null(
	struct bind_window *window,
	struct dom_node *node,
	vm_value *value)
{
	int error;

	/* No node is null. */
	if (node == NULL) {
		*value = VM_VALUE_NULL;
		return 0;
	}

	/* A node is its object. */
	error = bind_wrap(window, node, value);
	if (error != 0)
		return error;

	/* Succeeded: the value is the node's object. */
	return 0;
}

/*
 * Reports the node a value stands for, or NULL when it is not a node's
 * object.
 */
struct dom_node *
bind_node_of(
	vm_value value)
{
#if VM_HEAP_NEW
	struct vm_native *native;

	/* Follows any replaced wrapper and verifies that its body inherits from dom_node_class. */
	native = vm_native_of(value, &dom_node_class);
	if (native == NULL)
		return NULL;

	/* Succeeded: returns the DOM node behind the wrapper. */
	return (struct dom_node *)(void *)native;
#else
	struct vm_object *object;
	struct vm_cell *cell;
	int is_object;
	int is_cell;
	int is_node;

	/* Only an object can stand for a node. */
	is_object = vm_value_is_object(value);
	if (!is_object)
		return NULL;

	/* A platform object whose cell is a node. */
	object = vm_object_of(value);
	if (object->kind != VM_KIND_PLATFORM)
		return NULL;
	is_cell = vm_value_is_cell(object->internal);
	if (!is_cell)
		return NULL;
	cell = vm_value_as_cell(object->internal);
	is_node = dom_is_node(cell);
	if (!is_node)
		return NULL;

	/* The node. */
	return (struct dom_node *)cell;
#endif
}

/*
 * Finds the node a method's this value stands for, throwing a TypeError
 * when it stands for none.
 */
int
bind_this_node(
	struct vm_realm *realm,
	vm_value this_value,
	struct dom_node **node)
{
	int status;

	/* The node, or the error of a method on the wrong object. */
	*node = bind_node_of(this_value);
	if (*node == NULL) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the node is found. */
	return 0;
}

/*
 * Finds the node an argument stands for, throwing a TypeError when it
 * stands for none.
 */
int
bind_argument_node(
	struct vm_realm *realm,
	vm_value value,
	struct dom_node **node)
{
	int status;

	/* The node, or the error of an argument of the wrong type. */
	*node = bind_node_of(value);
	if (*node == NULL) {
		status = vm_throw_type_error(realm, "The argument is not of type 'Node'.");
		return status;
	}

	/* Succeeded: the node is found. */
	return 0;
}

/*
 * Appends the text of a node's descendant text nodes, in tree order (an
 * element's or a fragment's textContent).
 */
int
bind_text_content(
	const struct dom_node *node,
	struct wb_units *units)
{
	const struct dom_node *walk;
	const struct dom_character_data *text;
	int error;

	/* Walks the descendants in tree order. */
	for (walk = bind_following(node, node); walk != NULL; walk = bind_following(walk, node)) {
		if (walk->type != DOM_TEXT && walk->type != DOM_CDATA_SECTION)
			continue;
		text = (const struct dom_character_data *)walk;
		error = wb_units_append(units, text->data.data, text->data.length);
		if (error != 0)
			return error;
	}

	/* Succeeded: the text is appended. */
	return 0;
}

/*
 * Appends the data of a node's own text children, in tree order (the text of
 * a script element).  Descendants below the children, comments and elements
 * add nothing.
 */
int
bind_child_text_content(
	const struct dom_node *node,
	struct wb_units *units)
{
	const struct dom_node *child;
	const struct dom_character_data *text;
	int error;

	/* Walks the children only. */
	for (child = node->first_child; child != NULL; child = child->next) {
		if (child->type != DOM_TEXT && child->type != DOM_CDATA_SECTION)
			continue;
		text = (const struct dom_character_data *)child;
		error = wb_units_append(units, text->data.data, text->data.length);
		if (error != 0)
			return error;
	}

	/* Succeeded: the text is appended. */
	return 0;
}

/*
 * Takes a node out of its parent and records the removal, with the siblings
 * it had (nothing happens when it has no parent).
 */
int
bind_remove_node(
	struct bind_window *window,
	struct dom_node *node)
{
	struct dom_node *parent;
	struct dom_node *previous;
	struct dom_node *next;
	int status;

	/* A node without a parent has nothing to leave. */
	parent = node->parent;
	if (parent == NULL)
		return 0;

	/* The siblings are taken before the node goes; the record keeps the place it left. */
	previous = node->previous;
	next = node->next;
	dom_remove(node);
	status = bind_environment_children_mutation(window, parent, NULL, 0, &node, 1, previous, next);
	if (status != 0)
		return status;

	/* Updates a connected parent <style> element after its child has been unlinked. */
	status = bind_notify_style_parent(parent);
	if (status != 0)
		return status;

	/* Succeeded: the node is out and its removal recorded. */
	return 0;
}

/*
 * Notifies the host once when a connected HTML or SVG <style> element's children
 * or text content have finished changing.
 */
int
bind_notify_style_parent(
	struct dom_node *parent)
{
	int status;

	/* Dispatches a single style-block update without a separate removal notification. */
	status = node_notify_style_parent(parent, 0);
	if (status != 0)
		return status;

	/* Succeeded: the style element's block was updated. */
	return 0;
}

/*
 * Puts a node without a parent into parent before
 * reference (at the end when reference is NULL); a fragment's children go
 * in, adopted as they leave it, and the fragment, left empty, has its own
 * record.  The nodes put in
 * are kept in inserted, which the caller releases; no record of parent is
 * made, nor does the host hear of the nodes (bind_insert_finish does).
 */
int
bind_insert_nodes(
	struct bind_window *window,
	struct dom_node *parent,
	struct dom_node *node,
	struct dom_node *reference,
	struct bind_node_snapshot *inserted)
{
	struct dom_document *origin;
	size_t index;
	int status;

	/* Any other node than a fragment goes in as it is. */
	if (node->type != DOM_DOCUMENT_FRAGMENT) {
		status = bind_node_snapshot_capture(node, 0, inserted);
		if (status != 0)
			return status;
		dom_insert_before(parent, node, reference);

		/* Succeeded: the node is in (an open details of it may have closed). */
		return node_details_inserted(node);
	}

	/* A fragment's children are held while they leave it. */
	status = bind_node_snapshot_capture(node, 1, inserted);
	if (status != 0)
		return status;
	for (index = 0; index < inserted->count; index++)
		dom_remove(inserted->nodes[index]);

	/* The fragment's emptying is one record of its own. */
	if (inserted->count != 0) {
		status = bind_environment_children_mutation(window, node, NULL, 0, inserted->nodes, inserted->count, NULL, NULL);
		if (status != 0)
			return status;
	}

	/* Each child, now out of the fragment, joins the parent's document. */
	origin = node->document;
	for (index = 0; index < inserted->count; index++) {
		status = dom_adopt(parent->document, inserted->nodes[index]);
		if (status == 0)
			status = bind_mutation_adopted(origin, inserted->nodes[index]);
		if (status != 0)
			return status;
	}

	/* The children move, in order. */
	for (index = 0; index < inserted->count; index++)
		dom_insert_before(parent, inserted->nodes[index], reference);

	/* The details elements they hold, once all are in. */
	for (index = 0; index < inserted->count; index++) {
		status = node_details_inserted(inserted->nodes[index]);
		if (status != 0)
			return status;
	}

	/* Succeeded: every child is in. */
	return 0;
}

/*
 * Runs the insertion steps of the HTML details elements in a subtree that
 * went in, before its record: an open one closes when another of its name
 * group is open already.
 */
static int
node_details_inserted(
	struct dom_node *node)
{
	struct dom_node *walk;
	int status;

	/* Skips subtrees that contain no details elements. */
	if ((node->flags & DOM_NODE_HAS_DETAILS) == 0U)
		return 0;

	/* Each details, in tree order. */
	for (walk = node; walk != NULL; walk = bind_following(walk, node)) {
		if (!dom_element_is(walk, DOM_NS_HTML, DOM_TAG_DETAILS))
			continue;
		status = dom_details_exclusive((struct dom_element *)walk, 0);
		if (status != 0)
			return status;
	}

	/* Succeeded: at most one of each group is open. */
	return 0;
}

/* Executes an unstarted inline script in an owned child document when text is inserted into it. */
static int
node_notify_owned_script(
	struct dom_node *node)
{
	struct dom_document *document;
	struct bind_window *view;

	if (node == NULL || node->parent == NULL || node->document == NULL)
		return 0;
	if (!dom_element_is(node->parent, DOM_NS_HTML, DOM_TAG_SCRIPT))
		return 0;
	document = node->document;
	view = document->view;
	if (view == NULL || view->detached || !view->owned || !dom_is_connected(node->parent))
		return 0;

	/* A script waiting for its parser's turn is the parser's to run. */
	if ((node->parent->flags & DOM_NODE_PARSER_CREATED) != 0)
		return 0;
	return bind_run_inline_script_at(view, (struct dom_element *)node->parent, 1U, 1U);
}

/*
 * Tells the host of the nodes that bind_insert_nodes put in, once their
 * record is made.
 */
int
bind_insert_finish(
	struct bind_window *window,
	const struct bind_node_snapshot *inserted)
{
	size_t index;
	int status;

	/* Each node, in order. */
	if (window->host.node_inserted != NULL) {
		for (index = 0; index < inserted->count; index++) {
			status = window->host.node_inserted(window->host.context, inserted->nodes[index]);
			if (status != 0)
				return status;
		}
	}
	for (index = 0; index < inserted->count; index++) {
		status = node_notify_owned_script(inserted->nodes[index]);
		if (status != 0)
			return status;
	}

	/* Succeeded: the host has heard of every node. */
	return 0;
}

/*
 * Replaces all the children of parent with node (nothing when node is NULL)
 * as one change with one record.  The caller has checked that the node may
 * go in and has unloaded the frames of the children.
 */
int
bind_replace_all(
	struct vm_realm *realm,
	struct dom_node *parent,
	struct dom_node *node)
{
	struct bind_window *window;
	struct bind_node_snapshot added = {0};
	struct bind_node_snapshot removed = {0};
	int had_children;
	int prior_removed;
	int finish;
	int status;

	/* The window of the parent's own document hears of it. */
	window = bind_window_of(realm);
	if (parent->document->view != NULL)
		window = parent->document->view;

	/* The children that go are held only when someone watches, so that an unwatched change allocates nothing. */
	if (bind_mutation_watched(parent)) {
		status = bind_node_snapshot_capture(parent, 1, &removed);
		if (status != 0)
			return status;
	}

	/* Notes whether any children were present before all existing children are removed. */
	had_children = 0;
	if (parent->first_child != NULL)
		had_children = 1;

	/* The children go, repairing ranges, iterators and embedded views. */
	while (parent->first_child != NULL)
		dom_remove(parent->first_child);

	/* The node, adopted after the others are gone, takes their place. */
	status = 0;
	if (node != NULL) {
		status = bind_adopt_with_removal(realm, parent, node);
		if (status != 0)
			goto cleanup;
		status = bind_insert_nodes(window, parent, node, NULL, &added);
		if (status != 0)
			goto cleanup;
	}

	/* The host hears of the new nodes (and runs inserted scripts) before the parent's record, as replace all does. */
	finish = bind_insert_finish(window, &added);

	/* Notes when existing children were cleared before inserting replacements so load counts match removal plus insertion. */
	prior_removed = 0;
	if (had_children && added.count != 0)
		prior_removed = 1;

	/* Updates a connected parent <style> element once for the whole replacement. */
	if (finish == 0 && (had_children || added.count != 0))
		finish = node_notify_style_parent(parent, prior_removed);

	/* One record for the whole change; an empty parent made empty has none.  The record is made even when the host failed. */
	if (added.count != 0 || removed.count != 0) {
		status = bind_environment_children_mutation(window, parent, added.nodes, added.count, removed.nodes, removed.count, NULL, NULL);
		if (status != 0)
			goto cleanup;
	}

	/* The first error is the one returned. */
	status = finish;

cleanup:
	/* The nodes are held until the record owns them. */
	bind_node_snapshot_release(&added);
	bind_node_snapshot_release(&removed);
	if (status != 0)
		return status;

	/* Succeeded: the node replaced the children. */
	return 0;
}

/*
 * Replaces a child of parent with node as one change with one record.  The
 * caller has checked that the node may go in, has unloaded the frames of
 * both nodes, and has made sure the two differ.
 */
int
bind_replace_child(
	struct vm_realm *realm,
	struct dom_node *parent,
	struct dom_node *node,
	struct dom_node *child)
{
	struct bind_window *window;
	struct bind_node_snapshot added = {0};
	struct dom_node *reference;
	struct dom_node *previous;
	struct vm_cell *roots[2];
	struct vm_heap *heap;
	unsigned registered;
	unsigned index;
	int prior_removed;
	int status;

	/* The window of the parent's own document hears of it. */
	window = bind_window_of(realm);
	if (parent->document->view != NULL)
		window = parent->document->view;

	/* The node goes before the child's next sibling, or before the node's own next when it is that sibling. */
	reference = child->next;
	if (reference == node)
		reference = node->next;

	/* The node and the child outlive the tree edges they lose. */
	heap = parent->document->heap;
	roots[0] = &node->cell;
	roots[1] = &child->cell;
	registered = 0;
	status = 0;
	for (index = 0; index < 2U && status == 0; index++) {
		status = vm_heap_add_root(heap, &roots[index]);
		if (status == 0)
			registered++;
	}
	if (status != 0)
		goto cleanup;

	/* Moving the node leaves its old parent first, with its own record; the child's previous sibling is taken after that. */
	status = bind_adopt_with_removal(realm, parent, node);
	if (status != 0)
		goto cleanup;
	previous = child->previous;
	dom_remove(child);
	status = bind_insert_nodes(window, parent, node, reference, &added);
	if (status != 0)
		goto cleanup;

	/* One record holds what came in and what went. */
	status = bind_environment_children_mutation(window, parent, added.nodes, added.count, &child, 1, previous, reference);
	if (status != 0)
		goto cleanup;
	status = bind_insert_finish(window, &added);

	/* Notes when replacement children were inserted after removing child. */
	prior_removed = 0;
	if (added.count != 0)
		prior_removed = 1;

	/* Updates a connected parent <style> element for the child replacement. */
	if (status == 0)
		status = node_notify_style_parent(parent, prior_removed);

cleanup:
	/* The nodes are held until the record owns them. */
	bind_node_snapshot_release(&added);
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(heap, &roots[registered]);
	}
	if (status != 0)
		return status;

	/* Succeeded: the node stands where the child was. */
	return 0;
}

/*
 * Inserts a node into parent before reference (at the end when reference
 * is NULL), after the checks of the DOM's pre-insertion; a fragment
 * inserts its children.  Throws a DOM error when the insertion is not
 * allowed.
 */
int
bind_insert(
	struct vm_realm *realm,
	struct dom_node *parent,
	struct dom_node *node,
	struct dom_node *reference)
{
	struct bind_window *window;
	struct bind_node_snapshot inserted = {0};
	struct dom_node *previous;
	int status;

	/* Validate the whole operation before adoption, host resolution or fragment splicing. */
	status = bind_validate_insert(realm, parent, node, reference);
	if (status != 0)
		return status;

	/* A node that moves leaves its document: the frames in it are unloaded first, and what the listeners did is checked again. */
	if (node->parent != NULL) {
		status = bind_frames_unload(node, 1);
		if (status != 0)
			return status;
		status = bind_validate_insert(realm, parent, node, reference);
		if (status != 0)
			return status;
	}

	/* The actual parent Document's host observes even borrowed-method insertions. */
	window = bind_window_of(realm);
	if (parent->document->view != NULL)
		window = parent->document->view;

	/* Inserting a node before itself inserts it before its next sibling. */
	if (reference == node)
		reference = node->next;

	/* Checked adoption preserves original removal notifications and updates all current owners first; moving a node records its removal from the old parent. */
	status = bind_adopt_with_removal(realm, parent, node);
	if (status != 0)
		return status;

	/* The record names the siblings the node comes between, as they are once it is out of its old place. */
	previous = parent->last_child;
	if (reference != NULL)
		previous = reference->previous;

	/* Any other node than a fragment goes in at once; an open details in it may close. */
	if (node->type != DOM_DOCUMENT_FRAGMENT) {
		dom_insert_before(parent, node, reference);
		status = node_details_inserted(node);
		if (status != 0)
			return status;
		status = bind_environment_children_mutation(window, parent, &node, 1, NULL, 0, previous, reference);
		if (status != 0)
			return status;
		if (window->host.node_inserted != NULL) {
			status = window->host.node_inserted(window->host.context, node);
			if (status != 0)
				return status;
		}
		status = node_notify_owned_script(node);
		if (status != 0)
			return status;
		status = bind_notify_style_parent(parent);
		if (status != 0)
			return status;

		/* Succeeded: the node is in the parent. */
		return 0;
	}

	/* A fragment's children go in together, as one record, and the host hears of them after it; an empty fragment makes none. */
	status = bind_insert_nodes(window, parent, node, reference, &inserted);
	if (status == 0 && inserted.count != 0) {
		status = bind_environment_children_mutation(window, parent, inserted.nodes, inserted.count, NULL, 0, previous, reference);
		if (status == 0)
			status = bind_insert_finish(window, &inserted);
		if (status == 0)
			status = bind_notify_style_parent(parent);
	}
	bind_node_snapshot_release(&inserted);
	if (status != 0)
		return status;

	/* Succeeded: every child was moved. */
	return 0;
}

/*
 * Moves a node inside its tree before reference (NULL for the end), keeping
 * what it holds (moveBefore): no frame is unloaded, nothing is adopted, and the
 * host hears of no new node.  The observers get a removal and an insertion
 * record; the custom elements' observer gets one record of the move instead.
 */
int
bind_move(
	struct vm_realm *realm,
	struct dom_node *parent,
	struct dom_node *node,
	struct dom_node *reference)
{
	struct bind_window *window;
	struct dom_document *document;
	struct dom_node *old_parent;
	struct dom_node *old_previous;
	struct dom_node *old_next;
	int status;

	/* The whole move is checked before the tree changes. */
	status = bind_validate_move(realm, parent, node, reference);
	if (status != 0)
		return status;

	/* The actual parent Document's host observes even borrowed-method insertions. */
	window = bind_window_of(realm);
	if (parent->document->view != NULL)
		window = parent->document->view;

	/* The node has a parent: it shares the parent's root and is not the parent's ancestor. */
	document = parent->document;
	old_parent = node->parent;
	old_previous = node->previous;
	old_next = node->next;

	/* The mark stays until both records are made, so the custom elements' observer passes over them. */
	document->moving = 1;
	dom_move_before(parent, node, reference);
	status = bind_environment_children_mutation(window, old_parent, NULL, 0, &node, 1, old_previous, old_next);
	if (status == 0)
		status = bind_environment_children_mutation(window, parent, &node, 1, NULL, 0, node->previous, node->next);
	document->moving = 0;
	if (status != 0)
		return status;

	/* The custom elements hear that the tree moved. */
	status = bind_mutation_moved(node);
	if (status != 0)
		return status;

	/* A style element either parent is has a new text. */
	status = bind_notify_style_parent(old_parent);
	if (status != 0)
		return status;
	if (parent != old_parent) {
		status = bind_notify_style_parent(parent);
		if (status != 0)
			return status;
	}

	/* Succeeded: the node is in its new place. */
	return 0;
}

/*
 * Makes an empty array for a list of nodes.
 */
int
bind_array_create(
	struct vm_realm *realm,
	struct vm_object **array)
{
	/* An array of the realm. */
	*array = vm_array_create(realm->heap, realm->array_prototype);
	if (*array == NULL)
		return ENOMEM;

	/* Succeeded: the array is empty. */
	return 0;
}

/*
 * Appends a node's object to an array.
 */
int
bind_array_push_node(
	struct bind_window *window,
	struct vm_object *array,
	struct dom_node *node)
{
	struct vm_cell *array_root;
	struct vm_cell *wrapper_root;
	struct vm_heap *node_heap;
	vm_value wrapper;
	vm_value array_value;
	size_t mark;
	int error;

	/* The object in use: the caller may have one that was replaced. */
	array = vm_object_now(array);

	/* The result array survives wrapper construction in its caller's heap. */
	array_root = &array->cell;
	error = vm_heap_add_root(window->realm->heap, &array_root);
	if (error != 0)
		return error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	array_value = vm_value_cell(array);
	vm_pin_argument(window->realm->heap, &array_value);
	vm_pin_local(window->realm->heap, &wrapper);

	/* The node's object. */
	error = bind_wrap(window, node, &wrapper);
	if (error != 0) {
		vm_heap_remove_root(window->realm->heap, &array_root);
		return vm_pin_return(window->realm->heap, mark, error);
	}

	/* The wrapper's owning heap may differ from the array's heap. */
	node_heap = node->document->heap;
	wrapper_root = vm_value_as_cell(wrapper);
	error = vm_heap_add_root(node_heap, &wrapper_root);
	if (error != 0) {
		vm_heap_remove_root(window->realm->heap, &array_root);
		return vm_pin_return(window->realm->heap, mark, error);
	}

	/* At the array's end. */
	error = vm_object_define(window->realm->heap, vm_object_of(array_value), vm_value_int32((int32_t)vm_object_now(vm_object_of(array_value))->length), wrapper, VM_PROPERTY_DEFAULT);

	/* Each temporary root leaves the heap that owns its cell. */
	vm_heap_remove_root(node_heap, &wrapper_root);
	vm_heap_remove_root(window->realm->heap, &array_root);

	/* Reports the append or allocation outcome. */
	return vm_pin_return(window->realm->heap, mark, error);
}

/*
 * Reports the node after a node in tree order within root's subtree, or
 * NULL at its end.
 */
struct dom_node *
bind_following(
	const struct dom_node *node,
	const struct dom_node *root)
{
	const struct dom_node *walk;

	/* A node's first child comes next. */
	if (node->first_child != NULL)
		return node->first_child;

	/* Otherwise the next sibling of the node or of its nearest ancestor below root that has one. */
	for (walk = node; walk != NULL && walk != root; walk = walk->parent) {
		if (walk->next != NULL)
			return walk->next;
	}

	/* The subtree is done. */
	return NULL;
}

/*
 * Finds the first element in tree order below a document or fragment whose
 * id is the argument (NonElementParentNode's getElementById), or null.  An
 * empty id is no element's ID.
 */
int
bind_element_by_id(
	struct vm_realm *realm,
	struct dom_node *root,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *walk;
	struct dom_element *first;
	struct dom_attribute *attribute;
	struct vm_string *id;
	struct vm_string *name;
	struct vm_cell *id_root;
	int several;
	int told;
	int status;

	/* The id, which is required. */
	if (count == 0) {
		status = vm_throw_type_error(realm, root->type == DOM_DOCUMENT ?
		    "Failed to execute 'getElementById' on 'Document': 1 argument required, but only 0 present." :
		    "Failed to execute 'getElementById' on 'DocumentFragment': 1 argument required, but only 0 present.");
		return status;
	}
	status = bind_to_string(realm, args[0], &id);
	if (status != 0)
		return status;

	/* A document's table of ids tells at once. */
	if (root->type == DOM_DOCUMENT) {
		told = dom_lookup_id_below(root, id, 0, id->length, &first, &several);
		if (told) {
			walk = first != NULL ? &first->node : NULL;
			status = bind_wrap_or_null(bind_window_of(realm), walk, result);
			return status;
		}
	}

	/* Another tree is walked: the attribute's name. */
	id_root = &id->cell;
	status = vm_heap_add_root(realm->heap, &id_root);
	if (status != 0)
		return status;
	name = vm_atom_from_ascii(realm->heap, "id");
	vm_heap_remove_root(realm->heap, &id_root);
	if (name == NULL)
		return ENOMEM;

	/* The first element whose id attribute has the value; an empty id matches none. */
	walk = NULL;
	if (id->length != 0) {
		for (walk = bind_following(root, root); walk != NULL; walk = bind_following(walk, root)) {
			if (walk->type != DOM_ELEMENT)
				continue;
			attribute = dom_element_find_attribute((struct dom_element *)walk, DOM_NS_NONE, name);
			if (attribute != NULL && vm_string_equal(attribute->value, id))
				break;
		}
	}

	/* The element, or null. */
	return bind_wrap_or_null(bind_window_of(realm), walk, result);
}

/*
 * Reports a node's first element child, or NULL.
 */
struct dom_element *
bind_first_element_child(
	const struct dom_node *node)
{
	struct dom_node *child;

	/* The first child that is an element. */
	for (child = node->first_child; child != NULL; child = child->next) {
		if (child->type == DOM_ELEMENT)
			return (struct dom_element *)child;
	}

	/* No element child. */
	return NULL;
}

/* Reports the node's type number (nodeType). */
static int
node_type_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The node. */
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;

	/* Succeeded: the DOM numbers the types as the node records them. */
	*result = vm_value_int32(node->type);
	return 0;
}

/* Reports the node's name (nodeName): an element's tag name, or the name of the node's kind. */
static int
node_name_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct vm_string *qualified;
	const char *name;
	vm_value key;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_argument(realm->heap, &this_value);

	/* The node. */
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;

	/* An element's name is its tagName. */
	if (node->type == DOM_ELEMENT) {
		key = vm_key_from_ascii(realm->heap, "tagName");
		if (key == VM_VALUE_EMPTY)
			return ENOMEM;
		status = vm_get(realm, this_value, key, result);
		return status;
	}

	/* A DOCTYPE's is its name. */
	if (node->type == DOM_DOCUMENT_TYPE) {
		*result = vm_value_cell(((struct dom_doctype *)node)->name);
		return 0;
	}

	/* An Attr's is its qualified name. */
	if (node->type == DOM_ATTRIBUTE) {
		status = bind_attribute_qualified(realm, dom_attr_record((struct dom_attr *)node), &qualified);
		if (status != 0)
			return status;
		*result = vm_value_cell(qualified);
		return 0;
	}

	/* Processing instructions report their actual immutable native target. */
	if (node->type == DOM_PROCESSING_INSTRUCTION) {
		*result = vm_value_cell(((struct dom_character_data *)node)->target);
		return 0;
	}

	/* The others have the names of their kinds. */
	name = "#document-fragment";
	if (node->type == DOM_TEXT) {
		name = "#text";
	} else if (node->type == DOM_CDATA_SECTION) {
		name = "#cdata-section";
	} else if (node->type == DOM_COMMENT) {
		name = "#comment";
	} else if (node->type == DOM_DOCUMENT) {
		name = "#document";
	}

	/* The name as a string. */
	status = bind_string(realm, name, result);
	if (status != 0)
		return status;

	/* Succeeded: the name is reported. */
	return 0;
}

/* Reports the node's value (nodeValue): a text or comment node's data, null for the others. */
static int
node_value_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_character_data *text;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The node. */
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;

	/* An Attr's value is its attribute's. */
	if (node->type == DOM_ATTRIBUTE) {
		*result = vm_value_cell(dom_attr_record((struct dom_attr *)node)->value);
		return 0;
	}

	/* Only character data has a value. */
	if (node->type != DOM_TEXT &&
	    node->type != DOM_CDATA_SECTION &&
	    node->type != DOM_PROCESSING_INSTRUCTION &&
	    node->type != DOM_COMMENT) {
		*result = VM_VALUE_NULL;
		return 0;
	}

	/* The characters. */
	text = (struct dom_character_data *)node;
	status = bind_units(realm, text->data.data, text->data.length, result);
	if (status != 0)
		return status;

	/* Succeeded: the data is reported. */
	return 0;
}

/* Sets the node's value (nodeValue): a text or comment node's data; nothing for the others. */
static int
node_value_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct wb_units units;
	vm_value value;
	int status;

	/* The node. */
	*result = VM_VALUE_UNDEFINED;
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;

	/* An Attr's value is its attribute's (null is the empty string). */
	if (node->type == DOM_ATTRIBUTE) {
		status = node_attr_value_set(realm, node, "Failed to set the 'nodeValue' property on 'Node'", js_argument(args, count, 0));
		return status;
	}

	/* Only character data has a value to set. */
	if (node->type != DOM_TEXT &&
	    node->type != DOM_CDATA_SECTION &&
	    node->type != DOM_PROCESSING_INSTRUCTION &&
	    node->type != DOM_COMMENT)
		return 0;

	/* The new text (null, and undefined as of any nullable string, is the empty string). */
	value = js_argument(args, count, 0);
	wb_units_init(&units);
	if (value != VM_VALUE_NULL && value != VM_VALUE_UNDEFINED) {
		status = bind_value_to_units(realm, value, &units);
		if (status != 0) {
			wb_units_release(&units);
			return status;
		}
	}

	/* The node takes it, and its observers hear of it. */
	status = bind_character_data_replace(node, 0, ((struct dom_character_data *)node)->data.length, units.data, units.length);
	wb_units_release(&units);
	if (status != 0)
		return status;

	/* Succeeded: the data is set. */
	return 0;
}

/* Reports the node's text (textContent): its data, its descendants' text, or null for a document or DOCTYPE. */
static int
node_text_content_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct wb_units units;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_argument(realm->heap, &this_value);

	/* The node. */
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;

	/* Character data and an Attr report their data, as nodeValue does. */
	if (node->type == DOM_TEXT ||
	    node->type == DOM_CDATA_SECTION ||
	    node->type == DOM_PROCESSING_INSTRUCTION ||
	    node->type == DOM_COMMENT ||
	    node->type == DOM_ATTRIBUTE) {
		status = vm_native_run(realm, node_value_get, this_value, args, count, result);
		return status;
	}

	/* A document and a DOCTYPE have no text. */
	if (node->type == DOM_DOCUMENT || node->type == DOM_DOCUMENT_TYPE) {
		*result = VM_VALUE_NULL;
		return 0;
	}

	/* An element or a fragment has its descendants' text. */
	wb_units_init(&units);
	status = bind_text_content(node, &units);
	if (status == 0)
		status = bind_units(realm, units.data, units.length, result);
	wb_units_release(&units);
	if (status != 0)
		return status;

	/* Succeeded: the text is reported. */
	return 0;
}

/*
 * Replaces all the children of a node with one text node holding the units
 * (none when they are empty), as the replace-all step of the text setters.
 */
int
bind_replace_all_text(
	struct vm_realm *realm,
	struct dom_node *node,
	const uint16_t *units,
	size_t length)
{
	struct dom_node *text;
	struct vm_cell *root;
	int status;

	/* One text node takes the place of the children, unless the text is empty. */
	text = NULL;
	if (length != 0) {
		text = dom_text_create(node->document, units, length);
		if (text == NULL)
			return ENOMEM;
	}

	/* The text survives the allocations of the change until the node holds it. */
	root = NULL;
	if (text != NULL) {
		root = &text->cell;
		status = vm_heap_add_root(node->document->heap, &root);
		if (status != 0)
			return status;
	}

	/* The children go and the text takes their place, as one change. */
	status = bind_replace_all(realm, node, text);
	if (text != NULL)
		vm_heap_remove_root(node->document->heap, &root);
	if (status != 0)
		return status;

	/* Succeeded: the node holds the text. */
	return 0;
}

/* Sets the node's text (textContent): replaces an element's or fragment's children with one text node. */
static int
node_text_content_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct wb_units units;
	vm_value value;
	int is_script;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_argument(realm->heap, &this_value);

	/* The node. */
	*result = VM_VALUE_UNDEFINED;
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;

	/* Character data sets its data, as nodeValue does. */
	if (node->type == DOM_TEXT ||
	    node->type == DOM_CDATA_SECTION ||
	    node->type == DOM_PROCESSING_INSTRUCTION ||
	    node->type == DOM_COMMENT) {
		status = vm_native_run(realm, node_value_set, this_value, args, count, result);
		return status;
	}

	/* An Attr sets its attribute's value, as nodeValue does, under the name of this property. */
	if (node->type == DOM_ATTRIBUTE) {
		status = node_attr_value_set(realm, node, "Failed to set the 'textContent' property on 'Node'", js_argument(args, count, 0));
		return status;
	}

	/* A document and a DOCTYPE ignore it. */
	if (node->type == DOM_DOCUMENT || node->type == DOM_DOCUMENT_TYPE)
		return 0;

	/* The new text: undefined is null, as of any nullable string. */
	value = js_argument(args, count, 0);
	if (value == VM_VALUE_UNDEFINED)
		value = VM_VALUE_NULL;

	/* A script's new text may have to be a trusted one, judged while the old children stand. */
	is_script = dom_element_is(node, DOM_NS_HTML, DOM_TAG_SCRIPT);
	if (is_script) {
		status = node_script_text_content_set(realm, node, value);
		return status;
	}

	/* The new text (null is the empty string). */
	wb_units_init(&units);
	if (value != VM_VALUE_NULL) {
		status = bind_value_to_units(realm, value, &units);
		if (status != 0) {
			wb_units_release(&units);
			return status;
		}
	}

	/* The children go and the text takes their place. */
	status = node_replace_children_text(realm, node, &units);
	wb_units_release(&units);
	if (status != 0)
		return status;

	/* Succeeded: the node holds the text. */
	return 0;
}

/* Sets an HTML script's text content: the value may have to be a trusted one (null is the empty string). */
static int
node_script_text_content_set(
	struct vm_realm *realm,
	struct dom_node *node,
	vm_value value)
{
	struct wb_units units;
	vm_value given;
	size_t mark;
	int status;

	/* The value is judged in a slot, which keeps it while the default policy's script runs. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &given);
	given = value;
	status = bind_trusted_property(realm, (struct dom_element *)node, DOM_TAG_SCRIPT, "textContent", &given);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The judged text (null is the empty string). */
	wb_units_init(&units);
	if (given != VM_VALUE_NULL)
		status = bind_value_to_units(realm, given, &units);

	/* The children go and the text takes their place. */
	if (status == 0)
		status = node_replace_children_text(realm, node, &units);
	wb_units_release(&units);

	/* Succeeded or not: the status is reported. */
	return vm_pin_return(realm->heap, mark, status);
}

/* Replaces the children of an element or fragment with one text node of the units. */
static int
node_replace_children_text(
	struct vm_realm *realm,
	struct dom_node *node,
	const struct wb_units *units)
{
	int status;

	/* The frames in the children are unloaded before they go. */
	status = bind_frames_unload(node, 0);
	if (status != 0)
		return status;

	/* The children go and one text node takes their place. */
	status = bind_replace_all_text(realm, node, units->data, units->length);
	if (status != 0)
		return status;

	/* Succeeded: the node holds the text. */
	return 0;
}

/* Reports the node's parent (parentNode). */
static int
node_parent_node(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_argument(realm->heap, &this_value);

	/* The node. */
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;

	/* Its parent, or null. */
	status = node_link(realm, this_value, node->parent, result);
	if (status != 0)
		return status;

	/* Succeeded: the parent is reported. */
	return 0;
}

/* Reports the node's parent when it is an element (parentElement). */
static int
node_parent_element(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_node *parent;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_argument(realm->heap, &this_value);

	/* The node. */
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;

	/* A parent that is not an element does not count. */
	parent = node->parent;
	if (parent != NULL && parent->type != DOM_ELEMENT)
		parent = NULL;

	/* The parent, or null. */
	status = node_link(realm, this_value, parent, result);
	if (status != 0)
		return status;

	/* Succeeded: the parent element is reported. */
	return 0;
}

/* Reports the node's first child (firstChild). */
static int
node_first_child(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_argument(realm->heap, &this_value);

	/* The node. */
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;

	/* Its first child, or null. */
	status = node_link(realm, this_value, node->first_child, result);
	if (status != 0)
		return status;

	/* Succeeded: the child is reported. */
	return 0;
}

/* Reports the node's last child (lastChild). */
static int
node_last_child(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_argument(realm->heap, &this_value);

	/* The node. */
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;

	/* Its last child, or null. */
	status = node_link(realm, this_value, node->last_child, result);
	if (status != 0)
		return status;

	/* Succeeded: the child is reported. */
	return 0;
}

/* Reports the node's previous sibling (previousSibling). */
static int
node_previous_sibling(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_argument(realm->heap, &this_value);

	/* The node. */
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;

	/* The sibling, or null. */
	status = node_link(realm, this_value, node->previous, result);
	if (status != 0)
		return status;

	/* Succeeded: the sibling is reported. */
	return 0;
}

/* Reports the node's next sibling (nextSibling). */
static int
node_next_sibling(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_argument(realm->heap, &this_value);

	/* The node. */
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;

	/* The sibling, or null. */
	status = node_link(realm, this_value, node->next, result);
	if (status != 0)
		return status;

	/* Succeeded: the sibling is reported. */
	return 0;
}

/* Reports the node's document (ownerDocument), null for a document. */
static int
node_owner_document(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_node *document;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_argument(realm->heap, &this_value);

	/* The node. */
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;

	/* A document has no owner. */
	document = &node->document->node;
	if (node->type == DOM_DOCUMENT)
		document = NULL;

	/* The document, or null. */
	status = node_link(realm, this_value, document, result);
	if (status != 0)
		return status;

	/* Succeeded: the document is reported. */
	return 0;
}

/* Reports whether the node is in its document's tree (isConnected). */
static int
node_is_connected(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	int connected;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The node. */
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;

	/* Connected when the document is its inclusive ancestor. */
	connected = dom_is_connected(node);

	/* Succeeded: the answer is reported. */
	*result = vm_value_boolean(connected);
	return 0;
}

/* Appends a node to the node's children and reports it (appendChild). */
static int
node_append_child(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *parent;
	struct dom_node *child;
	int status;

	/* The parent and the node. */
	status = bind_this_node(realm, this_value, &parent);
	if (status != 0)
		return status;
	if (count < 1U) {
		status = vm_throw_type_error(realm, "Failed to execute 'appendChild' on 'Node': 1 argument required, but only 0 present.");
		return status;
	}
	child = bind_node_of(args[0]);
	if (child == NULL) {
		status = vm_throw_type_error(realm, "Failed to execute 'appendChild' on 'Node': parameter 1 is not of type 'Node'.");
		return status;
	}

	/* The insertion at the end. */
	status = bind_insert(realm, parent, child, NULL);
	if (status != 0)
		return status;

	/* Succeeded: the node is reported. */
	*result = js_argument(args, count, 0);
	return 0;
}

/* Inserts a node before a child of the node, or at the end for null, and reports it (insertBefore). */
static int
node_insert_before(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *parent;
	struct dom_node *child;
	struct dom_node *reference;
	vm_value reference_value;
	int status;

	/* The parent and the node. */
	status = bind_this_node(realm, this_value, &parent);
	if (status != 0)
		return status;
	if (count < 2U) {
		char message[128];

		snprintf(message, sizeof(message),
		    "Failed to execute 'insertBefore' on 'Node': 2 arguments required, but only %u present.",
		    count);
		status = vm_throw_type_error(realm, message);
		return status;
	}
	child = bind_node_of(args[0]);
	if (child == NULL) {
		status = vm_throw_type_error(realm, "Failed to execute 'insertBefore' on 'Node': parameter 1 is not of type 'Node'.");
		return status;
	}

	/* The reference child: null (or undefined) is the end. */
	reference = NULL;
	reference_value = js_argument(args, count, 1);
	if (reference_value != VM_VALUE_NULL && reference_value != VM_VALUE_UNDEFINED) {
		status = bind_argument_node(realm, reference_value, &reference);
		if (status != 0)
			return status;
	}

	/* The insertion. */
	status = bind_insert(realm, parent, child, reference);
	if (status != 0)
		return status;

	/* Succeeded: the node is reported. */
	*result = js_argument(args, count, 0);
	return 0;
}

/* Removes a child of the node and reports it (removeChild). */
static int
node_remove_child(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_node *parent;
	struct dom_node *child;
	int status;

	/* The parent and the child. */
	status = bind_this_node(realm, this_value, &parent);
	if (status != 0)
		return status;
	if (count < 1U) {
		status = vm_throw_type_error(realm, "Failed to execute 'removeChild' on 'Node': 1 argument required, but only 0 present.");
		return status;
	}
	child = bind_node_of(args[0]);
	if (child == NULL) {
		status = vm_throw_type_error(realm, "Failed to execute 'removeChild' on 'Node': parameter 1 is not of type 'Node'.");
		return status;
	}

	/* It must be the parent's child. */
	if (child->parent != parent) {
		status = bind_throw_dom(realm, "NotFoundError",
		    "Failed to execute 'removeChild' on 'Node': The node to be removed is not a child of this node.");
		return status;
	}

	/* The frames in the child are unloaded before it goes; the listeners may have moved it. */
	status = bind_frames_unload(child, 1);
	if (status != 0)
		return status;
	if (child->parent != parent) {
		status = bind_throw_dom(realm, "NotFoundError",
		    "Failed to execute 'removeChild' on 'Node': The node to be removed is not a child of this node.");
		return status;
	}

	/* The removal. */
	window = bind_window_of(realm);
	status = bind_remove_node(window, child);
	if (status != 0)
		return status;

	/* Succeeded: the child is reported. */
	*result = js_argument(args, count, 0);
	return 0;
}

/* Replaces a child of the node with a node and reports the child (replaceChild). */
static int
node_replace_child(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *parent;
	struct dom_node *node;
	struct dom_node *child;
	int status;

	/* The parent, the new node and the child it replaces. */
	status = bind_this_node(realm, this_value, &parent);
	if (status != 0)
		return status;
	status = bind_argument_node(realm, js_argument(args, count, 0), &node);
	if (status != 0)
		return status;
	status = bind_argument_node(realm, js_argument(args, count, 1), &child);
	if (status != 0)
		return status;

	/* The child must be the parent's. */
	if (child->parent != parent) {
		status = bind_throw_dom(realm, "NotFoundError",
		    "Failed to execute 'replaceChild' on 'Node': The node to be replaced is not a child of this node.");
		return status;
	}

	/* A node replacing itself stays where it is. */
	if (node == child) {
		*result = js_argument(args, count, 1);
		return 0;
	}

	/* The replacement is checked before anything leaves its place. */
	status = bind_validate_replace(realm, parent, node, child);
	if (status != 0)
		return status;

	/* The frames in the two nodes that leave their documents are unloaded first; the listeners may have moved the child. */
	status = bind_frames_unload(child, 1);
	if (status == 0 && node->parent != NULL)
		status = bind_frames_unload(node, 1);
	if (status != 0)
		return status;
	if (child->parent != parent) {
		status = bind_throw_dom(realm, "NotFoundError",
		    "Failed to execute 'replaceChild' on 'Node': The node to be replaced is not a child of this node.");
		return status;
	}

	/* What the listeners did is checked again. */
	status = bind_validate_replace(realm, parent, node, child);
	if (status != 0)
		return status;

	/* The new node goes where the child was, and the child goes, as one change. */
	status = bind_replace_child(realm, parent, node, child);
	if (status != 0)
		return status;

	/* Succeeded: the replaced child is reported. */
	*result = js_argument(args, count, 1);
	return 0;
}

/*
 * Merges adjacent Text descendants and drops empty ones (normalize).
 *
 * No script runs while the tree changes: observers are delivered later and there are no
 * mutation events.  A Text has no children, so the walk needs no care for the nodes it
 * removes, and template contents and shadow trees are outside the first_child links.
 */
static int
node_normalize(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *root;
	struct dom_node *node;
	struct dom_node *sibling;
	struct dom_node *next;
	struct dom_character_data *text;
	struct dom_character_data *other;
	struct bind_window *window;
	struct vm_cell *root_cell;
	size_t length;
	size_t added;
	int removed;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The node, which must belong to this realm's collector. */
	*result = VM_VALUE_UNDEFINED;
	status = bind_this_node(realm, this_value, &root);
	if (status != 0)
		return status;
	if (root->document->heap != realm->heap)
		return EINVAL;
	window = bind_window_of(realm);

	/* A detached tree stays alive while the records allocate. */
	root_cell = &root->cell;
	status = vm_heap_add_root(realm->heap, &root_cell);
	if (status != 0)
		return status;

	/* Every exclusive Text in tree order is merged with the Text that follows it. */
	status = 0;
	node = bind_following(root, root);
	while (node != NULL && status == 0) {
		/* Other kinds of node, CDATA sections included, stay as they are. */
		if (node->type != DOM_TEXT) {
			node = bind_following(node, root);
			continue;
		}

		/* An empty Text is removed. */
		text = (struct dom_character_data *)node;
		if (text->data.length == 0) {
			next = bind_following(node, root);
			status = bind_remove_node(window, node);
			node = next;
			continue;
		}

		/* The following Text siblings are appended one at a time and removed. */
		length = text->data.length;
		while (node->next != NULL && node->next->type == DOM_TEXT) {
			sibling = node->next;
			other = (struct dom_character_data *)sibling;
			added = other->data.length;
			if (added != 0) {
				status = bind_character_data_replace(node, length, 0, other->data.data, added);

				/* The characters stay joined when only the record failed, so the merge is finished first. */
				if (status != 0 && text->data.length == length)
					break;
			}
			dom_merge_notify(node->document, node, sibling, length);
			removed = bind_remove_node(window, sibling);
			if (status == 0)
				status = removed;
			if (status != 0)
				break;
			length += added;
		}
		if (status != 0)
			break;
		node = bind_following(node, root);
	}
	vm_heap_remove_root(realm->heap, &root_cell);
	if (status != 0)
		return status;

	/* Succeeded: the subtree has no empty Text and no adjacent Text. */
	return 0;
}

/* Reports whether the node has children (hasChildNodes). */
static int
node_has_child_nodes(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The node. */
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;

	/* Whether it has a first child. */
	*result = VM_VALUE_FALSE;
	if (node->first_child != NULL)
		*result = VM_VALUE_TRUE;

	/* Succeeded: the answer is reported. */
	return 0;
}

/* Reports whether a node is the node or one of its descendants (contains). */
static int
node_contains(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_node *other;
	int contained;
	int status;

	/* The node. */
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;

	/* null (or any other value) is not contained. */
	other = bind_node_of(js_argument(args, count, 0));
	if (other == NULL) {
		*result = VM_VALUE_FALSE;
		return 0;
	}

	/* Contained when the node is its inclusive ancestor. */
	contained = dom_is_inclusive_ancestor(node, other);

	/* Succeeded: the answer is reported. */
	*result = vm_value_boolean(contained);
	return 0;
}

/*
 * Reports where another node is from this one (compareDocumentPosition):
 * 0 for the node itself; an attribute stands where its element does, before
 * the element's children, and two attributes of one element are in the order
 * the element keeps them (implementation-specific); for a node of another
 * tree, disconnected and implementation-specific with a preceding or
 * following that stays the same for the two; for an ancestor, contains and
 * preceding; for a descendant, contained-by and following; otherwise
 * preceding or following in tree order.  A TypeError for a value that is
 * not a node.
 */
static int
node_compare_position(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct dom_attr *other_attribute;
	const struct dom_attr *node_attribute;
	struct dom_node *node;
	struct dom_node *other;
	struct dom_node *place;
	struct dom_node *other_place;
	int position;
	int same_tree;
	int contains;
	int contained;
	int before;
	int status;

	/* The node, and the other, which must be a node. */
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;
	other = bind_node_of(js_argument(args, count, 0));
	if (other == NULL)
		return vm_throw_type_error(realm, "Failed to execute 'compareDocumentPosition' on 'Node': parameter 1 is not of type 'Node'.");

	/* The same node. */
	if (other == node) {
		*result = vm_value_int32(0);
		return 0;
	}

	/* An attribute is compared from its element; one on no element is in no tree. */
	place = node_position_place(node, &node_attribute);
	other_place = node_position_place(other, &other_attribute);

	/* Nodes of two trees: an order that is arbitrary but the same each time (by address). */
	same_tree = node_same_tree(place, other_place);
	if (!same_tree) {
		position = 0x01 | 0x20 | ((uintptr_t)other < (uintptr_t)node ? 0x02 : 0x04);
		*result = vm_value_int32(position);
		return 0;
	}

	/* The element and its own attribute, or two attributes of one element. */
	if (place == other_place) {
		if (other_attribute == NULL)
			position = 0x08 | 0x02;
		else if (node_attribute == NULL)
			position = 0x10 | 0x04;
		else
			position = node_attribute_position(other_attribute, node_attribute);
		*result = vm_value_int32(position);
		return 0;
	}

	/*
	 * An ancestor contains the node and precedes it, and a descendant is
	 * contained and follows; neither contains an attribute, nor is contained
	 * by one.  Others are in tree order.
	 */
	contains = dom_is_inclusive_ancestor(other_place, place);
	contained = dom_is_inclusive_ancestor(place, other_place);
	if (contains) {
		position = other_attribute == NULL ? 0x08 | 0x02 : 0x02;
	} else if (contained) {
		position = node_attribute == NULL ? 0x10 | 0x04 : 0x04;
	} else {
		before = node_before(other_place, place);
		position = before ? 0x02 : 0x04;
	}

	/* Succeeded: the bits. */
	*result = vm_value_int32(position);
	return 0;
}

/* Gives the node a node is compared from: its element for an attribute (stored), NULL for an attribute on none. */
static struct dom_node *
node_position_place(
	struct dom_node *node,
	const struct dom_attr **attribute)
{
	const struct dom_attr *attr;

	/* Every other node is compared as it is. */
	*attribute = NULL;
	if (node->type != DOM_ATTRIBUTE)
		return node;

	/* An attribute on no element has no place. */
	attr = (const struct dom_attr *)node;
	*attribute = attr;
	if (attr->owner == NULL)
		return NULL;

	/* Succeeded: the element the attribute is on. */
	return &attr->owner->node;
}

/* Tells whether two places are in one tree (a missing place is in none). */
static int
node_same_tree(
	const struct dom_node *first,
	const struct dom_node *second)
{
	/* An attribute on no element. */
	if (first == NULL || second == NULL)
		return 0;

	/* The roots of the two. */
	while (first->parent != NULL)
		first = first->parent;
	while (second->parent != NULL)
		second = second->parent;

	/* Succeeded: the answer. */
	return first == second;
}

/* Gives the bits of another attribute of the same element: it precedes or follows as the element keeps them. */
static int
node_attribute_position(
	const struct dom_attr *other,
	const struct dom_attr *attribute)
{
	const struct dom_element *element;
	size_t index;

	/* The first of the two in the element's list. */
	element = attribute->owner;
	for (index = 0; index < element->attribute_count; index++) {
		if (element->attributes[index].attr == other)
			return 0x20 | 0x02;
		if (element->attributes[index].attr == attribute)
			return 0x20 | 0x04;
	}

	/* Succeeded: a list that holds neither (it holds both) puts the other after. */
	return 0x20 | 0x04;
}

/* Tells whether a node comes before another of the same tree that is neither its ancestor nor its descendant. */
static int
node_before(
	const struct dom_node *first,
	const struct dom_node *second)
{
	const struct dom_node *a;
	const struct dom_node *b;
	const struct dom_node *sibling;
	unsigned first_depth;
	unsigned second_depth;

	/* The depths of the two. */
	first_depth = 0;
	for (a = first; a->parent != NULL; a = a->parent)
		first_depth++;
	second_depth = 0;
	for (b = second; b->parent != NULL; b = b->parent)
		second_depth++;

	/* Up to the same depth, then up together to the children of the common ancestor. */
	a = first;
	b = second;
	for (; first_depth > second_depth; first_depth--)
		a = a->parent;
	for (; second_depth > first_depth; second_depth--)
		b = b->parent;
	while (a->parent != b->parent) {
		a = a->parent;
		b = b->parent;
	}

	/* The one of the two siblings that comes first. */
	for (sibling = a->next; sibling != NULL; sibling = sibling->next) {
		if (sibling == b)
			return 1;
	}
	return 0;
}

/* Copies a complete native graph and retains the result through actual owner wrapping. */
static int
node_clone(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_node *node;
	struct dom_node *clone;
	struct dom_document *copied;
	struct dom_shadow_root *shadow;
	struct vm_cell *source_root;
	struct vm_cell *copy_root;
	int deep;
	int status;

	/* Native receiver validation precedes allocation or unsupported-kind errors. */
	window = bind_window_of(realm);
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;
	deep = vm_to_boolean(js_argument(args, count, 0));

	/* Callee roots cover direct embedding invocations without an outer VM receiver frame. */
	source_root = &node->cell;
	copy_root = NULL;
	status = vm_heap_add_root(realm->heap, &source_root);
	if (status != 0)
		return status;
	status = vm_heap_add_root(realm->heap, &copy_root);
	if (status != 0) {
		vm_heap_remove_root(realm->heap, &source_root);
		return status;
	}

	/* A shadow root is not copied by itself. */
	shadow = dom_shadow_of(node);
	if (shadow != NULL) {
		status = bind_throw_dom(realm, "NotSupportedError", "Failed to execute 'cloneNode' on 'Node': ShadowRoot nodes are not clonable.");
		vm_heap_remove_root(realm->heap, &copy_root);
		vm_heap_remove_root(realm->heap, &source_root);
		return status;
	}

	/* The checked shared helpers publish only a complete native copy; a document's copy is a document of its own. */
	if (node->type == DOM_DOCUMENT) {
		status = bind_clone_document(realm, (struct dom_document *)node, deep, &copied);
		if (status == 0)
			clone = &copied->node;
	} else {
		status = bind_clone_node(realm, node->document, node, deep, NULL, &clone);
	}
	if (status != 0) {
		vm_heap_remove_root(realm->heap, &copy_root);
		vm_heap_remove_root(realm->heap, &source_root);
		return status;
	}

	/* Retain the native result across wrapper allocation. */
	copy_root = &clone->cell;

	/* A copy of a template's contents is of their inert document too; another one's images start loading. */
	if (bind_template_inert(node))
		clone->flags |= DOM_NODE_TEMPLATE_INERT;
	status = bind_images_adopted(clone);

	/* The custom elements of the copy are built before the call returns. */
	if (status == 0)
		status = bind_mutation_made(window, clone);

	/* Current native ownership determines the wrapper even through a borrowed method. */
	if (status == 0)
		status = bind_wrap(window, clone, result);
	if (status == 0 && node->type == DOM_DOCUMENT)
		status = node_keep_document_interface(window, (struct dom_document *)node, (struct dom_document *)clone);
	vm_heap_remove_root(realm->heap, &copy_root);
	vm_heap_remove_root(realm->heap, &source_root);
	if (status != 0)
		return status;

	/* Succeeded: the caller receives an independent complete node graph. */
	return 0;
}

/*
 * Keeps a plain Document (new Document()'s) a Document in its copy: the object
 * of a copy whose content is not HTML is an XMLDocument, but not when the
 * source's object is a plain Document.
 */
static int
node_keep_document_interface(
	struct bind_window *window,
	struct dom_document *source,
	struct dom_document *copy)
{
	struct vm_object *plain;
	struct vm_object *prototype;
	int same;
	int status;

	/* The Document prototype of the realm the source's objects are made in. */
	status = bind_interface_prototype(window, source, BIND_DOCUMENT, &plain);
	if (status != 0)
		return status;

	/* A source of another interface (an XMLDocument, an HTMLDocument) keeps the copy's own. */
	prototype = vm_object_prototype(vm_object_now(source->node.wrapper));
	if (prototype == NULL)
		return 0;
	same = vm_same_object(vm_value_cell(prototype), vm_value_cell(plain));
	if (!same)
		return 0;

	/* Succeeded: the copy's object is a plain Document too. */
	vm_object_put_prototype(window->realm->heap, vm_object_now(copy->node.wrapper), plain);
	return 0;
}

/*
 * Tells whether a node is of a template's inert contents document: a script
 * moved it there, or its shadow-including root is a template's contents.
 */
int
bind_template_inert(
	const struct dom_node *node)
{
	const struct dom_node *root;
	const struct dom_element *host;

	/* A node marked when it went into a template's contents. */
	if ((node->flags & DOM_NODE_TEMPLATE_INERT) != 0)
		return 1;

	/* Otherwise its shadow-including root tells: a template's contents are the fragment roots that are not shadow roots. */
	root = dom_tree_root(node);
	for (host = dom_shadow_host(root); host != NULL; host = dom_shadow_host(root))
		root = dom_tree_root(&host->node);
	return (root->flags & DOM_NODE_TEMPLATE_INERT) != 0 || dom_fragment_host(root) != NULL;
}

/*
 * Starts the load of each <img> in a subtree that a script copied or adopted
 * without putting it into a tree, so that its load or error event follows.
 * Nothing loads in a document without a live window or in a template's
 * contents.
 */
int
bind_images_adopted(
	struct dom_node *node)
{
	struct bind_window *window;
	struct dom_node *walk;
	int status;

	/* The window of the document the subtree is of now. */
	window = node->document->view;
	if (window == NULL || window->detached || window->host.image == NULL || bind_template_inert(node))
		return 0;

	/*
	 * Each image not watched before, or with a change that waits (one in a document with no window was not taken up),
	 * in shadow-including tree order; one whose change the queued microtask takes up is left to it.
	 */
	for (walk = node; walk != NULL; walk = dom_shadow_following(walk, node)) {
		if ((!dom_element_is(walk, DOM_NS_HTML, DOM_TAG_IMG) && !dom_element_is(walk, DOM_NS_SVG, DOM_TAG_IMAGE)) ||
		    bind_image_update_waits((struct dom_element *)walk) ||
		    (((struct dom_element *)walk)->image_watched && !((struct dom_element *)walk)->image_update_queued))
			continue;
		status = window->host.image(window->host.context, (struct dom_element *)walk, 0, NULL);
		if (status != 0)
			return status;
	}

	/* Succeeded: the subtree's images are loaded or on their way. */
	return 0;
}

/* Reports a node the attribute leads to (a parent, a child, a sibling), or null. */
static int
node_link(
	struct vm_realm *realm,
	vm_value this_value,
	struct dom_node *linked,
	vm_value *result)
{
	struct bind_window *window;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The node's object, or null. */
	window = bind_window_of(realm);
	status = bind_wrap_or_null(window, linked, result);
	if (status != 0)
		return status;

	/* Succeeded: the node is reported. */
	return 0;
}

/* Notifies the host when a connected HTML or SVG <style> element's children or text changed. */
static int
node_notify_style_parent(
	struct dom_node *parent,
	int prior_removed)
{
	struct dom_element *element;
	struct bind_window *window;
	int is_style;
	int connected;
	int status;

	/* Only a connected HTML or SVG <style> element updates a style block. */
	if (parent == NULL || parent->type != DOM_ELEMENT)
		return 0;

	/* Checks whether parent is an HTML or SVG <style> element. */
	element = (struct dom_element *)parent;
	is_style = 0;
	if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_STYLE) {
		is_style = vm_string_equal_ascii(element->local_name, "style");
	} else if (element->ns == DOM_NS_SVG && element->tag == DOM_TAG_STYLE) {
		is_style = vm_string_equal_ascii(element->local_name, "style");
	}
	if (!is_style)
		return 0;

	/* Skips detached style elements. */
	connected = dom_is_connected(parent);
	if (!connected)
		return 0;

	/* Dispatches to the owning document's live window host. */
	window = parent->document->view;
	if (window == NULL || window->detached || window->host.style_changed == NULL)
		return 0;

	/* Runs the host's style-block update callback. */
	status = window->host.style_changed(window->host.context, element, prior_removed);
	if (status != 0)
		return status;

	/* Succeeded: the style element's block was updated. */
	return 0;
}

/* Gives an Attr a new value; null or undefined is the empty string.  prefix starts the exception of a document that requires trusted values. */
static int
node_attr_value_set(
	struct vm_realm *realm,
	struct dom_node *node,
	const char *prefix,
	vm_value value)
{
	struct dom_attr *attr;
	struct vm_string *string;
	vm_value judged;
	size_t mark;
	int status;

	/* The value as a fixed string. */
	if (value == VM_VALUE_NULL || value == VM_VALUE_UNDEFINED) {
		string = vm_string_fixed_utf8(realm->heap, "", 0U);
		if (string == NULL)
			return ENOMEM;
	} else {
		status = bind_to_string(realm, value, &string);
		if (status != 0)
			return status;
	}

	/* The value of an Attr on an element is judged as that element's attribute; script may run. */
	attr = (struct dom_attr *)node;
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &judged);
	judged = vm_value_cell(string);
	status = 0;
	if (attr->owner != NULL)
		status = bind_trusted_attribute(realm, attr->owner, attr->self.ns, attr->self.name, prefix, &judged);

	/* The Attr (and the element it is on) takes it. */
	if (status == 0)
		status = dom_attr_set_value(attr, (struct vm_string *)vm_value_as_cell(judged));
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the value is set. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Reports the interface whose prototype a node's object gets: a BIND_ index,
 * or past them a surface table's (an SVG element's by its local name).
 */
int
bind_node_interface_index(
	const struct dom_node *node)
{
	const struct dom_element *element;
	int form;
	uint32_t number;
	const char *table_name;

	/* The kind of node decides, and an element's namespace. */
	switch (node->type) {
	case DOM_ELEMENT:
		element = (const struct dom_element *)node;
		if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_IMG)
			return BIND_HTML_IMAGE_ELEMENT;

		/* Media elements play through the host (ws121-p005). */
		if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_VIDEO)
			return BIND_HTML_VIDEO_ELEMENT;
		if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_AUDIO)
			return BIND_HTML_AUDIO_ELEMENT;
		/* Inline style wrappers preserve exact local case in XML-owned HTML nodes. */
		if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_STYLE) {
			form = vm_string_equal_ascii(element->local_name, "style");
			if (form)
				return BIND_HTML_STYLE_ELEMENT;
		}

		/* Script elements retain their existing native interface. */
		if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_SCRIPT)
			return BIND_HTML_SCRIPT_ELEMENT;
		if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_TEMPLATE)
			return BIND_HTML_TEMPLATE_ELEMENT;
		if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_IFRAME)
			return BIND_HTML_IFRAME_ELEMENT;
		if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_DETAILS)
			return BIND_HTML_DETAILS_ELEMENT;
		if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_DIALOG)
			return BIND_HTML_DIALOG_ELEMENT;
		if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_CANVAS)
			return BIND_HTML_CANVAS_ELEMENT;
		if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_A)
			return BIND_HTML_ANCHOR_ELEMENT;
		if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_AREA)
			return BIND_HTML_AREA_ELEMENT;
		/* Reflected HTML attributes live on their exact tagged interfaces. */
		if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_BUTTON)
			return BIND_HTML_BUTTON_ELEMENT;

		/* Labels expose the for content attribute through their htmlFor alias. */
		if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_LABEL)
			return BIND_HTML_LABEL_ELEMENT;

		/* Metadata keeps the http-equiv alias separate from arbitrary expandos. */
		if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_META)
			return BIND_HTML_META_ELEMENT;

		/* Links expose href, rel, media and the other reflected attributes of their fetch. */
		if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_LINK)
			return BIND_HTML_LINK_ELEMENT;

		/* Objects expose data through their own reflected URL interface. */
		if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_OBJECT)
			return BIND_HTML_OBJECT_ELEMENT;

		/* A textarea's value (ws177-p019), by its exact local name. */
		if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_TEXTAREA) {
			form = vm_string_equal_ascii(element->local_name, "textarea");
			if (form)
				return BIND_HTML_TEXT_AREA_ELEMENT;
		}

		/* Inputs use exact local identity independently of XML's folded internal tag. */
		if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_INPUT) {
			form = vm_string_equal_ascii(element->local_name, "input");
			if (form)
				return BIND_HTML_INPUT_ELEMENT;
		}

		/* Form interfaces require exact local case even in an XML Document. */
		if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_FORM) {
			form = vm_string_equal_ascii(element->local_name, "form");
			if (form)
				return BIND_HTML_FORM_ELEMENT;
		}

		/* Table-family prototypes require exact local names even in factory XML documents. */
		if (element->ns == DOM_NS_HTML &&
		    (element->tag == DOM_TAG_TABLE ||
		     element->tag == DOM_TAG_THEAD ||
		     element->tag == DOM_TAG_TBODY ||
		     element->tag == DOM_TAG_TFOOT ||
		     element->tag == DOM_TAG_TR ||
		     element->tag == DOM_TAG_CAPTION)) {
			table_name = dom_tag_name(element->tag);
			form = vm_string_equal_ascii(element->local_name, table_name);
			if (form) {
				/* Different table roots expose distinct branded live collection getters. */
				switch (element->tag) {
				case DOM_TAG_TABLE:
					return BIND_HTML_TABLE_ELEMENT;
				case DOM_TAG_CAPTION:
					return BIND_HTML_TABLE_CAPTION_ELEMENT;
				case DOM_TAG_THEAD:
				case DOM_TAG_TBODY:
				case DOM_TAG_TFOOT:
					return BIND_HTML_TABLE_SECTION_ELEMENT;
				case DOM_TAG_TR:
					return BIND_HTML_TABLE_ROW_ELEMENT;
				default:
					break;
				}
			}
		}

		/* Select-family identities retain exact local case in XML factory Documents. */
		if (element->ns == DOM_NS_HTML &&
		    (element->tag == DOM_TAG_SELECT ||
		     element->tag == DOM_TAG_OPTION ||
		     element->tag == DOM_TAG_OPTGROUP)) {
			table_name = dom_tag_name(element->tag);
			form = vm_string_equal_ascii(element->local_name, table_name);
			if (form) {
				/* Each exact native identity supplies its own inherited prototype. */
				switch (element->tag) {
				case DOM_TAG_SELECT:
					return BIND_HTML_SELECT_ELEMENT;
				case DOM_TAG_OPTION:
					return BIND_HTML_OPTION_ELEMENT;
				case DOM_TAG_OPTGROUP:
					return BIND_HTML_OPT_GROUP_ELEMENT;
				default:
					break;
				}
			}
		}

		/* Canonical SVG namespace and exact local case select actual native text interfaces. */
		if (element->ns == DOM_NS_SVG) {
			form = bind_svg_node_interface(element);

			/* A generic SVG element of a local name the surface table knows has that name's interface (numbered past the binding's). */
			if (form == BIND_SVG_ELEMENT && bind_surface_svg_element(element->local_name, &number) == 0)
				return BIND_INTERFACES + (int)number;
			return form;
		}

		/* All other HTML elements get the interface their tag names (HTMLElement for most semantic tags). */
		if (element->ns == DOM_NS_HTML)
			return bind_html_interface_of(element);
		if (element->ns == DOM_NS_MATHML)
			return BIND_MATHML_ELEMENT;
		return BIND_ELEMENT;
	case DOM_TEXT:
		return BIND_TEXT;
	case DOM_CDATA_SECTION:
		return BIND_CDATA_SECTION;
	case DOM_PROCESSING_INSTRUCTION:
		return BIND_PROCESSING_INSTRUCTION;
	case DOM_COMMENT:
		return BIND_COMMENT;
	case DOM_DOCUMENT:
		/* XML factory Documents have their own inherited Document interface. */
		if (node->document->content != DOM_CONTENT_HTML)
			return BIND_XML_DOCUMENT;

		/* HTML documents are HTMLDocument objects. */
		return BIND_HTML_DOCUMENT;
	case DOM_DOCUMENT_TYPE:
		return BIND_DOCUMENT_TYPE;
	case DOM_ATTRIBUTE:
		return BIND_ATTR;
	default:
		break;
	}

	/* A shadow root, or another document fragment. */
	if (dom_shadow_of(node) != NULL)
		return BIND_SHADOW_ROOT;
	return BIND_DOCUMENT_FRAGMENT;
}
