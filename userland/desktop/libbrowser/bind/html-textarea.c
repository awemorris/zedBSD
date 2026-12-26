/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * HTMLTextAreaElement (ws177-p019): its value, the textarea's own text
 * once it was typed or set (the control's dirty value), else its default
 * text (its children's text), as the form control keeps it for painting
 * and submission.  Setting it makes the value the control's own and ends
 * what an input method was composing.  defaultValue is its text
 * children's text; setting it replaces the children with one text node.
 */

#include "bind/internal.h"

#include <errno.h>
#include <string.h>

static int textarea_value_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int textarea_value_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int textarea_text_length_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int textarea_default_value_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int textarea_default_value_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int textarea_this(struct vm_realm *realm, vm_value receiver, struct dom_element **out);
static int textarea_selection_start_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int textarea_selection_start_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int textarea_selection_end_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int textarea_selection_end_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int textarea_selection_direction_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int textarea_selection_direction_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int textarea_select(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int textarea_set_range_text(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int textarea_set_selection_range(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);

/* The textarea's attributes on its prototype.  Constant for the program's life. */
static const struct bind_attribute textarea_attributes[] = {
	{ "defaultValue", textarea_default_value_get, textarea_default_value_set },
	{ "value", textarea_value_get, textarea_value_set },
	{ "textLength", textarea_text_length_get, NULL },
	{ "selectionStart", textarea_selection_start_get, textarea_selection_start_set },
	{ "selectionEnd", textarea_selection_end_get, textarea_selection_end_set },
	{ "selectionDirection", textarea_selection_direction_get, textarea_selection_direction_set },
	{ "form", bind_textarea_form_get, NULL },
	{ "labels", bind_textarea_labels_get, NULL },
	{ NULL, NULL, NULL }
};

/* The selection API's methods.  Constant for the program's life. */
static const struct bind_operation textarea_operations[] = {
	{ "select", 0, textarea_select },
	{ "setRangeText", 1, textarea_set_range_text },
	{ "setSelectionRange", 2, textarea_set_selection_range },
	{ NULL, 0, NULL }
};

/* Only actual textarea nodes receive this prototype; native construction remains illegal. */
const struct bind_interface bind_html_text_area_element_interface = {
	"HTMLTextAreaElement", BIND_HTML_ELEMENT, 0, NULL, textarea_attributes, textarea_operations, NULL
};

/* Reads the textarea's value: its own text, or its default text. */
static int
textarea_value_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct wb_units units;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only an actual textarea. */
	status = textarea_this(realm, receiver, &element);
	if (status != 0)
		return status;

	/* The value the control paints and submits. */
	wb_units_init(&units);
	status = dom_control_value(element, &units);
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}

	/* As a string. */
	status = bind_units(realm, units.data, units.length, result);
	wb_units_release(&units);
	if (status != 0)
		return status;

	/* Succeeded: the value is the script's. */
	return 0;
}

/* Sets the textarea's value, which becomes its own (null is the empty text). */
static int
textarea_value_set(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_string *empty;
	const struct vm_text *text;
	struct wb_units units;
	vm_value argument;
	vm_value string;
	size_t index;
	uint16_t unit;
	int status;

	/* Only an actual textarea, before a conversion that may run script. */
	*result = VM_VALUE_UNDEFINED;
	status = textarea_this(realm, receiver, &element);
	if (status != 0)
		return status;
	argument = js_argument(args, count, 0);

	/* The text: null is the empty one. */
	vm_pin_local(realm->heap, &string);
	if (argument == VM_VALUE_NULL) {
		empty = vm_atom_from_ascii(realm->heap, "");
		if (empty == NULL)
			return ENOMEM;
		string = vm_value_cell(empty);
	} else {
		status = bind_value_to_string(realm, argument, &string);
		if (status != 0)
			return status;
	}

	/* Its units, with CRLF and standalone CR normalized to LF (nothing here collects, so that the string stays where it is). */
	wb_units_init(&units);
	text = vm_text_of(string);
	for (index = 0; index < vm_text_length(text); index++) {
		unit = vm_text_at(text, index);
		if (unit == '\r') {
			if (index + 1 < vm_text_length(text) && vm_text_at(text, index + 1) == '\n')
				index++;
			unit = '\n';
		}
		status = wb_units_append(&units, &unit, 1);
		if (status != 0) {
			wb_units_release(&units);
			return status;
		}
	}

	/* The control's own value from now on. */
	status = dom_input_set_value(element, units.data, units.length);
	wb_units_release(&units);
	if (status != 0)
		return status;

	/* Succeeded: the value is set. */
	return 0;
}

/* Reads the textarea's API value length in UTF-16 code units without copying the string. */
static int
textarea_text_length_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	size_t length;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only an actual textarea. */
	status = textarea_this(realm, receiver, &element);
	if (status != 0)
		return status;

	/* Computes the normalized UTF-16 length directly from control storage or text children. */
	length = dom_textarea_text_length(element);
	*result = vm_value_number((double)length);

	/* Succeeded: returns the UTF-16 code unit count. */
	return 0;
}

/* Reads the textarea's default value: the text of its own text children. */
static int
textarea_default_value_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct wb_units units;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only an actual textarea. */
	status = textarea_this(realm, receiver, &element);
	if (status != 0)
		return status;

	/* The children's text, as a string. */
	wb_units_init(&units);
	status = bind_child_text_content(&element->node, &units);
	if (status == 0)
		status = bind_units(realm, units.data, units.length, result);
	wb_units_release(&units);
	return status;
}

/*
 * Sets the textarea's default value: its children are replaced with one text
 * node (null is the text "null").  The value follows unless it is dirty.
 */
static int
textarea_default_value_set(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_string *text;
	struct wb_units units;
	int status;

	/* Only an actual textarea, before a conversion that may run script. */
	*result = VM_VALUE_UNDEFINED;
	status = textarea_this(realm, receiver, &element);
	if (status != 0)
		return status;
	status = bind_to_string(realm, js_argument(args, count, 0), &text);
	if (status != 0)
		return status;

	/* The frames in the children are unloaded before they go, as for textContent. */
	wb_units_init(&units);
	status = vm_string_append_units(text, &units);
	if (status == 0)
		status = bind_frames_unload(&element->node, 0);
	if (status == 0)
		status = bind_replace_all_text(realm, &element->node, units.data, units.length);
	wb_units_release(&units);
	return status;
}

/* Takes the receiver when it is an actual HTML textarea (exact local name), else throws. */
static int
textarea_this(
	struct vm_realm *realm,
	vm_value receiver,
	struct dom_element **out)
{
	struct dom_node *node;
	struct dom_element *element;
	int same;
	int status;

	/* An element. */
	status = bind_this_node(realm, receiver, &node);
	if (status != 0)
		return status;
	if (node->type != DOM_ELEMENT) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* An HTML textarea by its exact local name. */
	element = (struct dom_element *)node;
	same = vm_string_equal_ascii(element->local_name, "textarea");
	if (element->ns != DOM_NS_HTML || !same) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the textarea. */
	*out = element;
	return 0;
}

/* The selection API's selection_start_get (bind_text_selection). */
static int
textarea_selection_start_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	return bind_text_selection(realm, receiver, 1, BIND_TEXT_START_GET, args, count, result);
}

/* The selection API's selection_start_set (bind_text_selection). */
static int
textarea_selection_start_set(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	return bind_text_selection(realm, receiver, 1, BIND_TEXT_START_SET, args, count, result);
}

/* The selection API's selection_end_get (bind_text_selection). */
static int
textarea_selection_end_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	return bind_text_selection(realm, receiver, 1, BIND_TEXT_END_GET, args, count, result);
}

/* The selection API's selection_end_set (bind_text_selection). */
static int
textarea_selection_end_set(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	return bind_text_selection(realm, receiver, 1, BIND_TEXT_END_SET, args, count, result);
}

/* The selection API's selection_direction_get (bind_text_selection). */
static int
textarea_selection_direction_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	return bind_text_selection(realm, receiver, 1, BIND_TEXT_DIRECTION_GET, args, count, result);
}

/* The selection API's selection_direction_set (bind_text_selection). */
static int
textarea_selection_direction_set(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	return bind_text_selection(realm, receiver, 1, BIND_TEXT_DIRECTION_SET, args, count, result);
}

/* The selection API's select (bind_text_selection). */
static int
textarea_select(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	return bind_text_selection(realm, receiver, 1, BIND_TEXT_SELECT, args, count, result);
}

/* The selection API's set_range_text (bind_text_selection). */
static int
textarea_set_range_text(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	return bind_text_selection(realm, receiver, 1, BIND_TEXT_SET_RANGE_TEXT, args, count, result);
}

/* The selection API's set_selection_range (bind_text_selection). */
static int
textarea_set_selection_range(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	return bind_text_selection(realm, receiver, 1, BIND_TEXT_SET_RANGE, args, count, result);
}
