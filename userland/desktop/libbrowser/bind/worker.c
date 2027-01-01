/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The dedicated workers, as a window sees them.
 *
 * The Worker of the prelude (prelude/worker.js) holds a hidden message port
 * to its worker and asks the embedder (bind_worker_calls) to make, start and
 * end the worker, which runs on a thread of its own in a window of its own.
 * That window is given the worker's end of the pair (bind_worker_scope).
 * The Worker interface is shown by default (to the windows that can make
 * workers); the environment's BROWSER_WORKER=0 hides it.
 *
 * The prelude's natives of this file:
 *
 * - workerShown(): whether the Worker interface is shown.
 * - workerOpen(): [number, stay, move] of a new worker (its number and the
 *   ends of its pair), or null when none can be made.
 * - workerStart(number, url, bytes, name, lines, module, credentials): gives
 *   the worker its script, the bytes read from url (the last URL of its
 *   fetch) with the response's header lines, its name, whether it is a module
 *   and the credentials of its imports ('same-origin', 'omit' or 'include');
 *   true when it was taken.
 * - workerTerminate(number): ends a worker.
 * - workerClosing(): the close() of the worker the window is in.
 * - workerReport(text): writes an uncaught error of a worker of the window's
 *   that no one canceled to the console.
 * - workerStrip(name): takes a property of a worker's global away that a
 *   script could not delete.
 * - scopeBase(): a worker's script's URL, or null in a window that is no
 *   worker's.
 * - workerImport(url): reads a script a worker imports from url and runs it;
 *   true when it ran, null when it could not be read or threw an error that
 *   is hidden from the worker.
 * - workerHooks(hooks): the prelude's functions scope(end, name, module),
 *   worklet(end), open() and error(message, filename, lineno, colno) of a
 *   worker's window.
 *
 * An audio worklet is a worker too (bind_worker_start_worklet); the natives
 * of its global are audio-worklet.c's.
 */

#include "bind/internal.h"
#include "js/builtin.h"
#include "net/net.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

static int worker_shown(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int worker_open(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int worker_start(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int worker_terminate(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int worker_closing(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int worker_report(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int worker_strip(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int worker_scope_base(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int worker_import(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int worker_hooks(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int worker_number(struct vm_realm *realm, const vm_value *args, unsigned count, uint64_t *number);
static int worker_start_bytes(struct bind_window *window, uint64_t number, struct bind_worker_script *script, int *started);
static int worker_argument_text(struct vm_realm *realm, const vm_value *args, unsigned count, unsigned index, struct wb_buffer *text);
static int worker_call(struct bind_window *window, const char *name, const vm_value *args, unsigned count, int report, int *ran);

/* A native of the table below: its name, the arguments it takes and its function. */
struct worker_native {
	const char *name;
	unsigned length;
	vm_native function;
};

/* The natives this file adds to the prelude's (constant, as long as the program). */
static const struct worker_native worker_natives[] = {
	{ "workerShown", 0, worker_shown },
	{ "workerOpen", 0, worker_open },
	{ "workerStart", 7, worker_start },
	{ "workerTerminate", 1, worker_terminate },
	{ "workerClosing", 0, worker_closing },
	{ "workerReport", 1, worker_report },
	{ "workerStrip", 1, worker_strip },
	{ "scopeBase", 0, worker_scope_base },
	{ "workerImport", 1, worker_import },
	{ "workerHooks", 1, worker_hooks }
};

/* Adds the natives of the workers to the prelude's. */
int
bind_worker_natives(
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

	/* Each native, made and put on the prelude's object by its name. */
	status = 0;
	for (index = 0; status == 0 && index < sizeof(worker_natives) / sizeof(worker_natives[0]); index++) {
		status = js_builtin_function(realm, worker_natives[index].name, worker_natives[index].length, worker_natives[index].function, NULL, &function);
		if (status == 0)
			status = js_builtin_value(realm, vm_object_of(natives_value), worker_natives[index].name, vm_value_cell(function), JS_BUILTIN_METHOD);
	}

	/* An audio worklet's natives too, as a worker's global may be made into one. */
	if (status == 0)
		status = bind_audio_worklet_natives(realm, vm_object_of(natives_value));

	/* Gives the slots back. */
	vm_pin_leave(realm->heap, mark);

	/* Reports why a native could not be added. */
	return status;
}

/* Adds scopeBase to the natives of the network prelude, whose URLs a worker reads against its script's. */
int
bind_worker_base_natives(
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

	/* scopeBase(). */
	status = js_builtin_function(realm, "scopeBase", 0, worker_scope_base, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives_value), "scopeBase", vm_value_cell(function), JS_BUILTIN_METHOD);

	/* Gives the slots back. */
	vm_pin_leave(realm->heap, mark);

	/* Reports why the native could not be added. */
	return status;
}

/* Gives a window the calls that make workers, or takes its Worker away. */
int
bind_window_set_worker(
	struct bind_window *window,
	const struct bind_worker_calls *calls,
	void *context)
{
	vm_value key;
	int deleted;
	int error;

	/* The calls. */
	window->host.worker = calls;
	window->host.worker_context = context;
	if (calls != NULL)
		return 0;

	/* A window that can make none has no Worker: the name the prelude may have made goes (no name is left without it). */
	key = vm_key_from_ascii(window->realm->heap, "Worker");
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;
	error = vm_object_delete(window->realm->heap, window->realm->global, key, &deleted);
	if (error != 0)
		return error;

	/* Succeeded: the window has no Worker. */
	return 0;
}

/* Ends the workers a window owns. */
void
bind_worker_forget(
	struct bind_window *window)
{
	/* Only a window with the embedder's calls owns any. */
	if (window->host.worker == NULL || window->host.worker->forget == NULL)
		return;
	window->host.worker->forget(window->host.worker_context, window);
}

/* Makes a window a worker's global, whose end of the pair is move, with its name, its script's URL and whether that is a module. */
int
bind_worker_scope(
	struct bind_window *window,
	uint64_t move,
	const char *name,
	const char *url,
	int module)
{
	struct vm_string *string;
	vm_value arguments[3];
	size_t mark;
	int status;

	/* The window keeps the script's URL, which the worker's URLs are read against. */
	window->worker = 1;
	free(window->worker_url);
	window->worker_url = strdup(url);
	if (window->worker_url == NULL)
		return ENOMEM;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	arguments[0] = vm_value_number((double)move);
	arguments[1] = VM_VALUE_UNDEFINED;
	arguments[2] = vm_value_boolean(module);
	vm_pin_local_values(window->realm->heap, arguments, 3U);

	/* The prelude's scope hook takes the end, the name and the kind of script. */
	string = vm_string_from_utf8(window->realm->heap, name, strlen(name));
	if (string == NULL)
		return vm_pin_return(window->realm->heap, mark, ENOMEM);
	arguments[1] = vm_value_cell(string);
	status = worker_call(window, "scope", arguments, 3U, 1, NULL);
	return vm_pin_return(window->realm->heap, mark, status);
}

/* Calls one of the hooks the worker's prelude gave, reporting its exception. */
int
bind_worker_hook(
	struct bind_window *window,
	const char *name,
	const vm_value *args,
	unsigned count)
{
	int status;

	status = worker_call(window, name, args, count, 1, NULL);
	return status;
}

/*
 * Gives a worker of the window the audio worklet of a seat: it has no script of
 * its own, loads its modules under the window's policies and origin, and reads
 * its URLs against url.  *started says whether it was taken.
 */
int
bind_worker_start_worklet(
	struct bind_window *window,
	uint64_t number,
	struct webaudio_seat *seat,
	const char *url,
	int *started)
{
	struct bind_worker_script script;
	int status;

	/* What the worker is told of: the seat, and no script. */
	memset(&script, 0, sizeof(script));
	script.url = url;
	script.name = "";
	script.mime = "";
	script.credentials = BIND_CREDENTIALS_SAME_ORIGIN;
	script.audio = seat;
	status = worker_start_bytes(window, number, &script, started);
	return status;
}

/* A worker's script as UTF-16 units, without a byte order mark. */
int
bind_worker_script_units(
	const unsigned char *bytes,
	size_t length,
	struct wb_units *units)
{
	int error;

	/* A byte order mark at the start is not part of the script. */
	if (length >= 3U && bytes[0] == 0xefU && bytes[1] == 0xbbU && bytes[2] == 0xbfU) {
		bytes += 3;
		length -= 3U;
	}
	error = wb_utf8_to_units(bytes, length, units);
	return error;
}

/* Lets the messages of a worker's end be delivered. */
int
bind_worker_open(
	struct bind_window *window)
{
	/* The prelude's open hook starts the port. */
	return worker_call(window, "open", NULL, 0, 1, NULL);
}

/* Tells a worker's owner of an uncaught exception its global did not cancel. */
void
bind_worker_error(
	struct bind_window *window,
	const struct wb_buffer *message,
	vm_value source,
	uint32_t line,
	uint32_t column,
	int *told)
{
	const struct vm_script_source *origin;
	struct vm_realm *realm;
	struct vm_string *converted;
	vm_value arguments[4];
	size_t mark;
	int ran;
	int status;

	/* What is disclosed is what the error event discloses: nothing of a muted script or of one of unknown source. */
	*told = 0;
	realm = window->realm;
	origin = vm_script_source_of(source);
	if (origin != NULL && (origin->url == NULL || (origin->flags & VM_SOURCE_MUTED) != 0U))
		origin = NULL;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	arguments[0] = VM_VALUE_UNDEFINED;
	arguments[1] = VM_VALUE_UNDEFINED;
	arguments[2] = vm_value_number(origin != NULL ? (double)line : 0.0);
	arguments[3] = vm_value_number(origin != NULL ? (double)column : 0.0);
	vm_pin_local_values(realm->heap, arguments, 4U);

	/* The URL and the message. */
	status = 0;
	if (origin != NULL) {
		arguments[1] = vm_value_cell(origin->url);
		converted = vm_string_from_utf8(realm->heap, wb_buffer_string(message), message->length);
		if (converted == NULL)
			status = ENOMEM;
		else
			arguments[0] = vm_value_cell(converted);
	} else {
		status = bind_string(realm, "Script error.", &arguments[0]);
		if (status == 0)
			status = bind_string(realm, "", &arguments[1]);
	}

	/* The prelude's error hook sends them to the owner; one that throws is not reported, which would come back here. */
	ran = 0;
	if (status == 0)
		status = worker_call(window, "error", arguments, 4U, 0, &ran);
	if (status == 0 && ran)
		*told = 1;

	/* Gives the slots back. */
	vm_pin_leave(realm->heap, mark);
}

/*
 * Calls one of the hooks a worker's prelude gave (nothing when the window
 * has none: its prelude did not run).  An exception is reported when report
 * is set, and only cleared otherwise.  *ran (may be NULL) says whether the
 * hook ran without one.
 */
static int
worker_call(
	struct bind_window *window,
	const char *name,
	const vm_value *args,
	unsigned count,
	int report,
	int *ran)
{
	struct vm_realm *realm;
	vm_value function;
	vm_value ignored;
	int callable;
	size_t mark;
	int status;

	/* No hooks, nothing to call. */
	if (ran != NULL)
		*ran = 0;
	if (window->worker_hooks == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &function);
	vm_pin_local(window->realm->heap, &ignored);

	/* The hook, then its call with the hooks' object as this. */
	realm = window->realm;
	status = vm_get(realm, vm_value_cell(window->worker_hooks), vm_value_cell(vm_atom_from_ascii(realm->heap, name)), &function);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	callable = vm_value_is_callable(function);
	if (!callable)
		return vm_pin_return(window->realm->heap, mark, 0);
	status = vm_call(realm, function, vm_value_cell(window->worker_hooks), args, count, &ignored);
	if (status == VM_THROWN) {
		if (report)
			bind_report_exception(window, realm->exception);
		realm->exception = VM_VALUE_UNDEFINED;
		return vm_pin_return(window->realm->heap, mark, 0);
	}
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* Succeeded: the hook ran. */
	if (ran != NULL)
		*ran = 1;
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* workerShown(): whether the Worker interface is shown. */
static int
worker_shown(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const char *value;
	int shown;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Unless the environment hides it. */
	shown = 1;
	value = getenv("BROWSER_WORKER");
	if (value != NULL && strcmp(value, "0") == 0)
		shown = 0;
	*result = vm_value_boolean(shown);
	return 0;
}

/* workerOpen(): a new worker of the window: [number, stay, move], or null when none can be made. */
static int
worker_open(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value numbers[3];
	uint64_t number;
	uint64_t stay;
	uint64_t move;
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/*
	 * A window taken away makes none: its workers were ended already, so one made after would last as long as
	 * the view.
	 */
	*result = VM_VALUE_NULL;
	window = bind_window_of(realm);
	if (window->detached || window->host.worker == NULL || window->host.worker->open == NULL)
		return 0;

	/* The embedder's number and ends; none when it has too many. */
	status = window->host.worker->open(window->host.worker_context, window, &number, &stay, &move);
	if (status == EAGAIN)
		return 0;
	if (status != 0)
		return status;

	/* The numbers. */
	numbers[0] = vm_value_number((double)number);
	numbers[1] = vm_value_number((double)stay);
	numbers[2] = vm_value_number((double)move);
	return js_builtin_array(realm, numbers, 3, result);
}

/* workerStart(number, url, bytes, name, lines, module, credentials): gives a worker its script; true when it was taken. */
static int
worker_start(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_worker_script script;
	struct wb_buffer address;
	struct wb_buffer name;
	struct wb_buffer lines;
	struct wb_buffer mode;
	struct wb_buffer mime;
	unsigned char *bytes;
	size_t length;
	uint64_t number;
	int no_store;
	int differs;
	int typed;
	int started;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The worker. */
	*result = VM_VALUE_FALSE;
	window = bind_window_of(realm);
	status = worker_number(realm, args, count, &number);
	if (status != 0)
		return status;

	/* Its URL, name, header lines and credentials, copied out of the heap before the bytes are looked at. */
	wb_buffer_init(&address);
	wb_buffer_init(&name);
	wb_buffer_init(&lines);
	wb_buffer_init(&mode);
	wb_buffer_init(&mime);
	status = worker_argument_text(realm, args, count, 1U, &address);
	if (status == 0)
		status = worker_argument_text(realm, args, count, 3U, &name);
	if (status == 0)
		status = worker_argument_text(realm, args, count, 4U, &lines);
	if (status == 0)
		status = worker_argument_text(realm, args, count, 6U, &mode);

	/* The type the response's header lines name (what caching it may do matters to no one here). */
	if (status == 0)
		status = net_http_header_facts((const char *)lines.data, lines.length, &mime, &no_store);

	/* What the worker is told of its script. */
	memset(&script, 0, sizeof(script));
	if (status == 0) {
		script.url = wb_buffer_string(&address);
		script.name = wb_buffer_string(&name);
		script.mime = wb_buffer_string(&mime);
		script.headers = wb_buffer_string(&lines);
		script.headers_length = lines.length;
		script.module = js_argument(args, count, 5) == VM_VALUE_TRUE;
		script.credentials = BIND_CREDENTIALS_SAME_ORIGIN;
		differs = strcmp(wb_buffer_string(&mode), "omit");
		if (differs == 0)
			script.credentials = BIND_CREDENTIALS_OMIT;
		differs = strcmp(wb_buffer_string(&mode), "include");
		if (differs == 0)
			script.credentials = BIND_CREDENTIALS_INCLUDE;
	}

	/*
	 * Its script's bytes, which stay with the arguments until they are copied (a detached buffer has none).
	 * Nothing that may collect comes after their address is taken.
	 */
	bytes = NULL;
	length = 0;
	started = 0;
	if (status == 0) {
		typed = js_typed_bytes(js_argument(args, count, 2), &bytes, &length);
		if (!typed)
			status = vm_throw_type_error(realm, "workerStart: the script is not bytes.");
	}

	/* The worker takes it. */
	if (status == 0) {
		script.bytes = bytes;
		script.length = length;
		status = worker_start_bytes(window, number, &script, &started);
	}
	wb_buffer_release(&mime);
	wb_buffer_release(&mode);
	wb_buffer_release(&lines);
	wb_buffer_release(&name);
	wb_buffer_release(&address);
	if (status != 0)
		return status;
	if (started)
		*result = VM_VALUE_TRUE;
	return 0;
}

/* Copies an argument, as a string, into UTF-8. */
static int
worker_argument_text(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	unsigned index,
	struct wb_buffer *text)
{
	struct vm_string *string;
	int status;

	status = bind_to_string(realm, js_argument(args, count, index), &string);
	if (status != 0)
		return status;
	status = vm_string_to_utf8(string, text);
	return status;
}

/*
 * Gives a worker its script (script, to which the origin and the secure
 * context are added).  *started says whether it was taken; a window that can
 * make none, or one whose policies are not looked at yet, gives none.
 * Reports 0, or ENOMEM.
 */
static int
worker_start_bytes(
	struct bind_window *window,
	uint64_t number,
	struct bind_worker_script *script,
	int *started)
{
	struct bind_csp_request check;
	struct bind_origin opaque;
	struct wb_buffer policies;
	int inherits;
	int allowed;
	int differs;
	int error;

	/* A window that can make none starts none. */
	*started = 0;
	if (window->host.worker == NULL || window->host.worker->start == NULL)
		return 0;

	/*
	 * A blob: URL, which no request was made for, is asked of the policies here (the others are asked by the request).
	 * An audio worklet's URL is its page's, which is no script.
	 */
	differs = strncmp(script->url, "blob:", 5U);
	if (differs == 0 && script->audio == NULL) {
		memset(&check, 0, sizeof(check));
		check.kind = BIND_CSP_WORKER;
		check.url = script->url;
		error = bind_csp_check(window, &check, &allowed, NULL);
		if (error != 0)
			return error;

		/* A refused one is not started: the owner hears an error. */
		if (!allowed)
			return 0;
	}

	/*
	 * A script with no response of its own is under its maker's policies, and another under its response's headers.
	 * A module's static imports are asked of its maker's policies either way, and an audio worklet's modules all are.
	 */
	wb_buffer_init(&policies);
	inherits = bind_csp_url_inherits(script->url);
	if ((inherits || script->module || script->audio != NULL) && window->csp_count != 0) {
		error = bind_csp_carry(window, SIZE_MAX, &policies);
		if (error != 0) {
			wb_buffer_release(&policies);
			return error;
		}
		script->policies = wb_buffer_string(&policies);
	}

	/* The headers of a blob: or data: URL's answer are not the script's. */
	if (inherits)
		script->headers = NULL;

	/* A data: URL's script has an origin of its own; any other has the window's. */
	script->insecure = window->insecure;
	differs = strncmp(script->url, "data:", 5U);
	if (differs == 0) {
		bind_origin_opaque(&opaque);
		script->origin = &opaque;
	} else {
		script->origin = bind_window_origin(window);
	}

	/* The embedder copies the script and takes it. */
	error = window->host.worker->start(window->host.worker_context, window, number, script);
	wb_buffer_release(&policies);
	if (error == ENOMEM)
		return error;
	if (error == 0)
		*started = 1;

	/* Succeeded: taken or not, as *started says. */
	return 0;
}

/* workerTerminate(number): ends a worker. */
static int
worker_terminate(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	uint64_t number;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The worker. */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	status = worker_number(realm, args, count, &number);
	if (status != 0)
		return status;
	if (window->host.worker == NULL || window->host.worker->terminate == NULL)
		return 0;
	window->host.worker->terminate(window->host.worker_context, number);
	return 0;
}

/* workerClosing(): the worker's close(): no task of the window runs after this one. */
static int
worker_closing(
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

	/* The requests and timers go now; the thread ends once the task that called is done. */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	window->scope_closed = 1;
	bind_requests_cancel(window);
	bind_sockets_cancel(window);
	bind_timers_drop(window);
	bind_scheduler_drop(window);
	if (window->host.worker != NULL && window->host.worker->closing != NULL)
		window->host.worker->closing(window->host.worker_context);
	return 0;
}

/* workerReport(text): writes a worker's uncaught error that no one canceled to the console. */
static int
worker_report(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_string *string;
	struct wb_buffer text;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The line, copied out of the heap at once. */
	*result = VM_VALUE_UNDEFINED;
	status = bind_to_string(realm, js_argument(args, count, 0), &string);
	if (status != 0)
		return status;
	wb_buffer_init(&text);
	status = vm_string_to_utf8(string, &text);
	if (status == 0)
		bind_console(bind_window_of(realm), BIND_CONSOLE_ERROR, wb_buffer_string(&text));
	wb_buffer_release(&text);
	return status;
}

/*
 * workerStrip(name): takes a property of a worker's global away that a script
 * could not delete (the window's own unforgeable names).  Nothing in a window
 * that is no worker's.
 */
static int
worker_strip(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_string *string;
	struct wb_buffer name;
	vm_value global;
	vm_value key;
	size_t mark;
	int deleted;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Only a worker's global loses names this way. */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	if (!window->worker)
		return 0;

	/* The name. */
	status = bind_to_string(realm, js_argument(args, count, 0), &string);
	if (status != 0)
		return status;
	wb_buffer_init(&name);
	status = vm_string_to_utf8(string, &name);
	if (status != 0) {
		wb_buffer_release(&name);
		return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &global);
	vm_pin_local(realm->heap, &key);
	global = vm_value_cell(realm->global);

	/* The property is made one that can be deleted, then deleted. */
	key = vm_key_from_ascii(realm->heap, wb_buffer_string(&name));
	wb_buffer_release(&name);
	if (key == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	status = vm_object_define(realm->heap, vm_object_of(global), key, VM_VALUE_UNDEFINED, VM_PROPERTY_CONFIGURABLE);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	deleted = 0;
	status = vm_object_delete(realm->heap, vm_object_of(global), key, &deleted);
	if (status == 0 && !deleted)
		status = EINVAL;
	return vm_pin_return(realm->heap, mark, status);
}

/* scopeBase(): a worker's script's URL, which its URLs are read against, or null. */
static int
worker_scope_base(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_string *string;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A window that is no worker's has no script of its own. */
	*result = VM_VALUE_NULL;
	window = bind_window_of(realm);
	if (window->worker_url == NULL)
		return 0;
	string = vm_string_from_utf8(realm->heap, window->worker_url, strlen(window->worker_url));
	if (string == NULL)
		return ENOMEM;
	*result = vm_value_cell(string);
	return 0;
}

/*
 * workerImport(url): reads a script a worker imports from url, waited for,
 * and runs it.  True when it ran; null when it could not be read or when it
 * threw an error that is hidden from the worker.  Its other errors are the
 * caller's.
 */
static int
worker_import(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_string *string;
	struct wb_buffer href;
	struct wb_buffer bytes;
	struct wb_buffer final_url;
	struct wb_buffer mime;
	struct wb_units units;
	int http_status;
	int disclosure;
	int muted;
	int error;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Only a worker reads scripts this way. */
	*result = VM_VALUE_NULL;
	window = bind_window_of(realm);
	if (!window->worker || window->host.import_script == NULL)
		return 0;

	/* The URL, copied out of the heap at once. */
	status = bind_to_string(realm, js_argument(args, count, 0), &string);
	if (status != 0)
		return status;
	wb_buffer_init(&href);
	status = vm_string_to_utf8(string, &href);
	if (status != 0) {
		wb_buffer_release(&href);
		return status;
	}

	/* The script, read and waited for. */
	wb_buffer_init(&bytes);
	wb_buffer_init(&final_url);
	wb_buffer_init(&mime);
	wb_units_init(&units);
	http_status = 0;
	disclosure = BIND_SCRIPT_BY_URL;
	error = window->host.import_script(window->host.context, window, wb_buffer_string(&href), &bytes, &final_url, &mime,
	    &http_status, &disclosure);
	if (error == ENOMEM)
		status = ENOMEM;

	/* One that was read runs, its errors the caller's unless they are hidden. */
	if (error == 0 && http_status >= 200 && http_status <= 299) {
		status = bind_worker_script_units(bytes.data, bytes.length, &units);
		if (status == 0) {
			muted = 0;
			status = bind_run_script_import(window, units.data, units.length, wb_buffer_string(&final_url), disclosure, &muted);
			if (status == VM_THROWN && muted) {
				realm->exception = VM_VALUE_UNDEFINED;
				status = 0;
			} else if (status == 0) {
				*result = VM_VALUE_TRUE;
			}
		}
	}

	/* Gives the buffers back. */
	wb_units_release(&units);
	wb_buffer_release(&mime);
	wb_buffer_release(&final_url);
	wb_buffer_release(&bytes);
	wb_buffer_release(&href);
	return status;
}

/* workerHooks(hooks): the prelude's functions of a worker's window. */
static int
worker_hooks(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int object;

	UNUSED_PARAMETER(this_value);

	/* An object with the functions. */
	*result = VM_VALUE_UNDEFINED;
	object = vm_value_is_object(js_argument(args, count, 0));
	if (!object)
		return vm_throw_type_error(realm, "workerHooks: a parameter is not an object.");
	window = bind_window_of(realm);
	window->worker_hooks = vm_value_as_cell(args[0]);
	return 0;
}

/* Reads an argument as the number of a worker. */
static int
worker_number(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	uint64_t *number)
{
	double value;
	int status;

	/* The number the prelude was given. */
	status = vm_to_number(realm, js_argument(args, count, 0), &value);
	if (status != 0)
		return status;
	if (value < 1.0 || value > 9007199254740991.0)
		return vm_throw_type_error(realm, "Not a worker.");
	*number = (uint64_t)value;
	return 0;
}
