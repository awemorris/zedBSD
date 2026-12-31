/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The natives of Web Locks (navigator.locks): what the prelude and the script group "locks" ask of the registry of
 * the locks of the instance's views (view/locks.c), and the news a window hears of its requests.
 *
 * A window asks the registry through bind_remote_calls.  Its news (granted, stolen, or none to be had) comes back as
 * a note over a pair of message ports of its own: the window is the home of one end (lock_stay), the registry sends
 * from the other (lock_move), so the news reaches the thread that runs the window in order, and bind_port_deliver
 * hands it to bind_lock_deliver instead of making a message of it.
 *
 * The prelude's natives:
 * - locksAvailable(): whether the window's host has a registry of locks (navigator.locks is undefined without one).
 * - locksSupport(object): the prelude's built-ins the script group uses (promises and abort signals).
 * - locksManager(): navigator.locks, the window's own manager.
 *
 * The group's natives:
 * - support(): the object locksSupport was given.
 * - hook(function): what hears the news: function(serial, kind).
 * - lockRequest(name, mode, flags): asks for a lock (flags: 1 ifAvailable, 2 steal); the request's number, or a
 *   negative code (the LOCKS_REFUSED_ values).
 * - lockRelease(serial), lockAbort(serial): lets a lock go; takes a waiting request out (whether it was).
 * - lockQuery(push): calls push(held, mode, name, clientId) for each lock of the origin and each request that
 *   waits; 0, or a negative code.
 */

#include "bind/internal.h"
#include "base/os-system.h"
#include "js/builtin.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* What lockRequest and lockQuery say instead of a number. */
#define LOCKS_REFUSED_QUOTA		(-1)
#define LOCKS_REFUSED_SECURITY		(-2)
#define LOCKS_REFUSED_MEMORY		(-3)
#define LOCKS_REFUSED_INACTIVE		(-4)

/* The bits of lockRequest's flags. */
#define LOCKS_FLAG_IF_AVAILABLE		1U
#define LOCKS_FLAG_STEAL		2U

static int locks_native_available(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int locks_native_set_support(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int locks_native_manager(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int locks_native_support(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int locks_native_hook(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int locks_native_request(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int locks_native_release(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int locks_native_abort(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int locks_native_query(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int locks_calls(struct bind_window *window, const struct bind_lock_calls **calls, void **context);
static int locks_open(struct bind_window *window);
static int locks_serial(struct vm_realm *realm, const vm_value *args, unsigned count, uint64_t *serial);
static int locks_push(struct vm_realm *realm, vm_value push, const struct bind_lock_info *info);
static int locks_tape_number(struct bind_tape *tape, double number);

/* The natives of the group "locks". */
const struct bind_group_native bind_lock_group_natives[] = {
	{ "support", 0, locks_native_support },
	{ "hook", 1, locks_native_hook },
	{ "lockRequest", 3, locks_native_request },
	{ "lockRelease", 1, locks_native_release },
	{ "lockAbort", 1, locks_native_abort },
	{ "lockQuery", 1, locks_native_query },
	{ NULL, 0, NULL }
};

/* The natives of the prelude. */
static const struct bind_group_native locks_prelude_natives[] = {
	{ "locksAvailable", 0, locks_native_available },
	{ "locksSupport", 1, locks_native_set_support },
	{ "locksManager", 0, locks_native_manager }
};

/* Adds the natives of Web Locks to the prelude's natives. */
int
bind_lock_natives(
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
	for (index = 0; status == 0 && index < sizeof(locks_prelude_natives) / sizeof(locks_prelude_natives[0]); index++) {
		status = js_builtin_function(realm, locks_prelude_natives[index].name, locks_prelude_natives[index].length, locks_prelude_natives[index].native, NULL, &function);
		if (status == 0)
			status = js_builtin_value(realm, vm_object_of(natives_value), locks_prelude_natives[index].name, vm_value_cell(function), JS_BUILTIN_METHOD);
	}

	/* Gives the slots back. */
	vm_pin_leave(realm->heap, mark);

	return status;
}

/* Writes the note of a request's news: a head that carries no ports, the request's number and what happened. */
int
bind_lock_note(
	struct bind_tape *tape,
	uint64_t serial,
	int kind)
{
	int error;

	/* The head, the number and the kind. */
	error = locks_tape_number(tape, 0.0);
	if (error == 0)
		error = locks_tape_number(tape, (double)serial);
	if (error == 0)
		error = locks_tape_number(tape, (double)kind);
	return error;
}

/* Lets a list of a query go. */
void
bind_lock_list_free(
	struct bind_lock_info *list,
	size_t count)
{
	size_t index;

	/* Each name, then the list. */
	for (index = 0; index < count; index++)
		free(list[index].name);
	free(list);
}

/*
 * Runs the hook of the group "locks" with a note's news.
 *
 * A window that was detached, or whose group never asked, hears nothing.  A microtask checkpoint follows, so that
 * one callback's microtasks run before the next note's.  Returns 0, or a fatal error.
 */
int
bind_lock_deliver(
	struct bind_window *window,
	const struct bind_tape *tape)
{
	const struct bind_tape_item *item;
	vm_value arguments[2];
	vm_value result;
	size_t mark;
	int status;

	/* The number and the kind, after the head. */
	if (window->detached || window->lock_hook == NULL || tape->items.count != 3U)
		return 0;
	item = wb_vector_at(&tape->items, 1);
	arguments[0] = vm_value_number(item->number);
	item = wb_vector_at(&tape->items, 2);
	arguments[1] = vm_value_number(item->number);

	/* The hook, with what it gives kept while it runs. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &result);
	result = VM_VALUE_UNDEFINED;
	status = vm_call(window->realm, vm_value_cell(window->lock_hook), VM_VALUE_UNDEFINED, arguments, 2, &result);
	status = bind_callback_status(window, status, "a Web Lock callback");
	vm_pin_leave(window->realm->heap, mark);
	if (status != 0)
		return status;

	/* The callback's microtasks, before anything else runs. */
	status = bind_checkpoint(window);
	if (status != 0)
		return status;

	/* Succeeded: the news was heard. */
	return 0;
}

/* Lets go all a window holds and waits for, and its pair of ports, as it is detached. */
void
bind_locks_leave(
	struct bind_window *window)
{
	const struct bind_lock_calls *calls;
	void *context;

	/* A window that never asked holds nothing. */
	if (window->lock_stay == 0)
		return;
	if (locks_calls(window, &calls, &context) == 0)
		calls->leave(context, window);

	/* The end in transit; the end at home goes with the window's ports. */
	if (window->host.remote != NULL && window->host.remote->port_close != NULL)
		window->host.remote->port_close(window->host.remote_context, window->lock_move);
	window->lock_stay = 0;
	window->lock_move = 0;
}

/* Whether a lock is held or waited for by the host's own window or a live window of its list. */
int
bind_windows_holds_locks(
	struct bind_window *own,
	struct bind_window *windows)
{
	const struct bind_lock_calls *calls;
	struct bind_window *window;
	void *context;

	/* The host's own window. */
	if (own != NULL && own->lock_stay != 0 && !own->detached && locks_calls(own, &calls, &context) == 0 && calls->holds(context, own))
		return 1;

	/* The windows of its frames. */
	for (window = windows; window != NULL; window = window->list_next) {
		if (window->lock_stay == 0 || window->detached || locks_calls(window, &calls, &context) != 0)
			continue;
		if (calls->holds(context, window))
			return 1;
	}

	/* Reports that nothing is held. */
	return 0;
}

/* locksAvailable(): whether navigator.locks may be had. */
static int
locks_native_available(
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

	/* A host with a registry (an insecure context has no navigator.locks to ask with: window.c removes it). */
	window = bind_window_of(realm);
	*result = vm_value_boolean(window->host.remote != NULL && window->host.remote->locks != NULL);
	return 0;
}

/* locksSupport(object): the built-ins of the prelude the group uses. */
static int
locks_native_set_support(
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
		return vm_throw_type_error(realm, "locksSupport: the parameter is not an object.");
	window = bind_window_of(realm);
	window->lock_support = vm_value_as_cell(args[0]);
	return 0;
}

/* locksManager(): the window's manager, which the group makes once. */
static int
locks_native_manager(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Asks the script group. */
	status = bind_surface_lock_manager(realm, result);
	if (status != 0)
		return status;

	/* Succeeded: navigator.locks. */
	return 0;
}

/* support(): the built-ins the prelude gave. */
static int
locks_native_support(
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

	/* What locksSupport was given. */
	window = bind_window_of(realm);
	*result = VM_VALUE_UNDEFINED;
	if (window->lock_support != NULL)
		*result = vm_value_cell(window->lock_support);
	return 0;
}

/* hook(function): what hears the news of the window's requests. */
static int
locks_native_hook(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;

	UNUSED_PARAMETER(this_value);

	/* A function. */
	*result = VM_VALUE_UNDEFINED;
	if (!vm_value_is_object(js_argument(args, count, 0)))
		return vm_throw_type_error(realm, "hook: the parameter is not a function.");
	window = bind_window_of(realm);
	window->lock_hook = vm_value_as_cell(args[0]);
	return 0;
}

/* lockRequest(name, mode, flags): asks the registry for a lock. */
static int
locks_native_request(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct bind_lock_calls *calls;
	const struct bind_origin *origin;
	struct bind_lock_request request;
	struct bind_window *window;
	struct vm_string *string;
	struct wb_units name;
	void *context;
	uint64_t serial;
	double mode;
	double flags;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The name, the mode and the flags, which the group has checked. */
	status = bind_to_string(realm, js_argument(args, count, 0), &string);
	if (status != 0)
		return status;
	status = vm_to_number(realm, js_argument(args, count, 1), &mode);
	if (status != 0)
		return status;
	status = vm_to_number(realm, js_argument(args, count, 2), &flags);
	if (status != 0)
		return status;

	/* A window that is gone asks nothing; an opaque origin may hold no lock. */
	window = bind_window_of(realm);
	if (window->detached || locks_calls(window, &calls, &context) != 0) {
		*result = vm_value_int32(LOCKS_REFUSED_INACTIVE);
		return 0;
	}
	origin = bind_window_origin(window);
	if (origin->kind == BIND_ORIGIN_OPAQUE) {
		*result = vm_value_int32(LOCKS_REFUSED_SECURITY);
		return 0;
	}

	/* The window's pair of ports and client id, on its first request. */
	status = locks_open(window);
	if (status != 0) {
		*result = vm_value_int32(LOCKS_REFUSED_MEMORY);
		return 0;
	}

	/* The name's units. */
	wb_units_init(&name);
	status = vm_string_append_units(string, &name);
	if (status != 0) {
		wb_units_release(&name);
		return status;
	}

	/* The registry's answer: the request's number. */
	request.origin = origin;
	request.name = name.data;
	request.length = name.length;
	request.mode = mode == BIND_LOCK_SHARED ? BIND_LOCK_SHARED : BIND_LOCK_EXCLUSIVE;
	request.if_available = ((unsigned)flags & LOCKS_FLAG_IF_AVAILABLE) != 0;
	request.steal = ((unsigned)flags & LOCKS_FLAG_STEAL) != 0;
	request.end = window->lock_move;
	request.client = window->lock_client;
	serial = 0;
	status = calls->request(context, window, &request, &serial);
	wb_units_release(&name);
	if (status == ERANGE) {
		*result = vm_value_int32(LOCKS_REFUSED_QUOTA);
		return 0;
	}
	if (status != 0) {
		*result = vm_value_int32(LOCKS_REFUSED_MEMORY);
		return 0;
	}

	/* Succeeded: the number. */
	*result = vm_value_number((double)serial);
	return 0;
}

/* lockRelease(serial): lets a lock the window holds go. */
static int
locks_native_release(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct bind_lock_calls *calls;
	struct bind_window *window;
	void *context;
	uint64_t serial;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The number; a lock already gone is left alone. */
	*result = VM_VALUE_UNDEFINED;
	status = locks_serial(realm, args, count, &serial);
	if (status != 0)
		return status;
	window = bind_window_of(realm);
	if (window->lock_stay != 0 && locks_calls(window, &calls, &context) == 0)
		(void)calls->release(context, window, serial);
	return 0;
}

/* lockAbort(serial): takes a waiting request out; whether one was. */
static int
locks_native_abort(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct bind_lock_calls *calls;
	struct bind_window *window;
	void *context;
	uint64_t serial;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The number. */
	*result = vm_value_boolean(0);
	status = locks_serial(realm, args, count, &serial);
	if (status != 0)
		return status;
	window = bind_window_of(realm);
	if (window->lock_stay != 0 && locks_calls(window, &calls, &context) == 0)
		*result = vm_value_boolean(calls->abort(context, window, serial) == 0);
	return 0;
}

/* lockQuery(push): each lock and waiting request of the window's origin. */
static int
locks_native_query(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct bind_lock_calls *calls;
	const struct bind_origin *origin;
	struct bind_lock_info *list;
	struct bind_window *window;
	void *context;
	vm_value push;
	size_t entries;
	size_t index;
	size_t mark;
	int status;

	UNUSED_PARAMETER(this_value);

	/* A window that is gone, or of an opaque origin, is told nothing. */
	window = bind_window_of(realm);
	if (window->detached || locks_calls(window, &calls, &context) != 0) {
		*result = vm_value_int32(LOCKS_REFUSED_INACTIVE);
		return 0;
	}
	origin = bind_window_origin(window);
	if (origin->kind == BIND_ORIGIN_OPAQUE) {
		*result = vm_value_int32(LOCKS_REFUSED_SECURITY);
		return 0;
	}

	/* The registry's copy, then each entry of it for push. */
	list = NULL;
	entries = 0;
	status = calls->query(context, origin, &list, &entries);
	if (status != 0) {
		*result = vm_value_int32(LOCKS_REFUSED_MEMORY);
		return 0;
	}
	mark = vm_pin_enter(realm->heap);
	push = js_argument(args, count, 0);
	vm_pin_argument(realm->heap, &push);
	for (index = 0; status == 0 && index < entries; index++)
		status = locks_push(realm, push, &list[index]);
	bind_lock_list_free(list, entries);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: every entry was given. */
	*result = vm_value_int32(0);
	return vm_pin_return(realm->heap, mark, 0);
}

/* The registry the window's host reaches, or an error when it reaches none. */
static int
locks_calls(
	struct bind_window *window,
	const struct bind_lock_calls **calls,
	void **context)
{
	/* A host that provides one. */
	if (window->host.remote == NULL || window->host.remote->locks == NULL)
		return ENOENT;
	return window->host.remote->locks(window->host.remote_context, calls, context);
}

/* Makes the window's pair of ports and its client id, once. */
static int
locks_open(
	struct bind_window *window)
{
	static const char digits[] = "0123456789abcdef";
	unsigned char bytes[(BIND_LOCK_CLIENT_SIZE - 1) / 2];
	const struct bind_remote_calls *remote;
	uint64_t stay;
	uint64_t move;
	int64_t next;
	size_t index;
	int status;

	/* Made before. */
	if (window->lock_stay != 0)
		return 0;

	/* The client id. */
	status = wb_os_random(bytes, sizeof(bytes));
	if (status != 0)
		return status;
	for (index = 0; index < sizeof(bytes); index++) {
		window->lock_client[2U * index] = digits[bytes[index] >> 4];
		window->lock_client[2U * index + 1U] = digits[bytes[index] & 15U];
	}
	window->lock_client[2U * index] = '\0';

	/* A pair of ends, the first this window's home. */
	remote = window->host.remote;
	if (remote->port_open == NULL || remote->port_claim == NULL || remote->port_close == NULL)
		return ENOENT;
	status = remote->port_open(window->host.remote_context, 0, &stay, &move);
	if (status != 0)
		return status;
	next = 0;
	status = remote->port_claim(window->host.remote_context, window, stay, &next);
	if (status != 0) {
		remote->port_close(window->host.remote_context, stay);
		remote->port_close(window->host.remote_context, move);
		return status;
	}
	window->lock_stay = stay;
	window->lock_move = move;

	/* Succeeded: the news has a way to the window. */
	return 0;
}

/* Reads a request's number. */
static int
locks_serial(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	uint64_t *serial)
{
	double number;
	int status;

	/* A number the registry gave. */
	status = vm_to_number(realm, js_argument(args, count, 0), &number);
	if (status != 0)
		return status;
	*serial = 0;
	if (number >= 0.0 && number < 9007199254740992.0)
		*serial = (uint64_t)number;
	return 0;
}

/* Calls push(held, mode, name, clientId) with one entry of a query. */
static int
locks_push(
	struct vm_realm *realm,
	vm_value push,
	const struct bind_lock_info *info)
{
	struct vm_string *string;
	vm_value arguments[4];
	vm_value result;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &push);
	arguments[0] = vm_value_boolean(info->held);
	arguments[1] = vm_value_int32(info->mode);
	arguments[2] = VM_VALUE_UNDEFINED;
	arguments[3] = VM_VALUE_UNDEFINED;
	vm_pin_local(realm->heap, &arguments[2]);
	vm_pin_local(realm->heap, &arguments[3]);
	vm_pin_local(realm->heap, &result);
	result = VM_VALUE_UNDEFINED;

	/* The name and the client's id. */
	string = vm_string_from_units(realm->heap, info->name, info->length);
	if (string == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	arguments[2] = vm_value_cell(string);
	string = vm_string_from_latin1(realm->heap, (const unsigned char *)info->client, strlen(info->client));
	if (string == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	arguments[3] = vm_value_cell(string);

	/* The group's function. */
	status = vm_call(realm, push, VM_VALUE_UNDEFINED, arguments, 4, &result);
	return vm_pin_return(realm->heap, mark, status);
}

/* Appends a number to a tape. */
static int
locks_tape_number(
	struct bind_tape *tape,
	double number)
{
	struct bind_tape_item item;

	/* The item. */
	memset(&item, 0, sizeof(item));
	item.type = BIND_TAPE_NUMBER;
	item.number = number;
	if (wb_vector_push(&tape->items, &item) != 0)
		return ENOMEM;
	return 0;
}
