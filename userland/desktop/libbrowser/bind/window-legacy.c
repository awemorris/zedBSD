/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The members of the Window interface that a window without a screen or a
 * user to ask answers by doing nothing or by saying that it has none:
 * status, event, styleMedia, crossOriginIsolated, originAgentCluster,
 * offscreenBuffering, the dialogs (alert, confirm, prompt, print), the
 * window geometry requests (moveBy, moveTo, resizeBy, resizeTo), the
 * legacy event capture methods and reportError.  The tables that list
 * them are in window.c.
 */

#include "bind/internal.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdio.h>

/*
 * Checks the receiver of a Window member: the window (also undefined and null, which stand for it) or
 * another window's global object; anything else is an illegal invocation.  Gives the receiver's window (the
 * caller's own for undefined and null).  Returns 0 or the error.
 */
static int
legacy_receiver_window(
	struct vm_realm *realm,
	vm_value this_value,
	struct bind_window **receiver)
{
	struct bind_window *window;
	int status;

	/* The window itself, as undefined and null stand for it. */
	if (this_value == VM_VALUE_UNDEFINED || this_value == VM_VALUE_NULL || this_value == vm_value_cell(realm->global)) {
		*receiver = bind_window_of(realm);
		return 0;
	}

	/* Another window's global object is a Window too. */
	status = bind_window_of_global(realm, this_value, &window);
	if (status != 0)
		return status;
	if (window == NULL)
		return bind_throw_illegal(realm);

	/* Succeeded: the receiver is a Window. */
	*receiver = window;
	return 0;
}

/* Checks the receiver of a Window member that keeps nothing of the window's own. */
static int
legacy_receiver(
	struct vm_realm *realm,
	vm_value this_value)
{
	struct bind_window *window;

	return legacy_receiver_window(realm, this_value, &window);
}

/*
 * The setter of a [Replaceable] attribute: the window gets an own data property of the attribute's name with
 * the value, as if it had been defined there.
 */
static int
legacy_replace(
	struct vm_realm *realm,
	vm_value this_value,
	const char *name,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value target;
	vm_value key;
	int status;

	/* The receiver. */
	status = legacy_receiver(realm, this_value);
	if (status != 0)
		return status;
	target = this_value;
	if (this_value == VM_VALUE_UNDEFINED || this_value == VM_VALUE_NULL)
		target = vm_value_cell(realm->global);

	/* The data property, writable, enumerable and configurable. */
	key = vm_key_from_ascii(realm->heap, name);
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;
	status = vm_define_data(realm, target, key, js_argument(args, count, 0));
	if (status != 0)
		return status;

	/* Succeeded: the attribute is replaced. */
	*result = VM_VALUE_UNDEFINED;
	return 0;
}

/* Throws the TypeError of a method called with fewer arguments than it needs. */
static int
legacy_missing_arguments(
	struct vm_realm *realm,
	const char *name,
	unsigned needed,
	unsigned count)
{
	char message[160];

	snprintf(message, sizeof(message), "Failed to execute '%s' on 'Window': %u argument%s required, but only %u present.",
	    name, needed, needed == 1U ? "" : "s", count);
	return vm_throw_type_error(realm, message);
}

/* Reports what the page set window.status to (the empty string until it sets one). */
int
bind_window_status_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_string *empty;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The receiver. */
	status = legacy_receiver_window(realm, this_value, &window);
	if (status != 0)
		return status;

	/* What the page set, or the empty string. */
	if (window->status_text != NULL) {
		*result = vm_value_cell(window->status_text);
		return 0;
	}
	empty = vm_atom_from_ascii(realm->heap, "");
	if (empty == NULL)
		return ENOMEM;
	*result = vm_value_cell(empty);

	/* Succeeded: the text is reported. */
	return 0;
}

/* Sets window.status to the string the value converts to; the window shows no status bar to put it in. */
int
bind_window_status_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_string *text;
	int status;

	/* The receiver. */
	status = legacy_receiver_window(realm, this_value, &window);
	if (status != 0)
		return status;

	/* The conversion may run the page's code, so it comes before the text is kept. */
	status = vm_to_string(realm, js_argument(args, count, 0), &text);
	if (status != 0)
		return status;
	window->status_text = text;

	/* Succeeded: the text is kept. */
	*result = VM_VALUE_UNDEFINED;
	return 0;
}

/* Reports the event whose listener runs now, or undefined (window.event). */
int
bind_window_event_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The receiver. */
	status = legacy_receiver_window(realm, this_value, &window);
	if (status != 0)
		return status;

	/* The event of the listener that runs, if one does. */
	*result = VM_VALUE_UNDEFINED;
	if (window->current_event != NULL)
		*result = vm_value_cell(window->current_event);

	/* Succeeded: the event is reported. */
	return 0;
}

/* Replaces window.event with an own data property. */
int
bind_window_event_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	return legacy_replace(realm, this_value, "event", args, count, result);
}

/* Reports offscreenBuffering, which a window has always answered true. */
int
bind_window_offscreen_buffering_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The receiver. */
	status = legacy_receiver(realm, this_value);
	if (status != 0)
		return status;
	*result = VM_VALUE_TRUE;

	/* Succeeded: it is true. */
	return 0;
}

/* Replaces window.offscreenBuffering with an own data property. */
int
bind_window_offscreen_buffering_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	return legacy_replace(realm, this_value, "offscreenBuffering", args, count, result);
}

/* Reports crossOriginIsolated: no document of the window is served with the headers that isolate it. */
int
bind_window_cross_origin_isolated(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The receiver. */
	status = legacy_receiver(realm, this_value);
	if (status != 0)
		return status;
	*result = VM_VALUE_FALSE;

	/* Succeeded: the window is not isolated. */
	return 0;
}

/* Reports originAgentCluster: a window cannot relax its origin with document.domain, so its origin is its cluster's key. */
int
bind_window_origin_agent_cluster(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The receiver. */
	status = legacy_receiver(realm, this_value);
	if (status != 0)
		return status;
	*result = VM_VALUE_TRUE;

	/* Succeeded: the cluster is keyed by the origin. */
	return 0;
}

/* A method that has nothing to do in a window without a user to show it to (alert, print, captureEvents, releaseEvents). */
int
bind_window_ignore(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The receiver. */
	status = legacy_receiver(realm, this_value);
	if (status != 0)
		return status;
	*result = VM_VALUE_UNDEFINED;

	/* Succeeded: nothing was done. */
	return 0;
}

/* confirm(): no one can answer, which is the user refusing. */
int
bind_window_confirm(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The receiver. */
	status = legacy_receiver(realm, this_value);
	if (status != 0)
		return status;
	*result = VM_VALUE_FALSE;

	/* Succeeded: the answer is no. */
	return 0;
}

/* prompt(): no one can type an answer, which is the user cancelling. */
int
bind_window_prompt(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The receiver. */
	status = legacy_receiver(realm, this_value);
	if (status != 0)
		return status;
	*result = VM_VALUE_NULL;

	/* Succeeded: the dialog was cancelled. */
	return 0;
}

/*
 * A request to move or resize the window by two numbers: both are converted (the page's code may run in the
 * conversions), and then the window stays as it is, as a window that the script did not open does.
 */
static int
legacy_geometry(
	struct vm_realm *realm,
	vm_value this_value,
	const char *name,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int32_t first;
	int32_t second;
	int status;

	/* The receiver, and the two numbers the method needs. */
	status = legacy_receiver(realm, this_value);
	if (status != 0)
		return status;
	if (count < 2U)
		return legacy_missing_arguments(realm, name, 2U, count);

	/* Each converted to a long, in order. */
	status = vm_to_int32(realm, args[0], &first);
	if (status != 0)
		return status;
	status = vm_to_int32(realm, args[1], &second);
	if (status != 0)
		return status;

	/* Succeeded: the window stays where it is and as large as it is. */
	*result = VM_VALUE_UNDEFINED;
	return 0;
}

/* moveBy(x, y). */
int
bind_window_move_by(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	return legacy_geometry(realm, this_value, "moveBy", args, count, result);
}

/* moveTo(x, y). */
int
bind_window_move_to(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	return legacy_geometry(realm, this_value, "moveTo", args, count, result);
}

/* resizeBy(x, y). */
int
bind_window_resize_by(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	return legacy_geometry(realm, this_value, "resizeBy", args, count, result);
}

/* resizeTo(width, height). */
int
bind_window_resize_to(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	return legacy_geometry(realm, this_value, "resizeTo", args, count, result);
}

/* reportError(error): the window reports the value as an uncaught exception (an error event, then the console). */
int
bind_window_report_error(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_function *function;
	vm_value source;
	uint32_t line;
	uint32_t column;
	int status;

	/* The receiver, and the value to report. */
	status = legacy_receiver(realm, this_value);
	if (status != 0)
		return status;
	if (count < 1U)
		return legacy_missing_arguments(realm, "reportError", 1U, count);

	/*
	 * The report is the window's own, as for an exception a script threw.  A value that was not thrown just now
	 * is reported from the place an Error object was made at, as V8 reports it, while the error still keeps its call
	 * stack; otherwise from the place of the page's script that called reportError (a call from the browser's own
	 * code, as a custom element's reaction, goes back to the page's frame under it), which its error event then names.
	 */
	window = bind_window_of(realm);
	if (realm->throw_value != args[0] && vm_error_site(args[0], &source, &line, &column)) {
		realm->throw_value = args[0];
		realm->throw_source = source;
		realm->throw_line = line;
		realm->throw_column = column;
		realm->throw_stack[0] = '\0';
	} else if (realm->throw_value != args[0]) {
		function = vm_incumbent_frame_position(realm->heap, &line, &column);
		if (function != NULL && line != 0U) {
			realm->throw_value = args[0];
			realm->throw_source = function->source;
			realm->throw_line = line;
			realm->throw_column = column;
			realm->throw_stack[0] = '\0';
		}
	}
	bind_report_exception(window, args[0]);

	/* Succeeded: the value was reported. */
	*result = VM_VALUE_UNDEFINED;
	return 0;
}

/* Tells whether a value is the window's styleMedia object (the one made by styleMedia). */
static int
legacy_is_style_media(
	struct vm_realm *realm,
	vm_value value)
{
	struct bind_window *window;

	window = bind_window_of(realm);
	if (window->style_media == NULL)
		return 0;
	if (value != vm_value_cell(window->style_media))
		return 0;
	return 1;
}

/* StyleMedia's type: the medium the window is shown on. */
static int
legacy_style_media_type(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_string *screen;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only the window's own object has it. */
	if (!legacy_is_style_media(realm, this_value))
		return bind_throw_illegal(realm);
	screen = vm_atom_from_ascii(realm->heap, "screen");
	if (screen == NULL)
		return ENOMEM;
	*result = vm_value_cell(screen);

	/* Succeeded: the window is shown on a screen. */
	return 0;
}

/* StyleMedia's matchMedium(query): whether a media query list holds, as matchMedia(query).matches does. */
static int
legacy_style_media_match(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_string *text;
	int matches;
	int status;

	/* Only the window's own object has it, and it needs the query. */
	if (!legacy_is_style_media(realm, this_value))
		return bind_throw_illegal(realm);
	if (count < 1U)
		return vm_throw_type_error(realm, "Failed to execute 'matchMedium' on 'StyleMedia': 1 argument required, but only 0 present.");

	/* The query as a string, tested at the window's viewport and color scheme. */
	status = vm_to_string(realm, args[0], &text);
	if (status != 0)
		return status;
	window = bind_window_of(realm);
	status = bind_window_media_matches(window, text, &matches);
	if (status != 0)
		return status;

	/* Succeeded: the answer. */
	*result = vm_value_boolean(matches);
	return 0;
}

/*
 * Makes the window's styleMedia object: an object whose prototype has the StyleMedia label, the type getter and
 * matchMedium.  The window holds the object as soon as it is made, and the object holds its prototype.
 */
static int
legacy_style_media_make(
	struct vm_realm *realm,
	struct bind_window *window)
{
	struct vm_object *object;
	struct vm_object *prototype;
	int error;

	/* The object, kept by the window at once. */
	object = vm_object_create(realm->heap, realm->object_prototype);
	if (object == NULL)
		return ENOMEM;
	window->style_media = object;

	/* Its prototype, kept by the object at once. */
	prototype = vm_object_create(realm->heap, realm->object_prototype);
	if (prototype == NULL) {
		window->style_media = NULL;
		return ENOMEM;
	}
	object->prototype = prototype;
	vm_heap_barrier(realm->heap, &object->cell, prototype);

	/* The members and the label. */
	error = js_builtin_accessor_flags(realm, prototype, "type", legacy_style_media_type, NULL, VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE);
	if (error == 0)
		error = bind_define_operation(realm, prototype, "matchMedium", 1, legacy_style_media_match);
	if (error == 0)
		error = bind_define_tag(realm, prototype, "StyleMedia");
	if (error != 0) {
		window->style_media = NULL;
		return error;
	}

	/* Succeeded: the object is complete. */
	return 0;
}

/* Reports styleMedia: the same object every time, made when it is first read. */
int
bind_window_style_media(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The receiver. */
	status = legacy_receiver_window(realm, this_value, &window);
	if (status != 0)
		return status;

	/* The object, made on the first read. */
	if (window->style_media == NULL) {
		status = legacy_style_media_make(window->realm, window);
		if (status != 0)
			return status;
	}
	*result = vm_value_cell(window->style_media);

	/* Succeeded: the object is reported. */
	return 0;
}

/*
 * Defines offscreenBuffering on the global object: a configurable accessor that is not enumerable (the only
 * member of the Window interface that is not), which tells that the window is buffered offscreen.
 */
int
bind_window_legacy_install(
	struct bind_window *window)
{
	struct vm_realm *realm;
	int error;

	realm = window->realm;
	error = js_builtin_accessor_flags(realm, realm->global, "offscreenBuffering", bind_window_offscreen_buffering_get,
	    bind_window_offscreen_buffering_set, VM_PROPERTY_CONFIGURABLE);
	if (error != 0)
		return error;

	/* Succeeded: the member is defined. */
	return 0;
}
