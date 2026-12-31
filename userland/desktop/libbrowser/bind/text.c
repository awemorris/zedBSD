/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The node interfaces besides Element and Document: CharacterData with
 * Text and Comment, DocumentType and DocumentFragment.
 */

#include "bind/internal.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

static int text_split(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int text_whole_text(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static void text_unroot(struct vm_heap *heap, struct vm_cell **roots, unsigned count);
static int text_this(struct vm_realm *realm, vm_value this_value, struct dom_character_data **text);
static int text_is_text(const struct dom_node *node);
static int text_data_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int text_data_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int text_length(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int text_append_data(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int text_insert_data(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int text_delete_data(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int text_replace_data(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int text_substring_data(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int text_replace_checked(struct vm_realm *realm, const char *operation, struct dom_character_data *text, uint32_t offset, uint32_t length, struct vm_string *data);
static int text_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int comment_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int text_subclass(struct vm_realm *realm, int index, vm_value *result);
static int text_make(struct vm_realm *realm, int type, const vm_value *args, unsigned count, vm_value *result);
static int doctype_this(struct vm_realm *realm, vm_value this_value, struct dom_doctype **doctype);
static int doctype_name(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int doctype_public_id(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int doctype_system_id(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int fragment_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int fragment_get_element_by_id(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/*
 * The attributes of CharacterData, with the element siblings of
 * NonDocumentTypeChildNode.  The table is constant for the life of the
 * program.
 */
static const struct bind_attribute character_data_attributes[] = {
	{ "data", text_data_get, text_data_set },
	{ "length", text_length, NULL },
	{ "previousElementSibling", bind_previous_element_sibling, NULL },
	{ "nextElementSibling", bind_next_element_sibling, NULL },
	{ NULL, NULL, NULL }
};

/*
 * The operations of CharacterData, with ChildNode's remove.  The table is
 * constant for the life of the program.
 */
static const struct bind_operation character_data_operations[] = {
	{ "substringData", 2, text_substring_data },
	{ "appendData", 1, text_append_data },
	{ "insertData", 2, text_insert_data },
	{ "deleteData", 2, text_delete_data },
	{ "replaceData", 3, text_replace_data },
	{ "remove", 0, bind_remove },
	{ "before", 0, bind_before },
	{ "after", 0, bind_after },
	{ "replaceWith", 0, bind_replace_with },
	{ NULL, 0, NULL }
};

/*
 * The CharacterData interface.
 */
const struct bind_interface bind_character_data_interface = {
	"CharacterData", BIND_NODE, 0, NULL, character_data_attributes, character_data_operations, NULL
};

/* The attributes of Text, with Slottable's assignedSlot. */
static const struct bind_attribute text_attributes[] = {
	{ "assignedSlot", bind_assigned_slot_get, NULL },
	{ "wholeText", text_whole_text, NULL },
	{ NULL, NULL, NULL }
};

/* The concrete Text split operation follows current native data and owner graphs. */
static const struct bind_operation text_operations[] = {
	{ "splitText", 1, text_split },
	{ NULL, 0, NULL }
};

/*
 * The Text interface (new Text(data) makes a text node).
 */
const struct bind_interface bind_text_interface = {
	"Text", BIND_CHARACTER_DATA, 0, text_construct, text_attributes, text_operations, NULL
};

/*
 * The Comment interface (new Comment(data) makes a comment).
 */
const struct bind_interface bind_comment_interface = {
	"Comment", BIND_CHARACTER_DATA, 0, comment_construct, NULL, NULL, NULL
};

/*
 * The attributes of DocumentType.  The table is constant for the life of
 * the program.
 */
static const struct bind_attribute doctype_attributes[] = {
	{ "name", doctype_name, NULL },
	{ "publicId", doctype_public_id, NULL },
	{ "systemId", doctype_system_id, NULL },
	{ NULL, NULL, NULL }
};

/*
 * The operations of DocumentType: ChildNode's remove.  The table is
 * constant for the life of the program.
 */
static const struct bind_operation doctype_operations[] = {
	{ "remove", 0, bind_remove },
	{ "before", 0, bind_before },
	{ "after", 0, bind_after },
	{ "replaceWith", 0, bind_replace_with },
	{ NULL, 0, NULL }
};

/*
 * The DocumentType interface.
 */
const struct bind_interface bind_document_type_interface = {
	"DocumentType", BIND_NODE, 0, NULL, doctype_attributes, doctype_operations, NULL
};

/*
 * The attributes of DocumentFragment: ParentNode's.  The table is
 * constant for the life of the program.
 */
static const struct bind_attribute fragment_attributes[] = {
	{ "children", bind_children, NULL },
	{ "firstElementChild", bind_first_element_child_get, NULL },
	{ "lastElementChild", bind_last_element_child_get, NULL },
	{ "childElementCount", bind_child_element_count, NULL },
	{ NULL, NULL, NULL }
};

/*
 * The operations of DocumentFragment: ParentNode's.  The table is
 * constant for the life of the program.
 */
static const struct bind_operation fragment_operations[] = {
	{ "append", 0, bind_append },
	{ "prepend", 0, bind_prepend },
	{ "replaceChildren", 0, bind_replace_children },
	{ "moveBefore", 2, bind_move_before },
	{ "querySelector", 1, bind_query_selector },
	{ "querySelectorAll", 1, bind_query_selector_all },
	{ "getElementById", 1, fragment_get_element_by_id },
	{ NULL, 0, NULL }
};

/*
 * The DocumentFragment interface (new DocumentFragment() makes one).
 */
const struct bind_interface bind_document_fragment_interface = {
	"DocumentFragment", BIND_NODE, 0, fragment_construct, fragment_attributes, fragment_operations, NULL
};

/*
 * Splits genuine native Text while retaining both halves through actual host callbacks.
 */
int
bind_split_text(
	struct vm_realm *realm,
	struct dom_node *node,
	uint32_t offset,
	struct dom_node **created)
{
	struct dom_character_data *text;
	struct dom_node *suffix;
	struct dom_node *parent;
	struct dom_node *next;
	struct bind_window *window;
	struct vm_cell *roots[2];
	const uint16_t *units;
	size_t length;
	unsigned index;
	int status;

	/* Invalid embedding arguments cannot start a split or publish an output. */
	if (realm == NULL ||
	    node == NULL ||
	    created == NULL)
		return EINVAL;

	/* The shared native helper supports only genuine Text in the invoking collector. */
	if ((node->type != DOM_TEXT &&
	     node->type != DOM_CDATA_SECTION) ||
	    node->document->heap != realm->heap)
		return EINVAL;

	/* Both original ownership and a pending suffix survive native allocation and host collection. */
	roots[0] = &node->cell;
	roots[1] = NULL;
	for (index = 0; index < 2U; index++) {
		status = vm_heap_add_root(realm->heap, &roots[index]);
		if (status != 0) {
			text_unroot(realm->heap, roots, index);
			return status;
		}
	}

	/* Current characters determine bounds after the public method's reentrant conversion. */
	text = (struct dom_character_data *)node;
	if (offset > text->data.length) {
		char message[160];

		snprintf(message, sizeof(message),
		    "Failed to execute 'splitText' on 'Text': The offset %u is larger than the Text node's length.",
		    (unsigned)offset);
		status = bind_throw_dom(realm, "IndexSizeError", message);
		text_unroot(realm->heap, roots, 2);
		return status;
	}

	/* Borrowed methods still deliver hooks to the actual current Document owner. */
	window = node->document->view;
	if (window == NULL)
		window = bind_window_of(realm);

	/* An embedding without a binding owner cannot deliver normal DOM environment hooks. */
	if (window == NULL) {
		text_unroot(realm->heap, roots, 2);
		return EINVAL;
	}

	/* Empty suffixes avoid pointer arithmetic on an empty native buffer. */
	length = text->data.length - offset;
	units = NULL;
	if (length != 0)
		units = text->data.data + offset;

	/* Allocate complete suffix data before changing the original tree or characters. */
	suffix = dom_text_create(node->document, units, length);
	if (suffix == NULL) {
		text_unroot(realm->heap, roots, 2);
		return ENOMEM;
	}

	/* Retain the complete suffix before insertion or any host callback can collect. */
	roots[1] = &suffix->cell;

	/* Attached splits repair insertion positions before transferring Text and equal parent points. */
	parent = node->parent;
	next = node->next;
	if (parent != NULL) {
		dom_insert_before(parent, suffix, next);
		dom_split_notify(node->document, node, suffix, offset);
	}

	/* Suffix truncation needs no allocation after the new Text has been inserted. */
	status = bind_character_data_replace(node, offset, text->data.length - offset, NULL, 0);
	if (status != 0) {
		text_unroot(realm->heap, roots, 2);
		return status;
	}

	/* Actual host observers see the complete split and all repaired live boundaries. */
	if (parent != NULL) {
		status = bind_environment_children_mutation(window, parent, &suffix, 1, NULL, 0, node, next);
		if (status != 0) {
			text_unroot(realm->heap, roots, 2);
			return status;
		}

		/* Optional host work retains both halves even if it collects or reports a failure. */
		if (window->host.node_inserted != NULL) {
			status = window->host.node_inserted(window->host.context, suffix);
			if (status != 0) {
				text_unroot(realm->heap, roots, 2);
				return status;
			}
		}
	}

	/* Publish the complete native suffix only after all checked split work succeeds. */
	*created = suffix;
	text_unroot(realm->heap, roots, 2);

	/* Succeeded: the caller receives a same-current-Document native Text suffix. */
	return 0;
}

/* Converts one current split offset while keeping native ownership independent of VM call frames. */
static int
text_split(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_node *created;
	struct bind_window *window;
	struct vm_cell *roots[3];
	uint32_t offset;
	unsigned index;
	int cell;
	int status;

	/* Exact Text branding precedes required arguments and numeric conversion. */
	*result = VM_VALUE_UNDEFINED;
	node = bind_node_of(receiver);
	if (node == NULL ||
	    (node->type != DOM_TEXT &&
	     node->type != DOM_CDATA_SECTION)) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* A missing required offset cannot enter observable numeric conversion. */
	if (count < 1U) {
		status = vm_throw_type_error(realm, "Text.splitText requires an offset.");
		return status;
	}

	/* Foreign collector cells cannot be retained by these root slots. */
	if (node->document->heap != realm->heap)
		return EINVAL;

	/* Register genuine node, conversion input and pending suffix before any reentrant work. */
	roots[0] = &node->cell;
	roots[1] = NULL;
	roots[2] = NULL;
	cell = vm_value_is_cell(args[0]);
	if (cell)
		roots[1] = vm_value_as_cell(args[0]);

	/* Conversion may remove or adopt the only otherwise reachable original Text. */
	for (index = 0; index < 3U; index++) {
		status = vm_heap_add_root(realm->heap, &roots[index]);
		if (status != 0) {
			text_unroot(realm->heap, roots, index);
			return status;
		}
	}

	/* Resolve actual current data and owner only after one unsigned offset conversion. */
	status = vm_to_uint32(realm, args[0], &offset);
	if (status != 0) {
		text_unroot(realm->heap, roots, 3);
		return status;
	}

	/* Split the genuine Text using its post-conversion data and owner. */
	status = bind_split_text(realm, node, offset, &created);
	if (status != 0) {
		text_unroot(realm->heap, roots, 3);
		return status;
	}

	/* Keep a detached returned suffix alive during wrapper allocation. */
	roots[2] = &created->cell;

	/* The actual current Document chooses the returned suffix's binding prototype. */
	window = bind_window_of(realm);
	status = bind_wrap(window, created, result);
	text_unroot(realm->heap, roots, 3);
	if (status != 0)
		return status;

	/* Succeeded: one genuine new Text wrapper is returned with no temporary root slots. */
	return 0;
}

/* Releases only the successfully registered temporary native root slots. */
static void
text_unroot(
	struct vm_heap *heap,
	struct vm_cell **roots,
	unsigned count)
{
	/* Reverse registration order keeps partial construction cleanup deterministic. */
	while (count != 0) {
		count--;
		vm_heap_remove_root(heap, &roots[count]);
	}

	/* Succeeded: the embedding holds no root slot on this returned C stack. */
	return;
}

/* Finds the text or comment node a method's this value stands for, throwing a TypeError otherwise. */
static int
text_this(
	struct vm_realm *realm,
	vm_value this_value,
	struct dom_character_data **text)
{
	struct dom_node *node;
	int status;

	/* The node, which must be character data. */
	node = bind_node_of(this_value);
	if (node == NULL ||
	    (node->type != DOM_TEXT &&
	     node->type != DOM_CDATA_SECTION &&
	     node->type != DOM_PROCESSING_INSTRUCTION &&
	     node->type != DOM_COMMENT)) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the node is found. */
	*text = (struct dom_character_data *)node;
	return 0;
}

/* Tells whether a node is a Text or a CDATA section, which wholeText joins. */
static int
text_is_text(
	const struct dom_node *node)
{
	/* Comments and processing instructions break a run of text. */
	if (node == NULL)
		return 0;
	if (node->type != DOM_TEXT && node->type != DOM_CDATA_SECTION)
		return 0;

	/* Succeeded: the node is text. */
	return 1;
}

/* Reports the text of the node and the text nodes that touch it on both sides, in tree order (wholeText). */
static int
text_whole_text(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct dom_character_data *data;
	struct dom_node *node;
	struct dom_node *walk;
	struct vm_string *string;
	struct wb_units units;
	int is_text;
	int error;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The receiver must be text, not just character data. */
	node = bind_node_of(this_value);
	is_text = text_is_text(node);
	if (!is_text) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* The first node of the run. */
	walk = node;
	for (;;) {
		is_text = text_is_text(walk->previous);
		if (!is_text)
			break;
		walk = walk->previous;
	}

	/* Each node's characters, forward to the end of the run. */
	wb_units_init(&units);
	error = 0;
	while (error == 0) {
		is_text = text_is_text(walk);
		if (!is_text)
			break;
		data = (const struct dom_character_data *)walk;
		error = wb_units_append(&units, data->data.data, data->data.length);
		walk = walk->next;
	}

	/* The joined characters as a string. */
	string = NULL;
	if (error == 0)
		string = vm_string_from_units(realm->heap, units.data, units.length);
	wb_units_release(&units);
	if (error != 0)
		return error;
	if (string == NULL)
		return ENOMEM;

	/* Succeeded: the whole text is reported. */
	*result = vm_value_cell(string);
	return 0;
}

/* Reports the node's characters (data). */
static int
text_data_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_character_data *text;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The node. */
	status = text_this(realm, this_value, &text);
	if (status != 0)
		return status;

	/* Its characters as a string. */
	status = bind_units(realm, text->data.data, text->data.length, result);
	if (status != 0)
		return status;

	/* Succeeded: the data is reported. */
	return 0;
}

/* Replaces the node's characters (data; null is the empty string). */
static int
text_data_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_character_data *text;
	struct wb_units units;
	vm_value value;
	int status;

	/* The node. */
	*result = VM_VALUE_UNDEFINED;
	status = text_this(realm, this_value, &text);
	if (status != 0)
		return status;

	/* The new characters. */
	value = js_argument(args, count, 0);
	wb_units_init(&units);
	if (value != VM_VALUE_NULL) {
		status = bind_value_to_units(realm, value, &units);
		if (status != 0) {
			wb_units_release(&units);
			return status;
		}
	}

	/* The node takes them, and its observers hear of it. */
	status = bind_character_data_replace(&text->node, 0, text->data.length, units.data, units.length);
	wb_units_release(&units);
	if (status != 0)
		return status;

	/* Succeeded: the data is set. */
	return 0;
}

/* Reports how many UTF-16 code units the node holds (length). */
static int
text_length(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_character_data *text;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The node. */
	status = text_this(realm, this_value, &text);
	if (status != 0)
		return status;

	/* Succeeded: the count is reported. */
	*result = vm_value_number((double)text->data.length);
	return 0;
}

/* Adds a string's characters at the end of the node's (appendData). */
static int
text_append_data(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_character_data *text;
	struct wb_units units;
	int status;

	/* The node. */
	*result = VM_VALUE_UNDEFINED;
	status = text_this(realm, this_value, &text);
	if (status != 0)
		return status;

	/* The string's characters at the end. */
	wb_units_init(&units);
	status = bind_value_to_units(realm, js_argument(args, count, 0), &units);
	if (status == 0)
		status = bind_character_data_replace(&text->node, text->data.length, 0, units.data, units.length);
	wb_units_release(&units);
	if (status != 0)
		return status;

	/* Succeeded: the characters are appended. */
	return 0;
}

/*
 * Replaces an interval of the characters of a text-like node, and tells the observers
 * that watch the node (the "replace data" steps).
 *
 * The old characters are copied only for an observer that asks for them, and a node
 * nobody watches costs nothing more than the replacement itself.
 */
int
bind_character_data_replace(
	struct dom_node *node,
	size_t offset,
	size_t count,
	const uint16_t *units,
	size_t length)
{
	struct dom_character_data *text;
	struct vm_string *old_value;
	int interest;
	int status;

	/* A node nobody watches is just replaced. */
	interest = bind_mutation_character_interest(node);
	if (interest == 0) {
		status = dom_text_replace(node, offset, count, units, length);
		if (status != 0)
			return status;
		status = bind_notify_style_parent(node->parent);
		if (status != 0)
			return status;
		return 0;
	}

	/* The characters before the change, for an observer that asks for them. */
	old_value = NULL;
	if (interest == 2) {
		text = (struct dom_character_data *)node;
		old_value = vm_string_fixed_units(node->document->heap, text->data.data, text->data.length);
		if (old_value == NULL)
			return ENOMEM;
	}

	/* The characters change, and then the observers get their records. */
	status = dom_text_replace(node, offset, count, units, length);
	if (status != 0)
		return status;
	status = bind_environment_character_mutation(node->document, node, old_value);
	if (status != 0)
		return status;
	status = bind_notify_style_parent(node->parent);
	if (status != 0)
		return status;

	/* Succeeded: the characters are replaced and every interested observer holds a record. */
	return 0;
}

/* Checks an offset against the node's current length and replaces the interval with a string's characters. */
static int
text_replace_checked(
	struct vm_realm *realm,
	const char *operation,
	struct dom_character_data *text,
	uint32_t offset,
	uint32_t length,
	struct vm_string *data)
{
	struct wb_units units;
	size_t count;
	int status;

	/* Conversions may have changed the node, so the bounds are those of now. */
	if (offset > text->data.length) {
		char message[160];

		snprintf(message, sizeof(message),
		    "Failed to execute '%s' on 'CharacterData': The offset %u is greater than the node's length (%lu).",
		    operation, (unsigned)offset, (unsigned long)text->data.length);
		status = bind_throw_dom(realm, "IndexSizeError", message);
		return status;
	}

	/* An interval that runs past the end stops at the end. */
	count = length;
	if (count > text->data.length - offset)
		count = text->data.length - offset;

	/* The replacement characters. */
	wb_units_init(&units);
	if (data != NULL) {
		status = vm_string_append_units(data, &units);
		if (status != 0) {
			wb_units_release(&units);
			return status;
		}
	}

	/* The node takes them. */
	status = bind_character_data_replace(&text->node, offset, count, units.data, units.length);
	wb_units_release(&units);
	if (status != 0)
		return status;

	/* Succeeded: the interval is replaced. */
	return 0;
}

/* Reads a required offset and, when wanted, a count and a string, in the order the arguments were given. */
static int
text_insert_data(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_character_data *text;
	struct vm_string *data;
	uint32_t offset;
	int status;

	/* The node and the required arguments. */
	*result = VM_VALUE_UNDEFINED;
	status = text_this(realm, this_value, &text);
	if (status != 0)
		return status;
	if (count < 2U) {
		status = vm_throw_type_error(realm, "CharacterData.insertData requires an offset and data.");
		return status;
	}

	/* The offset and the string, converted in order. */
	status = vm_to_uint32(realm, args[0], &offset);
	if (status != 0)
		return status;
	status = bind_to_string(realm, args[1], &data);
	if (status != 0)
		return status;

	/* Nothing is deleted, and the string goes in at the offset. */
	status = text_replace_checked(realm, "insertData", text, offset, 0, data);
	if (status != 0)
		return status;

	/* Succeeded: the data is inserted. */
	return 0;
}

/* Removes an interval of the node's characters (deleteData). */
static int
text_delete_data(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_character_data *text;
	uint32_t offset;
	uint32_t length;
	int status;

	/* The node and the required arguments. */
	*result = VM_VALUE_UNDEFINED;
	status = text_this(realm, this_value, &text);
	if (status != 0)
		return status;
	if (count < 2U) {
		status = vm_throw_type_error(realm, "CharacterData.deleteData requires an offset and a count.");
		return status;
	}

	/* The offset and the count, converted in order. */
	status = vm_to_uint32(realm, args[0], &offset);
	if (status != 0)
		return status;
	status = vm_to_uint32(realm, args[1], &length);
	if (status != 0)
		return status;

	/* The interval goes. */
	status = text_replace_checked(realm, "deleteData", text, offset, length, NULL);
	if (status != 0)
		return status;

	/* Succeeded: the interval is deleted. */
	return 0;
}

/* Replaces an interval of the node's characters with a string (replaceData). */
static int
text_replace_data(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_character_data *text;
	struct vm_string *data;
	uint32_t offset;
	uint32_t length;
	int status;

	/* The node and the required arguments. */
	*result = VM_VALUE_UNDEFINED;
	status = text_this(realm, this_value, &text);
	if (status != 0)
		return status;
	if (count < 3U) {
		status = vm_throw_type_error(realm, "CharacterData.replaceData requires an offset, a count and data.");
		return status;
	}

	/* The offset, the count and the string, converted in order. */
	status = vm_to_uint32(realm, args[0], &offset);
	if (status != 0)
		return status;
	status = vm_to_uint32(realm, args[1], &length);
	if (status != 0)
		return status;
	status = bind_to_string(realm, args[2], &data);
	if (status != 0)
		return status;

	/* The interval is replaced. */
	status = text_replace_checked(realm, "replaceData", text, offset, length, data);
	if (status != 0)
		return status;

	/* Succeeded: the interval is replaced. */
	return 0;
}

/* Reports an interval of the node's characters (substringData). */
static int
text_substring_data(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_character_data *text;
	uint32_t offset;
	uint32_t length;
	size_t take;
	int status;

	/* The node and the required arguments. */
	*result = VM_VALUE_UNDEFINED;
	status = text_this(realm, this_value, &text);
	if (status != 0)
		return status;
	if (count < 2U) {
		status = vm_throw_type_error(realm, "CharacterData.substringData requires an offset and a count.");
		return status;
	}

	/* The offset and the count, converted in order. */
	status = vm_to_uint32(realm, args[0], &offset);
	if (status != 0)
		return status;
	status = vm_to_uint32(realm, args[1], &length);
	if (status != 0)
		return status;

	/* Conversions may have changed the node, so the bounds are those of now. */
	if (offset > text->data.length) {
		char message[160];

		snprintf(message, sizeof(message),
		    "Failed to execute 'substringData' on 'CharacterData': The offset %u is greater than the node's length (%lu).",
		    (unsigned)offset, (unsigned long)text->data.length);
		status = bind_throw_dom(realm, "IndexSizeError", message);
		return status;
	}

	/* An interval that runs past the end stops at the end. */
	take = length;
	if (take > text->data.length - offset)
		take = text->data.length - offset;
	status = bind_units(realm, text->data.data + offset, take, result);
	if (status != 0)
		return status;

	/* Succeeded: the characters are reported. */
	return 0;
}

/* Makes a text node of the window's document (new Text(data)). */
static int
text_construct(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(this_value);

	/* A text node with the data. */
	status = text_make(realm, DOM_TEXT, args, count, result);
	if (status != 0)
		return status;
	status = text_subclass(realm, BIND_TEXT, result);
	if (status != 0)
		return status;

	/* Succeeded: the node is reported. */
	return 0;
}

/* Makes a comment of the window's document (new Comment(data)). */
static int
comment_construct(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(this_value);

	/* A comment with the data. */
	status = text_make(realm, DOM_COMMENT, args, count, result);
	if (status != 0)
		return status;
	status = text_subclass(realm, BIND_COMMENT, result);
	if (status != 0)
		return status;

	/* Succeeded: the node is reported. */
	return 0;
}

/* Gives a node just constructed the prototype new.target asks for, or its interface's (class Label extends Text). */
static int
text_subclass(
	struct vm_realm *realm,
	int index,
	vm_value *result)
{
	struct vm_object *prototype;
	vm_value made;
	size_t mark;
	int status;

	/* Keeps in a slot what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &made);
	made = *result;

	/* The prototype, which a script's getter may give. */
	status = vm_construct_prototype(realm, realm->new_target, bind_window_of(realm)->prototypes[index], &prototype);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	vm_object_put_prototype(realm->heap, vm_object_now(vm_object_of(made)), prototype);

	/* Succeeded: the node is of the subclass. */
	*result = made;
	return vm_pin_return(realm->heap, mark, 0);
}

/* Makes a text node or a comment of the window's document from an optional data argument. */
static int
text_make(
	struct vm_realm *realm,
	int type,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_node *node;
	struct wb_units units;
	vm_value value;
	int status;

	/* The data: the argument's string, or empty. */
	window = bind_window_of(realm);
	value = js_argument(args, count, 0);
	wb_units_init(&units);
	if (value != VM_VALUE_UNDEFINED) {
		status = bind_value_to_units(realm, value, &units);
		if (status != 0) {
			wb_units_release(&units);
			return status;
		}
	}

	/* The node. */
	if (type == DOM_TEXT) {
		node = dom_text_create(window->document, units.data, units.length);
	} else {
		node = dom_comment_create(window->document, units.data, units.length);
	}

	/* The characters are in the node now. */
	wb_units_release(&units);
	if (node == NULL)
		return ENOMEM;

	/* Its object. */
	status = bind_wrap(window, node, result);
	if (status != 0)
		return status;

	/* Succeeded: the node is made. */
	return 0;
}

/* Finds the DOCTYPE a method's this value stands for, throwing a TypeError otherwise. */
static int
doctype_this(
	struct vm_realm *realm,
	vm_value this_value,
	struct dom_doctype **doctype)
{
	struct dom_node *node;
	int status;

	/* The node, which must be a DOCTYPE. */
	node = bind_node_of(this_value);
	if (node == NULL || node->type != DOM_DOCUMENT_TYPE) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the DOCTYPE is found. */
	*doctype = (struct dom_doctype *)node;
	return 0;
}

/* Reports the DOCTYPE's name (name). */
static int
doctype_name(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_doctype *doctype;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The DOCTYPE. */
	status = doctype_this(realm, this_value, &doctype);
	if (status != 0)
		return status;

	/* Succeeded: the name is reported. */
	*result = vm_value_cell(doctype->name);
	return 0;
}

/* Reports the DOCTYPE's public identifier (publicId). */
static int
doctype_public_id(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_doctype *doctype;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The DOCTYPE. */
	status = doctype_this(realm, this_value, &doctype);
	if (status != 0)
		return status;

	/* Succeeded: the identifier is reported. */
	*result = vm_value_cell(doctype->public_id);
	return 0;
}

/* Reports the DOCTYPE's system identifier (systemId). */
static int
doctype_system_id(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_doctype *doctype;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The DOCTYPE. */
	status = doctype_this(realm, this_value, &doctype);
	if (status != 0)
		return status;

	/* Succeeded: the identifier is reported. */
	*result = vm_value_cell(doctype->system_id);
	return 0;
}

/* Makes an empty fragment of the window's document (new DocumentFragment()). */
static int
fragment_construct(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_node *fragment;
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The fragment. */
	window = bind_window_of(realm);
	fragment = dom_fragment_create(window->document);
	if (fragment == NULL)
		return ENOMEM;

	/* Its object. */
	status = bind_wrap(window, fragment, result);
	if (status != 0)
		return status;
	status = text_subclass(realm, BIND_DOCUMENT_FRAGMENT, result);
	if (status != 0)
		return status;

	/* Succeeded: the fragment is made. */
	return 0;
}

/* Finds an element by id below a fragment, a template's contents or a shadow root. */
static int
fragment_get_element_by_id(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;

	/* The fragment. */
	node = bind_node_of(this_value);
	if (node == NULL || node->type != DOM_DOCUMENT_FRAGMENT)
		return bind_throw_illegal(realm);

	/* The element, or null. */
	return bind_element_by_id(realm, node, args, count, result);
}
