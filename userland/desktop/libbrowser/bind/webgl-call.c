/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The operations and attributes of WebGLRenderingContext: the natives of
 * bind/surface.inc, which convert a page's arguments and call the layer.
 *
 * One native serves every operation and one every attribute.  The number of
 * the member that runs finds its entry in a table made once from the
 * interface's members, so no name is compared at a call.
 */

#include "bind/webgl-internal.h"

#include "base/thread.h"
#include "bind/surface.h"
#include "js/builtin.h"
#include "js/js.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The most members of the interface, its prototype's and its constants. */
#define WEBGL_MEMBERS		1024U

static void webgl_methods_fill(void *argument);
static int webgl_dispatch(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int webgl_argument_read(struct vm_realm *realm, char letter, vm_value value, union webgl_argument *argument);
static int webgl_arguments_short(struct vm_realm *realm, const char *name, unsigned needed, unsigned count);
static vm_value webgl_boolean(int flag);
static int webgl_member_set(struct vm_realm *realm, const vm_value *object, const char *name, const vm_value *value);
static int webgl_clear_run(struct webgl_call *call, vm_value *result);
static int webgl_clear_color_run(struct webgl_call *call, vm_value *result);
static int webgl_viewport_run(struct webgl_call *call, vm_value *result);
static int webgl_get_error_run(struct webgl_call *call, vm_value *result);
static int webgl_context_attributes_run(struct webgl_call *call, vm_value *result);
static int webgl_context_lost_run(struct webgl_call *call, vm_value *result);
static int webgl_extensions_run(struct webgl_call *call, vm_value *result);
static int webgl_extension_run(struct webgl_call *call, vm_value *result);
static int webgl_canvas_run(struct webgl_call *call, vm_value *result);
static int webgl_width_run(struct webgl_call *call, vm_value *result);
static int webgl_height_run(struct webgl_call *call, vm_value *result);

/* The operations and attributes of the context's state.  The table is constant for the life of the program. */
const struct webgl_method webgl_state_methods[] = {
	{ "canvas", "", 0, webgl_canvas_run },
	{ "drawingBufferWidth", "", 0, webgl_width_run },
	{ "drawingBufferHeight", "", 0, webgl_height_run },
	{ "getContextAttributes", "", 0, webgl_context_attributes_run },
	{ "isContextLost", "", 0, webgl_context_lost_run },
	{ "getSupportedExtensions", "", 0, webgl_extensions_run },
	{ "getExtension", "s", 0, webgl_extension_run },
	{ "clear", "e", 1, webgl_clear_run },
	{ "clearColor", "ffff", 0, webgl_clear_color_run },
	{ "viewport", "iiii", 0, webgl_viewport_run },
	{ "getError", "", 0, webgl_get_error_run },
	{ NULL, NULL, 0, NULL }
};

/*
 * The entry of each member of the interface by its index, NULL for one with
 * none.  Made once in the process, under webgl_methods_once, and never
 * changed.
 */
static struct wb_once webgl_methods_once = WB_ONCE_INIT;
static const struct webgl_method *webgl_methods[WEBGL_MEMBERS];

/*
 * Runs an operation of the context.
 */
int
bind_webgl_call(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The member's entry, which the arguments are converted for. */
	status = webgl_dispatch(realm, this_value, args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: the operation ran. */
	return 0;
}

/*
 * Reads an attribute of the context.
 */
int
bind_webgl_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* An attribute takes no arguments; its entry answers. */
	status = webgl_dispatch(realm, this_value, args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: the value. */
	return 0;
}

/* Makes the table of the members' entries from the interface's members. */
static void
webgl_methods_fill(
	void *argument)
{
	const struct surface_interface *entry;
	const struct surface_member *member;
	const struct webgl_method *method;
	uint32_t number;
	uint32_t index;
	int error;
	int same;

	UNUSED_PARAMETER(argument);

	/* The interface's members, by the index its functions carry. */
	error = bind_surface_number("WebGLRenderingContext", &number);
	if (error != 0)
		return;
	entry = bind_surface_entry(number);
	for (index = 0; index < WEBGL_MEMBERS; index++) {
		member = bind_surface_entry_member(entry, index);
		if (member == NULL)
			break;
		for (method = webgl_state_methods; method->name != NULL; method++) {
			same = strcmp(method->name, member->name);
			if (same == 0) {
				webgl_methods[index] = method;
				break;
			}
		}
	}
}

/*
 * Converts the arguments of the member that runs and runs it.  The context is
 * given as NULL once the page left it, which an operation answers with
 * nothing.
 */
static int
webgl_dispatch(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct webgl_method *method;
	struct vm_object *object;
	struct bind_webgl *webgl;
	struct webgl_call call;
	uint32_t number;
	uint32_t index;
	size_t needed;
	size_t at;
	int is_object;
	int error;
	int status;

	/* A context's object. */
	*result = VM_VALUE_UNDEFINED;
	webgl = NULL;
	is_object = vm_value_is_object(this_value);
	if (is_object) {
		object = vm_object_of(this_value);
		if (object->kind == VM_KIND_PLATFORM)
			webgl = bind_webgl_of(object);
	}
	if (webgl == NULL) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* The entry of the member whose function runs. */
	error = bind_surface_callee(realm, &number, &index);
	method = NULL;
	if (error == 0 && index < WEBGL_MEMBERS) {
		wb_once_run(&webgl_methods_once, webgl_methods_fill, NULL);
		method = webgl_methods[index];
	}
	if (method == NULL) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* The arguments the signature names; more are ignored. */
	needed = strlen(method->signature);
	if (count < needed) {
		status = webgl_arguments_short(realm, method->name, (unsigned)needed, count);
		return status;
	}
	memset(&call, 0, sizeof(call));
	for (at = 0; at < needed; at++) {
		status = webgl_argument_read(realm, method->signature[at], args[at], &call.arguments[at]);
		if (status != 0)
			return status;
	}

	/* Converting may have run script that left the page, so the context is looked for now. */
	call.realm = realm;
	call.webgl = webgl;
	call.name = method->name;
	call.count = count;
	if (webgl->record != NULL)
		call.context = webgl->record->context;

	/* A draw goes into a buffer of the canvas's size. */
	if (method->draws && call.context != NULL)
		webgl_size_fit(webgl);
	status = method->run(&call, result);
	if (call.context != NULL)
		webgl_said_flush(webgl);
	if (method->draws && call.context != NULL)
		webgl_drawn_note(webgl);
	if (status != 0)
		return status;

	/* Succeeded: the member ran. */
	return 0;
}

/* Converts one argument as its letter says (WebIDL's conversions). */
static int
webgl_argument_read(
	struct vm_realm *realm,
	char letter,
	vm_value value,
	union webgl_argument *argument)
{
	struct vm_string *string;
	uint32_t natural;
	int32_t integer;
	double number;
	int status;

	/* Each letter of union webgl_argument, and s for a string that is not kept. */
	switch (letter) {
	case 'e':
		status = vm_to_uint32(realm, value, &natural);
		if (status != 0)
			return status;
		argument->number = (GLenum)natural;
		break;
	case 'i':
		status = vm_to_int32(realm, value, &integer);
		if (status != 0)
			return status;
		argument->integer = (GLint)integer;
		break;
	case 'f':
		status = vm_to_number(realm, value, &number);
		if (status != 0)
			return status;
		argument->real = (GLfloat)number;
		break;
	case 'b':
		argument->flag = (GLboolean)vm_to_boolean(value);
		break;
	default:
		status = bind_to_string(realm, value, &string);
		if (status != 0)
			return status;
		break;
	}

	/* Succeeded: the argument. */
	return 0;
}

/* Throws the TypeError of an operation given too few arguments. */
static int
webgl_arguments_short(
	struct vm_realm *realm,
	const char *name,
	unsigned needed,
	unsigned count)
{
	const char *plural;
	char message[192];
	int status;

	/* The words browsers use. */
	plural = "s";
	if (needed == 1U)
		plural = "";
	(void)snprintf(message, sizeof(message), "Failed to execute '%s' on 'WebGLRenderingContext': %u argument%s required, but only %u present.", name, needed, plural, count);
	status = vm_throw_type_error(realm, message);

	/* Reports the throw. */
	return status;
}

/* The script's true or false. */
static vm_value
webgl_boolean(
	int flag)
{
	if (flag)
		return VM_VALUE_TRUE;

	/* Succeeded: false. */
	return VM_VALUE_FALSE;
}

/* Puts a data property on an object held in a pinned slot, its value held in another. */
static int
webgl_member_set(
	struct vm_realm *realm,
	const vm_value *object,
	const char *name,
	const vm_value *value)
{
	vm_value key;
	int error;

	/* The key, which never moves, before the object and the value are read. */
	key = vm_key_from_ascii(realm->heap, name);
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;
	error = vm_object_define(realm->heap, vm_object_of(*object), key, *value, VM_PROPERTY_DEFAULT);
	if (error != 0)
		return error;

	/* Succeeded: the member. */
	return 0;
}

/* clear(mask). */
static int
webgl_clear_run(
	struct webgl_call *call,
	vm_value *result)
{
	UNUSED_PARAMETER(result);

	if (call->context != NULL)
		webgl_clear(call->context, call->arguments[0].number);

	/* Succeeded: nothing to give. */
	return 0;
}

/* clearColor(red, green, blue, alpha). */
static int
webgl_clear_color_run(
	struct webgl_call *call,
	vm_value *result)
{
	UNUSED_PARAMETER(result);

	if (call->context != NULL)
		webgl_clear_color(call->context, call->arguments[0].real, call->arguments[1].real, call->arguments[2].real, call->arguments[3].real);

	/* Succeeded: nothing to give. */
	return 0;
}

/* viewport(x, y, width, height). */
static int
webgl_viewport_run(
	struct webgl_call *call,
	vm_value *result)
{
	UNUSED_PARAMETER(result);

	if (call->context != NULL)
		webgl_viewport(call->context, call->arguments[0].integer, call->arguments[1].integer, call->arguments[2].integer, call->arguments[3].integer);

	/* Succeeded: nothing to give. */
	return 0;
}

/* getError(): 0 once the page left the context. */
static int
webgl_get_error_run(
	struct webgl_call *call,
	vm_value *result)
{
	GLenum error;

	error = GL_NO_ERROR;
	if (call->context != NULL)
		error = webgl_get_error(call->context);

	/* Succeeded: the error's number. */
	*result = vm_value_int32((int32_t)error);
	return 0;
}

/* getContextAttributes(): what was given and what was asked, or null once lost. */
static int
webgl_context_attributes_run(
	struct webgl_call *call,
	vm_value *result)
{
	static const char *const powers[] = { "default", "low-power", "high-performance" };
	struct webgl_attributes given;
	struct vm_realm *realm;
	struct bind_webgl *webgl;
	vm_value object;
	vm_value value;
	size_t mark;
	int lost;
	int status;

	/* Null once the context is lost or left. */
	*result = VM_VALUE_NULL;
	if (call->context == NULL)
		return 0;
	lost = webgl_context_lost(call->context);
	if (lost)
		return 0;
	webgl_context_attributes(call->context, &given);
	realm = call->realm;
	webgl = call->webgl;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	object = VM_VALUE_UNDEFINED;
	value = VM_VALUE_UNDEFINED;
	vm_pin_local(realm->heap, &object);
	vm_pin_local(realm->heap, &value);
	object = vm_value_cell(vm_object_create(realm->heap, realm->object_prototype));
	if (object == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);

	/* Each member, in the order of the names. */
	value = webgl_boolean(given.alpha);
	status = webgl_member_set(realm, &object, "alpha", &value);
	if (status == 0) {
		value = webgl_boolean(given.antialias);
		status = webgl_member_set(realm, &object, "antialias", &value);
	}
	if (status == 0) {
		value = webgl_boolean(given.depth);
		status = webgl_member_set(realm, &object, "depth", &value);
	}
	if (status == 0) {
		value = webgl_boolean(webgl->desynchronized);
		status = webgl_member_set(realm, &object, "desynchronized", &value);
	}
	if (status == 0) {
		value = webgl_boolean(webgl->fail_if_major_performance_caveat);
		status = webgl_member_set(realm, &object, "failIfMajorPerformanceCaveat", &value);
	}
	if (status == 0)
		status = bind_string(realm, powers[webgl->power_preference], &value);
	if (status == 0)
		status = webgl_member_set(realm, &object, "powerPreference", &value);
	if (status == 0) {
		value = webgl_boolean(given.premultiplied_alpha);
		status = webgl_member_set(realm, &object, "premultipliedAlpha", &value);
	}
	if (status == 0) {
		value = webgl_boolean(given.preserve_drawing_buffer);
		status = webgl_member_set(realm, &object, "preserveDrawingBuffer", &value);
	}
	if (status == 0) {
		value = webgl_boolean(given.stencil);
		status = webgl_member_set(realm, &object, "stencil", &value);
	}
	if (status == 0) {
		value = webgl_boolean(webgl->xr_compatible);
		status = webgl_member_set(realm, &object, "xrCompatible", &value);
	}
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the new object. */
	*result = object;
	return vm_pin_return(realm->heap, mark, 0);
}

/* isContextLost(). */
static int
webgl_context_lost_run(
	struct webgl_call *call,
	vm_value *result)
{
	int lost;

	lost = 1;
	if (call->context != NULL)
		lost = webgl_context_lost(call->context);

	/* Succeeded: whether it is. */
	*result = webgl_boolean(lost);
	return 0;
}

/* getSupportedExtensions(): none yet, or null once lost. */
static int
webgl_extensions_run(
	struct webgl_call *call,
	vm_value *result)
{
	struct vm_object *array;
	int lost;
	int status;

	/* Null once the context is lost or left. */
	*result = VM_VALUE_NULL;
	if (call->context == NULL)
		return 0;
	lost = webgl_context_lost(call->context);
	if (lost)
		return 0;
	status = bind_array_create(call->realm, &array);
	if (status != 0)
		return status;

	/* Succeeded: the empty list. */
	*result = vm_value_cell(array);
	return 0;
}

/* getExtension(name): none yet. */
static int
webgl_extension_run(
	struct webgl_call *call,
	vm_value *result)
{
	UNUSED_PARAMETER(call);

	/* Succeeded: no extension of that name. */
	*result = VM_VALUE_NULL;
	return 0;
}

/* The canvas attribute: the element the context belongs to. */
static int
webgl_canvas_run(
	struct webgl_call *call,
	vm_value *result)
{
	struct bind_window *window;
	int status;

	window = bind_window_of(call->realm);
	status = bind_wrap(window, &call->webgl->element->node, result);
	if (status != 0)
		return status;

	/* Succeeded: the element. */
	return 0;
}

/* drawingBufferWidth: the buffer's, 0 once the page left the context. */
static int
webgl_width_run(
	struct webgl_call *call,
	vm_value *result)
{
	uint32_t width;
	uint32_t height;

	width = 0U;
	if (call->context != NULL) {
		webgl_size_fit(call->webgl);
		webgl_context_size(call->context, &width, &height);
	}

	/* Succeeded: the width. */
	*result = vm_value_int32((int32_t)width);
	return 0;
}

/* drawingBufferHeight: the buffer's, 0 once the page left the context. */
static int
webgl_height_run(
	struct webgl_call *call,
	vm_value *result)
{
	uint32_t width;
	uint32_t height;

	height = 0U;
	if (call->context != NULL) {
		webgl_size_fit(call->webgl);
		webgl_context_size(call->context, &width, &height);
	}

	/* Succeeded: the height. */
	*result = vm_value_int32((int32_t)height);
	return 0;
}
