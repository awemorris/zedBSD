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
 *
 * A URL a script points something at is read as the script does it, not as it
 * is carried out: before one that names a Blob is revoked (native
 * objectUrlLeaves), the page starts the loads of the frames that point to it,
 * and the top-level window keeps a copy of the Blob for a navigation or a new
 * window it asked for with it.
 */

#include "bind/internal.h"
#include "js/builtin.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* What each frame's window is asked: an object URL, for which window, and where its answer goes. */
struct object_url_question {
	struct bind_window *window;
	const char *url;
	struct wb_buffer *out;
};

static int object_url_native_set_reader(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int object_url_native_leaves(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int object_url_leaves(struct vm_realm *realm, const char *url);
static int object_url_names(const char *location, const char *url);
static int object_url_bytes_of(struct bind_window *window, const char *url, struct wb_buffer *out);
static int object_url_type_of(struct bind_window *window, const char *url, struct wb_buffer *out);
static int object_url_bytes_ask(struct bind_window *each, void *argument);
static int object_url_type_ask(struct bind_window *each, void *argument);

/*
 * Adds the object URL natives (setObjectUrlReader, objectUrlLeaves) to the
 * object the prelude is given.  Returns 0, or the error of making one.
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

	/* objectUrlLeaves(url): the URL is about to be revoked. */
	if (status == 0)
		status = js_builtin_function(realm, "objectUrlLeaves", 1, object_url_native_leaves, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives_value), "objectUrlLeaves", vm_value_cell(function), JS_BUILTIN_METHOD);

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
	if (string == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	argument = vm_value_cell((struct vm_cell *)string);

	/* The call; a reader that throws is reported and has no bytes. */
	status = vm_call(realm, vm_value_cell(window->object_url_reader), VM_VALUE_UNDEFINED, &argument, 1, &returned);
	if (status == VM_THROWN) {
		bind_report_exception(window, realm->exception);
		realm->exception = VM_VALUE_UNDEFINED;
		return vm_pin_return(realm->heap, mark, EIO);
	}
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* A typed array of bytes answers; anything else (null) is no Blob. */
	bytes = NULL;
	length = 0;
	if (!js_typed_bytes(returned, &bytes, &length))
		return vm_pin_return(realm->heap, mark, ENOENT);

	/* Copied before anything else can run in the heap. */
	status = wb_buffer_append(out, bytes, length);

	/* Gives the answer back. */
	return vm_pin_return(realm->heap, mark, status);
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
	if (string == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	arguments[0] = vm_value_cell((struct vm_cell *)string);
	string = vm_string_from_utf8(realm->heap, "type", 4U);
	if (string == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	arguments[1] = vm_value_cell((struct vm_cell *)string);

	/* The call; a reader that throws is reported and has no type. */
	status = vm_call(realm, vm_value_cell(window->object_url_reader), VM_VALUE_UNDEFINED, arguments, 2, &returned);
	if (status == VM_THROWN) {
		bind_report_exception(window, realm->exception);
		realm->exception = VM_VALUE_UNDEFINED;
		return vm_pin_return(realm->heap, mark, EIO);
	}
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* A string answers; anything else (null) is no Blob. */
	if (!vm_value_is_string(returned))
		return vm_pin_return(realm->heap, mark, ENOENT);
	status = vm_string_to_utf8((const struct vm_string *)vm_value_as_cell(returned), out);

	/* Gives the answer back. */
	return vm_pin_return(realm->heap, mark, status);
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

/*
 * Appends the bytes and type of the Blob the window keeps when url names it.
 * Returns 0; ENOENT when it keeps none for it; or ENOMEM.
 */
int
bind_object_url_kept(
	const struct bind_window *window,
	const char *url,
	struct wb_buffer *bytes,
	struct wb_buffer *type)
{
	int names;
	int error;

	/* The one kept, if the URL names it. */
	if (window->object_url_kept == NULL)
		return ENOENT;
	names = object_url_names(url, window->object_url_kept);
	if (!names)
		return ENOENT;

	/* Its bytes and its type. */
	error = wb_buffer_append(bytes, window->object_url_kept_bytes.data, window->object_url_kept_bytes.length);
	if (error == 0)
		error = wb_buffer_append(type, window->object_url_kept_type.data, window->object_url_kept_type.length);
	return error;
}

/*
 * Lets the Blob the window keeps go.
 */
void
bind_object_url_kept_release(
	struct bind_window *window)
{
	free(window->object_url_kept);
	window->object_url_kept = NULL;
	wb_buffer_release(&window->object_url_kept_bytes);
	wb_buffer_release(&window->object_url_kept_type);
}

/* objectUrlLeaves(url): what points to the Blob the URL names is let read it, before the URL is revoked. */
static int
object_url_native_leaves(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wb_buffer url;
	vm_value argument;
	int status;

	UNUSED_PARAMETER(this_value);

	/* A string. */
	*result = VM_VALUE_UNDEFINED;
	argument = js_argument(args, count, 0);
	if (!vm_value_is_string(argument))
		return 0;

	/* Its text, and what is done with it. */
	wb_buffer_init(&url);
	status = vm_string_to_utf8((const struct vm_string *)vm_value_as_cell(argument), &url);
	if (status == 0)
		status = object_url_leaves(realm, wb_buffer_string(&url));
	wb_buffer_release(&url);
	return status;
}

/*
 * Starts the loads of the page's frames that point to the URL, and has the
 * top-level window keep the Blob when the navigation or the new window it
 * asked for names the URL and is of this window's origin.  The caller has
 * found that the URL names a Blob of this window's.  Returns 0 or ENOMEM; a
 * Blob that cannot be read is left as it is.
 */
static int
object_url_leaves(
	struct vm_realm *realm,
	const char *url)
{
	struct bind_window *window;
	struct bind_window *top;
	struct wb_buffer bytes;
	struct wb_buffer type;
	int named;
	int same;
	int status;

	/* The frames that point to it start reading now. */
	window = bind_window_of(realm);
	if (window->host.object_url_leaves != NULL)
		window->host.object_url_leaves(window->host.context, window, url);

	/* The top-level window, when it is one this agent reaches and of the same origin. */
	top = window;
	if (window->top_global != NULL && bind_window_of_global(realm, vm_value_cell(window->top_global), &top) != 0)
		top = NULL;
	same = 0;
	if (top != NULL)
		same = bind_origin_same(bind_window_origin(window), bind_window_origin(top));

	/* Only what it asked for with the URL keeps the Blob. */
	named = 0;
	if (same && top->top_navigation != NULL)
		named = object_url_names(top->top_navigation, url);
	if (same && !named && top->open_request != NULL)
		named = object_url_names(top->open_request->url, url);
	if (!named)
		return 0;

	/* The Blob's bytes and type, copied. */
	wb_buffer_init(&bytes);
	wb_buffer_init(&type);
	status = object_url_bytes_of(window, url, &bytes);
	if (status == 0)
		status = object_url_type_of(window, url, &type);
	if (status == 0) {
		bind_object_url_kept_release(top);
		top->object_url_kept = strdup(url);
		if (top->object_url_kept != NULL) {
			top->object_url_kept_bytes = bytes;
			top->object_url_kept_type = type;
			return 0;
		}
		status = ENOMEM;
	}

	/* Nothing keeps it. */
	wb_buffer_release(&bytes);
	wb_buffer_release(&type);
	return status == ENOMEM ? ENOMEM : 0;
}

/* Tells whether a location names the object URL: it is the URL, or the URL with a fragment. */
static int
object_url_names(
	const char *location,
	const char *url)
{
	size_t length;
	int differs;

	length = strlen(url);
	differs = strncmp(location, url, length);
	if (differs != 0)
		return 0;
	return location[length] == '\0' || location[length] == '#';
}
