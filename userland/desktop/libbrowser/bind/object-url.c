/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The bytes behind an object URL, for the host: an <img> whose source is a
 * blob: URL made by URL.createObjectURL, or a fetch/XMLHttpRequest that
 * captures the Blob's [bytes, type] record when constructed (objectUrlRecord).
 * The table of object URLs is the prelude's (prelude/url.js); it gives, with
 * setObjectUrlReader, the one function that answers a URL with the bytes,
 * type, or [bytes, type] record of the Blob it names (null for anything else:
 * a MediaSource, a URL revoked, one never made).  bind_object_url_bytes calls
 * it and copies the bytes out.  The tables are per realm; the host asks the
 * window it gives, then the in-process frames below it whose origin that
 * window may reach (an object URL names its Blob for the documents of its own
 * origin only), or, with bind_object_url_bytes_within, the whole tree of a
 * window above the one asking; objectUrlRecord also searches the page's top
 * window and its reachable frames.
 *
 * What the window does not find is asked of the embedder (bind_worker_calls'
 * url_get), which keeps copies of the Blobs of windows of other agents: the
 * prelude gives its own to it (objectUrlPut, objectUrlDrop) once the window
 * makes a worker or is one.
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

/* What each frame's window is asked when looking up a Blob's [bytes, type] record. */
struct object_url_record_question {
	struct bind_window *window;
	struct bind_window *skip;
	const char *url;
	vm_value *record;
};

static int object_url_native_set_reader(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int object_url_native_leaves(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int object_url_native_record(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int object_url_leaves(struct vm_realm *realm, const char *url);
static int object_url_names(const char *location, const char *url);
static int object_url_read(struct bind_window *window, const char *url, const char *what, vm_value *returned);
static int object_url_bytes_of(struct bind_window *window, const char *url, struct wb_buffer *out);
static int object_url_type_of(struct bind_window *window, const char *url, struct wb_buffer *out);
static int object_url_record_of(struct bind_window *window, const char *url, vm_value *out);
static int object_url_record_find(struct bind_window *window, const char *url, vm_value *out);
static int object_url_bytes_ask(struct bind_window *each, void *argument);
static int object_url_type_ask(struct bind_window *each, void *argument);
static int object_url_record_ask(struct bind_window *each, void *argument);
static int object_url_shared(struct bind_window *window, const char *url, struct wb_buffer *bytes, struct wb_buffer *type);
static int object_url_record_shared(struct vm_realm *realm, const char *url, vm_value *record);
static int object_url_native_put(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int object_url_native_drop(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int object_url_argument(const vm_value *args, unsigned count, unsigned index, struct wb_buffer *text, int *is_string);

/*
 * Adds the object URL natives (setObjectUrlReader, objectUrlLeaves,
 * objectUrlPut, objectUrlDrop) to the object the prelude is given.  Returns
 * 0, or the error of making one.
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

	/* objectUrlPut(url, bytes, type) and objectUrlDrop(url): the copy other threads read. */
	if (status == 0)
		status = js_builtin_function(realm, "objectUrlPut", 3, object_url_native_put, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives_value), "objectUrlPut", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "objectUrlDrop", 1, object_url_native_drop, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives_value), "objectUrlDrop", vm_value_cell(function), JS_BUILTIN_METHOD);

	/* Gives the slots back. */
	vm_pin_leave(realm->heap, mark);

	return status;
}

/*
 * Adds the object URL native (objectUrlRecord) to the object the network
 * prelude is given.  Returns 0, or the error of making it.
 */
int
bind_object_url_net_natives(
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

	/* objectUrlRecord(url): the [bytes, type] record of the Blob the URL names, or null. */
	status = js_builtin_function(realm, "objectUrlRecord", 1, object_url_native_record, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives_value), "objectUrlRecord", vm_value_cell(function), JS_BUILTIN_METHOD);

	/* Gives the slots back. */
	vm_pin_leave(realm->heap, mark);

	/* Reports why the native could not be added. */
	if (status != 0)
		return status;

	/* Succeeded: the network prelude has objectUrlRecord. */
	return 0;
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
	status = bind_frames_ask(window, object_url_bytes_ask, &question);
	if (status != ENOENT)
		return status;

	/* Then what a window of another agent shared. */
	return object_url_shared(window, url, out, NULL);
}

/*
 * Copies the bytes of the Blob an object URL names, as bind_object_url_bytes does, looking in the tables of the tree of
 * top (top's own first) as the window viewer asks: only the windows viewer may reach, those of its origin, are asked,
 * also the ones beside or above it.  Returns what bind_object_url_bytes returns.
 */
int
bind_object_url_bytes_within(
	struct bind_window *viewer,
	struct bind_window *top,
	const char *url,
	struct wb_buffer *out)
{
	struct object_url_question question;
	int reachable;
	int status;

	/* The top window's own table first, when the asking one may reach it. */
	reachable = bind_window_reachable(viewer, top);
	if (reachable) {
		status = object_url_bytes_of(top, url, out);
		if (status != ENOENT)
			return status;
	}

	/* Then the tables of the frames below the top that are of the asking window's origin. */
	question.window = viewer;
	question.url = url;
	question.out = out;
	return bind_frames_ask(top, object_url_bytes_ask, &question);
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
 * Calls a window's object URL reader with (url) or (url, what) and stores the
 * returned value in *returned (which the caller keeps pinned).  Returns 0;
 * ENOENT when the window has no reader or is detached; ENOMEM; or EIO when
 * the reader threw (the exception is reported).
 */
static int
object_url_read(
	struct bind_window *window,
	const char *url,
	const char *what,
	vm_value *returned)
{
	struct vm_realm *realm;
	struct vm_string *string;
	vm_value arguments[2];
	vm_value answer;
	unsigned argument_count;
	size_t mark;
	int status;

	/* No reader, no Blob; a window that is gone has none either. */
	*returned = VM_VALUE_NULL;
	if (window->object_url_reader == NULL || window->detached)
		return ENOENT;

	/* Keeps in slots what is read after a call that may collect. */
	realm = window->realm;
	mark = vm_pin_enter(realm->heap);
	arguments[0] = VM_VALUE_UNDEFINED;
	arguments[1] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, arguments, 2U);
	vm_pin_local(realm->heap, &answer);

	/* Converts the URL string for the reader call. */
	string = vm_string_from_utf8(realm->heap, url, strlen(url));
	if (string == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);

	/* Sets the first argument and converts the optional selector when given. */
	arguments[0] = vm_value_cell((struct vm_cell *)string);
	argument_count = 1U;
	if (what != NULL) {
		string = vm_string_from_utf8(realm->heap, what, strlen(what));
		if (string == NULL)
			return vm_pin_return(realm->heap, mark, ENOMEM);

		/* Passes the requested selector as the second argument. */
		arguments[1] = vm_value_cell((struct vm_cell *)string);
		argument_count = 2U;
	}

	/* Calls the reader; an exception is reported and yields no Blob. */
	status = vm_call(realm, vm_value_cell(window->object_url_reader), VM_VALUE_UNDEFINED, arguments, argument_count, &answer);
	if (status == VM_THROWN) {
		bind_report_exception(window, realm->exception);
		realm->exception = VM_VALUE_UNDEFINED;
		return vm_pin_return(realm->heap, mark, EIO);
	}

	/* Propagates non-exception VM errors such as out of memory. */
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: stores the reader's answer while still pinned. */
	*returned = answer;
	return vm_pin_return(realm->heap, mark, 0);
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
	struct vm_heap *heap;
	vm_value returned;
	unsigned char *bytes;
	size_t length;
	size_t mark;
	int typed;
	int status;

	/* Keeps the reader's answer pinned until its bytes are copied out. */
	heap = window->realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &returned);

	/* Asks the window's reader for the Blob's bytes. */
	status = object_url_read(window, url, NULL, &returned);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* A typed array of bytes answers; anything else (null) is no Blob. */
	bytes = NULL;
	length = 0U;
	typed = js_typed_bytes(returned, &bytes, &length);
	if (!typed)
		return vm_pin_return(heap, mark, ENOENT);

	/* Copies the bytes out before anything else can run in the heap. */
	status = wb_buffer_append(out, bytes, length);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* Succeeded: the Blob's bytes were appended to *out. */
	return vm_pin_return(heap, mark, 0);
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
	status = bind_frames_ask(window, object_url_type_ask, &question);
	if (status != ENOENT)
		return status;

	/* Then what a window of another agent shared. */
	return object_url_shared(window, url, NULL, out);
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
	struct vm_heap *heap;
	vm_value returned;
	size_t mark;
	int is_string;
	int status;

	/* Keeps the reader's answer pinned until its UTF-8 text is copied out. */
	heap = window->realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &returned);

	/* Asks the window's reader for the Blob's MIME type. */
	status = object_url_read(window, url, "type", &returned);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* A string answers; anything else (null) is no Blob. */
	is_string = vm_value_is_string(returned);
	if (!is_string)
		return vm_pin_return(heap, mark, ENOENT);

	/* Copies the MIME type string out as UTF-8. */
	status = vm_string_to_utf8((const struct vm_string *)vm_value_as_cell(returned), out);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* Succeeded: the Blob's type was appended to *out. */
	return vm_pin_return(heap, mark, 0);
}

/* Finds the [bytes, type] record of an object URL in the window's own table (*out is pinned by caller). */
static int
object_url_record_of(
	struct bind_window *window,
	const char *url,
	vm_value *out)
{
	struct vm_heap *heap;
	vm_value returned;
	size_t mark;
	int is_object;
	int status;

	/* Keeps the reader's answer pinned until stored in *out. */
	heap = window->realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &returned);

	/* Asks the window's reader for the [bytes, type] record. */
	status = object_url_read(window, url, "record", &returned);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* An array object answers; anything else (null) is no Blob. */
	is_object = vm_value_is_object(returned);
	if (!is_object)
		return vm_pin_return(heap, mark, ENOENT);

	/* Succeeded: stores the record into the caller's pinned slot. */
	*out = returned;
	return vm_pin_return(heap, mark, 0);
}

/* Asks one frame's window for the [bytes, type] record; unreachable or already-checked windows answer ENOENT. */
static int
object_url_record_ask(
	struct bind_window *each,
	void *argument)
{
	struct object_url_record_question *question;
	struct vm_heap *heap;
	vm_value found;
	size_t mark;
	int reachable;
	int status;

	/* Skips a window that was already checked directly. */
	question = argument;
	if (each == question->skip)
		return ENOENT;

	/* Another origin's object URLs name nothing here. */
	reachable = bind_window_reachable(question->window, each);
	if (!reachable)
		return ENOENT;

	/* Pins a local slot for the reader result before copying into the caller's slot. */
	heap = each->realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &found);

	/* Asks this reachable frame's table for the record. */
	status = object_url_record_of(each, question->url, &found);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* Succeeded: publishes the record into the caller's pinned slot. */
	*question->record = found;
	return vm_pin_return(heap, mark, 0);
}

/* Finds the [bytes, type] record across window, its frames, and the page's top window and frames (all reachable). */
static int
object_url_record_find(
	struct bind_window *window,
	const char *url,
	vm_value *out)
{
	struct object_url_record_question question;
	struct bind_window *top;
	struct bind_window *parent;
	unsigned depth;
	int reachable;
	int status;

	/* Checks the calling window's own table first. */
	status = object_url_record_of(window, url, out);
	if (status != ENOENT)
		return status;

	/* Checks the frames below the calling window that share its origin. */
	question.window = window;
	question.skip = NULL;
	question.url = url;
	question.record = out;
	status = bind_frames_ask(window, object_url_record_ask, &question);
	if (status != ENOENT)
		return status;

	/* Climbs to the topmost window in this agent's heap. */
	top = window;
	for (depth = 0U; depth < 64U; depth++) {
		parent = bind_window_frame_parent(top);
		if (parent == NULL || parent->realm->heap != window->realm->heap)
			break;

		/* Moves one frame level upward toward the page's root window. */
		top = parent;
	}

	/* Stops when the calling window is already the top window. */
	if (top == window)
		return ENOENT;

	/* Checks the top window itself when it is reachable from the caller. */
	reachable = bind_window_reachable(window, top);
	if (reachable) {
		status = object_url_record_of(top, url, out);
		if (status != ENOENT)
			return status;
	}

	/* Checks sibling and other reachable frames below the top window. */
	question.skip = window;
	status = bind_frames_ask(top, object_url_record_ask, &question);
	if (status != 0)
		return status;

	/* Succeeded: a reachable frame in the page holds the Blob record. */
	return 0;
}

/* objectUrlRecord(url): returns the [bytes, type] record of the Blob the URL names, or null. */
static int
object_url_native_record(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wb_buffer url;
	struct bind_window *window;
	vm_value argument;
	vm_value record;
	int is_string;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Keeps the found record pinned across the search. */
	record = VM_VALUE_UNDEFINED;
	vm_pin_local(realm->heap, &record);

	/* Returns null unless given a string URL. */
	*result = VM_VALUE_NULL;
	argument = js_argument(args, count, 0);
	is_string = vm_value_is_string(argument);
	if (!is_string)
		return 0;

	/* Copies the URL text to UTF-8 and looks up the Blob record. */
	wb_buffer_init(&url);
	status = vm_string_to_utf8((const struct vm_string *)vm_value_as_cell(argument), &url);
	if (status == 0) {
		window = bind_window_of(realm);
		status = object_url_record_find(window, wb_buffer_string(&url), &record);
	}

	/* Then what a window of another agent shared. */
	if (status == ENOENT)
		status = object_url_record_shared(realm, wb_buffer_string(&url), &record);

	/* Releases the UTF-8 URL buffer. */
	wb_buffer_release(&url);

	/* Reports missing or throwing lookups as null. */
	if (status == ENOENT || status == EIO)
		return 0;

	/* Propagates fatal errors such as out of memory. */
	if (status != 0)
		return status;

	/* Succeeded: returns the [bytes, type] record. */
	*result = record;
	return 0;
}

/*
 * Appends the bytes and the type (either buffer may be NULL) of the Blob a
 * window of another agent gave for an object URL of the asking window's
 * origin.  Returns 0; ENOENT when none did; or ENOMEM.
 */
static int
object_url_shared(
	struct bind_window *window,
	const char *url,
	struct wb_buffer *bytes,
	struct wb_buffer *type)
{
	struct wb_buffer before;
	const char *fragment;
	int status;

	/* A window that reaches no other has none. */
	if (window->detached || window->host.worker == NULL || window->host.worker->url_get == NULL)
		return ENOENT;

	/* A fragment is not part of the name the Blob has. */
	wb_buffer_init(&before);
	fragment = strchr(url, '#');
	if (fragment != NULL) {
		status = wb_buffer_append(&before, url, (size_t)(fragment - url));
		if (status != 0) {
			wb_buffer_release(&before);
			return status;
		}
		url = wb_buffer_string(&before);
	}

	/* The embedder's copy. */
	status = window->host.worker->url_get(window->host.worker_context, window, url, bytes, type);
	wb_buffer_release(&before);
	return status;
}

/* Makes the [Uint8Array, type] record of a Blob another agent gave (*record is pinned by caller).  ENOENT when none did. */
static int
object_url_record_shared(
	struct vm_realm *realm,
	const char *url,
	vm_value *record)
{
	struct wb_buffer bytes;
	struct wb_buffer type;
	struct vm_string *string;
	vm_value kept[2];
	size_t mark;
	int status;

	/* The copy of the bytes and the type. */
	wb_buffer_init(&bytes);
	wb_buffer_init(&type);
	status = object_url_shared(bind_window_of(realm), url, &bytes, &type);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	kept[0] = VM_VALUE_UNDEFINED;
	kept[1] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, kept, 2U);

	/* The record's two members, then the record. */
	if (status == 0)
		status = js_typed_uint8_from(realm, bytes.data, bytes.length, &kept[0]);
	if (status == 0) {
		string = vm_string_from_utf8(realm->heap, wb_buffer_string(&type), type.length);
		if (string == NULL)
			status = ENOMEM;
		else
			kept[1] = vm_value_cell(string);
	}
	if (status == 0)
		status = js_builtin_array(realm, kept, 2, record);
	wb_buffer_release(&type);
	wb_buffer_release(&bytes);
	return vm_pin_return(realm->heap, mark, status);
}

/* objectUrlPut(url, bytes, type): gives the embedder a copy of the Blob an object URL names, for other threads. */
static int
object_url_native_put(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct wb_buffer url;
	struct wb_buffer type;
	unsigned char *bytes;
	size_t length;
	int url_string;
	int type_string;
	int typed;
	int status;

	UNUSED_PARAMETER(this_value);

	/* A window that reaches no other, or a frame that is gone, shares nothing. */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	if (window->detached || window->host.worker == NULL || window->host.worker->url_put == NULL)
		return 0;

	/* The URL and the type, copied out of the heap before the bytes are looked at. */
	wb_buffer_init(&url);
	wb_buffer_init(&type);
	url_string = 0;
	type_string = 0;
	status = object_url_argument(args, count, 0, &url, &url_string);
	if (status == 0)
		status = object_url_argument(args, count, 2, &type, &type_string);

	/* The bytes, given away at once: nothing that may collect comes between. */
	bytes = NULL;
	length = 0U;
	if (status == 0 && url_string && type_string) {
		typed = js_typed_bytes(js_argument(args, count, 1), &bytes, &length);
		if (typed)
			status = window->host.worker->url_put(window->host.worker_context, window, wb_buffer_string(&url), bytes, length,
			    wb_buffer_string(&type));
	}
	wb_buffer_release(&type);
	wb_buffer_release(&url);

	/* The URL still works here when it cannot be shared. */
	if (status == EAGAIN || status == ENOMEM) {
		bind_console(window, BIND_CONSOLE_WARN, "An object URL cannot be read by other threads: too many bytes are shared already.");
		status = 0;
	}
	return status;
}

/* objectUrlDrop(url): lets go of the embedder's copy. */
static int
object_url_native_drop(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct wb_buffer url;
	int is_string;
	int status;

	UNUSED_PARAMETER(this_value);

	/* A window that reaches no other shared nothing. */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	if (window->host.worker == NULL || window->host.worker->url_drop == NULL)
		return 0;

	/* The URL. */
	wb_buffer_init(&url);
	is_string = 0;
	status = object_url_argument(args, count, 0, &url, &is_string);
	if (status == 0 && is_string)
		window->host.worker->url_drop(window->host.worker_context, window, wb_buffer_string(&url));
	wb_buffer_release(&url);
	return status;
}

/* Copies an argument that is a string into UTF-8; *is_string says whether it is one. */
static int
object_url_argument(
	const vm_value *args,
	unsigned count,
	unsigned index,
	struct wb_buffer *text,
	int *is_string)
{
	vm_value argument;
	int status;

	argument = js_argument(args, count, index);
	*is_string = vm_value_is_string(argument);
	if (!*is_string)
		return 0;
	status = vm_string_to_utf8((const struct vm_string *)vm_value_as_cell(argument), text);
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
