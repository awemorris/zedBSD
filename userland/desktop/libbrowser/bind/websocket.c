/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The natives of WebSocket (bind/prelude/net.js): socketOpen(url, protocols,
 * callback) asks the host for a connection and gives its number (-1 when a
 * policy refused it, 0 when it could not start), socketSend(id, value) sends a
 * string as a text message and an ArrayBuffer or view as a binary one, and
 * socketClose(id, code, reason) the close frame (code 0 for none);
 * socketSize(value) is the bytes socketSend would send (which it gives too),
 * -1 for another value; and socketDrop(id) ends one.
 * The host tells the news of each socket to bind_socket_told, which hands it
 * to the script's callback(kind, data, code, clean): data is a string, an
 * ArrayBuffer for a binary message, or the count of bytes written.
 * A failure is also written to the console.  A window that goes drops its
 * sockets.
 */

#include "bind/internal.h"
#include "js/builtin.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/*
 * One WebSocket of a window: its number, its URL (for the console), the
 * script's callback, visited as a heap root until the socket is over, and the
 * host's handle.
 */
struct bind_socket_pending {
	struct bind_socket_pending *next;
	struct bind_window *window;
	unsigned long id;
	char *url;
	vm_value callback;
	void *handle;
};

static void websocket_visit(struct vm_visitor *visitor, void *context);
static void websocket_unlink(struct bind_socket_pending *pending);
static void websocket_free(struct bind_socket_pending *pending);
static void websocket_told(void *context, int kind, const unsigned char *bytes, size_t length, int code, int clean);
static void websocket_say_failed(struct bind_socket_pending *pending, const unsigned char *bytes, size_t length);
static int websocket_open(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int websocket_drop(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int websocket_send(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int websocket_close(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int websocket_size(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int websocket_text(const vm_value *args, unsigned count, unsigned index, struct wb_buffer *out);
static int websocket_payload(const vm_value *args, unsigned count, unsigned index, struct wb_buffer *out, int *kind);
static int websocket_data(struct vm_realm *realm, int kind, const unsigned char *bytes, size_t length, vm_value *data);
static struct bind_socket_pending *websocket_find(struct bind_window *window, const vm_value *args, unsigned count);

/* Adds the natives of WebSocket to the natives of the network prelude. */
int
bind_socket_natives(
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

	/* socketOpen, socketSend, socketClose, socketSize and socketDrop. */
	status = js_builtin_function(realm, "socketOpen", 3, websocket_open, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives_value), "socketOpen", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "socketSend", 2, websocket_send, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives_value), "socketSend", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "socketClose", 3, websocket_close, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives_value), "socketClose", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "socketSize", 1, websocket_size, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives_value), "socketSize", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "socketDrop", 1, websocket_drop, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives_value), "socketDrop", vm_value_cell(function), JS_BUILTIN_METHOD);

	/* Gives the slots back. */
	vm_pin_leave(realm->heap, mark);

	/* Reports why a native could not be added. */
	return status;
}

/* Lets go of the window's sockets with its host and forgets them (their callbacks are not called). */
void
bind_sockets_cancel(
	struct bind_window *window)
{
	struct bind_socket_pending *pending;

	/* Each host socket, then the records. */
	for (pending = window->sockets; pending != NULL; pending = pending->next) {
		if (pending->handle != NULL && window->host.socket_drop != NULL)
			window->host.socket_drop(window->host.context, pending->handle);
		pending->handle = NULL;
	}
	bind_sockets_release(window);
}

/* Forgets the window's sockets (the page dropped their host sockets). */
void
bind_sockets_release(
	struct bind_window *window)
{
	struct bind_socket_pending *next;
	struct bind_socket_pending *pending;

	/* Each record's root and memory. */
	pending = window->sockets;
	while (pending != NULL) {
		next = pending->next;
		websocket_free(pending);
		pending = next;
	}
	window->sockets = NULL;
}

/* Visits the script's callback a socket keeps. */
static void
websocket_visit(
	struct vm_visitor *visitor,
	void *context)
{
	struct bind_socket_pending *pending;

	/* The one value. */
	pending = context;
	vm_visit_value(visitor, &pending->callback);
}

/* Takes a socket out of its window's list. */
static void
websocket_unlink(
	struct bind_socket_pending *pending)
{
	struct bind_socket_pending **link;

	/* Found by pointer. */
	link = &pending->window->sockets;
	while (*link != NULL && *link != pending)
		link = &(*link)->next;
	if (*link == pending)
		*link = pending->next;
}

/* Frees a socket's record: its root and its memory (it is out of the list already, or the list goes with it). */
static void
websocket_free(
	struct bind_socket_pending *pending)
{
	/* The root, then the URL and the record. */
	vm_root_remove(pending->window->realm->heap, websocket_visit, pending);
	free(pending->url);
	free(pending);
}

/*
 * One news of a socket from the host: calls the script's callback with (kind,
 * data, code, clean).  A closed socket's record goes, and is gone before the
 * script runs, since the script may drop sockets; the record of any other
 * news is not read after the call, which may let the window go.
 */
static void
websocket_told(
	void *context,
	int kind,
	const unsigned char *bytes,
	size_t length,
	int code,
	int clean)
{
	struct bind_socket_pending *pending;
	struct bind_window *window;
	struct vm_realm *realm;
	vm_value arguments[4];
	vm_value callback;
	vm_value returned;
	size_t mark;
	size_t slot;
	int result;

	/* The window is kept: the script may end this socket, which frees the record. */
	pending = context;
	window = pending->window;
	realm = window->realm;

	/* The console's line of a failure. */
	if (kind == BIND_SOCKET_FAILED)
		websocket_say_failed(pending, bytes, length);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	for (slot = 0; slot < 4U; slot++)
		arguments[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, arguments, 4U);
	vm_pin_local(realm->heap, &callback);
	vm_pin_local(realm->heap, &returned);

	/* The callback and its arguments. */
	callback = pending->callback;
	arguments[0] = vm_value_int32(kind);
	result = websocket_data(realm, kind, bytes, length, &arguments[1]);
	arguments[2] = vm_value_int32(code);
	arguments[3] = vm_value_int32(clean);

	/* A closed socket's record goes before the script runs. */
	if (kind == BIND_SOCKET_CLOSED) {
		websocket_unlink(pending);
		websocket_free(pending);
	}

	/* A message too large to make is reported, not handed on. */
	if (result == 0)
		result = vm_call(realm, callback, vm_value_cell(realm->global), arguments, 4, &returned);
	(void)bind_callback_status(window, result, "a WebSocket callback");

	/* Gives the slots back. */
	vm_pin_leave(realm->heap, mark);
}

/* Writes why a socket failed to the console. */
static void
websocket_say_failed(
	struct bind_socket_pending *pending,
	const unsigned char *bytes,
	size_t length)
{
	struct wb_buffer line;
	int error;

	/* The line, as a browser words it. */
	wb_buffer_init(&line);
	error = wb_buffer_printf(&line, "WebSocket connection to '%s' failed: %.*s", pending->url, (int)length, bytes == NULL ? "" : (const char *)bytes);
	if (error == 0)
		bind_console(pending->window, BIND_CONSOLE_ERROR, wb_buffer_string(&line));
	wb_buffer_release(&line);
}

/* socketOpen(url, protocols, callback): the number of a new socket, -1 refused by a policy, 0 not started. */
static int
websocket_open(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_socket_pending *pending;
	struct bind_window *window;
	struct wb_buffer url;
	struct wb_buffer protocols;
	vm_value callback;
	vm_value value;
	vm_value asked;
	void *handle;
	int has_protocols;
	int status;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &callback);

	UNUSED_PARAMETER(this_value);
	*result = vm_value_int32(0);
	window = bind_window_of(realm);
	callback = js_argument(args, count, 2);
	if (!vm_value_is_callable(callback))
		return vm_throw_type_error(realm, "A socket needs a callback.");

	/* A window that has gone, or whose host makes no sockets, starts none. */
	if (window->detached || window->host.socket_open == NULL)
		return 0;

	/* The URL and the subprotocols, as UTF-8. */
	wb_buffer_init(&url);
	wb_buffer_init(&protocols);
	value = js_argument(args, count, 0);
	asked = js_argument(args, count, 1);
	has_protocols = vm_value_is_string(asked);
	status = 0;
	if (vm_value_is_string(value))
		status = vm_string_to_utf8((const struct vm_string *)vm_value_as_cell(value), &url);
	if (status == 0 && has_protocols)
		status = vm_string_to_utf8((const struct vm_string *)vm_value_as_cell(asked), &protocols);

	/* The record, rooted, in the window's list before the host is asked. */
	pending = NULL;
	if (status == 0) {
		pending = calloc(1, sizeof(*pending));
		if (pending == NULL)
			status = ENOMEM;
	}
	if (status == 0) {
		pending->window = window;
		pending->id = ++window->next_request;
		pending->callback = callback;
		pending->url = strdup(wb_buffer_string(&url));
		if (pending->url == NULL)
			status = ENOMEM;
		if (status == 0)
			status = vm_root_add(realm->heap, websocket_visit, pending, 0U);
		if (status != 0) {
			free(pending->url);
			free(pending);
			pending = NULL;
		}
	}

	/* The connection; one refused or not started leaves no record. */
	if (status == 0) {
		pending->next = window->sockets;
		window->sockets = pending;
		handle = NULL;
		error = window->host.socket_open(window->host.context, window, wb_buffer_string(&url),
		    has_protocols ? wb_buffer_string(&protocols) : NULL, websocket_told, pending, &handle);
		if (error == 0) {
			pending->handle = handle;
			*result = vm_value_int32((int32_t)pending->id);
		} else {
			websocket_unlink(pending);
			websocket_free(pending);
			if (error == EACCES)
				*result = vm_value_int32(-1);
		}
	}
	wb_buffer_release(&url);
	wb_buffer_release(&protocols);
	return status;
}

/* socketSend(id, value): sends a text or binary message on a socket; the bytes of its payload. */
static int
websocket_send(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_socket_pending *pending;
	struct bind_window *window;
	struct wb_buffer payload;
	int kind;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = vm_value_int32(0);
	window = bind_window_of(realm);

	/* The payload, copied out of the heap before anything else is made in it. */
	wb_buffer_init(&payload);
	kind = BIND_SOCKET_TEXT;
	status = websocket_payload(args, count, 1, &payload, &kind);
	if (status != 0) {
		wb_buffer_release(&payload);
		return status == ENOENT ? 0 : status;
	}
	*result = vm_value_number((double)payload.length);

	/* To the host; one that is over, or whose host cannot send, takes nothing. */
	pending = websocket_find(window, args, count);
	if (pending != NULL && pending->handle != NULL && window->host.socket_send != NULL)
		(void)window->host.socket_send(window->host.context, pending->handle, kind, payload.data, payload.length);
	wb_buffer_release(&payload);

	/* Succeeded: it is queued. */
	return 0;
}

/* socketClose(id, code, reason): sends the close frame of a socket (code 0: none). */
static int
websocket_close(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_socket_pending *pending;
	struct bind_window *window;
	struct wb_buffer reason;
	int code;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	code = vm_value_as_int32(js_argument(args, count, 1));

	/* The reason as UTF-8. */
	wb_buffer_init(&reason);
	status = websocket_text(args, count, 2, &reason);
	if (status != 0) {
		wb_buffer_release(&reason);
		return status;
	}

	/* To the host. */
	pending = websocket_find(window, args, count);
	if (pending != NULL && pending->handle != NULL && window->host.socket_close != NULL)
		(void)window->host.socket_close(window->host.context, pending->handle, code, reason.data, reason.length);
	wb_buffer_release(&reason);

	/* Succeeded: the socket is closing. */
	return 0;
}

/* socketSize(value): the bytes of a string as UTF-8 or of an ArrayBuffer or view; -1 for another value. */
static int
websocket_size(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wb_buffer payload;
	int kind;
	int status;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);
	*result = vm_value_int32(-1);

	/* Converted to count. */
	wb_buffer_init(&payload);
	kind = BIND_SOCKET_TEXT;
	status = websocket_payload(args, count, 0, &payload, &kind);
	if (status == 0)
		*result = vm_value_number((double)payload.length);
	wb_buffer_release(&payload);
	return status == ENOENT ? 0 : status;
}

/*
 * Appends the payload an argument gives to out, with its kind: a string's
 * UTF-8 (BIND_SOCKET_TEXT) or the bytes of an ArrayBuffer or view
 * (BIND_SOCKET_BINARY).  ENOENT for another value.
 */
static int
websocket_payload(
	const vm_value *args,
	unsigned count,
	unsigned index,
	struct wb_buffer *out,
	int *kind)
{
	unsigned char *bytes;
	size_t length;
	vm_value value;
	int typed;
	int status;

	/* A string is text. */
	value = js_argument(args, count, index);
	if (vm_value_is_string(value)) {
		*kind = BIND_SOCKET_TEXT;
		status = websocket_text(args, count, index, out);
		return status;
	}

	/* Bytes go as they are: copied at once, before the heap can move or collect them. */
	bytes = NULL;
	length = 0;
	typed = js_typed_bytes(value, &bytes, &length);
	if (!typed)
		return ENOENT;
	*kind = BIND_SOCKET_BINARY;
	if (length != 0) {
		status = wb_buffer_append(out, bytes, length);
		if (status != 0)
			return status;
	}

	/* Succeeded: the bytes are copied. */
	return 0;
}

/* Makes the data argument of one news in *data: a string, an ArrayBuffer, or the count of bytes written. */
static int
websocket_data(
	struct vm_realm *realm,
	int kind,
	const unsigned char *bytes,
	size_t length,
	vm_value *data)
{
	const char *text;
	size_t size;
	int status;

	/* A count is a number. */
	if (kind == BIND_SOCKET_SENT) {
		*data = vm_value_number((double)length);
		return 0;
	}

	/* A binary message is a new ArrayBuffer of the window's. */
	if (kind == BIND_SOCKET_BINARY) {
		status = js_typed_buffer_from(realm, bytes, length, data);
		if (status != 0)
			return status;
		return 0;
	}

	/* The rest are text. */
	text = "";
	size = 0;
	if (bytes != NULL) {
		text = (const char *)bytes;
		size = length;
	}
	*data = vm_value_cell(vm_string_from_utf8(realm->heap, text, size));

	/* Succeeded: the data is made. */
	return 0;
}

/* Appends an argument that is a string to out as UTF-8 (an unpaired surrogate as U+FFFD); any other value as nothing. */
static int
websocket_text(
	const vm_value *args,
	unsigned count,
	unsigned index,
	struct wb_buffer *out)
{
	vm_value value;
	int status;

	/* No string is no text. */
	value = js_argument(args, count, index);
	if (!vm_value_is_string(value))
		return 0;
	status = vm_string_to_utf8((const struct vm_string *)vm_value_as_cell(value), out);
	if (status != 0)
		return status;

	/* Succeeded: the bytes are at the end of out. */
	return 0;
}

/* socketDrop(id): ends a socket whose callback will not be called again. */
static int
websocket_drop(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_socket_pending *pending;
	struct bind_window *window;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);

	/* The host's socket, then the record. */
	pending = websocket_find(window, args, count);
	if (pending == NULL)
		return 0;
	if (pending->handle != NULL && window->host.socket_drop != NULL)
		window->host.socket_drop(window->host.context, pending->handle);
	websocket_unlink(pending);
	websocket_free(pending);

	/* Succeeded: the socket is gone. */
	return 0;
}

/* Finds the socket the first argument names (NULL when it is over). */
static struct bind_socket_pending *
websocket_find(
	struct bind_window *window,
	const vm_value *args,
	unsigned count)
{
	struct bind_socket_pending *pending;
	unsigned long id;

	/* By its number. */
	id = (unsigned long)vm_value_as_int32(js_argument(args, count, 0));
	for (pending = window->sockets; pending != NULL; pending = pending->next) {
		if (pending->id == id)
			return pending;
	}

	/* None. */
	return NULL;
}
