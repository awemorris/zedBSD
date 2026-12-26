/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* Typed select additions use current option membership and protect graphs across callbacks. */

#include "bind/internal.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>

static int option_default_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int option_default_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int option_selected_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int option_selected_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int option_index_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int select_length_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int select_length_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int select_item(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);

/* A select exposes its traced SameObject native options wrapper. */
static const struct bind_attribute select_attributes[] = {
    {"options", bind_select_options, NULL},
    {"selectedIndex", bind_select_index_get, bind_select_index_set},
    {"form", bind_select_form_get, NULL},
    {"labels", bind_select_labels_get, NULL},
    {"length", select_length_get, select_length_set},
    {"selectedOptions", bind_select_selected_options, NULL},
    {NULL, NULL, NULL}};

/* Typed addition leaves option selectedness and mutable collection setters to their own increment. */
static const struct bind_operation select_operations[] = {
    {"add", 1, bind_select_add},
    {"remove", 0, bind_select_remove},
    {"item", 1, select_item},
    {NULL, 0, NULL}};

/* Owned selection remains distinct from the independently reflected default attribute. */
static const struct bind_attribute option_attributes[] = {
    {"defaultSelected", option_default_get, option_default_set},
    {"selected", option_selected_get, option_selected_set},
    {"index", option_index_get, NULL},
    {"form", bind_option_form_get, NULL},
    {NULL, NULL, NULL}};

/* Native select prototypes follow actual owner Documents independently of method borrowers. */
const struct bind_interface bind_html_select_element_interface = {
    "HTMLSelectElement", BIND_HTML_ELEMENT, 0, NULL, select_attributes, select_operations, NULL};

/* Exact option identities establish the first typed argument of native addition. */
const struct bind_interface bind_html_option_element_interface = {
    "HTMLOptionElement", BIND_HTML_ELEMENT, 0, NULL, option_attributes, NULL, NULL};

/* Groups can move complete option subtrees through the same checked insertion path. */
const struct bind_interface bind_html_opt_group_element_interface = {
    "HTMLOptGroupElement", BIND_HTML_ELEMENT, 0, NULL, NULL, NULL, NULL};

static int select_insert(struct vm_realm *realm, struct dom_node *select, struct dom_node *incoming, vm_value before, struct vm_cell **roots);
static int select_html(struct dom_node *node, int tag);
static void select_unroot(struct vm_heap *heap, struct vm_cell **roots, unsigned count);
static uint32_t select_option_count(struct dom_node *select);
static struct dom_node *select_option_at(struct dom_node *select, uint32_t index);
static int select_drop(struct vm_realm *realm, struct dom_node *option);
static int select_cut(struct vm_realm *realm, struct dom_node *select, uint32_t index, uint32_t count);
static int select_pad(struct vm_realm *realm, struct dom_node *select, uint32_t count);
static int select_this(struct vm_realm *realm, vm_value receiver, int tag, struct dom_element **element);

/* Validates native brands and protects every conversion and insertion participant. */
int
bind_select_add(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *select;
	struct dom_node *incoming;
	struct vm_cell *roots[5];
	vm_value before;
	vm_value argument;
	unsigned index;
	int actual;
	int cell;
	int status;

	/* Receiver validation precedes required argument and numeric union conversion. */
	status = bind_this_node(realm, receiver, &select);
	if (status != 0)
		return status;
	actual = select_html(select, DOM_TAG_SELECT);
	if (!actual) {
		status = bind_throw_illegal(realm);
		if (status != 0)
			return status;

		/* Succeeded: the VM accepted this native operation exception. */
		return 0;
	}

	/* Only actual option and optgroup instances satisfy the typed required union. */
	argument = js_argument(args, count, 0);
	incoming = bind_node_of(argument);
	actual = select_html(incoming, DOM_TAG_OPTION);
	if (!actual)
		actual = select_html(incoming, DOM_TAG_OPTGROUP);
	if (!actual) {
		status = vm_throw_type_error(realm, "The element must be an actual option or optgroup.");
		if (status != 0)
			return status;

		/* Succeeded: the VM accepted this native operation exception. */
		return 0;
	}

	/* Conversion can detach every node otherwise held by the calling script. */
	before = js_argument(args, count, 1);
	roots[0] = &select->cell;
	roots[1] = &incoming->cell;
	roots[2] = NULL;
	roots[3] = NULL;
	roots[4] = NULL;
	cell = vm_value_is_cell(before);
	if (cell)
		roots[2] = vm_value_as_cell(before);

	/* Register all mutable slots before invoking numeric conversion or embedding callbacks. */
	for (index = 0; index < 5; index++) {
		status = vm_heap_add_root(realm->heap, &roots[index]);
		if (status != 0) {
			select_unroot(realm->heap, roots, index);
			return status;
		}
	}

	/* The shared checked insertion algorithm never consults script-visible collections. */
	status = select_insert(realm, select, incoming, before, roots);
	if (status != 0) {
		select_unroot(realm->heap, roots, 5);
		return status;
	}

	/* Releases the rooted graph after its complete insertion outcome. */
	select_unroot(realm->heap, roots, 5);

	/* Succeeded: typed addition has no script result beyond its current DOM mutation. */
	*result = VM_VALUE_UNDEFINED;
	return 0;
}

/*
 * Removes the option at an index (remove(index)); without an argument the
 * select itself leaves its parent, as ChildNode's remove does.
 */
int
bind_select_remove(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_element *select;
	struct dom_node *option;
	struct vm_cell *roots[3];
	vm_value argument;
	int32_t index;
	int32_t offset;
	int cell;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &receiver);

	/* The receiver must be an actual select whichever overload is chosen. */
	*result = VM_VALUE_UNDEFINED;
	status = select_this(realm, receiver, DOM_TAG_SELECT, &select);
	if (status != 0) {
		vm_pin_leave(realm->heap, mark);
		return status;
	}

	/* Overloads are resolved by the argument count alone, so remove(undefined) takes index 0. */
	if (count == 0) {
		status = vm_native_run(realm, bind_remove, receiver, args, count, result);

		/* Reports the outcome of the select's own removal. */
		vm_pin_leave(realm->heap, mark);
		return status;
	}

	/* The select and the argument are kept while valueOf can run script. */
	argument = js_argument(args, count, 0);
	roots[0] = &select->node.cell;
	roots[1] = NULL;
	roots[2] = NULL;
	cell = vm_value_is_cell(argument);
	if (cell)
		roots[1] = vm_value_as_cell(argument);
	for (offset = 0; offset < 3; offset++) {
		status = vm_heap_add_root(realm->heap, &roots[offset]);
		if (status != 0) {
			select_unroot(realm->heap, roots, (unsigned)offset);
			vm_pin_leave(realm->heap, mark);
			return status;
		}
	}
	status = vm_to_int32(realm, argument, &index);
	if (status != 0) {
		select_unroot(realm->heap, roots, 3);
		vm_pin_leave(realm->heap, mark);
		return status;
	}

	/* The current list is walked after conversion; an index outside it does nothing. */
	option = NULL;
	if (index >= 0) {
		offset = 0;
		option = dom_select_option_next(&select->node, NULL);
		while (option != NULL && offset < index) {
			option = dom_select_option_next(&select->node, option);
			offset++;
		}
	}
	if (option == NULL) {
		select_unroot(realm->heap, roots, 3);

		/* Succeeded: no option has the index, and nothing changes. */
		vm_pin_leave(realm->heap, mark);
		return 0;
	}

	/* The option leaves its own parent (an optgroup or the select) as remove() would take it. */
	roots[2] = &option->cell;
	status = bind_frames_unload(option, 1);
	if (status == 0) {
		window = bind_window_of(realm);
		status = bind_remove_node(window, option);
	}
	select_unroot(realm->heap, roots, 3);
	if (status != 0) {
		vm_pin_leave(realm->heap, mark);
		return status;
	}

	/* Succeeded: the option at the index is out of the list. */
	vm_pin_leave(realm->heap, mark);
	return 0;
}

/* A list may not be made longer than this by setting its length or an index past its end. */
#define SELECT_LIST_MAX 100000U

/*
 * Sets the length of a select's list (the options collection's length
 * setter): options past the new length leave their parents, and a longer
 * list is made by appending empty options to the select.
 */
int
bind_select_length_set(
	struct vm_realm *realm,
	struct dom_node *select,
	vm_value value)
{
	struct vm_cell *roots[2];
	uint32_t length;
	uint32_t current;
	int status;

	/* The select and the value are kept while valueOf can run script. */
	roots[0] = &select->cell;
	roots[1] = NULL;
	if (vm_value_is_cell(value))
		roots[1] = vm_value_as_cell(value);
	status = vm_heap_add_root(realm->heap, &roots[0]);
	if (status != 0)
		return status;
	status = vm_heap_add_root(realm->heap, &roots[1]);
	if (status != 0) {
		vm_heap_remove_root(realm->heap, &roots[0]);
		return status;
	}
	status = vm_to_uint32(realm, value, &length);
	if (status == 0) {
		/* The list is counted after the conversion. */
		current = select_option_count(select);
		if (length > current) {
			/* A list longer than the limit is refused without a change. */
			if (length <= SELECT_LIST_MAX)
				status = select_pad(realm, select, length - current);
		} else {
			/* The options from the new length on leave in tree order. */
			status = select_cut(realm, select, length, current - length);
		}
	}
	select_unroot(realm->heap, roots, 2);
	if (status != 0)
		return status;

	/* Succeeded: the list has the new length, or the length was refused. */
	return 0;
}

/*
 * Puts an option at an index of a select's list (the options collection's
 * indexed setter): null or undefined removes the option there, an index
 * past the end appends empty options before the new one, and an index in
 * the list replaces the option there.
 */
int
bind_select_option_set(
	struct vm_realm *realm,
	struct dom_node *select,
	uint32_t index,
	vm_value value)
{
	struct bind_window *window;
	struct dom_node *incoming;
	struct dom_node *existing;
	struct vm_cell *roots[3];
	uint32_t current;
	int status;

	/* Only an actual option (or null) may be put in the list. */
	incoming = NULL;
	if (value != VM_VALUE_NULL && value != VM_VALUE_UNDEFINED) {
		incoming = bind_node_of(value);
		if (!select_html(incoming, DOM_TAG_OPTION)) {
			status = vm_throw_type_error(realm, "The value must be an option or null.");
			return status;
		}
	}

	/* The select, the option and the one it replaces are kept across the mutations. */
	roots[0] = &select->cell;
	roots[1] = NULL;
	roots[2] = NULL;
	if (incoming != NULL)
		roots[1] = &incoming->cell;
	status = vm_heap_add_root(realm->heap, &roots[0]);
	if (status != 0)
		return status;
	status = vm_heap_add_root(realm->heap, &roots[1]);
	if (status != 0) {
		vm_heap_remove_root(realm->heap, &roots[0]);
		return status;
	}
	status = vm_heap_add_root(realm->heap, &roots[2]);
	if (status != 0) {
		select_unroot(realm->heap, roots, 2);
		return status;
	}

	/* Null removes the option at the index, if there is one. */
	current = select_option_count(select);
	if (incoming == NULL) {
		status = select_drop(realm, select_option_at(select, index));
	} else if (index >= SELECT_LIST_MAX) {
		/* An index at or past the limit is refused without a change. */
		status = 0;
	} else if (index >= current) {
		/* Empty options fill the gap, and the option goes at the end. */
		status = select_pad(realm, select, index - current);
		if (status == 0)
			status = bind_insert(realm, select, incoming, NULL);
	} else {
		/* The option takes the place of the one at the index, in that one's parent. */
		existing = select_option_at(select, index);
		if (existing != incoming) {
			roots[2] = &existing->cell;
			status = bind_insert(realm, existing->parent, incoming, existing);
			if (status == 0) {
				status = bind_frames_unload(existing, 1);
				if (status == 0) {
					window = bind_window_of(realm);
					status = bind_remove_node(window, existing);
				}
			}
		}
	}
	select_unroot(realm->heap, roots, 3);
	if (status != 0)
		return status;

	/* Succeeded: the list has the option at the index, or lost the one there. */
	return 0;
}

/* Counts the options of a select's list. */
static uint32_t
select_option_count(
	struct dom_node *select)
{
	struct dom_node *option;
	uint32_t count;

	/* The list's own order and membership. */
	count = 0;
	option = dom_select_option_next(select, NULL);
	while (option != NULL && count < UINT32_MAX) {
		count++;
		option = dom_select_option_next(select, option);
	}

	/* Succeeded: the number of options. */
	return count;
}

/* Finds the option at an index of a select's list (NULL past its end). */
static struct dom_node *
select_option_at(
	struct dom_node *select,
	uint32_t index)
{
	struct dom_node *option;
	uint32_t offset;

	/* The list is walked in its own order. */
	offset = 0;
	option = dom_select_option_next(select, NULL);
	while (option != NULL && offset < index) {
		option = dom_select_option_next(select, option);
		offset++;
	}

	/* Succeeded: the option, or NULL. */
	return option;
}

/* Takes an option out of its parent, as its remove() does (nothing for NULL). */
static int
select_drop(
	struct vm_realm *realm,
	struct dom_node *option)
{
	struct bind_window *window;
	struct vm_cell *root;
	int status;

	/* No option at the index leaves the list as it is. */
	if (option == NULL)
		return 0;

	/* The option is kept while its frames unload and its removal is recorded. */
	root = &option->cell;
	status = vm_heap_add_root(realm->heap, &root);
	if (status != 0)
		return status;
	status = bind_frames_unload(option, 1);
	if (status == 0) {
		window = bind_window_of(realm);
		status = bind_remove_node(window, option);
	}
	vm_heap_remove_root(realm->heap, &root);
	if (status != 0)
		return status;

	/* Succeeded: the option is out of the list. */
	return 0;
}

/*
 * Takes up to count options of a select's list, from an index on, out of
 * their parents in tree order.  They are all found in one walk before any
 * leaves, as a frame inside one can run script while it unloads; each one
 * that still has a parent then leaves it.
 */
static int
select_cut(
	struct vm_realm *realm,
	struct dom_node *select,
	uint32_t index,
	uint32_t count)
{
	struct dom_node *option;
	struct vm_cell **slots;
	uint32_t found;
	uint32_t kept;
	uint32_t step;
	int status;

	/* An empty range changes nothing. */
	if (count == 0)
		return 0;
	slots = calloc(count, sizeof(*slots));
	if (slots == NULL)
		return ENOMEM;

	/* One walk from the index finds the options to take. */
	found = 0;
	option = select_option_at(select, index);
	while (option != NULL && found < count) {
		slots[found] = &option->cell;
		found++;
		option = dom_select_option_next(select, option);
	}

	/* Each is kept while the ones before it leave. */
	status = 0;
	kept = 0;
	while (kept < found && status == 0) {
		status = vm_heap_add_root(realm->heap, &slots[kept]);
		if (status == 0)
			kept++;
	}
	for (step = 0; step < kept && status == 0; step++) {
		option = (struct dom_node *)slots[step];
		if (option->parent != NULL)
			status = select_drop(realm, option);
	}

	/* The roots go in the reverse order they were added. */
	while (kept > 0) {
		kept--;
		vm_heap_remove_root(realm->heap, &slots[kept]);
	}
	free(slots);
	if (status != 0)
		return status;

	/* Succeeded: the options found have left their parents. */
	return 0;
}

/* Appends empty options to a select, one at a time. */
static int
select_pad(
	struct vm_realm *realm,
	struct dom_node *select,
	uint32_t count)
{
	struct dom_element *option;
	struct vm_string *name;
	struct vm_cell *root;
	uint32_t step;
	int status;

	/* Each new option is an HTML option of the select's document, with no attributes and no children. */
	for (step = 0; step < count; step++) {
		name = vm_atom_from_ascii(realm->heap, "option");
		if (name == NULL)
			return ENOMEM;
		option = dom_element_create(select->document, DOM_NS_HTML, name, NULL);
		if (option == NULL)
			return ENOMEM;
		root = &option->node.cell;
		status = vm_heap_add_root(realm->heap, &root);
		if (status != 0)
			return status;
		status = bind_insert(realm, select, &option->node, NULL);
		vm_heap_remove_root(realm->heap, &root);
		if (status != 0)
			return status;
	}

	/* Succeeded: the empty options are at the end of the select. */
	return 0;
}

/* Converts the optional union before resolving current ancestry and insertion location. */
static int
select_insert(
	struct vm_realm *realm,
	struct dom_node *select,
	struct dom_node *incoming,
	vm_value before,
	struct vm_cell **roots)
{
	struct dom_node *reference;
	struct dom_node *parent;
	struct dom_node *node;
	struct dom_element *element;
	int32_t position;
	int32_t offset;
	int status;

	/* A real HTMLElement selects the interface branch; other non-null values convert to long. */
	reference = NULL;
	position = -1;
	if (before != VM_VALUE_UNDEFINED && before != VM_VALUE_NULL) {
		reference = bind_node_of(before);
		if (reference != NULL) {
			/* Foreign elements and non-element Nodes take the numeric union branch. */
			if (reference->type != DOM_ELEMENT) {
				reference = NULL;
			} else {
				element = (struct dom_element *)reference;
				if (element->ns != DOM_NS_HTML)
					reference = NULL;
			}
		}

		/* Number conversion runs once and may replace or adopt the select's entire tree. */
		if (reference == NULL) {
			status = vm_to_int32(realm, before, &position);
			if (status != 0)
				return status;
		}
	}

	/* An incoming ancestor is rejected before testing the supplied reference's membership. */
	node = select->parent;
	while (node != NULL) {
		if (node == incoming) {
			status = bind_throw_dom(realm, "HierarchyRequestError", "The incoming element contains this select.");
			if (status != 0)
				return status;

			/* Succeeded: the VM accepted this native operation exception. */
			return 0;
		}

		/* Continue checking the select's current ancestor chain. */
		node = node->parent;
	}

	/* An element reference must be any current descendant, rather than only an option member. */
	if (reference != NULL) {
		node = reference->parent;
		while (node != NULL && node != select)
			node = node->parent;

		/* A sibling, detached node or the select itself does not supply a descendant reference. */
		if (node != select) {
			status = bind_throw_dom(realm, "NotFoundError", "The reference is not a descendant of this select.");
			if (status != 0)
				return status;

			/* Succeeded: the VM accepted this native operation exception. */
			return 0;
		}

		/* Re-adding an element before itself is a successful mutation-free operation. */
		if (incoming == reference)
			return 0;
	}

	/* Resolve numeric indices against the current native list only after conversion. */
	if (reference == NULL && position >= 0) {
		offset = 0;
		reference = dom_select_option_next(select, NULL);
		while (reference != NULL && offset < position) {
			reference = dom_select_option_next(select, reference);
			offset++;
		}
	}

	/* A group option reference inserts into that option's actual parent; missing indices append. */
	parent = select;
	if (reference != NULL)
		parent = reference->parent;
	roots[4] = &parent->cell;
	if (reference != NULL)
		roots[3] = &reference->cell;
	status = bind_insert(realm, parent, incoming, reference);
	if (status != 0)
		return status;

	/* Succeeded: actual owner adoption and host notifications completed through canonical insertion. */
	return 0;
}

/* Validates actual HTML local identity independently of mutable wrapper prototypes. */
static int
select_html(
	struct dom_node *node,
	int tag)
{
	struct dom_element *element;
	const char *name;
	int actual;

	/* Invalid union operands and non-elements cannot establish a native select-family brand. */
	if (node == NULL || node->type != DOM_ELEMENT)
		return 0;
	element = (struct dom_element *)node;

	/* Namespace and exact case take precedence over the parser's internal folded tag code. */
	if (element->ns != DOM_NS_HTML || element->tag != tag)
		return 0;
	name = dom_tag_name(tag);
	actual = vm_string_equal_ascii(element->local_name, name);

	/* Succeeded: the native brand check has no conversion or callback effects. */
	return actual;
}

/* Releases exactly the root slots registered by the current invocation. */
static void
select_unroot(
	struct vm_heap *heap,
	struct vm_cell **roots,
	unsigned count)
{
	unsigned index;

	/* Root slots protect only the synchronous invocation, leaving no lasting ownership cycle. */
	for (index = 0; index < count; index++) {
		vm_heap_remove_root(heap, &roots[index]);
	}

	/* Succeeded: normal, conversion-failure and host-failure exits share complete cleanup. */
	return;
}

/* Reads default attribute presence while retaining the actual option brand. */
static int
option_default_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *option;
	struct vm_string *attribute;
	int present;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Default reflection observes attribute presence independently of dirty owned state. */
	status = select_this(realm, receiver, DOM_TAG_OPTION, &option);
	if (status != 0)
		return status;
	attribute = dom_attribute_ascii(option, "selected");
	present = 0;
	if (attribute != NULL)
		present = 1;

	/* Succeeded: only the content attribute determines defaultSelected. */
	*result = vm_value_boolean(present);
	return 0;
}

/* Reflects default selection with no user-defined Boolean conversion callbacks. */
static int
option_default_set(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *option;
	struct vm_string *name;
	struct vm_string *empty;
	int selected;
	int status;

	/* Actual option brands are checked before conversion or allocating attribute atoms. */
	*result = VM_VALUE_UNDEFINED;
	status = select_this(realm, receiver, DOM_TAG_OPTION, &option);
	if (status != 0)
		return status;
	selected = vm_to_boolean(js_argument(args, count, 0));
	name = vm_atom_from_ascii(realm->heap, "selected");
	if (name == NULL)
		return ENOMEM;

	/* False removes the attribute without changing dirty owned selectedness. */
	if (!selected) {
		status = dom_element_remove_attribute(option, name);
		if (status != 0)
			return status;

		/* Succeeded: the absent default passes through ordinary attribute hooks. */
		return 0;
	}

	/* Fully allocate the empty Boolean attribute before publishing its committed presence. */
	empty = vm_atom_from_ascii(realm->heap, "");
	if (empty == NULL)
		return ENOMEM;

	/* Publishes the completely allocated default attribute value. */
	status = dom_element_set_attribute(option, name, empty);
	if (status != 0)
		return status;

	/* Succeeded: default presence and clean-state normalization reflect the same DOM mutation. */
	return 0;
}

/* Reads actual owned selectedness without changing a clean default or explicit empty index. */
static int
option_selected_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *option;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Native owned state remains observable after removal or adoption. */
	status = select_this(realm, receiver, DOM_TAG_OPTION, &option);
	if (status != 0)
		return status;

	/* Succeeded: dirty selectedness need not match the default attribute. */
	*result = vm_value_boolean(option->option_selected);
	return 0;
}

/* Writes dirty option selectedness and normalizes actual single-select peers. */
static int
option_selected_set(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *option;
	struct dom_node *owner;
	int selected;
	int status;

	/* The Boolean conversion cannot invoke script or relocate the actual branded option. */
	*result = VM_VALUE_UNDEFINED;
	status = select_this(realm, receiver, DOM_TAG_OPTION, &option);
	if (status != 0)
		return status;
	selected = vm_to_boolean(js_argument(args, count, 0));
	dom_option_set_selected(option, selected, 1);
	owner = dom_option_select(&option->node);
	if (selected && owner != NULL)
		bind_list_reveal_later((struct dom_element *)owner);

	/* Succeeded: selection, dirtiness and current peers are updated without default reflection. */
	return 0;
}

/* Reads the option's place in its select's list of options, 0 when it is in none, with one walk of that list. */
static int
option_index_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *option;
	struct dom_node *select;
	struct dom_node *node;
	int32_t index;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only an actual option has a place in a list. */
	status = select_this(realm, receiver, DOM_TAG_OPTION, &option);
	if (status != 0)
		return status;

	/* The list counts up to this option in tree order; an option outside every list is at 0. */
	index = 0;
	select = dom_option_select(&option->node);
	node = select != NULL ? dom_select_option_next(select, NULL) : NULL;
	while (node != NULL && node != &option->node) {
		/* Refuse an unrepresentable host index rather than overflowing signed arithmetic. */
		if (index == INT32_MAX)
			return EOVERFLOW;
		index++;
		node = dom_select_option_next(select, node);
	}

	/* Succeeded: the place, or 0 for an option its select's list does not hold. */
	*result = vm_value_int32(node != NULL ? index : 0);
	return 0;
}

/* Reads the first selected member of the current native list without causing fallback. */
int
bind_select_index_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *select;
	struct dom_node *node;
	struct dom_element *option;
	int32_t index;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Exact receiver identity precedes all membership and owned-state observations. */
	status = select_this(realm, receiver, DOM_TAG_SELECT, &select);
	if (status != 0)
		return status;

	/* Native membership supplies tree order, regardless of script-visible list overrides. */
	index = 0;
	node = dom_select_option_next(&select->node, NULL);
	while (node != NULL) {
		option = (struct dom_element *)node;
		if (option->option_selected) {
			*result = vm_value_int32(index);
			return 0;
		}

		/* Refuse an unrepresentable host index rather than overflowing signed arithmetic. */
		if (index == INT32_MAX)
			return EOVERFLOW;
		index++;
		node = dom_select_option_next(&select->node, node);
	}

	/* No current member is selected, including explicitly cleared single-select lists. */
	*result = vm_value_int32(-1);
	return 0;
}

/* Converts the proposed index once while explicitly retaining target and conversion argument. */
int
bind_select_index_set(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *select;
	struct dom_element *option;
	struct dom_node *node;
	struct vm_cell *roots[2];
	vm_value argument;
	size_t offset;
	int32_t index;
	int cell;
	int status;

	/* Receiver brands precede numeric conversion and every reentrant tree mutation. */
	*result = VM_VALUE_UNDEFINED;
	status = select_this(realm, receiver, DOM_TAG_SELECT, &select);
	if (status != 0)
		return status;
	argument = js_argument(args, count, 0);
	roots[0] = &select->node.cell;
	roots[1] = NULL;
	cell = vm_value_is_cell(argument);
	if (cell)
		roots[1] = vm_value_as_cell(argument);

	/* Retain both native participants before a valueOf callback can detach and collect them. */
	status = vm_heap_add_root(realm->heap, &roots[0]);
	if (status != 0)
		return status;
	status = vm_heap_add_root(realm->heap, &roots[1]);
	if (status != 0) {
		vm_heap_remove_root(realm->heap, &roots[0]);
		return status;
	}

	/* Current membership is selected only after the single WebIDL long conversion completes. */
	status = vm_to_int32(realm, argument, &index);
	if (status != 0) {
		select_unroot(realm->heap, roots, 2);
		return status;
	}

	/* Explicit index assignment clears all states and only dirties the matching selected member. */
	offset = 0;
	node = dom_select_option_next(&select->node, NULL);
	while (node != NULL) {
		option = (struct dom_element *)node;
		option->option_selected = 0;
		if (index >= 0 && offset == (size_t)index) {
			option->option_selected = 1;
			option->option_dirty = 1;
		}

		/* The pure traversal performs no allocation or callbacks after conversion. */
		offset++;
		node = dom_select_option_next(&select->node, node);
	}

	/* Deliberately skip fallback: invalid or negative indices preserve an empty selected state. */
	dom_note_change(&select->node, DOM_CHANGE_STATE, NULL, NULL);
	bind_list_reveal_later(select);
	select_unroot(realm->heap, roots, 2);

	/* Succeeded: current owned selection is published and both temporary root slots are released. */
	return 0;
}

/* Reports the number of options in a select's list (length). */
static int
select_length_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *select;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The list's current members. */
	status = select_this(realm, receiver, DOM_TAG_SELECT, &select);
	if (status != 0)
		return status;
	status = bind_select_length(realm, select, result);
	if (status != 0)
		return status;

	/* Succeeded: the length. */
	return 0;
}

/* Sets the length of a select's list, as its options collection's length setter does. */
static int
select_length_set(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *select;
	int status;

	/* The receiver is a select. */
	*result = VM_VALUE_UNDEFINED;
	status = select_this(realm, receiver, DOM_TAG_SELECT, &select);
	if (status != 0)
		return status;
	status = bind_select_length_set(realm, &select->node, js_argument(args, count, 0));
	return status;
}

/* Reports the option at an index of a select's list, or null (item). */
static int
select_item(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *select;
	struct dom_node *option;
	struct vm_cell *roots[1];
	uint32_t index;
	int status;

	/* The receiver, and the index. */
	status = select_this(realm, receiver, DOM_TAG_SELECT, &select);
	if (status != 0)
		return status;
	if (count < 1U) {
		status = vm_throw_type_error(realm, "Failed to execute 'item' on 'HTMLSelectElement': 1 argument required, but only 0 present.");
		return status;
	}

	/* The select is kept while valueOf can run script. */
	roots[0] = &select->node.cell;
	status = vm_heap_add_root(realm->heap, &roots[0]);
	if (status != 0)
		return status;
	status = vm_to_uint32(realm, args[0], &index);
	if (status != 0) {
		select_unroot(realm->heap, roots, 1);
		return status;
	}
	*result = VM_VALUE_NULL;
	option = NULL;
	status = bind_select_option(realm, select, index, &option);
	if (status == 0 && option != NULL)
		status = bind_wrap(NULL, option, result);
	select_unroot(realm->heap, roots, 1);
	if (status != 0)
		return status;

	/* Succeeded: the option, or null past the end. */
	return 0;
}

/* Establishes actual native identity independently of wrapper prototypes and expandos. */
static int
select_this(
	struct vm_realm *realm,
	vm_value receiver,
	int tag,
	struct dom_element **element)
{
	struct dom_node *node;
	int actual;
	int status;

	/* A forged or foreign wrapper cannot establish an exact select-family identity. */
	status = bind_this_node(realm, receiver, &node);
	if (status != 0)
		return status;
	actual = select_html(node, tag);
	if (!actual) {
		status = bind_throw_illegal(realm);
		if (status != 0)
			return status;

		/* Succeeded: the VM accepted this native operation exception. */
		return 0;
	}

	/* Succeeded: this exact node supports the requested owned-state accessor. */
	*element = (struct dom_element *)node;
	return 0;
}
