/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The message ports that cross agents.
 *
 * A MessageChannel of one heap is a pair of objects of the prelude
 * (prelude/messaging.js) that reach each other directly.  A port that is
 * transferred to a window of another agent becomes an end of a pair the
 * embedder keeps (bind_remote_calls's port_*): the messages sent over it
 * are written out of the sender's heap as tapes (bind/remote.c) and read
 * into the heap of the window the other end is at home in.
 *
 * The prelude's natives of this file:
 *
 * - portHooks(hooks): the prelude's functions kind(port) (0 not a port,
 *   1 a port, 2 a port that was transferred), carry(port) (the number of
 *   the end that carries it), adopt(end) (the port of this heap for an end
 *   that arrived) and receive(end, seq, data, ports, failed) (a message that
 *   arrived, with its number; failed when it could not be read or written).
 * - portOpen(reserve): the numbers of a new pair of ends, [stay, move]; reserve
 *   messages already wait in the queue of the port that stays.
 * - portClaim(end): makes this window the home of an end and gives the number
 *   of the message it receives first; 0 when the end is closed.
 * - portPost(end, value, transfer, source, what, failed): sends a message
 *   from an end; failed sends an empty tape, a message that cannot be read
 *   (the other arguments are not used).
 * - portCopy(value, transfer, source, what): a message as the port's own window
 *   would receive it, [value, ports]: what the list transfers leaves the
 *   sender, and the rest is copied; null for a message that is to go as it
 *   is (the copy cannot carry it, or it transfers only ports that this window
 *   cannot carry), undefined for one that goes nowhere, false for one that
 *   was written and cannot be read back.  what is the
 *   interface the errors name (MessagePort when there is none).
 * - portRequeue(end, seq, value, transfer, failed): sends a message again to
 *   an end under its number (an unwritable one as a gap that is filled);
 *   true when it went as written, false when it went as an empty tape.
 * - portMove(end, next): the end is carried; its next home receives the
 *   message numbered next first.
 * - portClose(end).
 */

#include "bind/internal.h"
#include "js/builtin.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

static int port_open(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int port_claim(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int port_post(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int port_copy(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int port_requeue(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int port_requeue_write(struct vm_realm *realm, struct bind_window *window, const vm_value *args, unsigned count, struct bind_tape *tape);
static int port_move(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int port_close(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int port_hooks(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int port_call(struct bind_window *window, const char *name, const vm_value *args, unsigned count, vm_value *result);
static int port_call_covered(struct vm_cover cover, struct bind_window *window, const char *name, const vm_value *args, unsigned count, vm_value *result);
/* The question put to the windows of a heap in turn: which one's prelude knows the object as its port. */
struct port_question {
	vm_value port;
	int carry;
	const struct bind_window *skip[2];
	vm_value *result;
};

static int port_find(struct bind_window *window, vm_value port, int carry, vm_value *result);
static int port_find_ask(struct bind_window *each, void *argument);
static int port_find_one(struct bind_window *each, struct port_question *question);
static int port_end(struct vm_realm *realm, const vm_value *args, unsigned count, unsigned index, uint64_t *id);

/* A native of the table below: its name, the arguments it takes and its function. */
struct port_native {
	const char *name;
	unsigned length;
	vm_native function;
};

/* The natives this file adds to the prelude's (constant, as long as the program). */
static const struct port_native port_natives[] = {
	{ "portHooks", 1, port_hooks },
	{ "portOpen", 1, port_open },
	{ "portClaim", 1, port_claim },
	{ "portPost", 6, port_post },
	{ "portCopy", 4, port_copy },
	{ "portRequeue", 5, port_requeue },
	{ "portMove", 2, port_move },
	{ "portClose", 1, port_close }
};

/* Adds the natives of the message ports to the prelude's. */
int
bind_port_natives(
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
	for (index = 0; status == 0 && index < sizeof(port_natives) / sizeof(port_natives[0]); index++) {
		status = js_builtin_function(realm, port_natives[index].name, port_natives[index].length, port_natives[index].function, NULL, &function);
		if (status == 0)
			status = js_builtin_value(realm, vm_object_of(natives_value), port_natives[index].name, vm_value_cell(function), JS_BUILTIN_METHOD);
	}

	/* Gives the slots back. */
	vm_pin_leave(realm->heap, mark);

	/* Reports why a native could not be added. */
	return status;
}

/* Closes the ends a tape's head carries (a message nobody reads). */
void
bind_port_drop(
	struct bind_window *window,
	const struct bind_tape *tape)
{
	uint64_t *ids;
	size_t count;
	size_t index;

	/* A window that reaches no other agent has none. */
	if (window->host.remote == NULL || window->host.remote->port_close == NULL)
		return;
	count = bind_tape_ports(tape, NULL, 0);
	if (count == 0)
		return;
	ids = malloc(count * sizeof(*ids));
	if (ids == NULL)
		return;
	(void)bind_tape_ports(tape, ids, count);

	/* Each end. */
	for (index = 0; index < count; index++)
		window->host.remote->port_close(window->host.remote_context, ids[index]);
	free(ids);
}

/* Closes the ends that are at home in a window that goes. */
void
bind_port_forget(
	struct bind_window *window)
{
	/* Only a window with the embedder's calls has ends there. */
	if (window->host.remote == NULL || window->host.remote->port_forget == NULL)
		return;
	window->host.remote->port_forget(window->host.remote_context, window);
}

/*
 * Delivers a message that came over a message port's end to the window the
 * end is at home in (a task of the window's thread): the tape is read into
 * the window's heap, and the prelude's hook gives the message, with its
 * number, to the port.  A message that cannot be read, and an empty tape (a
 * message that could not be written), are handed on the same way: the port
 * still needs its number, and the ports the message carries are closed.  When
 * the hook cannot be called at all, the end is closed so that its home waits
 * for nothing more.  Reports 0, or a fatal error.
 */
int
bind_port_deliver(
	struct bind_window *window,
	uint64_t id,
	int64_t seq,
	struct bind_tape *tape)
{
	return bind_port_deliver_covered(VM_COVER_NONE, window, id, seq, tape);
}

int
bind_port_deliver_covered(
	struct vm_cover cover,
	struct bind_window *window,
	uint64_t id,
	int64_t seq,
	struct bind_tape *tape)
{
	struct vm_realm *realm;
	struct vm_cell *roots[2];
	vm_value array;
	vm_value read;
	vm_value reader;
	vm_value kept_realm;
	vm_value arguments[6];
	vm_value ignored;
	unsigned registered;
	unsigned index;
	int failed;
	int note;
	size_t mark;
	size_t slot;
	int status;

	/* The news of the window's lock requests comes through a pair of its own. */
	if (window->lock_stay != 0U && id == window->lock_stay)
		return bind_lock_deliver(window, tape);

	/* A window gone takes nothing; neither does one that never read a message from another agent. */
	if (window->detached || window->port_hooks == NULL) {
		bind_port_drop(window, tape);
		return 0;
	}
	realm = window->realm;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	for (slot = 0; slot < 6U; slot++)
		arguments[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(window->realm->heap, arguments, 6U);
	vm_pin_local(window->realm->heap, &array);
	vm_pin_local(window->realm->heap, &ignored);
	vm_pin_local(window->realm->heap, &kept_realm);
	vm_pin_local(window->realm->heap, &read);
	vm_pin_local(window->realm->heap, &reader);
	if (realm->managed)
		vm_keep(&kept_realm, realm);

	/* An empty tape stands for a message that could not be written: it only takes its place.  A note is not read as a message. */
	arguments[0] = vm_value_number((double)id);
	arguments[1] = vm_value_number((double)seq);
	arguments[2] = VM_VALUE_UNDEFINED;
	arguments[3] = VM_VALUE_UNDEFINED;
	failed = tape->items.count == 0;
	note = bind_tape_note_of(tape);
	if (note == BIND_NOTE_FAILED)
		bind_console(window, BIND_CONSOLE_ERROR, "A worker could not be started, or ended for want of memory");
	registered = 0;
	roots[0] = NULL;
	roots[1] = NULL;
	status = 0;

	/* The message, read in the window's heap; the temporary roots are the tape's array and what the reader made of it. */
	if (!failed && note == 0) {
		status = bind_remote_ready(window);
		for (index = 0; status == 0 && index < 2U; index++) {
			status = vm_heap_add_root(realm->heap, &roots[index]);
			if (status == 0)
				registered++;
		}
		if (status == 0) {
			status = bind_remote_tape_take(realm, tape, &array);
			if (status == 0)
				roots[0] = vm_value_as_cell(array);
		}
		if (status == 0) {
			reader = vm_value_cell(window->remote_read);
			status = vm_function_call_covered(cover, realm, &reader, &vm_undefined_slot, &array, 1, &read);
		}
		if (status == 0)
			roots[1] = vm_value_as_cell(read);
		if (status == 0)
			status = vm_get(realm, read, vm_value_int32(0), &arguments[2]);
		if (status == 0)
			status = vm_get(realm, read, vm_value_int32(1), &arguments[3]);
		if (status == VM_TERMINATED) {
			/* The frame is ending: its ends are closed with it. */
			bind_port_drop(window, tape);
			goto done;
		}
		if (status != 0) {
			if (status == VM_THROWN)
				realm->exception = VM_VALUE_UNDEFINED;
			bind_console(window, BIND_CONSOLE_ERROR, "A message over a port from another agent could not be read");
			bind_port_drop(window, tape);
			arguments[2] = VM_VALUE_UNDEFINED;
			arguments[3] = VM_VALUE_UNDEFINED;
			failed = 1;
			status = 0;
		}
	}

	/* The prelude's hook gives the value and the ports to the port the end is (or only the number, when failed). */
	arguments[4] = failed ? VM_VALUE_TRUE : VM_VALUE_FALSE;
	arguments[5] = vm_value_number((double)note);
	status = port_call_covered(cover, window, "receive", arguments, 6, &ignored);
	if (status == VM_THROWN) {
		realm->exception = VM_VALUE_UNDEFINED;
		status = 0;
	}
	if (status != 0 && status != VM_TERMINATED) {
		/* The port could not take the number: the end is closed so that its home waits for nothing more. */
		if (window->host.remote != NULL && window->host.remote->port_close != NULL)
			window->host.remote->port_close(window->host.remote_context, id);
	}

done:
	/* The roots go on either outcome. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* Gives the slots back. */
	vm_pin_leave(window->realm->heap, mark);

	return status;
}

/* kind(port) for the remote prelude: 0 for what is no message port, 1 for a port, 2 for one that was transferred. */
int
bind_port_kind(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value argument;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Only an object can be a port; a window without the prelude's hooks has none. */
	*result = vm_value_int32(0);
	window = bind_window_of(realm);
	argument = js_argument(args, count, 0);
	if (!vm_value_is_object(argument) || window->port_hooks == NULL)
		return 0;

	/* The prelude's answer: the caller's window first, then the other windows of the heap (a failing one counts as no port). */
	status = port_find(window, argument, 0, result);
	if (status == ENOENT) {
		*result = vm_value_int32(0);
		return 0;
	}
	return status;
}

/* export(port) for the remote prelude: the number of the end that carries a transferred port. */
int
bind_port_export(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value argument;
	double number;
	uint64_t id;
	size_t mark;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &argument);

	/* The prelude of the window that made the port carries it (what no window knows is left to the caller's own, which refuses it). */
	*result = vm_value_int32(0);
	window = bind_window_of(realm);
	if (window->port_hooks == NULL) {
		status = bind_throw_dom(realm, "DataCloneError", "A MessagePort could not be cloned.");
		return vm_pin_return(realm->heap, mark, status);
	}
	argument = js_argument(args, count, 0);
	status = port_find(window, argument, 1, result);
	if (status == ENOENT)
		status = port_call(window, "carry", &argument, 1, result);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The end is the write's that runs in this window (the head of its tape is made of these). */
	if (!vm_value_is_number(*result)) {
		status = bind_throw_dom(realm, "DataCloneError", "A MessagePort could not be cloned.");
		return vm_pin_return(realm->heap, mark, status);
	}
	number = vm_value_as_number(*result);
	if (!(number >= 1.0 && number <= 9007199254740991.0)) {
		status = bind_throw_dom(realm, "DataCloneError", "A MessagePort could not be cloned.");
		return vm_pin_return(realm->heap, mark, status);
	}
	id = (uint64_t)number;
	if ((double)id != number) {
		status = bind_throw_dom(realm, "DataCloneError", "A MessagePort could not be cloned.");
		return vm_pin_return(realm->heap, mark, status);
	}
	status = wb_vector_push(&window->port_carried, &id);
	if (status != 0 && window->host.remote != NULL && window->host.remote->port_close != NULL)
		window->host.remote->port_close(window->host.remote_context, id);
	return vm_pin_return(realm->heap, mark, status);
}

/* adopt(end) for the remote prelude: the port of this heap an end that arrived is. */
int
bind_port_adopt(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int status;
	size_t mark;
	vm_value argument;

	UNUSED_PARAMETER(this_value);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &argument);

	/* The prelude's answer. */
	*result = VM_VALUE_NULL;
	window = bind_window_of(realm);
	if (window->port_hooks == NULL)
		return vm_pin_return(realm->heap, mark, 0);
	argument = js_argument(args, count, 0);
	status = port_call(window, "adopt", &argument, 1, result);

	/* Gives the answer back. */
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * Asks the windows of the caller's heap, one after another, whose prelude knows an object as its port: the
 * caller's window first, then the window the object was made in (also a sibling's, or one that is gone), then the
 * topmost window of the caller's heap and the frames below that.  The first that does answers.  With carry the
 * answer is that prelude's carry(port) (the number of the end), otherwise its kind (1 or 2).  Reports ENOENT when
 * no window knows the object (kind then gives 0 in *result), and otherwise the status of the answering call.
 */
static int
port_find(
	struct bind_window *window,
	vm_value port,
	int carry,
	vm_value *result)
{
	struct port_question question;
	struct bind_listeners *listeners;
	struct bind_window *top;
	struct bind_window *parent;
	unsigned depth;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_argument(window->realm->heap, &port);
	vm_pin_local(window->realm->heap, &question.port);

	question.port = port;
	question.carry = carry;
	question.skip[0] = window;
	question.skip[1] = NULL;
	question.result = result;

	/* The caller's window. */
	status = port_find_one(window, &question);
	if (status != ENOENT)
		return vm_pin_return(window->realm->heap, mark, status);

	/* The window the port was made in, which its set of listeners keeps. */
	status = bind_listeners_of(window, port, 0, &listeners);
	if (status == 0 && listeners != NULL && listeners->home != NULL && listeners->home != window->realm) {
		status = port_find_one(bind_window_of(listeners->home), &question);
		if (status != ENOENT)
			return vm_pin_return(window->realm->heap, mark, status);
	}

	/* The topmost window that shares the caller's heap, and then the frames below it. */
	top = window;
	for (depth = 0; depth < 64U; depth++) {
		parent = bind_window_frame_parent(top);
		if (parent == NULL || parent->realm->heap != window->realm->heap)
			break;
		top = parent;
	}
	if (top != window) {
		question.skip[1] = top;
		status = port_find_one(top, &question);
		if (status != ENOENT)
			return vm_pin_return(window->realm->heap, mark, status);
	}
	status = bind_frames_ask(top, port_find_ask, &question);

	/* Gives the answer back. */
	return vm_pin_return(window->realm->heap, mark, status);
}

/* Asks one frame's window (bind_frames_ask's question); the windows already asked are not asked again. */
static int
port_find_ask(
	struct bind_window *each,
	void *argument)
{
	struct port_question *question;

	question = argument;
	if (each == question->skip[0] || each == question->skip[1])
		return ENOENT;
	return port_find_one(each, question);
}

/* Asks one window's prelude: ENOENT when it does not know the object as its port. */
static int
port_find_one(
	struct bind_window *each,
	struct port_question *question)
{
	vm_value kind;
	vm_value carried;
	size_t mark;
	int status;

	if (each->port_hooks == NULL)
		return ENOENT;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(each->realm->heap);
	vm_pin_local(each->realm->heap, &kind);
	vm_pin_local(each->realm->heap, &carried);

	/* A failing hook counts as no port. */
	status = port_call(each, "kind", &question->port, 1, &kind);
	if (status == VM_THROWN) {
		each->realm->exception = VM_VALUE_UNDEFINED;
		return vm_pin_return(each->realm->heap, mark, ENOENT);
	}
	if (status != 0)
		return vm_pin_return(each->realm->heap, mark, status);
	if (!vm_value_is_int32(kind) || vm_value_as_int32(kind) == 0)
		return vm_pin_return(each->realm->heap, mark, ENOENT);
	if (question->carry) {
		status = port_call(each, "carry", &question->port, 1, &carried);

		/* The exception stays with the caller's realm, which reports it. */
		if (status == VM_THROWN && each->realm != question->skip[0]->realm) {
			question->skip[0]->realm->exception = each->realm->exception;
			each->realm->exception = VM_VALUE_UNDEFINED;
		}
		if (status == 0)
			*question->result = carried;
		return vm_pin_return(each->realm->heap, mark, status);
	}
	*question->result = kind;
	return vm_pin_return(each->realm->heap, mark, 0);
}

/* Calls one of the prelude's hooks of a window by its name. */
static int
port_call(
	struct bind_window *window,
	const char *name,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	return port_call_covered(VM_COVER_NONE, window, name, args, count, result);
}

static int
port_call_covered(
	struct vm_cover cover,
	struct bind_window *window,
	const char *name,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_realm *realm;
	vm_value function;
	vm_value hooks;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &function);
	vm_pin_local(window->realm->heap, &hooks);

	/* The hook, then its call with the hooks' object as this. */
	realm = window->realm;
	hooks = vm_value_cell(window->port_hooks);
	status = vm_get(realm, hooks, vm_value_cell(vm_atom_from_ascii(realm->heap, name)), &function);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	if (!vm_value_is_callable(function)) {
		status = vm_throw_type_error(realm, "A message port hook is missing.");
		return vm_pin_return(window->realm->heap, mark, status);
	}
	status = vm_function_call_covered(cover, realm, &function, &hooks, args, count, result);

	/* Gives the answer back. */
	return vm_pin_return(window->realm->heap, mark, status);
}

/*
 * canvasCarry(canvas): the port a transferred OffscreenCanvas's picture comes
 * back over, from the message prelude, or null.
 */
int
bind_port_canvas_carry(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value argument;
	size_t mark;
	int status;

	UNUSED_PARAMETER(this_value);

	/* A window without the prelude's hooks carries none. */
	*result = VM_VALUE_NULL;
	window = bind_window_of(realm);
	if (window->port_hooks == NULL)
		return 0;

	/* Keeps in a slot what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &argument);
	argument = js_argument(args, count, 0);

	/* Succeeded when the prelude answers. */
	status = port_call(window, "carryCanvas", &argument, 1, result);
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * canvasAdopt(canvas, port): an OffscreenCanvas that arrived with the port of
 * its picture sends it there.
 */
int
bind_port_canvas_adopt(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value arguments[2];
	size_t mark;
	int status;

	UNUSED_PARAMETER(this_value);

	/* A window without the prelude's hooks takes none. */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	if (window->port_hooks == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	arguments[0] = js_argument(args, count, 0);
	arguments[1] = js_argument(args, count, 1);
	vm_pin_local_values(realm->heap, arguments, 2U);

	/* Succeeded when the prelude takes it. */
	status = port_call(window, "adoptCanvas", arguments, 2, result);
	return vm_pin_return(realm->heap, mark, status);
}

/* Reads an argument as the number of an end. */
static int
port_end(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	unsigned index,
	uint64_t *id)
{
	double number;
	int status;

	/* The script's number (the prelude only passes what it was given). */
	status = vm_to_number(realm, js_argument(args, count, index), &number);
	if (status != 0)
		return status;
	if (!(number >= 1.0 && number <= 9007199254740991.0))
		return vm_throw_type_error(realm, "Not a message port.");
	*id = (uint64_t)number;
	return 0;
}

/* portHooks(hooks): the prelude's functions. */
static int
port_hooks(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;

	UNUSED_PARAMETER(this_value);

	/* An object with the functions. */
	*result = VM_VALUE_UNDEFINED;
	if (!vm_value_is_object(js_argument(args, count, 0)))
		return vm_throw_type_error(realm, "portHooks: a parameter is not an object.");
	window = bind_window_of(realm);
	window->port_hooks = vm_value_as_cell(args[0]);
	return 0;
}

/* portOpen(reserve): a new pair of ends, in transit: [stay, move]. */
static int
port_open(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value ends[2];
	uint64_t stay;
	uint64_t move;
	double reserve;
	int status;

	UNUSED_PARAMETER(this_value);

	/* A window that reaches no other agent has no pairs to open. */
	window = bind_window_of(realm);
	if (window->host.remote == NULL || window->host.remote->port_open == NULL)
		return vm_throw_type_error(realm, "A message port cannot be sent to another agent here.");
	status = vm_to_number(realm, js_argument(args, count, 0), &reserve);
	if (status != 0)
		return status;
	if (!(reserve >= 0.0 && reserve <= 4294967295.0))
		reserve = 0.0;
	status = window->host.remote->port_open(window->host.remote_context, (uint64_t)reserve, &stay, &move);
	if (status != 0)
		return status;

	/* The numbers. */
	ends[0] = vm_value_number((double)stay);
	ends[1] = vm_value_number((double)move);
	return js_builtin_array(realm, ends, 2, result);
}

/* portClaim(end): this window is the home of the end; the number of the message it receives first, 0 when the end is closed. */
static int
port_claim(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	uint64_t id;
	int64_t next;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The end, and the embedder's registry. */
	*result = vm_value_int32(0);
	window = bind_window_of(realm);
	if (window->host.remote == NULL || window->host.remote->port_claim == NULL)
		return 0;
	status = port_end(realm, args, count, 0, &id);
	if (status != 0)
		return status;

	/* A window that is gone is no home (nothing would close the end after it): the end is closed. */
	if (window->detached) {
		if (window->host.remote->port_close != NULL)
			window->host.remote->port_close(window->host.remote_context, id);
		return 0;
	}

	/* An end that is gone is closed. */
	next = 0;
	status = window->host.remote->port_claim(window->host.remote_context, window, id, &next);
	if (status == 0)
		*result = vm_value_number((double)next);
	else if (status != ENOENT)
		return status;
	return 0;
}

/* portPost(end, value, transfer, source, what, failed): sends a message from an end to its other end. */
static int
port_post(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_tape tape;
	struct vm_string *name;
	vm_value arguments[4];
	uint64_t id;
	size_t slot;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The end and the embedder's registry. */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	if (window->host.remote == NULL || window->host.remote->port_send == NULL || window->detached)
		return 0;
	status = port_end(realm, args, count, 0, &id);
	if (status != 0)
		return status;

	/* A message that cannot be read goes as an empty tape: it takes its number, and the end's home hears it as an error. */
	if (vm_to_boolean(js_argument(args, count, 5))) {
		bind_tape_init(&tape);
		return window->host.remote->port_send(window->host.remote_context, id, &tape);
	}
	status = bind_remote_ready(window);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	for (slot = 0; slot < 4U; slot++)
		arguments[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, arguments, 4U);

	/* The message written out of this heap (the ports it transfers leave their objects here), as the tape's array. */
	arguments[0] = js_argument(args, count, 1);
	arguments[1] = js_argument(args, count, 2);
	arguments[2] = js_argument(args, count, 3);
	arguments[3] = js_argument(args, count, 4);

	/* The interface the errors name: MessagePort, or the one that posts over a worker's hidden port. */
	if (!vm_value_is_string(arguments[3])) {
		name = vm_string_from_utf8(realm->heap, "MessagePort", 11);
		if (name == NULL)
			return ENOMEM;
		arguments[3] = vm_value_cell(name);
	}
	bind_tape_init(&tape);
	status = bind_remote_write(window->realm, window, arguments, 4, &tape);
	if (status != 0)
		return status;

	/* The tape is the registry's from then on. */
	return window->host.remote->port_send(window->host.remote_context, id, &tape);
}

/* portCopy(value, transfer, source, what): a message between two ports of this heap, copied as one that crosses agents is. */
static int
port_copy(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_tape tape;
	struct vm_cell *holder;
	vm_value arguments[5];
	vm_value items[2];
	size_t mark;
	int kept;
	int status;

	UNUSED_PARAMETER(this_value);

	/* A window that is gone sends nothing. */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	if (window->detached)
		return 0;
	status = bind_remote_ready(window);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	arguments[0] = js_argument(args, count, 0);
	arguments[1] = js_argument(args, count, 1);
	arguments[2] = js_argument(args, count, 2);
	arguments[3] = js_argument(args, count, 3);
	arguments[4] = VM_VALUE_TRUE;
	items[0] = VM_VALUE_UNDEFINED;
	items[1] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, arguments, 5U);
	vm_pin_local_values(realm->heap, items, 2U);

	/* Written with the transfer list and read back at once; a message that cannot be written throws and transfers nothing. */
	if (!vm_value_is_string(arguments[3])) {
		status = js_builtin_string(realm, "MessagePort", &arguments[3]);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}
	holder = NULL;
	status = vm_heap_add_root(realm->heap, &holder);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	bind_tape_init(&tape);
	kept = 0;
	status = bind_remote_write_or_keep(realm, window, arguments, 5U, &tape, &kept);
	if (status == 0 && kept)
		*result = VM_VALUE_NULL;
	if (status == 0 && !kept) {
		status = bind_remote_read(window, &tape, &holder, &items[0], &items[1]);
		bind_tape_release(&tape);
	}

	/* The pair of a message read back; false for one written that cannot be (the console has been told), while the window is here. */
	if (status == 0 && holder != NULL)
		status = js_builtin_array(realm, items, 2U, result);
	else if (status == 0 && !kept && !window->detached)
		*result = VM_VALUE_FALSE;
	vm_heap_remove_root(realm->heap, &holder);
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * portRequeue(end, seq, value, transfer, failed): sends a message again to an
 * end under the number it has.  A message that is failed, or that cannot be
 * written, goes as an empty tape: its number is still taken, so the end's
 * home does not wait for it.  Gives true when the message went as written,
 * false when it went as an empty tape.
 */
static int
port_requeue(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_tape tape;
	double seq;
	uint64_t id;
	int written;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The end, its number for the message and the embedder's registry. */
	*result = VM_VALUE_FALSE;
	window = bind_window_of(realm);
	if (window->host.remote == NULL || window->host.remote->port_requeue == NULL)
		return 0;
	status = port_end(realm, args, count, 0, &id);
	if (status != 0)
		return status;
	status = vm_to_number(realm, js_argument(args, count, 1), &seq);
	if (status != 0)
		return status;
	if (!(seq >= 1.0 && seq <= 9007199254740991.0))
		return vm_throw_type_error(realm, "Not a message number.");
	bind_tape_init(&tape);

	/* A message that is not failed is written out of this heap; one that cannot be written goes as an empty tape. */
	written = 0;
	status = 0;
	if (!vm_to_boolean(js_argument(args, count, 4)) && !window->detached) {
		status = port_requeue_write(realm, window, args, count, &tape);
		if (status == 0)
			written = 1;
		else {
			if (status == VM_THROWN)
				realm->exception = VM_VALUE_UNDEFINED;
			bind_port_drop(window, &tape);
			bind_tape_release(&tape);
			bind_tape_init(&tape);
		}
	}

	/* The number is taken either way. */
	(void)window->host.remote->port_requeue(window->host.remote_context, id, (int64_t)seq, &tape);
	if (status == VM_TERMINATED)
		return status;
	*result = written ? VM_VALUE_TRUE : VM_VALUE_FALSE;
	return 0;
}

/* Writes a message that is sent again out of the heap into a tape (portRequeue's value and transfer). */
static int
port_requeue_write(
	struct vm_realm *realm,
	struct bind_window *window,
	const vm_value *args,
	unsigned count,
	struct bind_tape *tape)
{
	struct vm_string *name;
	vm_value arguments[4];
	size_t mark;
	size_t slot;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	for (slot = 0; slot < 4U; slot++)
		arguments[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, arguments, 4U);

	status = bind_remote_ready(window);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	arguments[0] = js_argument(args, count, 2);
	arguments[1] = js_argument(args, count, 3);
	arguments[2] = VM_VALUE_UNDEFINED;
	name = vm_string_from_utf8(realm->heap, "MessagePort", 11);
	if (name == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	arguments[3] = vm_value_cell(name);
	status = bind_remote_write(window->realm, window, arguments, 4, tape);

	/* Gives the answer back. */
	return vm_pin_return(realm->heap, mark, status);
}

/* portMove(end, next): the end is carried in a message; its next home receives the message numbered next first. */
static int
port_move(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	uint64_t id;
	double next;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The end and the embedder's registry. */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	if (window->host.remote == NULL || window->host.remote->port_move == NULL)
		return 0;
	status = port_end(realm, args, count, 0, &id);
	if (status != 0)
		return status;
	status = vm_to_number(realm, js_argument(args, count, 1), &next);
	if (status != 0)
		return status;
	if (!(next >= 1.0 && next <= 9007199254740991.0))
		next = 1.0;
	status = window->host.remote->port_move(window->host.remote_context, id, (int64_t)next);
	if (status == ENOENT)
		status = 0;
	return status;
}

/* portClose(end): the end is closed. */
static int
port_close(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	uint64_t id;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The end and the embedder's registry. */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	if (window->host.remote == NULL || window->host.remote->port_close == NULL)
		return 0;
	status = port_end(realm, args, count, 0, &id);
	if (status != 0)
		return status;
	window->host.remote->port_close(window->host.remote_context, id);
	return 0;
}
