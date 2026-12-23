/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Genuine XML character interfaces expose native identity without synthesizing public factories.
 * The XML serialization XMLSerializer reports is also reached from here.
 */

#include "bind/internal.h"

static int pi_target(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);

/* This immutable process-lifetime PI-only table never consults script-side target properties. */
static const struct bind_attribute pi_attributes[] = {
	{ "target", pi_target, NULL },
	{ NULL, NULL, NULL }
};

/* This immutable process-lifetime CDATA descriptor preserves its native prototype and Text operations. */
const struct bind_interface bind_cdata_interface = {
	"CDATASection", BIND_TEXT, 0, NULL, NULL, NULL, NULL
};

/* This immutable process-lifetime PI descriptor inherits CharacterData and exposes its native target. */
const struct bind_interface bind_pi_interface = {
	"ProcessingInstruction", BIND_CHARACTER_DATA, 0, NULL, pi_attributes, NULL, NULL
};

/*
 * Writes a node as XML, for XMLSerializer.serializeToString.
 */
int
bind_xml_serialize(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct wb_units units;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Only a native node is written. */
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL)
		return vm_throw_type_error(realm, "Failed to execute 'serializeToString' on 'XMLSerializer': parameter 1 is not of type 'Node'.");

	/* The node with its descendants. */
	wb_units_init(&units);
	status = dom_serialize_xml(node, 1, &units);
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}

	/* As a string. */
	status = bind_units(realm, units.data, units.length, result);
	wb_units_release(&units);
	if (status != 0)
		return status;

	/* Succeeded: the markup is reported. */
	return 0;
}

/* Returns only a genuine ProcessingInstruction's native traced target. */
static int
pi_target(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_character_data *data;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Native node identity precedes any public prototype or expando metadata. */
	node = bind_node_of(receiver);
	if (node == NULL || node->type != DOM_PROCESSING_INSTRUCTION) {
		error = bind_throw_illegal(realm);
		return error;
	}

	/* The actual target is already retained by the receiver's native node graph. */
	data = (struct dom_character_data *)node;
	*result = vm_value_cell(data->target);

	/* Succeeded: no allocation or copied substitute changes target identity. */
	return 0;
}
