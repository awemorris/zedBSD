/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The script groups of the surface table: the interfaces whose members are
 * written in a script (bind/surface-js/<name>.js) that is evaluated when a
 * page first uses one of them, and kept for the window.
 *
 * A group's source evaluates to a function of a host object that gives an
 * object of functions by interface and member.  The host has no prototype
 * and holds the built-ins the realm was made with and the natives below (the
 * common ones, and the group's own), so nothing a page changes is reached
 * through it.  A member of the table forwards to the group's function: an
 * attribute's getter to "get_" and its setter to "set_" before the member's
 * name, an operation to the name, a static operation to "static_" before it,
 * each with the receiver first (a static operation without it); new makes an
 * object with new.target's prototype and calls "construct" with it.
 *
 * The windows of a top-level window's tree keep the records of a group's
 * values in one WeakMap, so that a member of one frame's interface finds the
 * record of another frame's object.  The functions here are the only places
 * that run a group.
 */

#include "bind/internal.h"
#include "bind/surface.h"
#include "css/internal.h"
#include "js/builtin.h"

#include <errno.h>
#include <float.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The arguments a forwarded call keeps on the C stack; a longer list is allocated. */
#define SURFACE_GROUP_ARGUMENTS 16U

/* The longest name of a function of a group (a prefix and a member's name), with its end. */
#define SURFACE_GROUP_NAME_SIZE 96U

/* The longest name of an interface the host's prototype() looks up, with its end. */
#define SURFACE_GROUP_INTERFACE_SIZE 64U

/*
 * The kinds of the tokens the host's tokens() gives a script; the scripts
 * read these numbers, not the tokenizer's.
 */
enum surface_group_token {
	SURFACE_TOKEN_OTHER = 0,
	SURFACE_TOKEN_IDENT = 1,
	SURFACE_TOKEN_FUNCTION = 2,
	SURFACE_TOKEN_NUMBER = 3,
	SURFACE_TOKEN_PERCENTAGE = 4,
	SURFACE_TOKEN_DIMENSION = 5,
	SURFACE_TOKEN_WHITESPACE = 6,
	SURFACE_TOKEN_COMMA = 7,
	SURFACE_TOKEN_CLOSE_PAREN = 8,
	SURFACE_TOKEN_OPEN_PAREN = 9,
	SURFACE_TOKEN_DELIM = 10,
	SURFACE_TOKEN_STRING = 11,
	SURFACE_TOKEN_URL = 12
};

/* A built-in every group's host holds, taken from the realm's primordials: its name there and its place in them. */
struct surface_group_primordial {
	const char *name;
	int index;
};

/* A group and the natives its host has besides the common ones. */
struct surface_group_natives {
	const char *group;
	const struct bind_group_native *natives;
};

static int surface_group_forward(struct vm_realm *realm, const char *prefix, int with_receiver, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int surface_group_run(struct vm_realm *realm, vm_value function, const vm_value *first, const vm_value *args, unsigned count, vm_value *result);
static int surface_group_function(struct vm_realm *realm, struct vm_object *group, const char *interface_name, const char *prefix, const char *member, vm_value *function);
static int surface_group_own(struct vm_realm *realm, struct vm_object *object, const char *name, vm_value *value);
static int surface_group_host(struct bind_window *window, unsigned group, struct vm_object **host);
static int surface_group_add_native(struct vm_realm *realm, struct vm_object *host, const struct bind_group_native *native, unsigned group);
static int surface_group_native_registry(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int surface_group_native_exception(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int surface_group_native_tokens(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int surface_group_native_internals(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int surface_group_native_lower(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int surface_group_native_append(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int surface_group_native_brand(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int surface_group_tokens_array(struct vm_realm *realm, const struct wb_units *source, const struct css_token *tokens, size_t count, vm_value *result);
static int surface_group_token_fields(struct vm_realm *realm, const struct wb_units *source, const struct css_token *token, struct vm_object *array, uint32_t first);
static int surface_group_token_kind(int type);
static int surface_group_string(struct vm_realm *realm, const uint16_t *units, size_t length, vm_value *value);

/* The natives every group's host has; the names are what the scripts call them.  Constant for the life of the program. */
static const struct bind_group_native surface_group_common[] = {
	{ "registry", 1, surface_group_native_registry },
	{ "prototype", 1, bind_surface_group_prototype },
	{ "domException", 2, surface_group_native_exception },
	{ "tokens", 1, surface_group_native_tokens },
	{ "lower", 1, surface_group_native_lower },
	{ "append", 2, surface_group_native_append },
	{ "brand", 2, surface_group_native_brand },
	{ "internals", 1, surface_group_native_internals },
	{ NULL, 0, NULL }
};

/* The built-ins every group's host holds.  Constant for the life of the program. */
static const struct surface_group_primordial surface_group_primordials[] = {
	{ "call", JS_PRIMORDIAL_CALL_UNCURRIED },
	{ "apply", JS_PRIMORDIAL_APPLY },
	{ "create", JS_PRIMORDIAL_CREATE },
	{ "defineProperty", JS_PRIMORDIAL_DEFINE_PROPERTY },
	{ "getOwnPropertyDescriptor", JS_PRIMORDIAL_GET_OWN_PROPERTY_DESCRIPTOR },
	{ "WeakMap", JS_PRIMORDIAL_WEAK_MAP },
	{ "weakMapGet", JS_PRIMORDIAL_WEAK_MAP_GET },
	{ "weakMapSet", JS_PRIMORDIAL_WEAK_MAP_SET },
	{ "TypeError", JS_PRIMORDIAL_TYPE_ERROR },
	{ "RangeError", JS_PRIMORDIAL_RANGE_ERROR },
	{ "symbolIterator", JS_PRIMORDIAL_SYMBOL_ITERATOR },
	{ "symbolToStringTag", JS_PRIMORDIAL_SYMBOL_TO_STRING_TAG },
	{ "iteratorPrototype", JS_PRIMORDIAL_ITERATOR_PROTOTYPE },
	{ "Proxy", JS_PRIMORDIAL_PROXY },
	{ "reflectGet", JS_PRIMORDIAL_REFLECT_GET },
	{ "reflectSet", JS_PRIMORDIAL_REFLECT_SET },
	{ "reflectHas", JS_PRIMORDIAL_REFLECT_HAS },
	{ "reflectOwnKeys", JS_PRIMORDIAL_REFLECT_OWN_KEYS },
	{ "reflectDeleteProperty", JS_PRIMORDIAL_REFLECT_DELETE_PROPERTY },
	{ "reflectDefineProperty", JS_PRIMORDIAL_REFLECT_DEFINE_PROPERTY },
	{ "toPrecision", JS_PRIMORDIAL_NUMBER_TO_PRECISION }
};

/* The groups and their natives.  Constant for the life of the program. */
static const struct surface_group_natives surface_group_lists[] = {
	{ "geometry", bind_geometry_natives },
	{ "svg-values", bind_svg_values_natives },
	{ "locks", bind_lock_group_natives },
	{ "scheduler", bind_scheduler_group_natives },
	{ "streams-bytes", bind_streams_group_natives },
	{ "trusted-types", bind_trusted_natives },
	{ "typed-om", bind_typed_om_natives },
	{ "typed-om-map", bind_typed_om_map_natives },
	{ "typed-om-reify", bind_typed_om_reify_natives },
	{ "typed-om-style", bind_typed_om_style_natives },
	{ "url-pattern", bind_url_pattern_natives },
	{ "web-audio", bind_web_audio_natives }
};

/*
 * Gives a script group's object of functions by its number, evaluating the
 * group when the window has not yet.
 *
 * A failed evaluation is not kept, so the next use evaluates it again.  It
 * returns 0, EINVAL (no such group, a window that is gone, or a group that
 * gave no object), ENOMEM or VM_THROWN.
 */
int
bind_surface_group(
	struct bind_window *window,
	unsigned group,
	struct vm_object **object)
{
	const char *name;
	struct vm_realm *realm;
	struct vm_object *host;
	vm_value function;
	vm_value argument;
	vm_value made;
	size_t mark;
	int error;

	/* Refuses a number that is no group's, and a window that has let its table go. */
	name = bind_surface_group_name(group);
	if (name == NULL)
		return EINVAL;
	if (window->surface_groups == NULL)
		return EINVAL;

	/* A group evaluated before is the one every use gets. */
	if (window->surface_groups[group] != NULL) {
		*object = window->surface_groups[group];
		return 0;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &argument);
	vm_pin_local(window->realm->heap, &function);
	vm_pin_local(window->realm->heap, &made);

	/* The group's function, compiled once for the heap. */
	realm = window->realm;
	function = VM_VALUE_UNDEFINED;
	error = bind_prelude_group(realm, name, &function);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);

	/* What the function is called with. */
	host = NULL;
	error = surface_group_host(window, group, &host);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);

	/* Its result is the group's object of functions. */
	argument = vm_value_cell(host);
	made = VM_VALUE_UNDEFINED;
	error = vm_call(realm, function, VM_VALUE_UNDEFINED, &argument, 1, &made);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);
	if (!vm_value_is_object(made))
		return vm_pin_return(window->realm->heap, mark, EINVAL);
	if (window->surface_groups == NULL)
		return vm_pin_return(window->realm->heap, mark, EINVAL);

	/* Kept for the window; the window's trace marks it. */
	window->surface_groups[group] = vm_object_of(made);
	*object = window->surface_groups[group];

	/* Succeeded: the group is evaluated. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* The getter of an attribute a script group implements: calls "get_NAME" with the receiver. */
int
bind_surface_script_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	/* Forwards to the group's getter. */
	error = surface_group_forward(realm, "get_", 1, this_value, args, count, result);
	if (error != 0)
		return error;

	/* Succeeded: the getter's value. */
	return 0;
}

/* The setter of an attribute a script group implements: calls "set_NAME" with the receiver and the value. */
int
bind_surface_script_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	/* Forwards to the group's setter. */
	error = surface_group_forward(realm, "set_", 1, this_value, args, count, result);
	if (error != 0)
		return error;

	/* Succeeded: a setter gives undefined. */
	*result = VM_VALUE_UNDEFINED;
	return 0;
}

/* An operation a script group implements: calls "NAME" with the receiver and the arguments. */
int
bind_surface_script_call(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	/* Forwards to the group's operation. */
	error = surface_group_forward(realm, "", 1, this_value, args, count, result);
	if (error != 0)
		return error;

	/* Succeeded: the operation's result. */
	return 0;
}

/* A static operation a script group implements: calls "static_NAME" with the arguments only. */
int
bind_surface_script_static(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	/* Forwards to the group's static operation. */
	error = surface_group_forward(realm, "static_", 0, this_value, args, count, result);
	if (error != 0)
		return error;

	/* Succeeded: the operation's result. */
	return 0;
}

/* What a call without new of an interface a group constructs does: it throws, naming the interface. */
int
bind_surface_script_plain_call(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct surface_interface *entry;
	char text[192];
	uint32_t number;
	uint32_t index;
	int status;
	int error;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Which interface's object is being called. */
	*result = VM_VALUE_UNDEFINED;
	error = bind_surface_callee(realm, &number, &index);
	if (error != 0)
		return error;
	entry = bind_surface_entry(number);
	if (entry == NULL)
		return EINVAL;

	/* The error browsers throw for a DOM constructor called as a function. */
	snprintf(text, sizeof(text), "Failed to construct '%s': Please use the 'new' operator, this DOM object constructor cannot be called as a function.", entry->name);
	status = vm_throw_type_error(realm, text);

	/* Reports the throw. */
	return status;
}

/*
 * What new of an interface a group constructs does: makes an object with the
 * prototype new.target gives (the interface's own when it gives none), and
 * calls the interface's "construct" with it and the arguments.  An object the
 * function returns is the result instead.
 */
int
bind_surface_script_construct(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct surface_interface *entry;
	struct bind_window *window;
	struct vm_object *fallback;
	struct vm_object *prototype;
	struct vm_object *group;
	vm_value object;
	vm_value new_target;
	vm_value function;
	vm_value receiver;
	vm_value made;
	uint32_t number;
	uint32_t index;
	int status;
	size_t mark;
	int error;

	UNUSED_PARAMETER(this_value);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &function);
	vm_pin_local(realm->heap, &made);
	vm_pin_local(realm->heap, &new_target);
	vm_pin_local(realm->heap, &object);
	vm_pin_local(realm->heap, &receiver);

	/* Which interface, and new.target, both read before any script runs. */
	*result = VM_VALUE_UNDEFINED;
	error = bind_surface_callee(realm, &number, &index);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	entry = bind_surface_entry(number);
	if (entry == NULL)
		return vm_pin_return(realm->heap, mark, EINVAL);
	new_target = realm->new_target;

	/* A window that has let its table go makes nothing. */
	window = bind_window_of(realm);
	if (window == NULL || window->surface_groups == NULL) {
		status = bind_throw_illegal(realm);
		return vm_pin_return(realm->heap, mark, status);
	}

	/* The object, with new.target's prototype or else the interface's. */
	fallback = NULL;
	error = bind_surface_prototype(window, number, &fallback);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	prototype = NULL;
	error = vm_construct_prototype(realm, new_target, fallback, &prototype);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	object = vm_value_cell(vm_object_create(realm->heap, prototype));
	if (object == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);

	/* The group's constructor of the interface. */
	group = NULL;
	error = bind_surface_group(window, entry->group, &group);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	function = VM_VALUE_UNDEFINED;
	error = surface_group_function(realm, group, entry->name, "", "construct", &function);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	receiver = object;
	made = VM_VALUE_UNDEFINED;
	error = surface_group_run(realm, function, &receiver, args, count, &made);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* An object the constructor gives takes the new one's place. */
	if (vm_value_is_object(made)) {
		*result = made;
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* Succeeded: the object the constructor filled. */
	*result = receiver;
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Calls a function of the group that implements an interface of the table (by
 * the interface's name), in the running realm's window, with arguments that are
 * no cells (numbers) or that the caller has pinned.  For a member written in C
 * that gives an object of a script group.
 */
int
bind_surface_group_call(
	struct vm_realm *realm,
	const char *interface,
	const char *name,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct surface_interface *entry;
	struct bind_window *window;
	struct vm_object *group;
	vm_value function;
	uint32_t number;
	size_t mark;
	int error;

	/* Finds the interface's group entry in the surface table. */
	window = bind_window_of(realm);
	if (window == NULL || window->surface_groups == NULL)
		return EINVAL;
	error = bind_surface_number(interface, &number);
	if (error != 0)
		return error;
	entry = bind_surface_entry(number);
	if (entry == NULL)
		return EINVAL;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &function);
	function = VM_VALUE_UNDEFINED;

	/* Loads the group and calls its function. */
	group = NULL;
	error = bind_surface_group(window, entry->group, &group);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = surface_group_own(realm, group, name, &function);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = vm_call(realm, function, VM_VALUE_UNDEFINED, args, count, result);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: what the function returned. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Reads the numeric fields of a script-backed geometry object (DOMPoint,
 * DOMPointReadOnly, DOMQuad, DOMMatrix or DOMMatrixReadOnly) through the
 * unmodifiable geometry script group without invoking page-replaceable getters.
 */
int
bind_surface_geometry_read(
	struct vm_realm *realm,
	vm_value value,
	vm_value *result)
{
	const struct surface_interface *entry;
	struct bind_window *window;
	struct vm_object *group;
	vm_value function;
	uint32_t number;
	size_t mark;
	int error;

	/* Finds the geometry group entry in the surface table. */
	*result = VM_VALUE_NULL;
	window = bind_window_of(realm);
	if (window == NULL || window->surface_groups == NULL)
		return 0;
	error = bind_surface_number("DOMPoint", &number);
	if (error != 0)
		return error;
	entry = bind_surface_entry(number);
	if (entry == NULL)
		return EINVAL;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &value);
	vm_pin_local(realm->heap, &function);

	/* Loads the geometry group and calls its internal reader. */
	group = NULL;
	error = bind_surface_group(window, entry->group, &group);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	function = VM_VALUE_UNDEFINED;
	error = surface_group_own(realm, group, "__cloneRead", &function);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = surface_group_run(realm, function, &value, NULL, 0U, result);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the numbers array, or null. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Gives navigator.locks: what the script group "locks" makes once for the window. */
int
bind_surface_lock_manager(
	struct vm_realm *realm,
	vm_value *result)
{
	const struct surface_interface *entry;
	struct bind_window *window;
	struct vm_object *group;
	vm_value function;
	vm_value argument;
	uint32_t number;
	size_t mark;
	int error;

	/* Finds the group of LockManager in the surface table. */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	if (window == NULL || window->surface_groups == NULL)
		return EINVAL;
	error = bind_surface_number("LockManager", &number);
	if (error != 0)
		return error;
	entry = bind_surface_entry(number);
	if (entry == NULL)
		return EINVAL;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &function);

	/* Loads the group and calls its maker of the manager. */
	group = NULL;
	error = bind_surface_group(window, entry->group, &group);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	function = VM_VALUE_UNDEFINED;
	error = surface_group_own(realm, group, "__manager", &function);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	argument = VM_VALUE_UNDEFINED;
	error = surface_group_run(realm, function, &argument, NULL, 0U, result);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the manager. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Makes a DOMStringList of the lines of a text, each ended by LF, in the
 * window of a realm: what location.ancestorOrigins gives.  The object is made
 * by the script group "string-list".  Returns 0, EINVAL, ENOMEM or
 * VM_THROWN.
 */
int
bind_surface_string_list(
	struct vm_realm *realm,
	const char *lines,
	size_t length,
	vm_value *result)
{
	const struct surface_interface *entry;
	struct bind_window *window;
	struct vm_object *group;
	struct vm_string *text;
	vm_value function;
	vm_value argument;
	uint32_t number;
	size_t mark;
	int error;

	/* Finds the group of DOMStringList in the surface table. */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	if (window == NULL || window->surface_groups == NULL)
		return EINVAL;
	error = bind_surface_number("DOMStringList", &number);
	if (error != 0)
		return error;
	entry = bind_surface_entry(number);
	if (entry == NULL)
		return EINVAL;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	function = VM_VALUE_UNDEFINED;
	argument = VM_VALUE_UNDEFINED;
	vm_pin_local(realm->heap, &function);
	vm_pin_local(realm->heap, &argument);

	/* Loads the group and takes its maker of a list. */
	group = NULL;
	error = bind_surface_group(window, entry->group, &group);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = surface_group_own(realm, group, "__make", &function);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* The maker takes the lines as one string (an empty text has no data to point at). */
	text = vm_string_from_utf8(realm->heap, length != 0 ? lines : "", length);
	if (text == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	argument = vm_value_cell(text);
	error = surface_group_run(realm, function, &argument, NULL, 0U, result);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the list. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Constructs a script-backed geometry object (DOMPoint, DOMPointReadOnly,
 * DOMQuad, DOMMatrix or DOMMatrixReadOnly) from its interface name and numeric
 * array through the unmodifiable geometry script group.
 */
int
bind_surface_geometry_make(
	struct vm_realm *realm,
	vm_value name,
	vm_value values,
	vm_value *result)
{
	const struct surface_interface *entry;
	struct bind_window *window;
	struct vm_object *group;
	vm_value function;
	uint32_t number;
	size_t mark;
	int error;

	/* Finds the geometry group entry in the surface table. */
	*result = VM_VALUE_NULL;
	window = bind_window_of(realm);
	if (window == NULL || window->surface_groups == NULL)
		return EINVAL;
	error = bind_surface_number("DOMPoint", &number);
	if (error != 0)
		return error;
	entry = bind_surface_entry(number);
	if (entry == NULL)
		return EINVAL;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &name);
	vm_pin_argument(realm->heap, &values);
	vm_pin_local(realm->heap, &function);

	/* Loads the geometry group and calls its internal constructor. */
	group = NULL;
	error = bind_surface_group(window, entry->group, &group);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	function = VM_VALUE_UNDEFINED;
	error = surface_group_own(realm, group, "__cloneMake", &function);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = surface_group_run(realm, function, &name, &values, 1U, result);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the reconstructed geometry object. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Calls the group's function of the running member with the receiver (when with_receiver) and the arguments. */
static int
surface_group_forward(
	struct vm_realm *realm,
	const char *prefix,
	int with_receiver,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct surface_interface *entry;
	const struct surface_member *member;
	struct bind_window *window;
	struct vm_object *group;
	const vm_value *first;
	vm_value function;
	uint32_t number;
	uint32_t index;
	int status;
	size_t mark;
	int error;

	/* Which member is running, read before anything changes the function that runs. */
	*result = VM_VALUE_UNDEFINED;
	error = bind_surface_callee(realm, &number, &index);
	if (error != 0)
		return error;
	entry = bind_surface_entry(number);
	if (entry == NULL)
		return EINVAL;
	member = bind_surface_entry_member(entry, index);
	if (member == NULL)
		return EINVAL;

	/* A window that has let its table go has no groups. */
	window = bind_window_of(realm);
	if (window == NULL || window->surface_groups == NULL) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &function);
	vm_pin_argument(realm->heap, &this_value);

	/* The group that implements the member, which need not be the constructor's, and the member's function in it. */
	group = NULL;
	error = bind_surface_group(window, member->group, &group);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	function = VM_VALUE_UNDEFINED;
	error = surface_group_function(realm, group, entry->name, prefix, member->name, &function);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Calls it, the receiver first unless the member is static. */
	first = NULL;
	if (with_receiver)
		first = &this_value;
	error = surface_group_run(realm, function, first, args, count, result);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the function's result. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Calls a function with *first (when first is not NULL) and then the
 * arguments.  A longer list than the C stack's is allocated, and whichever
 * buffer holds the arguments is pinned across the call.
 */
static int
surface_group_run(
	struct vm_realm *realm,
	vm_value function,
	const vm_value *first,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_pin_vector pin;
	vm_value fixed[SURFACE_GROUP_ARGUMENTS];
	vm_value *allocated;
	size_t filled;
	unsigned total;
	unsigned index;
	unsigned offset;
	size_t mark;
	int error;

	/* The list's length: the arguments and the first value. */
	offset = 0;
	if (first != NULL)
		offset = 1U;
	if (count > UINT32_MAX / sizeof(*allocated) - 1U)
		return ENOMEM;
	total = count + offset;

	/* Takes the C stack's list, or allocates one that is long enough. */
	if (total <= SURFACE_GROUP_ARGUMENTS) {
		for (index = 0; index < SURFACE_GROUP_ARGUMENTS; index++)
			fixed[index] = VM_VALUE_UNDEFINED;
		if (first != NULL)
			fixed[0] = *first;
		for (index = 0; index < count; index++)
			fixed[offset + index] = args[index];

		/* Pins the C stack's argument array across the call. */
		mark = vm_pin_enter(realm->heap);
		vm_pin_local_values(realm->heap, fixed, SURFACE_GROUP_ARGUMENTS);
		error = vm_call(realm, function, VM_VALUE_UNDEFINED, fixed, total, result);
		vm_pin_leave(realm->heap, mark);
	} else {
		allocated = malloc((size_t)total * sizeof(*allocated));
		if (allocated == NULL)
			return ENOMEM;
		if (first != NULL)
			allocated[0] = *first;
		for (index = 0; index < count; index++)
			allocated[offset + index] = args[index];

		/* Pins the allocated argument list across the call and clears it before freeing. */
		filled = (size_t)total;
		mark = vm_pin_enter(realm->heap);
		vm_pin_vector(realm->heap, &pin, &allocated, &filled);
		error = vm_call(realm, function, VM_VALUE_UNDEFINED, allocated, total, result);
		filled = 0U;
		vm_pin_leave(realm->heap, mark);
		free(allocated);
	}
	if (error != 0)
		return error;

	/* Succeeded: the function's result. */
	return 0;
}

/*
 * Reads the function of a member from a group's object: group[interface]
 * [prefix + member], both own data properties of objects the page never
 * sees.  EINVAL when the script has no such function, which is a mismatch of
 * the table and the script.
 */
static int
surface_group_function(
	struct vm_realm *realm,
	struct vm_object *group,
	const char *interface_name,
	const char *prefix,
	const char *member,
	vm_value *function)
{
	char name[SURFACE_GROUP_NAME_SIZE];
	vm_value implementation;
	int length;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &implementation);

	/* The interface's object of functions. */
	implementation = VM_VALUE_UNDEFINED;
	error = surface_group_own(realm, group, interface_name, &implementation);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	if (!vm_value_is_object(implementation))
		return vm_pin_return(realm->heap, mark, EINVAL);

	/* The function's name. */
	length = snprintf(name, sizeof(name), "%s%s", prefix, member);
	if (length < 0 || (size_t)length >= sizeof(name))
		return vm_pin_return(realm->heap, mark, EINVAL);

	/* The function. */
	error = surface_group_own(realm, vm_object_of(implementation), name, function);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the member's function. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Reads an own data property of an object of a group. */
static int
surface_group_own(
	struct vm_realm *realm,
	struct vm_object *object,
	const char *name,
	vm_value *value)
{
	struct vm_property property;
	vm_value key;
	int found;
	int error;

	/* The property's key. */
	key = vm_key_from_ascii(realm->heap, name);
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;

	/* The own property, which a script's literal makes a data property. */
	found = vm_object_get_own(realm->heap, object, key, &property);
	if (found < 0) {
		error = vm_lookup_status(found);
		return error;
	}
	if (found == 0 || (property.attributes & VM_PROPERTY_ACCESSOR) != 0U)
		return EINVAL;

	/* Succeeded: the property's value. */
	*value = *property.value;
	return 0;
}

/* Makes the host object a group's function is called with: no prototype, the built-ins and the natives. */
static int
surface_group_host(
	struct bind_window *window,
	unsigned group,
	struct vm_object **host)
{
	const struct bind_group_native *own;
	const char *name;
	struct vm_realm *realm;
	vm_value primordials;
	vm_value made;
	vm_value value;
	size_t index;
	size_t mark;
	int error;

	/* The group's own natives, by its name; a group the list does not have has only the common ones. */
	name = bind_surface_group_name(group);
	if (name == NULL)
		return EINVAL;
	own = NULL;
	for (index = 0; index < sizeof(surface_group_lists) / sizeof(surface_group_lists[0]); index++) {
		if (strcmp(surface_group_lists[index].group, name) == 0) {
			own = surface_group_lists[index].natives;
			break;
		}
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &made);
	vm_pin_local(window->realm->heap, &primordials);

	/* No prototype: nothing a page adds to Object.prototype is found through it. */
	realm = window->realm;
	made = vm_value_cell(vm_object_create(realm->heap, NULL));
	if (made == VM_VALUE_EMPTY)
		return vm_pin_return(window->realm->heap, mark, ENOMEM);

	/* The built-ins the realm was made with, which no script can have replaced. */
	primordials = vm_value_cell(realm->intrinsics[VM_INTRINSIC_PRIMORDIALS]);
	if (primordials == VM_VALUE_EMPTY)
		return vm_pin_return(window->realm->heap, mark, EINVAL);
	for (index = 0; index < sizeof(surface_group_primordials) / sizeof(surface_group_primordials[0]); index++) {
		value = VM_VALUE_UNDEFINED;
		error = js_builtin_part_value(vm_object_of(primordials), (uint32_t)surface_group_primordials[index].index, &value);
		if (error != 0)
			return vm_pin_return(window->realm->heap, mark, error);
		error = js_builtin_value(realm, vm_object_of(made), surface_group_primordials[index].name, value, JS_BUILTIN_METHOD);
		if (error != 0)
			return vm_pin_return(window->realm->heap, mark, error);
	}

	/* The common natives. */
	for (index = 0; surface_group_common[index].name != NULL; index++) {
		error = surface_group_add_native(realm, vm_object_of(made), &surface_group_common[index], group);
		if (error != 0)
			return vm_pin_return(window->realm->heap, mark, error);
	}

	/* The group's natives. */
	for (index = 0; own != NULL && own[index].name != NULL; index++) {
		error = surface_group_add_native(realm, vm_object_of(made), &own[index], group);
		if (error != 0)
			return vm_pin_return(window->realm->heap, mark, error);
	}

	/* Succeeded: the host object is made. */
	*host = vm_object_now(vm_object_of(made));
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* Puts one native on a host object; the function keeps its group's number (registry() reads it). */
static int
surface_group_add_native(
	struct vm_realm *realm,
	struct vm_object *host,
	const struct bind_group_native *native,
	unsigned group)
{
	struct vm_function *function;
	vm_value host_value;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	host_value = vm_value_cell(host);
	vm_pin_argument(realm->heap, &host_value);

	/* The function and the group it belongs to; an int32 is no cell, so no barrier is needed. */
	function = NULL;
	error = js_builtin_function(realm, native->name, native->length, native->native, NULL, &function);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	function->data = vm_value_int32((int32_t)group);

	/* The host's property. */
	error = js_builtin_value(realm, vm_object_of(host_value), native->name, vm_value_cell(function), JS_BUILTIN_METHOD);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the host has the native. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * registry(candidate): the WeakMap the group keeps the records of its values
 * in, one for all the windows of a top-level window's tree: the top-level
 * window's, which is candidate when it has none yet (its group may run after
 * its frames').  A window whose top-level window is not found (or is of
 * another heap, or has let its table go) keeps its own.
 */
static int
surface_group_native_registry(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct vm_function *callee;
	struct bind_window *window;
	struct bind_window *top;
	vm_value candidate;
	struct vm_object *prototype;
	int32_t group;
	int done;
	int error;

	UNUSED_PARAMETER(this_value);

	/* The group, which the running function keeps. */
	callee = js_builtin_callee(realm);
	if (callee == NULL || !vm_value_is_int32(callee->data))
		return EINVAL;
	group = vm_value_as_int32(callee->data);
	if (group < 0 || bind_surface_group_name((unsigned)group) == NULL)
		return EINVAL;
	candidate = js_argument(args, count, 0);
	if (!vm_value_is_object(candidate))
		return EINVAL;

	/* A window that has let its table go keeps the candidate itself. */
	*result = candidate;
	window = bind_window_of(realm);
	if (window == NULL || window->surface_registries == NULL)
		return 0;

	/* The window whose tree it serves. */
	top = NULL;
	error = bind_prelude_joint_top(realm, window, &top);
	if (error != 0)
		return error;
	if (top == NULL || top->realm->heap != realm->heap || top->surface_registries == NULL)
		top = window;

	/* The first one given is kept (the window's trace marks it). */
	if (top->surface_registries[group] == NULL) {
		/* A frame's has the top-level window's prototype instead of its own, which would keep the frame's realm as long as the page. */
		if (top != window) {
			prototype = top->realm->intrinsics[VM_INTRINSIC_WEAK_MAP_PROTOTYPE];
			error = vm_set_prototype(realm, vm_object_of(candidate), prototype, &done);
			if (error != 0)
				return error;
			candidate = js_argument(args, count, 0);
		}
		top->surface_registries[group] = vm_value_as_cell(candidate);
	}

	/* Succeeded: the tree's registry. */
	*result = vm_value_cell(top->surface_registries[group]);
	return 0;
}

/*
 * prototype(name): the prototype object of an interface of the table, made
 * when it is not yet, whatever the page did with the global object's name.
 * The groups' hosts have it, and the prelude's natives as surfacePrototype.
 */
int
bind_surface_group_prototype(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	char name[SURFACE_GROUP_INTERFACE_SIZE];
	struct bind_window *window;
	struct vm_object *prototype;
	const struct vm_string *string;
	vm_value given;
	uint32_t number;
	size_t index;
	uint16_t unit;
	int status;
	int error;

	UNUSED_PARAMETER(this_value);

	/* The name, an ASCII string of the script's. */
	given = js_argument(args, count, 0);
	if (!vm_value_is_string(given))
		return EINVAL;
	string = (const struct vm_string *)vm_value_as_cell(given);
	if (string->length >= sizeof(name))
		return EINVAL;
	for (index = 0; index < string->length; index++) {
		unit = vm_string_at(string, index);
		if (unit > 0x7fU)
			return EINVAL;
		name[index] = (char)unit;
	}
	name[string->length] = '\0';

	/* A window that has let its table go has no interfaces. */
	window = bind_window_of(realm);
	if (window == NULL || window->surface_objects == NULL) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* The interface's prototype. */
	error = bind_surface_number(name, &number);
	if (error != 0)
		return EINVAL;
	prototype = NULL;
	error = bind_surface_prototype(window, number, &prototype);
	if (error != 0)
		return error;

	/* Succeeded: the prototype. */
	*result = vm_value_cell(prototype);
	return 0;
}

/* domException(name, message): a DOMException of the native's realm, for the script to throw. */
static int
surface_group_native_exception(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value name;
	vm_value message;
	int status;
	int error;

	UNUSED_PARAMETER(this_value);

	/* The name and the message are strings the script made. */
	name = js_argument(args, count, 0);
	message = js_argument(args, count, 1);
	if (!vm_value_is_string(name) || !vm_value_is_string(message))
		return EINVAL;

	/* A window that is gone makes none. */
	window = bind_window_of(realm);
	if (window == NULL) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* The exception. */
	error = bind_dom_exception(window, (struct vm_string *)vm_value_as_cell(name), (struct vm_string *)vm_value_as_cell(message), result);
	if (error != 0)
		return error;

	/* Succeeded: the exception, not yet thrown. */
	return 0;
}

/*
 * tokens(text): the CSS tokens of a string as a flat array, four entries a
 * token: its kind (enum surface_group_token), its source text, its number (a
 * percentage's is the number before the %), and its name (an identifier's
 * or a function's name with escapes resolved, a dimension's unit, "%" of a
 * percentage, else "").  There is no end-of-file token, and comments are no
 * tokens.
 */
static int
surface_group_native_tokens(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wb_units source;
	struct wb_arena arena;
	struct css_token *tokens;
	size_t token_count;
	vm_value given;
	int error;

	UNUSED_PARAMETER(this_value);

	/* The text, a string the script converted. */
	given = js_argument(args, count, 0);
	if (!vm_value_is_string(given))
		return EINVAL;
	wb_units_init(&source);
	error = vm_string_append_units((const struct vm_string *)vm_value_as_cell(given), &source);
	if (error != 0) {
		wb_units_release(&source);
		return error;
	}

	/* Its tokens, whose last is the end-of-file token, which is left out. */
	wb_arena_init(&arena, 0);
	tokens = NULL;
	token_count = 0;
	if (source.length != 0U)
		error = css_tokenize(&arena, source.data, source.length, &tokens, &token_count);
	if (token_count != 0U)
		token_count--;

	/* The tokens as the script's array. */
	if (error == 0)
		error = surface_group_tokens_array(realm, &source, tokens, token_count, result);
	wb_arena_release(&arena);
	wb_units_release(&source);
	if (error != 0)
		return error;

	/* Succeeded: the array of the tokens. */
	return 0;
}

/* Makes the array of the tokens: all zeros first, held on the C stack, then each token's four entries. */
static int
surface_group_tokens_array(
	struct vm_realm *realm,
	const struct wb_units *source,
	const struct css_token *tokens,
	size_t count,
	vm_value *result)
{
	vm_value *zeros;
	vm_value array;
	uint32_t entries;
	size_t index;
	size_t mark;
	int error;

	/* Four entries a token, which an array's length must hold. */
	if (count > UINT32_MAX / 4U / sizeof(*zeros))
		return ENOMEM;
	entries = (uint32_t)count * 4U;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &array);

	/* The array of zeros, which are no cells. */
	zeros = malloc(((size_t)entries + 1U) * sizeof(*zeros));
	if (zeros == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	for (index = 0; index < entries; index++)
		zeros[index] = vm_value_int32(0);
	array = VM_VALUE_UNDEFINED;
	error = js_builtin_array(realm, zeros, entries, &array);
	free(zeros);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Each token's entries. */
	for (index = 0; index < count; index++) {
		error = surface_group_token_fields(realm, source, &tokens[index], vm_object_of(array), (uint32_t)index * 4U);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
	}

	/* Succeeded: the array. */
	*result = array;
	return vm_pin_return(realm->heap, mark, 0);
}

/* Writes one token's kind, source text, number and name at the array's entries from first. */
static int
surface_group_token_fields(
	struct vm_realm *realm,
	const struct wb_units *source,
	const struct css_token *token,
	struct vm_object *array,
	uint32_t first)
{
	static const uint16_t percent[] = { '%' };
	const uint16_t *name;
	size_t name_length;
	double number;
	vm_value text;
	vm_value named;
	int kind;
	vm_value array_value;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	array_value = vm_value_cell(array);
	vm_pin_argument(realm->heap, &array_value);
	vm_pin_local(realm->heap, &named);
	vm_pin_local(realm->heap, &text);

	/* The token's source, whose extent the tokenizer keeps. */
	kind = surface_group_token_kind(token->type);
	text = VM_VALUE_UNDEFINED;
	error = surface_group_string(realm, source->data + token->source_start, token->source_end - token->source_start, &text);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Its number and its name, which only some kinds have. */
	number = 0.0;
	name = NULL;
	name_length = 0;
	if (kind == SURFACE_TOKEN_NUMBER || kind == SURFACE_TOKEN_PERCENTAGE || kind == SURFACE_TOKEN_DIMENSION)
		number = token->number;

	/* A number past a float's largest reads as it, as in the other browsers. */
	if (number > (double)FLT_MAX)
		number = (double)FLT_MAX;
	if (number < -(double)FLT_MAX)
		number = -(double)FLT_MAX;
	if (kind == SURFACE_TOKEN_IDENT || kind == SURFACE_TOKEN_FUNCTION || kind == SURFACE_TOKEN_DIMENSION) {
		name = token->text;
		name_length = token->length;
	}
	if (kind == SURFACE_TOKEN_PERCENTAGE) {
		name = percent;
		name_length = 1U;
	}

	/* The four entries, which the array already has. */
	error = vm_object_define(realm->heap, vm_object_of(array_value), vm_value_int32((int32_t)first), vm_value_int32(kind), VM_PROPERTY_DEFAULT);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = vm_object_define(realm->heap, vm_object_of(array_value), vm_value_int32((int32_t)(first + 1U)), text, VM_PROPERTY_DEFAULT);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = vm_object_define(realm->heap, vm_object_of(array_value), vm_value_int32((int32_t)(first + 2U)), vm_value_number(number), VM_PROPERTY_DEFAULT);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	named = VM_VALUE_UNDEFINED;
	error = surface_group_string(realm, name, name_length, &named);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = vm_object_define(realm->heap, vm_object_of(array_value), vm_value_int32((int32_t)(first + 3U)), named, VM_PROPERTY_DEFAULT);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the token is in the array. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Gives the script's number of a tokenizer's kind of token. */
static int
surface_group_token_kind(
	int type)
{
	/* The kinds the scripts read; the others are all one. */
	switch (type) {
	case CSS_TOKEN_IDENT:
		return SURFACE_TOKEN_IDENT;
	case CSS_TOKEN_FUNCTION:
		return SURFACE_TOKEN_FUNCTION;
	case CSS_TOKEN_NUMBER:
		return SURFACE_TOKEN_NUMBER;
	case CSS_TOKEN_PERCENTAGE:
		return SURFACE_TOKEN_PERCENTAGE;
	case CSS_TOKEN_DIMENSION:
		return SURFACE_TOKEN_DIMENSION;
	case CSS_TOKEN_WHITESPACE:
		return SURFACE_TOKEN_WHITESPACE;
	case CSS_TOKEN_COMMA:
		return SURFACE_TOKEN_COMMA;
	case CSS_TOKEN_CLOSE_PAREN:
		return SURFACE_TOKEN_CLOSE_PAREN;
	case CSS_TOKEN_OPEN_PAREN:
		return SURFACE_TOKEN_OPEN_PAREN;
	case CSS_TOKEN_DELIM:
		return SURFACE_TOKEN_DELIM;
	case CSS_TOKEN_STRING:
		return SURFACE_TOKEN_STRING;
	case CSS_TOKEN_URL:
		return SURFACE_TOKEN_URL;
	default:
		return SURFACE_TOKEN_OTHER;
	}
}

/* Makes a string value of UTF-16 units (the empty string of none). */
static int
surface_group_string(
	struct vm_realm *realm,
	const uint16_t *units,
	size_t length,
	vm_value *value)
{
	static const uint16_t nothing[] = { 0 };
	struct vm_string *string;

	/* A string of no units is read from no pointer. */
	if (length == 0U)
		units = nothing;
	string = vm_string_from_units(realm->heap, units, length);
	if (string == NULL)
		return ENOMEM;

	/* Succeeded: the string. */
	*value = vm_value_cell(string);
	return 0;
}

/*
 * internals(name): the functions another group keeps for the groups built on
 * it, evaluating that group when the window has not yet.
 */
static int
surface_group_native_internals(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_object *object;
	const struct vm_string *string;
	const char *name;
	vm_value given;
	unsigned group;
	int status;
	int error;

	UNUSED_PARAMETER(this_value);

	/* The name, a string the script writes. */
	given = js_argument(args, count, 0);
	if (!vm_value_is_string(given))
		return EINVAL;
	string = (const struct vm_string *)vm_value_as_cell(given);

	/* A window that has let its table go has no groups. */
	window = bind_window_of(realm);
	if (window == NULL || window->surface_groups == NULL) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* The group of the name. */
	for (group = 1U; (name = bind_surface_group_name(group)) != NULL; group++) {
		if (vm_string_equal_ascii(string, name))
			break;
	}
	if (name == NULL)
		return EINVAL;
	object = NULL;
	error = bind_surface_group(window, group, &object);
	if (error != 0)
		return error;

	/* What it keeps for the others. */
	error = surface_group_own(realm, object, "internals", result);
	if (error != 0)
		return error;

	/* Succeeded: the group's functions. */
	return 0;
}

/* lower(text): a string with its ASCII letters in lower case. */
static int
surface_group_native_lower(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wb_units units;
	vm_value given;
	size_t index;
	int error;

	UNUSED_PARAMETER(this_value);

	/* The text, a string the script converted. */
	given = js_argument(args, count, 0);
	if (!vm_value_is_string(given))
		return EINVAL;
	wb_units_init(&units);
	error = vm_string_append_units((const struct vm_string *)vm_value_as_cell(given), &units);
	if (error != 0) {
		wb_units_release(&units);
		return error;
	}

	/* Each upper case ASCII letter becomes its lower case one. */
	for (index = 0; index < units.length; index++) {
		if (units.data[index] >= 'A' && units.data[index] <= 'Z')
			units.data[index] = (uint16_t)(units.data[index] - 'A' + 'a');
	}

	/* The lower case string. */
	error = surface_group_string(realm, units.data, units.length, result);
	wb_units_release(&units);
	if (error != 0)
		return error;

	/* Succeeded: the string. */
	return 0;
}

/* append(list, value): value as an own property at the end of the array list, past any setter a page put on Array.prototype. */
static int
surface_group_native_append(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_object *list;
	vm_value given;
	vm_value value;
	int error;

	UNUSED_PARAMETER(this_value);

	/* The list, an array of the script's own. */
	given = js_argument(args, count, 0);
	if (!vm_value_is_object(given))
		return EINVAL;
	list = vm_object_of(given);
	if ((list->flags & VM_OBJECT_ARRAY) == 0U)
		return EINVAL;

	/* The value at the end: a list holds far fewer elements than an int32 counts. */
	value = js_argument(args, count, 1);
	error = vm_object_define(realm->heap, list, vm_value_int32((int32_t)list->length), value, VM_PROPERTY_DEFAULT);
	if (error != 0)
		return error;

	/* Succeeded: nothing is given back. */
	*result = VM_VALUE_UNDEFINED;
	return 0;
}

/* brand(object, name): marks a script-backed platform object with its interface name. */
static int
surface_group_native_brand(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(this_value);

	/* Stamps the object with the platform kind and interface name atom. */
	*result = VM_VALUE_UNDEFINED;
	error = bind_platform_brand_value(realm->heap, js_argument(args, count, 0), js_argument(args, count, 1));
	if (error != 0)
		return error;

	/* Succeeded: the object is branded. */
	return 0;
}
