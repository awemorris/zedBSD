/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* Input reflection separates default attributes from the control's owned text value. */

#include "bind/internal.h"
#include "css/css.h"

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Current value modes distinguish owned text, reflected defaults and empty file state. */
enum input_value_mode {
	INPUT_VALUE,
	INPUT_DEFAULT,
	INPUT_DEFAULT_ON,
	INPUT_FILENAME
};

static int input_name_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int input_name_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int input_type_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int input_type_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int input_default_value_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int input_default_value_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int input_value_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int input_value_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int input_value_as_date_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int input_value_as_date_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int input_value_as_number_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int input_value_as_number_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int input_step_up(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int input_step_down(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int input_form_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int input_list_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int input_width_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int input_width_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int input_height_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int input_height_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int input_size_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int input_size_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);

static int input_checked_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int input_checked_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);

static int input_disabled_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int input_disabled_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int input_indeterminate_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int input_indeterminate_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int input_selection_start_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int input_selection_start_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int input_selection_end_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int input_selection_end_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int input_selection_direction_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int input_selection_direction_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int input_select(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int input_set_range_text(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int input_set_selection_range(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);

/* Canonical type keywords are constant and preserve exact invalid/missing text fallback. */
static const char *const input_types[] = {
	"hidden", "text", "search", "tel", "url", "email", "password",
	"date", "month", "week", "time", "datetime-local", "number", "range",
	"color", "checkbox", "radio", "file", "submit", "image", "reset", "button"
};

/* Attributes are installed on the native prototype, keeping content and dirty state distinct. */
static const struct bind_attribute input_attributes[] = {
	{ "name", input_name_get, input_name_set },
	{ "type", input_type_get, input_type_set },
	{ "defaultValue", input_default_value_get, input_default_value_set },
	{ "value", input_value_get, input_value_set },
	{ "valueAsDate", input_value_as_date_get, input_value_as_date_set },
	{ "valueAsNumber", input_value_as_number_get, input_value_as_number_set },
	{ "form", input_form_get, NULL },
	{ "labels", bind_input_labels_get, NULL },
	{ "list", input_list_get, NULL },
	{ "width", input_width_get, input_width_set },
	{ "height", input_height_get, input_height_set },
	{ "size", input_size_get, input_size_set },
	{ "formAction", bind_input_form_action_get, bind_input_form_action_set },
	{ "formEnctype", bind_input_form_enctype_get, bind_input_form_enctype_set },
	{ "formMethod", bind_input_form_method_get, bind_input_form_method_set },
	{ "formNoValidate", bind_input_form_no_validate_get, bind_input_form_no_validate_set },
	{ "formTarget", bind_input_form_target_get, bind_input_form_target_set },
	{ "checked", input_checked_get, input_checked_set },
	{ "disabled", input_disabled_get, input_disabled_set },
	{ "indeterminate", input_indeterminate_get, input_indeterminate_set },
	{ "selectionStart", input_selection_start_get, input_selection_start_set },
	{ "selectionEnd", input_selection_end_get, input_selection_end_set },
	{ "selectionDirection", input_selection_direction_get, input_selection_direction_set },
	{ NULL, NULL, NULL }
};

/* The stepping and selection methods.  Constant for the program's life. */
static const struct bind_operation input_operations[] = {
	{ "stepDown", 0, input_step_down },
	{ "stepUp", 0, input_step_up },
	{ "select", 0, input_select },
	{ "setRangeText", 1, input_set_range_text },
	{ "setSelectionRange", 2, input_set_selection_range },
	{ NULL, 0, NULL }
};

/* Only actual input nodes receive this prototype; native construction remains illegal. */
const struct bind_interface bind_html_input_element_interface = {
	"HTMLInputElement", BIND_HTML_ELEMENT, 0, NULL, input_attributes, input_operations, NULL
};

static int input_this(struct vm_realm *realm, vm_value receiver, struct dom_element **out);
static int input_attribute_get(struct vm_realm *realm, vm_value receiver, const char *name, vm_value *result);
static int input_attribute_set(struct vm_realm *realm, vm_value receiver, const char *name, const vm_value *args, unsigned count, vm_value *result);
static const char *input_type(const struct dom_element *element);
static enum input_value_mode input_mode(const char *type);
static int input_current_value(struct dom_element *element, const char *type, struct wb_units *units);
static int input_value_write(struct dom_element *element, const char *type, struct wb_units *units);
static int input_number_now(struct dom_element *element, const char *type, int kind, double *number);
static int input_step(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, int up, vm_value *result);
static int input_sanitize(const struct dom_element *element, const char *type, struct wb_units *units);
static int input_dimension_get(struct vm_realm *realm, vm_value receiver, const char *name, vm_value *result);
static int input_has_list(const char *type);

/* Reads the input's name content attribute through its native brand. */
static int
input_name_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The common reflection path preserves DOM ownership and conversion failures. */
	status = input_attribute_get(realm, receiver, "name", result);
	if (status != 0)
		return status;

	/* Succeeded: the actual input's name attribute is observed. */
	return 0;
}

/* Reflects the input's name content attribute through its native brand. */
static int
input_name_set(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The common reflection path preserves DOM ownership and conversion failures. */
	status = input_attribute_set(realm, receiver, "name", args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: the actual input's name attribute is updated. */
	return 0;
}

/* Reflects the input's type content attribute through its native brand. */
static int
input_type_set(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The common reflection path preserves DOM ownership and conversion failures. */
	status = input_attribute_set(realm, receiver, "type", args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: the actual input's type attribute is updated. */
	return 0;
}

/* Reads the input's value content attribute through its native brand. */
static int
input_default_value_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The common reflection path preserves DOM ownership and conversion failures. */
	status = input_attribute_get(realm, receiver, "value", result);
	if (status != 0)
		return status;

	/* Succeeded: the actual input's value attribute is observed. */
	return 0;
}

/* Reflects the input's value content attribute through its native brand. */
static int
input_default_value_set(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The common reflection path preserves DOM ownership and conversion failures. */
	status = input_attribute_set(realm, receiver, "value", args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: the actual input's value attribute is updated. */
	return 0;
}

/* Reports the canonical enumerated type without changing its raw content attribute. */
static int
input_type_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	const char *type;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A borrowed getter requires actual input namespace and local case. */
	status = input_this(realm, receiver, &element);
	if (status != 0)
		return status;
	type = input_type(element);
	status = bind_string(realm, type, result);
	if (status != 0)
		return status;

	/* Succeeded: the raw attribute retains its original spelling independently. */
	return 0;
}

/* Reads a selected value mode, sanitizing simple text without changing its default attribute. */
static int
input_value_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_string *attribute;
	struct wb_units units;
	const char *type;
	enum input_value_mode mode;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Branding precedes every native-state observation. */
	status = input_this(realm, receiver, &element);
	if (status != 0)
		return status;
	type = input_type(element);
	mode = input_mode(type);

	/* No selected-file service exists; script cannot synthesize a filename. */
	if (mode == INPUT_FILENAME) {
		status = bind_string(realm, "", result);
		if (status != 0)
			return status;
		return 0;
	}

	/* Default and default/on modes always follow the current no-namespace attribute. */
	if (mode != INPUT_VALUE) {
		attribute = dom_attribute_ascii(element, "value");
		if (attribute != NULL) {
			*result = vm_value_cell(attribute);
			return 0;
		}

		/* An absent radio or checkbox value uses the historical on keyword. */
		if (mode == INPUT_DEFAULT_ON) {
			status = bind_string(realm, "on", result);
		} else {
			status = bind_string(realm, "", result);
		}

		/* Refuse to publish a failed string allocation as a valid default value. */
		if (status != 0)
			return status;
		return 0;
	}

	/* Existing dirty storage is shared with painting and form submission. */
	wb_units_init(&units);
	status = input_current_value(element, type, &units);
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}
	status = bind_units(realm, units.data, units.length, result);
	wb_units_release(&units);
	if (status != 0)
		return status;

	/* Succeeded: a clean default or dirty owned text value is exposed as UTF-16. */
	return 0;
}

/* Converts once before selecting the current mode and updating owned or reflected value. */
static int
input_value_set(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_string *text;
	struct vm_string *name;
	struct vm_cell *roots[2];
	struct wb_units units;
	vm_value argument;
	const char *type;
	enum input_value_mode mode;
	size_t index;
	unsigned registered;
	uint16_t unit;
	int status;

	/* Native receiver identity is established before a potentially mutating conversion. */
	*result = VM_VALUE_UNDEFINED;
	status = input_this(realm, receiver, &element);
	if (status != 0)
		return status;
	argument = js_argument(args, count, 0);

	/* The legacy null-to-empty conversion applies to value only. */
	if (argument == VM_VALUE_NULL) {
		text = vm_atom_from_ascii(realm->heap, "");
		if (text == NULL)
			return ENOMEM;
	} else {
		status = bind_to_string(realm, argument, &text);
		if (status != 0)
			return status;
	}

	/* User conversion may change type, so select the mode only afterward. */
	type = input_type(element);
	mode = input_mode(type);
	if (mode == INPUT_FILENAME) {
		if (text->length != 0) {
			status = bind_throw_dom(realm, "InvalidStateError", "File input value must be empty.");
			return status;
		}

		/* Empty file value has no selected files or owned text to expose. */
		return 0;
	}

	/* Reflected value modes update the actual attribute without setting a text dirty flag. */
	if (mode != INPUT_VALUE) {
		/* Text is not yet owned by the DOM while the attribute atom allocates. */
		roots[0] = &text->cell;
		roots[1] = NULL;
		registered = 0;
		for (index = 0; index < 2U; index++) {
			status = vm_heap_add_root(realm->heap, &roots[index]);
			if (status != 0)
				goto cleanup;
			registered++;
		}

		/* The freshly allocated attribute atom also needs a registered slot. */
		name = vm_atom_from_ascii(realm->heap, "value");
		if (name == NULL) {
			status = ENOMEM;
			goto cleanup;
		}

		/* The actual DOM mutation takes ownership before temporary roots leave. */
		roots[1] = &name->cell;
		status = dom_element_set_attribute(element, name, text);

cleanup:
		while (registered != 0) {
			registered--;
			vm_heap_remove_root(realm->heap, &roots[registered]);
		}

		/* Failed publication leaves the previous reflected value intact. */
		if (status != 0)
			return status;
		return 0;
	}

	/* Preserve every UTF-16 unit except the selected simple-text newline sanitization. */
	wb_units_init(&units);
	for (index = 0; index < text->length; index++) {
		unit = vm_string_at(text, index);
		status = wb_units_append(&units, &unit, 1);
		if (status != 0) {
			wb_units_release(&units);
			return status;
		}
	}

	/* Prepared owned storage avoids modifying the old value on an allocation failure. */
	status = input_value_write(element, type, &units);
	wb_units_release(&units);
	if (status != 0)
		return status;

	/* Succeeded: owned value and dirty state changed without creating a default attribute. */
	return 0;
}

/* Reports the current ordinary-tree form owner in the input's actual relevant realm. */
static int
input_form_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct dom_element *owner;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Form ownership never comes from a script property or prototype lookalike. */
	status = input_this(realm, receiver, &element);
	if (status != 0)
		return status;
	owner = dom_form_owner(element);
	if (owner == NULL) {
		*result = VM_VALUE_NULL;
		return 0;
	}

	/* Actual ownership selects the correct wrapper even through another realm's getter. */
	status = bind_wrap(NULL, &owner->node, result);
	if (status != 0)
		return status;

	/* Succeeded: the value is this input's current ordinary form owner. */
	return 0;
}

/* Rejects foreign nodes and uppercase XML input identities before accessing state. */
static int
input_this(
	struct vm_realm *realm,
	vm_value receiver,
	struct dom_element **out)
{
	struct dom_node *node;
	struct dom_element *element;
	int same;
	int status;

	/* Only an actual DOM Element carries the required local name and namespace. */
	status = bind_this_node(realm, receiver, &node);
	if (status != 0)
		return status;
	if (node->type != DOM_ELEMENT) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Exact local case matters in XML even though internal tag enums fold names. */
	element = (struct dom_element *)node;
	same = vm_string_equal_ascii(element->local_name, "input");
	if (element->ns != DOM_NS_HTML || !same) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the actual input's native storage is accessible to this operation. */
	*out = element;
	return 0;
}

/* Observes one raw content attribute with absence represented by the empty string. */
static int
input_attribute_get(
	struct vm_realm *realm,
	vm_value receiver,
	const char *name,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_string *text;
	int status;

	/* The common accessor does not trust a receiver's prototype chain. */
	status = input_this(realm, receiver, &element);
	if (status != 0)
		return status;
	text = dom_attribute_ascii(element, name);
	if (text != NULL) {
		*result = vm_value_cell(text);
		return 0;
	}

	/* Absence does not create a new attribute or dirty value state. */
	status = bind_string(realm, "", result);
	if (status != 0)
		return status;

	/* Succeeded: raw default and reflected properties remain distinct from owned text. */
	return 0;
}

/* Uses the ordinary DOM mutation path after one branded DOMString conversion. */
static int
input_attribute_set(
	struct vm_realm *realm,
	vm_value receiver,
	const char *name,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_string *attribute;
	struct vm_string *text;
	struct vm_cell *roots[2];
	unsigned index;
	unsigned registered;
	int status;

	/* A receiver error must precede every user-provided argument side effect. */
	*result = VM_VALUE_UNDEFINED;
	status = input_this(realm, receiver, &element);
	if (status != 0)
		return status;
	status = bind_to_string(realm, js_argument(args, count, 0), &text);
	if (status != 0)
		return status;

	/* Converted text remains live while creating and publishing the attribute. */
	roots[0] = &text->cell;
	roots[1] = NULL;
	registered = 0;
	for (index = 0; index < 2U; index++) {
		status = vm_heap_add_root(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;
		registered++;
	}

	/* The constant name allocates only after the converted value has a root. */
	attribute = vm_atom_from_ascii(realm->heap, name);
	if (attribute == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* The second root retains the name through ordinary DOM mutation. */
	roots[1] = &attribute->cell;

	/* Generation invalidation and live collection names follow the real attribute. */
	status = dom_element_set_attribute(element, attribute, text);

cleanup:
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* Failed mutation cannot be reported as a successful reflection. */
	if (status != 0)
		return status;

	/* Succeeded: reflected views and actual HTML attributes now agree. */
	return 0;
}

/* Gives the datalist the list attribute names (list), or null: the first element of the input's tree with that id, if it is a datalist. */
static int
input_list_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct dom_element *candidate;
	struct dom_node *root;
	struct dom_node *walk;
	struct vm_string *reference;
	struct vm_string *id;
	const char *type;
	int listed;
	int same;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only the types that offer suggestions have a list. */
	status = input_this(realm, receiver, &element);
	if (status != 0)
		return status;
	*result = VM_VALUE_NULL;
	type = input_type(element);
	listed = input_has_list(type);
	if (!listed)
		return 0;
	reference = dom_attribute_ascii(element, "list");
	if (reference == NULL || reference->length == 0)
		return 0;

	/* The first element in tree order with the id decides, whether it is a datalist or not. */
	for (root = &element->node; root->parent != NULL; root = root->parent)
		;
	for (walk = root; walk != NULL; walk = bind_following(walk, root)) {
		if (walk->type != DOM_ELEMENT)
			continue;
		candidate = (struct dom_element *)walk;
		id = dom_attribute_ascii(candidate, "id");
		if (id == NULL)
			continue;
		same = vm_string_equal(id, reference);
		if (same)
			break;
	}
	if (walk == NULL)
		return 0;
	candidate = (struct dom_element *)walk;
	if (candidate->ns != DOM_NS_HTML || candidate->tag != DOM_TAG_DATALIST)
		return 0;

	/* Succeeded: the datalist. */
	status = bind_wrap(NULL, walk, result);
	return status;
}

/* Gives an image input's width: what it is drawn at, else its attribute; other inputs have 0. */
static int
input_width_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The shared reading of a dimension. */
	status = input_dimension_get(realm, receiver, "width", result);
	return status;
}

/* Reflects a number into the width attribute. */
static int
input_width_set(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* An unsigned long attribute. */
	*result = VM_VALUE_UNDEFINED;
	status = bind_reflection_ulong_set(realm, receiver, DOM_TAG_INPUT, "width", 0U, args, count);
	return status;
}

/* Gives an image input's height: what it is drawn at, else its attribute; other inputs have 0. */
static int
input_height_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The shared reading of a dimension. */
	status = input_dimension_get(realm, receiver, "height", result);
	return status;
}

/* Reflects a number into the height attribute. */
static int
input_height_set(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* An unsigned long attribute. */
	*result = VM_VALUE_UNDEFINED;
	status = bind_reflection_ulong_set(realm, receiver, DOM_TAG_INPUT, "height", 0U, args, count);
	return status;
}

/* Gives the size attribute as a positive number: 20 when it is missing, zero or no number. */
static int
input_size_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_string *attribute;
	uint32_t magnitude;
	int negative;
	int parsed;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The attribute, read by HTML's rules for integers. */
	status = input_this(realm, receiver, &element);
	if (status != 0)
		return status;
	*result = vm_value_int32(20);
	attribute = dom_attribute_ascii(element, "size");
	if (attribute == NULL)
		return 0;
	parsed = bind_reflection_parse_integer(attribute, &negative, &magnitude);
	if (!parsed || negative || magnitude == 0U || magnitude > (uint32_t)INT32_MAX)
		return 0;

	/* Succeeded: the size. */
	*result = vm_value_int32((int32_t)magnitude);
	return 0;
}

/* Sets the size attribute: zero is refused, and a number past the signed limit sets 20. */
static int
input_size_set(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	char digits[16];
	uint32_t number;
	int printed;
	int status;

	/* The number, after the one conversion that may run script. */
	*result = VM_VALUE_UNDEFINED;
	status = input_this(realm, receiver, &element);
	if (status != 0)
		return status;
	status = vm_to_uint32(realm, js_argument(args, count, 0), &number);
	if (status != 0)
		return status;
	if (number == 0U) {
		status = bind_throw_dom(realm, "IndexSizeError", "Failed to set the 'size' property on 'HTMLInputElement': A size of 0 is not allowed.");
		return status;
	}
	if (number > (uint32_t)INT32_MAX)
		number = 20U;
	printed = snprintf(digits, sizeof(digits), "%u", (unsigned)number);
	if (printed < 0 || (size_t)printed >= sizeof(digits))
		return EINVAL;

	/* Succeeded: the attribute holds the size. */
	status = bind_reflection_store(realm, element, "size", digits);
	return status;
}

/* Reads a width or a height of an input: an image input's drawn size or its attribute, and 0 for the other types. */
static int
input_dimension_get(
	struct vm_realm *realm,
	vm_value receiver,
	const char *name,
	vm_value *result)
{
	struct dom_element *element;
	const char *type;
	int available;
	int image;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &receiver);

	/* Only an image input has dimensions. */
	status = input_this(realm, receiver, &element);
	if (status != 0) {
		vm_pin_leave(realm->heap, mark);
		return status;
	}
	type = input_type(element);
	image = strcmp(type, "image");
	if (image != 0) {
		*result = vm_value_int32(0);
		vm_pin_leave(realm->heap, mark);
		return 0;
	}

	/* What it is drawn at, when it has a box. */
	status = bind_image_rendered_dimension(realm, element, name, &available, result);
	if (status != 0) {
		vm_pin_leave(realm->heap, mark);
		return status;
	}
	if (available) {
		vm_pin_leave(realm->heap, mark);
		return 0;
	}

	/* Succeeded: the attribute's number. */
	status = bind_reflection_ulong_get(realm, receiver, DOM_TAG_INPUT, name, 0U, result);
	vm_pin_leave(realm->heap, mark);
	return status;
}

/* Tells whether an input of a type offers the suggestions of a datalist. */
static int
input_has_list(
	const char *type)
{
	static const char *const types[] = {
		"text", "search", "url", "tel", "email", "date", "month", "week", "time", "datetime-local", "number", "range", "color"
	};
	size_t index;
	int different;

	/* The type's keyword is one of them, or not. */
	for (index = 0; index < sizeof(types) / sizeof(types[0]); index++) {
		different = strcmp(type, types[index]);
		if (!different)
			return 1;
	}

	/* Succeeded: it offers none. */
	return 0;
}

/* Finds the exact ASCII-insensitive type keyword, preserving text fallback for invalid input. */
static const char *
input_type(
	const struct dom_element *element)
{
	struct vm_string *text;
	size_t index;
	size_t offset;
	size_t length;
	uint16_t unit;
	int same;

	/* Missing type uses the Text state without inserting a content attribute. */
	text = dom_attribute_ascii(element, "type");
	if (text == NULL)
		return "text";

	/* Compare all canonical keywords without trimming whitespace or folding Unicode. */
	for (index = 0; index < sizeof(input_types) / sizeof(input_types[0]); index++) {
		length = strlen(input_types[index]);
		if (length != text->length)
			continue;
		same = 1;
		for (offset = 0; offset < length; offset++) {
			unit = vm_string_at(text, offset);
			if (unit >= 'A' && unit <= 'Z')
				unit += 'a' - 'A';
			if (unit != (uint16_t)(unsigned char)input_types[index][offset]) {
				same = 0;
				break;
			}
		}

		/* The original spelling remains untouched in DOM attribute storage. */
		if (same)
			return input_types[index];
	}

	/* Invalid values select the canonical Text state. */
	return "text";
}

/* Classifies current IDL value behavior independently of widget drawing kinds. */
static enum input_value_mode
input_mode(
	const char *type)
{
	int same;

	/* Checkbox and radio reflect content values with an absent on default. */
	same = strcmp(type, "checkbox");
	if (same == 0)
		return INPUT_DEFAULT_ON;
	same = strcmp(type, "radio");
	if (same == 0)
		return INPUT_DEFAULT_ON;

	/* File names cannot be created by a script text setter. */
	same = strcmp(type, "file");
	if (same == 0)
		return INPUT_FILENAME;

	/* These ordinary button and hidden modes reflect the value attribute. */
	same = strcmp(type, "hidden");
	if (same == 0)
		return INPUT_DEFAULT;
	same = strcmp(type, "submit");
	if (same == 0)
		return INPUT_DEFAULT;
	same = strcmp(type, "image");
	if (same == 0)
		return INPUT_DEFAULT;
	same = strcmp(type, "reset");
	if (same == 0)
		return INPUT_DEFAULT;
	same = strcmp(type, "button");
	if (same == 0)
		return INPUT_DEFAULT;

	/* Succeeded: other types retain owned value-mode storage in this increment. */
	return INPUT_VALUE;
}

/* The color state's value sanitization: a CSS color as #rrggbb in lower case (alpha dropped), anything else #000000. */
static int
input_sanitize_color(
	struct wb_units *units)
{
	static const char digits[] = "0123456789abcdef";
	uint16_t text[7];
	uint32_t color;
	unsigned index;
	int current;
	int status;

	/* currentcolor and text that is not a color are black. */
	status = css_canvas_color(units->data, units->length, &color, &current);
	if (status == ENOMEM)
		return status;
	if (status != 0 || current)
		color = 0;

	/* The red, green and blue bytes as six hexadecimal digits. */
	text[0] = '#';
	for (index = 0; index < 6U; index++)
		text[1U + index] = (uint16_t)digits[(color >> (20U - 4U * index)) & 0xfU];
	wb_units_clear(units);
	return wb_units_append(units, text, 7);
}

/* Applies the value sanitization algorithm of the input's type to a value (a color's reads CSS, the others are the document's). */
static int
input_sanitize(
	const struct dom_element *element,
	const char *type,
	struct wb_units *units)
{
	if (strcmp(type, "color") == 0)
		return input_sanitize_color(units);
	return dom_input_sanitize(element, units);
}

/* Observes current input checkedness independently of the checked content attribute. */
static int
input_checked_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	int checked;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only an actual native input can expose this current state. */
	status = input_this(realm, receiver, &element);
	if (status != 0)
		return status;
	checked = dom_control_checked(element);

	/* Succeeded: current checkedness is boolean even when content attributes differ. */
	*result = vm_value_boolean(checked);
	return 0;
}

/* Establishes dirty input checkedness and applies current ordinary radio exclusivity. */
static int
input_checked_set(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	int checked;
	int status;

	/* Boolean conversion never calls a user valueOf or toString method. */
	*result = VM_VALUE_UNDEFINED;
	status = input_this(realm, receiver, &element);
	if (status != 0)
		return status;
	checked = vm_to_boolean(js_argument(args, count, 0));
	status = dom_input_set_checked(element, checked, 1);
	if (status != 0)
		return status;

	/* Succeeded: this setter changes current state without reflecting a checked attribute. */
	return 0;
}

/* Reflects disabled attribute presence, independently of disabled ancestor fieldsets. */
static int
input_disabled_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_string *attribute;
	int disabled;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Native brand rejection precedes all attribute observations. */
	status = input_this(realm, receiver, &element);
	if (status != 0)
		return status;
	attribute = dom_attribute_ascii(element, "disabled");
	disabled = 0;
	if (attribute != NULL)
		disabled = 1;

	/* Attribute presence is the reflected boolean; inherited disabling is separate. */
	*result = vm_value_boolean(disabled);
	return 0;
}

/* Reflects boolean disabled without invoking any user conversion methods. */
static int
input_disabled_set(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_string *name;
	struct vm_string *value;
	struct vm_cell *roots[2];
	unsigned index;
	unsigned registered;
	int disabled;
	int status;

	/* Brand before conversion and fully allocate before changing an attribute. */
	*result = VM_VALUE_UNDEFINED;
	status = input_this(realm, receiver, &element);
	if (status != 0)
		return status;
	disabled = vm_to_boolean(js_argument(args, count, 0));
	name = vm_atom_from_ascii(realm->heap, "disabled");
	if (name == NULL)
		return ENOMEM;

	/* The attribute atom must survive both native mutation paths. */
	roots[0] = &name->cell;
	roots[1] = NULL;
	registered = 0;
	for (index = 0; index < 2U; index++) {
		status = vm_heap_add_root(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;
		registered++;
	}

	/* False removes the attribute through ordinary DOM mutation. */
	if (!disabled) {
		status = dom_element_remove_attribute(element, name);
		goto cleanup;
	}

	/* True uses the canonical empty content value, preserving ordinary generation hooks. */
	value = vm_atom_from_ascii(realm->heap, "");
	if (value == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* The empty attribute value remains live until the actual DOM owns it. */
	roots[1] = &value->cell;
	status = dom_element_set_attribute(element, name, value);

cleanup:
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* Return the native mutation error after removing acquired roots. */
	if (status != 0)
		return status;

	/* Succeeded: the native reflected boolean is now present. */
	return 0;
}

/* Reads independent indeterminateness for every actual HTML input. */
static int
input_indeterminate_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	int indeterminate;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A clean input's initially false state needs no native storage. */
	status = input_this(realm, receiver, &element);
	if (status != 0)
		return status;
	indeterminate = 0;
	if (element->control != NULL)
		indeterminate = element->control->indeterminate;

	/* Indeterminateness is independent of both checkedness and content attributes. */
	*result = vm_value_boolean(indeterminate);
	return 0;
}

/* Updates owned indeterminateness with WebIDL boolean conversion and native branding. */
static int
input_indeterminate_set(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct dom_control *control;
	int indeterminate;
	int status;

	/* Reject a foreign receiver before evaluating its proposed boolean value. */
	*result = VM_VALUE_UNDEFINED;
	status = input_this(realm, receiver, &element);
	if (status != 0)
		return status;
	indeterminate = vm_to_boolean(js_argument(args, count, 0));
	control = dom_control_of(element);
	if (control == NULL)
		return ENOMEM;

	/* Cloning and click preactivation share this independent owned state. */
	control->indeterminate = indeterminate;
	dom_note_change(&element->node, DOM_CHANGE_STATE, NULL, NULL);
	return 0;
}

/* The selection API's selection_start_get (bind_text_selection). */
static int
input_selection_start_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	return bind_text_selection(realm, receiver, 0, BIND_TEXT_START_GET, args, count, result);
}

/* The selection API's selection_start_set (bind_text_selection). */
static int
input_selection_start_set(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	return bind_text_selection(realm, receiver, 0, BIND_TEXT_START_SET, args, count, result);
}

/* The selection API's selection_end_get (bind_text_selection). */
static int
input_selection_end_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	return bind_text_selection(realm, receiver, 0, BIND_TEXT_END_GET, args, count, result);
}

/* The selection API's selection_end_set (bind_text_selection). */
static int
input_selection_end_set(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	return bind_text_selection(realm, receiver, 0, BIND_TEXT_END_SET, args, count, result);
}

/* The selection API's selection_direction_get (bind_text_selection). */
static int
input_selection_direction_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	return bind_text_selection(realm, receiver, 0, BIND_TEXT_DIRECTION_GET, args, count, result);
}

/* The selection API's selection_direction_set (bind_text_selection). */
static int
input_selection_direction_set(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	return bind_text_selection(realm, receiver, 0, BIND_TEXT_DIRECTION_SET, args, count, result);
}

/* The selection API's select (bind_text_selection). */
static int
input_select(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	return bind_text_selection(realm, receiver, 0, BIND_TEXT_SELECT, args, count, result);
}

/* The selection API's set_range_text (bind_text_selection). */
static int
input_set_range_text(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	return bind_text_selection(realm, receiver, 0, BIND_TEXT_SET_RANGE_TEXT, args, count, result);
}

/* The selection API's set_selection_range (bind_text_selection). */
static int
input_set_selection_range(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	return bind_text_selection(realm, receiver, 0, BIND_TEXT_SET_RANGE, args, count, result);
}

/* What the selection API does for a control: nothing, only select(), or all of it. */
enum text_kind {
	TEXT_NONE,
	TEXT_SELECT,
	TEXT_ALL
};

/* The ends and the direction of a control's selection. */
struct text_range {
	size_t start;
	size_t end;
	int backward;
};

static int text_this(struct vm_realm *realm, vm_value receiver, int textarea, struct dom_element **out);
static int text_kind(const struct dom_element *element, int textarea);
static int text_offset(struct vm_realm *realm, vm_value value, uint32_t *out);
static int text_current(struct dom_element *element, size_t *length, struct text_range *range);
static int text_apply(struct bind_window *window, struct dom_element *element, size_t start, size_t end, int backward, const struct text_range *before);
static int text_unsupported(struct vm_realm *realm, int textarea, struct dom_element *element, const char *member, int setter);
static int text_select_task(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int text_change_task(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int text_queue(struct bind_window *window, struct dom_element *element, vm_native body, const char *name);
static int text_set_range_text(struct vm_realm *realm, struct dom_element *element, int textarea, const vm_value *args, unsigned count);
static int text_select(struct vm_realm *realm, struct dom_element *element, int textarea);

/*
 * Makes of text typed into a control the value scripts read of it: an
 * input's by its type (a number, or nothing); a textarea's stays as it is.
 */
int
bind_input_sanitize(
	const struct dom_element *element,
	struct wb_units *units)
{
	const char *type;

	/* Only an input changes what is typed. */
	if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_INPUT)
		return 0;

	/* As the value getter reads it. */
	type = input_type(element);
	if (strcmp(type, "number") == 0)
		dom_input_number_typed(units);
	return input_sanitize(element, type, units);
}

/*
 * Does what the selection API of input and textarea asks (op, BIND_TEXT_*):
 * the offsets are in UTF-16 units of the control's value, as the control
 * keeps them.  An input whose type has no selection reads null and throws
 * InvalidStateError on the rest; select() focuses it all the same.
 */
int
bind_text_selection(
	struct vm_realm *realm,
	vm_value receiver,
	int textarea,
	int op,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_string *text;
	struct text_range range;
	vm_value argument;
	uint32_t start;
	uint32_t end;
	size_t length;
	int backward;
	int status;

	/* Only an actual control of the interface, before any conversion. */
	*result = VM_VALUE_UNDEFINED;
	status = text_this(realm, receiver, textarea, &element);
	if (status != 0)
		return status;

	switch (op) {
	case BIND_TEXT_START_GET:
	case BIND_TEXT_END_GET:
	case BIND_TEXT_DIRECTION_GET:
		/* null for a type without a selection. */
		if (text_kind(element, textarea) != TEXT_ALL) {
			*result = VM_VALUE_NULL;
			return 0;
		}
		status = text_current(element, &length, &range);
		if (status != 0)
			return status;
		if (op == BIND_TEXT_START_GET)
			*result = vm_value_number((double)range.start);
		else if (op == BIND_TEXT_END_GET)
			*result = vm_value_number((double)range.end);
		else
			status = bind_string(realm, range.backward ? "backward" : "forward", result);
		return status;

	case BIND_TEXT_START_SET:
	case BIND_TEXT_END_SET:
		/* The offset (null is 0), then whether the type has a selection. */
		status = text_offset(realm, js_argument(args, count, 0), &start);
		if (status != 0)
			return status;
		if (text_kind(element, textarea) != TEXT_ALL)
			return text_unsupported(realm, textarea, element, op == BIND_TEXT_START_SET ? "selectionStart" : "selectionEnd", 1);
		status = text_current(element, &length, &range);
		if (status != 0)
			return status;

		/* The start keeps the end unless it passes it; the end keeps the start. */
		if (op == BIND_TEXT_START_SET) {
			end = range.end < start ? start : (uint32_t)range.end;
			return text_apply(bind_window_of(realm), element, start, end, range.backward, &range);
		}
		return text_apply(bind_window_of(realm), element, range.start, start, range.backward, &range);

	case BIND_TEXT_DIRECTION_SET:
		/* "backward" is backward; anything else (null too) is forward. */
		argument = js_argument(args, count, 0);
		backward = 0;
		if (argument != VM_VALUE_NULL) {
			status = bind_to_string(realm, argument, &text);
			if (status != 0)
				return status;
			backward = vm_string_equal_ascii(text, "backward");
		}
		if (text_kind(element, textarea) != TEXT_ALL)
			return text_unsupported(realm, textarea, element, "selectionDirection", 1);
		status = text_current(element, &length, &range);
		if (status != 0)
			return status;
		return text_apply(bind_window_of(realm), element, range.start, range.end, backward, &range);

	case BIND_TEXT_SET_RANGE:
		/* setSelectionRange(start, end, direction). */
		if (count < 2U)
			return vm_throw_type_error(realm, "setSelectionRange requires 2 arguments.");
		status = vm_to_uint32(realm, args[0], &start);
		if (status != 0)
			return status;
		status = vm_to_uint32(realm, args[1], &end);
		if (status != 0)
			return status;
		backward = 0;
		if (count > 2U && args[2] != VM_VALUE_UNDEFINED) {
			status = bind_to_string(realm, args[2], &text);
			if (status != 0)
				return status;
			backward = vm_string_equal_ascii(text, "backward");
		}
		if (text_kind(element, textarea) != TEXT_ALL)
			return text_unsupported(realm, textarea, element, "setSelectionRange", 0);
		status = text_current(element, &length, &range);
		if (status != 0)
			return status;
		return text_apply(bind_window_of(realm), element, start, end, backward, &range);

	case BIND_TEXT_SET_RANGE_TEXT:
		return text_set_range_text(realm, element, textarea, args, count);

	case BIND_TEXT_SELECT:
		return text_select(realm, element, textarea);

	default:
		break;
	}

	/* Succeeded: nothing else is asked. */
	return 0;
}

/*
 * Tells a text control, after the task, that the user's selection in it
 * changed: select (BIND_TEXT_TELL_SELECT, asked for when something is
 * selected) and then selectionchange (BIND_TEXT_TELL_CHANGED).
 */
int
bind_text_selection_tell(
	struct bind_window *window,
	struct dom_element *element,
	unsigned what)
{
	int status;

	/* select first. */
	if ((what & BIND_TEXT_TELL_SELECT) != 0U) {
		status = text_queue(window, element, text_select_task, "select event task");
		if (status != 0)
			return status;
	}

	/* selectionchange after it. */
	if ((what & BIND_TEXT_TELL_CHANGED) != 0U) {
		status = text_queue(window, element, text_change_task, "selectionchange event task");
		if (status != 0)
			return status;
	}

	/* Succeeded: the tasks are queued. */
	return 0;
}

/* Takes the receiver when it is an actual HTML input (or textarea, when textarea is set), else throws. */
static int
text_this(
	struct vm_realm *realm,
	vm_value receiver,
	int textarea,
	struct dom_element **out)
{
	struct dom_node *node;
	struct dom_element *element;
	int same;
	int status;

	/* An input is branded as its other members are. */
	if (!textarea)
		return input_this(realm, receiver, out);

	/* A textarea by its exact local name. */
	status = bind_this_node(realm, receiver, &node);
	if (status != 0)
		return status;
	if (node->type != DOM_ELEMENT)
		return bind_throw_illegal(realm);
	element = (struct dom_element *)node;
	same = vm_string_equal_ascii(element->local_name, "textarea");
	if (element->ns != DOM_NS_HTML || !same)
		return bind_throw_illegal(realm);

	/* Succeeded: the textarea. */
	*out = element;
	return 0;
}

/* Tells what the selection API does for a control by its type now. */
static int
text_kind(
	const struct dom_element *element,
	int textarea)
{
	static const char *const all[] = { "text", "search", "url", "tel", "password" };
	const char *type;
	size_t index;

	/* A textarea has all of it. */
	if (textarea)
		return TEXT_ALL;

	/* The text types have all of it; email and number only select(). */
	type = input_type(element);
	for (index = 0; index < sizeof(all) / sizeof(all[0]); index++) {
		if (strcmp(type, all[index]) == 0)
			return TEXT_ALL;
	}
	if (strcmp(type, "email") == 0 || strcmp(type, "number") == 0)
		return TEXT_SELECT;

	/* The others have none. */
	return TEXT_NONE;
}

/* Converts an offset (an unsigned long, null being 0). */
static int
text_offset(
	struct vm_realm *realm,
	vm_value value,
	uint32_t *out)
{
	/* null is the start. */
	*out = 0;
	if (value == VM_VALUE_NULL)
		return 0;

	/* As WebIDL's unsigned long. */
	return vm_to_uint32(realm, value, out);
}

/* Reads a control's value length and its selection within it (nothing selected at 0 before it has a state). */
static int
text_current(
	struct dom_element *element,
	size_t *length,
	struct text_range *range)
{
	struct wb_units value;
	int status;

	/* The value's length. */
	wb_units_init(&value);
	status = dom_control_value(element, &value);
	*length = value.length;
	wb_units_release(&value);
	if (status != 0)
		return status;

	/* The selection. */
	range->start = 0;
	range->end = 0;
	range->backward = 0;
	if (element->control != NULL)
		dom_control_selection(element->control, *length, &range->start, &range->end, &range->backward);

	/* Succeeded: the selection is read. */
	return 0;
}

/*
 * Sets a control's selection (the HTML Standard's "set the selection
 * range"): ends past the value go to its end, a start past the end to the
 * end.  When it differs from before, the page draws it again and select
 * is queued at the control.
 */
static int
text_apply(
	struct bind_window *window,
	struct dom_element *element,
	size_t start,
	size_t end,
	int backward,
	const struct text_range *before)
{
	struct dom_control *control;
	struct text_range now;
	size_t length;
	int status;

	/* Within the value. */
	status = text_current(element, &length, &now);
	if (status != 0)
		return status;
	if (end > length)
		end = length;
	if (start > end)
		start = end;

	/* The control keeps it. */
	control = dom_control_of(element);
	if (control == NULL)
		return ENOMEM;
	dom_control_select(control, start, end, backward);
	if (start == before->start && end == before->end && backward == before->backward)
		return 0;

	/* Drawn again where it is now. */
	dom_note_change(&element->node, DOM_CHANGE_STATE, NULL, NULL);

	/* select, once for each change, after the task. */
	status = text_queue(window, element, text_select_task, "select event task");
	if (status != 0)
		return status;

	/* Succeeded: the control keeps the selection. */
	return 0;
}

/* Queues a task that runs body with the control, which the task keeps alive. */
static int
text_queue(
	struct bind_window *window,
	struct dom_element *element,
	vm_native body,
	const char *name)
{
	struct vm_function *function;
	struct vm_cell *roots[2];
	unsigned registered;
	int status;

	/* The control is kept while the task's function is made. */
	roots[0] = &element->node.cell;
	roots[1] = NULL;
	registered = 0U;
	status = vm_heap_add_root(window->realm->heap, &roots[0]);
	if (status != 0)
		return status;
	registered++;

	/* The function holds the control, and the timer holds the function. */
	status = js_builtin_function(window->realm, name, 0, body, NULL, &function);
	if (status != 0)
		goto cleanup;
	roots[1] = &function->object.cell;
	status = vm_heap_add_root(window->realm->heap, &roots[1]);
	if (status != 0)
		goto cleanup;
	registered++;
	function->data = vm_value_cell(element);
	status = bind_timer_start(window->realm, vm_value_cell(function), 0.0, 0U);

cleanup:
	while (registered != 0U) {
		registered--;
		vm_heap_remove_root(window->realm->heap, &roots[registered]);
	}
	return status;
}

/* Fires select at the control the task was queued for (it bubbles, and cannot be canceled). */
static int
text_select_task(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_function *callee;
	struct dom_element *element;
	int canceled;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	*result = VM_VALUE_UNDEFINED;
	callee = js_builtin_callee(realm);
	element = (struct dom_element *)vm_value_as_cell(callee->data);
	canceled = 0;
	return bind_fire_event(bind_window_of(realm), &element->node, "select", BIND_EVENT_BUBBLES, &canceled);
}

/* Fires selectionchange at the control the task was queued for (it bubbles, and cannot be canceled). */
static int
text_change_task(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_function *callee;
	struct dom_element *element;
	int canceled;
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The control the task was made for. */
	*result = VM_VALUE_UNDEFINED;
	callee = js_builtin_callee(realm);
	element = (struct dom_element *)vm_value_as_cell(callee->data);
	canceled = 0;

	/* The event. */
	status = bind_fire_event(bind_window_of(realm), &element->node, "selectionchange", BIND_EVENT_BUBBLES, &canceled);
	if (status != 0)
		return status;

	/* Succeeded: the control heard of the change. */
	return 0;
}

/* Throws InvalidStateError for an input whose type has no selection. */
static int
text_unsupported(
	struct vm_realm *realm,
	int textarea,
	struct dom_element *element,
	const char *member,
	int setter)
{
	char message[192];

	/* As Chromium words it. */
	snprintf(message, sizeof(message), "Failed to %s '%s' %s '%s': The input element's type ('%s') does not support selection.",
	    setter ? "set the" : "execute", member, setter ? "property on" : "on", textarea ? "HTMLTextAreaElement" : "HTMLInputElement",
	    textarea ? "textarea" : input_type(element));
	return bind_throw_dom(realm, "InvalidStateError", message);
}

/*
 * setRangeText(replacement) and setRangeText(replacement, start, end,
 * selectionMode): the replacement takes the place of the selection or of
 * the range, the value becomes the control's own (no input fires), and the
 * selection goes as the mode says.
 */
static int
text_set_range_text(
	struct vm_realm *realm,
	struct dom_element *element,
	int textarea,
	const vm_value *args,
	unsigned count)
{
	static const char *const modes[] = { "select", "start", "end", "preserve" };
	struct vm_string *text;
	struct text_range range;
	struct wb_units replacement;
	struct wb_units value;
	size_t length;
	size_t index;
	size_t start;
	size_t end;
	size_t new_end;
	size_t old_length;
	size_t added;
	size_t selected_start;
	size_t selected_end;
	uint32_t from;
	uint32_t to;
	uint16_t unit;
	int mode;
	int status;
	char message[160];

	/* One argument, or three or four. */
	if (count == 0U || count == 2U)
		return vm_throw_type_error(realm, count == 0U ? "setRangeText requires at least 1 argument." : "setRangeText requires 1, 3 or 4 arguments.");

	/* The replacement's units, kept apart from the heap before the other conversions run. */
	status = bind_to_string(realm, args[0], &text);
	if (status != 0)
		return status;
	wb_units_init(&replacement);
	for (index = 0; index < text->length; index++) {
		unit = vm_string_at(text, index);
		status = wb_units_append(&replacement, &unit, 1);
		if (status != 0) {
			wb_units_release(&replacement);
			return status;
		}
	}

	/* The range and the mode. */
	from = 0;
	to = 0;
	mode = 3;
	if (count >= 3U) {
		status = vm_to_uint32(realm, args[1], &from);
		if (status == 0)
			status = vm_to_uint32(realm, args[2], &to);
		if (status == 0 && count > 3U && args[3] != VM_VALUE_UNDEFINED) {
			status = bind_to_string(realm, args[3], &text);
			if (status == 0) {
				for (mode = 0; mode < 4; mode++) {
					if (vm_string_equal_ascii(text, modes[mode]))
						break;
				}
				if (mode == 4)
					status = vm_throw_type_error(realm, "The provided value is not a valid enum value of type SelectionMode.");
			}
		}
	}
	if (status != 0) {
		wb_units_release(&replacement);
		return status;
	}

	/* Only a type with a selection. */
	if (text_kind(element, textarea) != TEXT_ALL) {
		wb_units_release(&replacement);
		return text_unsupported(realm, textarea, element, "setRangeText", 0);
	}

	/* The value and the selection as they are. */
	wb_units_init(&value);
	status = dom_control_value(element, &value);
	if (status != 0)
		goto done;
	length = value.length;
	range.start = 0;
	range.end = 0;
	range.backward = 0;
	if (element->control != NULL)
		dom_control_selection(element->control, length, &range.start, &range.end, &range.backward);

	/* The range: the selection, or the one given, which may not run backward. */
	start = range.start;
	end = range.end;
	if (count >= 3U) {
		if (from > to) {
			snprintf(message, sizeof(message), "The provided start value (%lu) is larger than the provided end value (%lu).", (unsigned long)from, (unsigned long)to);
			status = bind_throw_dom(realm, "IndexSizeError", message);
			goto done;
		}
		start = from > length ? length : from;
		end = to > length ? length : to;
	}

	/* The replacement takes the range's place. */
	old_length = end - start;
	status = wb_units_reserve(&value, replacement.length);
	if (status != 0)
		goto done;
	memmove(value.data + start + replacement.length, value.data + end, (value.length - end) * sizeof(uint16_t));
	memcpy(value.data + start, replacement.data, replacement.length * sizeof(uint16_t));
	value.length = value.length - old_length + replacement.length;
	new_end = start + replacement.length;

	/* The new value (an input's type drops its line breaks), the control's own. */
	if (!textarea) {
		status = dom_input_sanitize(element, &value);
		if (status != 0)
			goto done;
	}
	status = dom_input_set_value(element, value.data, value.length);
	if (status != 0)
		goto done;

	/* The selection as the mode says. */
	added = replacement.length;
	switch (mode) {
	case 0:
		status = text_apply(bind_window_of(realm), element, start, new_end, 0, &range);
		break;
	case 1:
		status = text_apply(bind_window_of(realm), element, start, start, 0, &range);
		break;
	case 2:
		status = text_apply(bind_window_of(realm), element, new_end, new_end, 0, &range);
		break;
	default:
		/* preserve: past the range it moves by the change; within it, to the range's ends. */
		selected_start = range.start;
		selected_end = range.end;
		if (selected_start > end)
			selected_start = selected_start + added - old_length;
		else if (selected_start > start)
			selected_start = start;
		if (selected_end > end)
			selected_end = selected_end + added - old_length;
		else if (selected_end > start)
			selected_end = new_end;
		status = text_apply(bind_window_of(realm), element, selected_start, selected_end, 0, &range);
		break;
	}

done:
	wb_units_release(&value);
	wb_units_release(&replacement);
	return status;
}

/*
 * select(): the control takes the focus as focus() gives it, and then all
 * its text is selected (an empty field has none to select, and a type
 * without text only takes the focus).
 */
static int
text_select(
	struct vm_realm *realm,
	struct dom_element *element,
	int textarea)
{
	struct bind_window *window;
	struct text_range range;
	size_t length;
	int status;

	/* The focus, which the page keeps (a frame's window has none to move). */
	window = bind_window_of(realm);
	if (window->host.focus != NULL && element->node.document == window->document) {
		status = window->host.focus(window->host.context, element, BIND_FOCUS_SCRIPT);
		if (status != 0)
			return status;
	}

	/* All the text of a type that has it (its listeners may have changed it). */
	if (text_kind(element, textarea) == TEXT_NONE)
		return 0;
	status = text_current(element, &length, &range);
	if (status != 0)
		return status;
	if (!textarea && length == 0)
		return 0;
	return text_apply(window, element, 0, length, 0, &range);
}

/* Reads an input's value as scripts see it: the control's value, a typed number read and sanitized. */
static int
input_current_value(
	struct dom_element *element,
	const char *type,
	struct wb_units *units)
{
	int same;
	int status;

	/* The control's text. */
	status = dom_control_value(element, units);
	if (status != 0)
		return status;

	/* Text the user typed into a number field is read as a number first. */
	same = strcmp(type, "number");
	if (element->control != NULL && element->control->dirty && same == 0)
		dom_input_number_typed(units);

	/* A clean value came sanitized, but for a color; the step of a range is not applied twice, as its rounding would show. */
	same = strcmp(type, "color");
	if ((element->control != NULL && element->control->dirty) || same == 0) {
		status = input_sanitize(element, type, units);
		if (status != 0)
			return status;
	}

	/* Succeeded: the value is read. */
	return 0;
}

/* Sanitizes a new value and makes it the control's own (dirty) value, the way the value setter does. */
static int
input_value_write(
	struct dom_element *element,
	const char *type,
	struct wb_units *units)
{
	int status;

	/* The type's sanitization, then the owned storage. */
	status = input_sanitize(element, type, units);
	if (status != 0)
		return status;
	status = dom_input_set_value(element, units->data, units->length);
	if (status != 0)
		return status;

	/* Succeeded: the value is stored. */
	return 0;
}

/*
 * Reads the number view of an input's current value for a type (kind, a
 * DOM_INPUT_* type); NaN when it is empty or not one.  0 or ENOMEM.
 */
static int
input_number_now(
	struct dom_element *element,
	const char *type,
	int kind,
	double *number)
{
	struct wb_units units;
	int status;

	/* The value, then its number by the type's grammar. */
	*number = NAN;
	wb_units_init(&units);
	status = input_current_value(element, type, &units);
	if (status == 0 && units.length != 0)
		status = dom_input_number(kind, units.data, units.length, number);
	wb_units_release(&units);
	if (status == ENOMEM)
		return status;
	if (status != 0)
		*number = NAN;

	/* Succeeded: the number is read. */
	return 0;
}

/* valueAsNumber: the value as a number, NaN for a type with no number view. */
static int
input_value_as_number_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	double number;
	int kind;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The input's own value, by its type. */
	status = input_this(realm, receiver, &element);
	if (status != 0)
		return status;
	kind = dom_input_type(element);
	status = input_number_now(element, input_type(element), kind, &number);
	if (status != 0)
		return status;

	/* Succeeded: the number. */
	*result = vm_value_number(number);
	return 0;
}

/* valueAsNumber's setter: the number's text becomes the value, NaN empties it. */
static int
input_value_as_number_set(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct wb_units units;
	double number;
	int infinite;
	int kind;
	int status;

	/* The receiver, then the number. */
	*result = VM_VALUE_UNDEFINED;
	status = input_this(realm, receiver, &element);
	if (status != 0)
		return status;
	status = vm_to_number(realm, js_argument(args, count, 0), &number);
	if (status != 0)
		return status;

	/* An infinity is refused before the type is looked at. */
	infinite = isinf(number);
	if (infinite) {
		status = vm_throw_type_error(realm,
		    "Failed to set the 'valueAsNumber' property on 'HTMLInputElement': The value provided is infinite.");
		return status;
	}
	kind = dom_input_type(element);
	if (kind != DOM_INPUT_NUMBER && kind != DOM_INPUT_RANGE && kind != DOM_INPUT_DATE && kind != DOM_INPUT_MONTH &&
	    kind != DOM_INPUT_WEEK && kind != DOM_INPUT_TIME && kind != DOM_INPUT_DATETIME_LOCAL) {
		status = bind_throw_dom(realm, "InvalidStateError",
		    "Failed to set the 'valueAsNumber' property on 'HTMLInputElement': This input element does not support Number values.");
		return status;
	}

	/* The text of the number, written as the value setter writes. */
	wb_units_init(&units);
	status = dom_input_number_text(kind, number, &units);
	if (status == 0)
		status = input_value_write(element, input_type(element), &units);
	wb_units_release(&units);
	if (status != 0)
		return status;

	/* Succeeded: the value is set. */
	return 0;
}

/* valueAsDate: a Date of the realm for a date, a month, a week or a time value, else null. */
static int
input_value_as_date_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	double number;
	int kind;
	int none;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only the types of a day or a time of day give a Date. */
	status = input_this(realm, receiver, &element);
	if (status != 0)
		return status;
	*result = VM_VALUE_NULL;
	kind = dom_input_type(element);
	if (kind != DOM_INPUT_DATE && kind != DOM_INPUT_MONTH && kind != DOM_INPUT_WEEK && kind != DOM_INPUT_TIME)
		return 0;
	status = input_number_now(element, input_type(element), kind, &number);
	if (status != 0)
		return status;
	none = isnan(number);
	if (none)
		return 0;

	/* A month counts months, so its Date is that of its first day. */
	if (kind == DOM_INPUT_MONTH)
		number = dom_input_month_ms(number);
	status = js_date_create(realm, number, result);
	if (status != 0)
		return status;

	/* Succeeded: the Date. */
	return 0;
}

/* valueAsDate's setter: a Date's UTC fields become the value, null and an invalid Date empty it. */
static int
input_value_as_date_set(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct wb_units units;
	vm_value argument;
	double time;
	int is_object;
	int not_date;
	int none;
	int kind;
	int status;

	/* The receiver, then the conversion to a Date or nothing. */
	*result = VM_VALUE_UNDEFINED;
	status = input_this(realm, receiver, &element);
	if (status != 0)
		return status;
	argument = js_argument(args, count, 0);
	time = NAN;
	if (argument != VM_VALUE_NULL && argument != VM_VALUE_UNDEFINED) {
		is_object = vm_value_is_object(argument);
		if (!is_object) {
			status = vm_throw_type_error(realm,
			    "Failed to set the 'valueAsDate' property on 'HTMLInputElement': Failed to convert value to 'object'.");
			return status;
		}
		not_date = js_date_value(argument, &time);
		if (not_date != 0) {
			status = vm_throw_type_error(realm,
			    "Failed to set the 'valueAsDate' property on 'HTMLInputElement': The provided value is not a Date.");
			return status;
		}
	}

	/* Only the types of a day or a time of day take one. */
	kind = dom_input_type(element);
	if (kind != DOM_INPUT_DATE && kind != DOM_INPUT_MONTH && kind != DOM_INPUT_WEEK && kind != DOM_INPUT_TIME) {
		status = bind_throw_dom(realm, "InvalidStateError",
		    "Failed to set the 'valueAsDate' property on 'HTMLInputElement': This input element does not support Date values.");
		return status;
	}

	/* The text, a month from the Date's month; a NaN time gives the empty text. */
	wb_units_init(&units);
	none = isnan(time);
	if (!none && kind == DOM_INPUT_MONTH)
		time = dom_input_ms_month(time);
	status = dom_input_number_text(kind, time, &units);
	if (status == 0)
		status = input_value_write(element, input_type(element), &units);
	wb_units_release(&units);
	if (status != 0)
		return status;

	/* Succeeded: the value is set. */
	return 0;
}

/* stepUp(): the value goes up by steps. */
static int
input_step_up(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The shared stepping, upward. */
	status = input_step(realm, receiver, args, count, 1, result);
	if (status != 0)
		return status;

	/* Succeeded: stepped. */
	return 0;
}

/* stepDown(): the value goes down by steps. */
static int
input_step_down(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The shared stepping, downward. */
	status = input_step(realm, receiver, args, count, 0, result);
	if (status != 0)
		return status;

	/* Succeeded: stepped. */
	return 0;
}

/* Steps the value by the argument (1 by default), writing it as the value setter does; no event is fired. */
static int
input_step(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	int up,
	vm_value *result)
{
	struct dom_element *element;
	struct wb_units value;
	struct wb_units next;
	vm_value argument;
	const char *type;
	const char *message;
	int32_t steps;
	int outcome;
	int status;

	/* The receiver and the count. */
	*result = VM_VALUE_UNDEFINED;
	status = input_this(realm, receiver, &element);
	if (status != 0)
		return status;
	steps = 1;
	argument = js_argument(args, count, 0);
	if (argument != VM_VALUE_UNDEFINED) {
		status = vm_to_int32(realm, argument, &steps);
		if (status != 0)
			return status;
	}

	/* The new value from the current one. */
	type = input_type(element);
	outcome = DOM_STEP_NOTHING;
	wb_units_init(&value);
	wb_units_init(&next);
	status = input_current_value(element, type, &value);
	if (status == 0)
		status = dom_input_step(element, &value, steps, up, &next, &outcome);
	if (status == 0 && outcome == DOM_STEP_VALUE)
		status = input_value_write(element, type, &next);
	wb_units_release(&value);
	wb_units_release(&next);
	if (status != 0)
		return status;

	/* An input that takes no step says why. */
	if (outcome == DOM_STEP_NOT_STEPPABLE) {
		message = up ? "Failed to execute 'stepUp' on 'HTMLInputElement': An input of this type has no steps." :
		    "Failed to execute 'stepDown' on 'HTMLInputElement': An input of this type has no steps.";
		status = bind_throw_dom(realm, "InvalidStateError", message);
		return status;
	}
	if (outcome == DOM_STEP_ANY) {
		message = up ? "Failed to execute 'stepUp' on 'HTMLInputElement': This input allows any value, so it has no step to move by." :
		    "Failed to execute 'stepDown' on 'HTMLInputElement': This input allows any value, so it has no step to move by.";
		status = bind_throw_dom(realm, "InvalidStateError", message);
		return status;
	}

	/* Succeeded: the value moved, or had nowhere to go. */
	return 0;
}
