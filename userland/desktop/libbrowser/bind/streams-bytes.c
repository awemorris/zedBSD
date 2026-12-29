/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The natives of byte streams, whose implementation is the script group "streams-bytes"
 * (bind/surface-js/streams-bytes.js):
 *
 * - the prelude's streamsSupport(object): what of streams.js and of the built-ins the group works with;
 * - the prelude's surfaceGroup(name): a script group's object of functions, evaluated when the window has not yet;
 * - the group's internals(): the object streamsSupport was given.
 */

#include "bind/internal.h"
#include "js/builtin.h"

#include <errno.h>
#include <string.h>

static int streams_native_support(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int streams_native_group(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int streams_native_internals(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* The natives of the group "streams-bytes". */
const struct bind_group_native bind_streams_group_natives[] = {
	{ "internals", 0, streams_native_internals },
	{ NULL, 0, NULL }
};

/* The natives of the prelude. */
static const struct bind_group_native streams_prelude_natives[] = {
	{ "streamsSupport", 1, streams_native_support },
	{ "surfaceGroup", 1, streams_native_group }
};

/* Adds the natives of byte streams to the prelude's natives. */
int
bind_streams_natives(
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

	status = 0;
	for (index = 0; status == 0 && index < sizeof(streams_prelude_natives) / sizeof(streams_prelude_natives[0]); index++) {
		status = js_builtin_function(realm, streams_prelude_natives[index].name, streams_prelude_natives[index].length, streams_prelude_natives[index].native, NULL, &function);
		if (status == 0)
			status = js_builtin_value(realm, vm_object_of(natives_value), streams_prelude_natives[index].name, vm_value_cell(function), JS_BUILTIN_METHOD);
	}

	/* Gives the slots back. */
	vm_pin_leave(realm->heap, mark);

	return status;
}

/* streamsSupport(object): what the group works with. */
static int
streams_native_support(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;

	UNUSED_PARAMETER(this_value);

	/* An object. */
	*result = VM_VALUE_UNDEFINED;
	if (!vm_value_is_object(js_argument(args, count, 0)))
		return vm_throw_type_error(realm, "streamsSupport: the parameter is not an object.");
	window = bind_window_of(realm);
	window->stream_support = vm_value_as_cell(args[0]);
	return 0;
}

/* surfaceGroup(name): a script group's object of functions. */
static int
streams_native_group(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_string *string;
	struct vm_object *object;
	struct wb_buffer name;
	const char *group_name;
	unsigned group;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The group's name. */
	*result = VM_VALUE_UNDEFINED;
	status = bind_to_string(realm, js_argument(args, count, 0), &string);
	if (status != 0)
		return status;
	wb_buffer_init(&name);
	status = vm_string_to_utf8(string, &name);
	if (status != 0) {
		wb_buffer_release(&name);
		return status;
	}

	/* The group of that name, evaluated when the window has not yet. */
	for (group = 1; (group_name = bind_surface_group_name(group)) != NULL; group++) {
		if (strcmp(group_name, wb_buffer_string(&name)) == 0)
			break;
	}
	wb_buffer_release(&name);
	if (group_name == NULL)
		return EINVAL;
	object = NULL;
	status = bind_surface_group(bind_window_of(realm), group, &object);
	if (status != 0)
		return status;

	/* Succeeded: the group's object. */
	*result = vm_value_cell(object);
	return 0;
}

/* internals(): the object the prelude gave. */
static int
streams_native_internals(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* What streamsSupport was given. */
	window = bind_window_of(realm);
	*result = VM_VALUE_UNDEFINED;
	if (window->stream_support != NULL)
		*result = vm_value_cell(window->stream_support);
	return 0;
}
