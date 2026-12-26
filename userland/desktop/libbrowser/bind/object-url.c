/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The bytes behind an object URL, for the host: an <img> whose source is a
 * blob: URL made by URL.createObjectURL.  The table of object URLs is the
 * prelude's (prelude/url.js); it gives, with setObjectUrlReader, the one
 * function that answers a URL with the bytes of the Blob it names (null for
 * anything else: a MediaSource, a URL revoked, one never made).
 * bind_object_url_bytes calls it and copies the bytes out.  The tables are
 * per realm; the host asks the window it gives, then the in-process frames
 * below it whose origin that window may reach (an object URL names its Blob
 * for the documents of its own origin only).
 */

#include "bind/internal.h"
#include "js/builtin.h"

#include <errno.h>
#include <string.h>

/* What each frame's window is asked: an object URL, for which window, and where its answer goes. */
struct object_url_question {
	struct bind_window *window;
	const char *url;
	struct wb_buffer *out;
};

static int object_url_native_set_reader(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int object_url_bytes_of(struct bind_window *window, const char *url, struct wb_buffer *out);
static int object_url_type_of(struct bind_window *window, const char *url, struct wb_buffer *out);
static int object_url_bytes_ask(struct bind_window *each, void *argument);
static int object_url_type_ask(struct bind_window *each, void *argument);

/*
 * Adds the object URL natives (setObjectUrlReader) to the object the prelude
 * is given.  Returns 0, or the error of making one.
 */
int
bind_object_url_natives(
	struct vm_realm *realm,
	struct vm_object *natives)
{
	struct vm_function *function;
	vm_value natives_value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	natives_value = vm_value_cell(natives);
	vm_pin_argument(realm->heap, &natives_value);

	/* setObjectUrlReader(function): the function the host asks for a Blob's bytes. */
	status = js_builtin_function(realm, "setObjectUrlReader", 1, object_url_native_set_reader, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives_value), "setObjectUrlReader", vm_value_cell(function), JS_BUILTIN_METHOD);

	/* Gives the slots back. */
	vm_pin_leave(realm->heap, mark);

	return status;
}

/*
 * Copies the bytes of the Blob an object URL names into *out (which the caller releases).
 * Returns 0; ENOENT when no table names a Blob for the URL; ENOMEM; or EIO when
 * a reader threw (the exception is reported).
 */
int
bind_object_url_bytes(
	struct bind_window *window,
	const char *url,
	struct wb_buffer *out)
{
	struct object_url_question question;
	int status;

	/* The window's own table first: the URLs its scripts made. */
	status = object_url_bytes_of(window, url, out);
	if (status != ENOENT)
		return status;

	/* Then the tables of the frames below it that are of its origin. */
	question.window = window;
	question.url = url;
	question.out = out;
	return bind_frames_ask(window, object_url_bytes_ask, &question);
}

/* Asks one frame's window for the bytes (bind_frames_ask's question); a frame of another origin has none for the asking one. */
static int
object_url_bytes_ask(
	struct bind_window *each,
	void *argument)
{
	struct object_url_question *question;
	int reachable;

	/* Another origin's object URLs name nothing here. */
	question = argument;
	reachable = bind_window_reachable(question->window, each);
	if (!reachable)
		return ENOENT;

	return object_url_bytes_of(each, question->url, question->out);
}

/*
 * Copies the bytes of the Blob an object URL names in the window's own table
 * into *out.  Returns 0; ENOENT when the table has no Blob for it (a
 * MediaSource, a URL revoked, one never made, or no reader yet); ENOMEM; or
 * EIO when the reader threw (the exception is reported).
 */
static int
object_url_bytes_of(
	struct bind_window *window,
	const char *url,
	struct wb_buffer *out)
{
	struct vm_realm *realm;
	struct vm_string *string;
	vm_value argument;
	vm_value returned;
	unsigned char *bytes;
	size_t length;
	size_t mark;
	int status;

	/* No reader, no bytes; a window that is gone has none either. */
	realm = window->realm;
	if (window->object_url_reader == NULL || window->detached)
		return ENOENT;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &argument);
	vm_pin_local(realm->heap, &returned);

	/* The URL as a string for the call. */
	string = vm_string_from_utf8(realm->heap, url, strlen(url));
	if (string == NULL) {
		vm_pin_leave(realm->heap, mark);
		return ENOMEM;
	}
	argument = vm_value_cell((struct vm_cell *)string);

	/* The call; a reader that throws is reported and has no bytes. */
	status = vm_call(realm, vm_value_cell(window->object_url_reader), VM_VALUE_UNDEFINED, &argument, 1, &returned);
	if (status == VM_THROWN) {
		bind_report_exception(window, realm->exception);
		realm->exception = VM_VALUE_UNDEFINED;
		vm_pin_leave(realm->heap, mark);
		return EIO;
	}
	if (status != 0) {
		vm_pin_leave(realm->heap, mark);
		return status;
	}

	/* A typed array of bytes answers; anything else (null) is no Blob. */
	bytes = NULL;
	length = 0;
	if (!js_typed_bytes(returned, &bytes, &length)) {
		vm_pin_leave(realm->heap, mark);
		return ENOENT;
	}

	/* Copied before anything else can run in the heap. */
	status = wb_buffer_append(out, bytes, length);

	/* Gives the answer back. */
	vm_pin_leave(realm->heap, mark);
	return status;
}

/*
 * Appends the type of the Blob an object URL names (its type attribute, "" for none) to *out.
 * Returns 0; ENOENT when no table names a Blob for the URL; ENOMEM; or EIO when
 * a reader threw (the exception is reported).
 */
int
bind_object_url_type(
	struct bind_window *window,
	const char *url,
	struct wb_buffer *out)
{
	struct object_url_question question;
	int status;

	/* The window's own table first: the URLs its scripts made. */
	status = object_url_type_of(window, url, out);
	if (status != ENOENT)
		return status;

	/* Then the tables of the frames below it that are of its origin. */
	question.window = window;
	question.url = url;
	question.out = out;
	return bind_frames_ask(window, object_url_type_ask, &question);
}

/* Asks one frame's window for the type (bind_frames_ask's question), as object_url_bytes_ask does for the bytes. */
static int
object_url_type_ask(
	struct bind_window *each,
	void *argument)
{
	struct object_url_question *question;
	int reachable;

	/* Another origin's object URLs name nothing here. */
	question = argument;
	reachable = bind_window_reachable(question->window, each);
	if (!reachable)
		return ENOENT;

	return object_url_type_of(each, question->url, question->out);
}

/*
 * Appends the type of the Blob an object URL names in the window's own table
 * (its type attribute, "" for none) to *out.  Returns 0; ENOENT when the
 * table has no Blob for it; ENOMEM; or EIO when the reader threw (the
 * exception is reported).
 */
static int
object_url_type_of(
	struct bind_window *window,
	const char *url,
	struct wb_buffer *out)
{
	struct vm_realm *realm;
	struct vm_string *string;
	vm_value arguments[2];
	vm_value returned;
	size_t mark;
	int status;

	/* No reader, no type; a window that is gone has none either. */
	realm = window->realm;
	if (window->object_url_reader == NULL || window->detached)
		return ENOENT;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	arguments[0] = VM_VALUE_UNDEFINED;
	arguments[1] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, arguments, 2U);
	vm_pin_local(realm->heap, &returned);

	/* The URL, and what is asked of it. */
	string = vm_string_from_utf8(realm->heap, url, strlen(url));
	if (string == NULL) {
		vm_pin_leave(realm->heap, mark);
		return ENOMEM;
	}
	arguments[0] = vm_value_cell((struct vm_cell *)string);
	string = vm_string_from_utf8(realm->heap, "type", 4U);
	if (string == NULL) {
		vm_pin_leave(realm->heap, mark);
		return ENOMEM;
	}
	arguments[1] = vm_value_cell((struct vm_cell *)string);

	/* The call; a reader that throws is reported and has no type. */
	status = vm_call(realm, vm_value_cell(window->object_url_reader), VM_VALUE_UNDEFINED, arguments, 2, &returned);
	if (status == VM_THROWN) {
		bind_report_exception(window, realm->exception);
		realm->exception = VM_VALUE_UNDEFINED;
		vm_pin_leave(realm->heap, mark);
		return EIO;
	}
	if (status != 0) {
		vm_pin_leave(realm->heap, mark);
		return status;
	}

	/* A string answers; anything else (null) is no Blob. */
	if (!vm_value_is_string(returned)) {
		vm_pin_leave(realm->heap, mark);
		return ENOENT;
	}
	status = vm_string_to_utf8((const struct vm_string *)vm_value_as_cell(returned), out);

	/* Gives the answer back. */
	vm_pin_leave(realm->heap, mark);
	return status;
}

/* setObjectUrlReader(function): the function bind_object_url_bytes and bind_object_url_type call (url, what). */
static int
object_url_native_set_reader(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value reader;

	UNUSED_PARAMETER(this_value);

	/* A function. */
	*result = VM_VALUE_UNDEFINED;
	reader = js_argument(args, count, 0);
	if (!vm_value_is_callable(reader))
		return vm_throw_type_error(realm, "setObjectUrlReader: parameter 1 is not a function.");

	/* The window keeps it (and marks it). */
	window = bind_window_of(realm);
	window->object_url_reader = vm_value_as_cell(reader);
	return 0;
}
