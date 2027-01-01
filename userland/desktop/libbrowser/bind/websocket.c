/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The natives of WebSocket (bind/prelude/net.js): socketOpen(url, protocols,
 * callback) asks the host for a connection and gives its number (-1 when a
 * policy refused it, -2 when it would be mixed content, 0 when it could not
 * start), socketSend(id, value) sends a
 * string as a text message and an ArrayBuffer or view as a binary one, and
 * socketClose(id, code, reason) the close frame (code 0 for none);
 * socketSize(value) is the bytes socketSend would send (which it gives too),
 * -1 for another value; and socketDrop(id) ends one.
 * The host tells the news of each socket to bind_socket_told, which hands it
 * to the script's callback(kind, data, code, clean): data is a string, an
 * ArrayBuffer for a binary message, or the count of bytes written.
 * A failure is also written to the console.  A window that goes drops its
 * sockets.
 *
 * A document of an https origin may open ws only to a place near: this
 * machine, a private or link-local address, or a .local name; anything else
 * is mixed content.
 */

#include "bind/internal.h"
#include "js/builtin.h"
#include "net/net.h"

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
static int websocket_insecure(struct bind_window *window, const char *url);
static int websocket_near(const char *host);
static int websocket_near_address(const char *host);
static int websocket_hex(int c);
static void websocket_say_mixed(struct bind_window *window, const char *url);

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
	int insecure;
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

	/* A policy may send it over a secure connection instead. */
	if (status == 0)
		status = bind_csp_upgrade(window, &url);

	/* A secure document may not connect in the clear to a place far off, whatever its policies say. */
	insecure = 0;
	if (status == 0)
		insecure = websocket_insecure(window, wb_buffer_string(&url));
	if (insecure) {
		websocket_say_mixed(window, wb_buffer_string(&url));
		*result = vm_value_int32(-2);
	}

	/* The record, rooted, in the window's list before the host is asked. */
	pending = NULL;
	if (status == 0 && !insecure) {
		pending = calloc(1, sizeof(*pending));
		if (pending == NULL)
			status = ENOMEM;
	}
	if (status == 0 && !insecure) {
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
	if (status == 0 && !insecure) {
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

/* Tells whether a socket to url would be mixed content: ws from a document of an https origin, to a place not near. */
static int
websocket_insecure(
	struct bind_window *window,
	const char *url)
{
	const struct bind_origin *origin;
	struct net_url parsed;
	int secure;
	int clear;
	int near;
	int error;

	/* Only an https document's connections in the clear are judged. */
	origin = bind_window_origin(window);
	secure = strncmp(origin->text, "https://", 8) == 0;
	clear = strncmp(url, "ws://", 5) == 0;
	if (!secure || !clear)
		return 0;

	/* By the host the URL names, as it is read; a URL that cannot be read reaches nothing. */
	error = net_url_parse(url, strlen(url), NULL, &parsed);
	if (error != 0)
		return 0;
	near = 0;
	if (parsed.host != NULL)
		near = websocket_near(parsed.host);
	net_url_release(&parsed);

	/* Far off is mixed content. */
	return !near;
}

/*
 * Tells whether a host (as a parsed URL has it) is near: this machine
 * (localhost and the names below it, 127/8, [::1]), a name of the link
 * (.local), a private address (10/8, 172.16/12, 192.168/16, fc00::/7) or a
 * link-local one (169.254/16, fe80::/10).
 */
static int
websocket_near(
	const char *host)
{
	static const char *const suffixes[] = { ".localhost", ".local" };
	size_t length;
	size_t suffix;
	size_t index;
	int differs;
	int near;

	/* The names of this machine and of the link. */
	length = strlen(host);
	differs = strcmp(host, "localhost");
	if (differs == 0)
		return 1;
	for (index = 0; index < sizeof(suffixes) / sizeof(suffixes[0]); index++) {
		suffix = strlen(suffixes[index]);
		if (length <= suffix)
			continue;
		differs = strcmp(host + length - suffix, suffixes[index]);
		if (differs == 0)
			return 1;
	}

	/* An address. */
	near = websocket_near_address(host);
	return near;
}

/* Tells whether a host is a near address: an IPv4 address of four numbers, or an IPv6 one in brackets. */
static int
websocket_near_address(
	const char *host)
{
	unsigned octets[4];
	unsigned part;
	const char *cursor;
	int differs;
	int third;
	int fourth;
	int digits;
	int first;
	int second;

	/* IPv6: the loopback, or a first group of four digits in fc00::/7 or fe80::/10. */
	if (host[0] == '[') {
		differs = strcmp(host, "[::1]");
		if (differs == 0)
			return 1;
		if (host[1] != 'f' || host[2] == '\0')
			return 0;
		third = websocket_hex(host[3]);
		if (!third)
			return 0;
		fourth = websocket_hex(host[4]);
		if (!fourth || host[5] != ':')
			return 0;
		if (host[2] == 'c' || host[2] == 'd')
			return 1;
		return host[2] == 'e' && (host[3] == '8' || host[3] == '9' || host[3] == 'a' || host[3] == 'b');
	}

	/* IPv4: four numbers of at most 255, dots between, and nothing else. */
	cursor = host;
	for (part = 0; part < 4U; part++) {
		octets[part] = 0;
		for (digits = 0; *cursor >= '0' && *cursor <= '9' && digits < 3; digits++) {
			octets[part] = octets[part] * 10U + (unsigned)(*cursor - '0');
			cursor++;
		}
		if (digits == 0 || octets[part] > 255U)
			return 0;
		if (part < 3U) {
			if (*cursor != '.')
				return 0;
			cursor++;
		}
	}
	if (*cursor != '\0')
		return 0;

	/* The loopback, private and link-local ranges. */
	first = (int)octets[0];
	second = (int)octets[1];
	if (first == 127 || first == 10)
		return 1;
	if (first == 172 && second >= 16 && second <= 31)
		return 1;
	if (first == 192 && second == 168)
		return 1;
	return first == 169 && second == 254;
}

/* Tells whether a character is a hexadecimal digit as a parsed URL writes one. */
static int
websocket_hex(
	int c)
{
	/* The digits, lower case. */
	return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
}

/* Writes why a mixed connection was refused to the console. */
static void
websocket_say_mixed(
	struct bind_window *window,
	const char *url)
{
	struct wb_buffer page;
	struct wb_buffer line;
	int error;

	/* The page's URL, then the line as a browser words it. */
	wb_buffer_init(&page);
	wb_buffer_init(&line);
	error = bind_document_url(window->document, 0, &page);
	if (error == 0)
		error = wb_buffer_printf(&line, "Mixed Content: The page at '%s' was loaded over HTTPS, but attempted to connect to the insecure WebSocket endpoint '%s'. This request has been blocked; this endpoint must be available over WSS.", wb_buffer_string(&page), url);
	if (error == 0)
		bind_console(window, BIND_CONSOLE_ERROR, wb_buffer_string(&line));
	wb_buffer_release(&page);
	wb_buffer_release(&line);
}
