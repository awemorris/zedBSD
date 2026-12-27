/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The clipboard's side of the binding: the events of a copy, a cut and a
 * paste, and what a script may ask.
 *
 * A script never gets the clipboard's text by asking.  The host hands the
 * text of a paste the person made to bind_clipboard_fire, which gives it
 * to the prelude's hook only when somebody hears the paste event; the hook
 * puts it into a DataTransfer, which is held here through the dispatch and
 * emptied when it has ended, whatever the page did to the event or to its
 * interface.  The natives below write or carry out a copy, each
 * after the checks made here, where nothing of the page's is asked: the
 * person's activation, the focus, and the frame's place.  Nothing logs the
 * text or its length.
 */

#include "bind/internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/*
 * A write of the clipboard a script waits for: its number (0 while the host
 * has not given it, which it does before any answer), the function that
 * settles the promise (a root of the heap), whether the host is still
 * starting it, and the answer when it came during that (answered, and why it
 * failed in error, 0 when it did not).
 */
struct bind_clipboard_pending {
	struct bind_clipboard_pending *next;
	uint64_t id;
	struct vm_cell *settle;
	int starting;
	int answered;
	int error;
};

static int clipboard_place(struct bind_window *window, struct dom_node *target, vm_value *place);
static int clipboard_call(struct bind_window *window, int step, vm_value first, vm_value second, vm_value *returned);
static int clipboard_event(struct bind_window *window, vm_value target, const char *type, vm_value text, int *canceled, vm_value *left);
static int clipboard_take(vm_value value, struct wb_units *text, int *written);
static vm_value clipboard_message(struct vm_realm *realm, const char *text);
static void clipboard_pending_free(struct bind_window *window, struct bind_clipboard_pending *pending);
static int clipboard_begin(struct bind_window *window, struct vm_string *text, vm_value settle, int *over, int *failed);
static int clipboard_framed(struct bind_window *window);
static const char *clipboard_refusal(struct bind_window *window);
static int clipboard_set_hook(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int clipboard_write(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int clipboard_command(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int clipboard_selected(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* A native of the prelude's: its name, its length and its function. */
struct clipboard_native {
	const char *name;
	unsigned length;
	vm_native function;
};

/* The natives, constant for the life of the program. */
static const struct clipboard_native clipboard_natives[] = {
	{ "setClipboardHook", 1, clipboard_set_hook },
	{ "clipboardWrite", 2, clipboard_write },
	{ "clipboardCommand", 1, clipboard_command },
	{ "clipboardSelected", 1, clipboard_selected }
};

/* The names of the commands' events, and of the ones before them (NULL: none). */
static const char *const clipboard_events[] = { "copy", "cut", "paste" };
static const char *const clipboard_before[] = { "beforecopy", "beforecut", NULL };

/* The steps the prelude's hook is asked: the event's target, the event's data, the event, the data's end, the selection's text, select all, and whether there is a selection. */
#define CLIPBOARD_TARGET	0
#define CLIPBOARD_DATA		1
#define CLIPBOARD_EVENT		2
#define CLIPBOARD_END		3
#define CLIPBOARD_TEXT		4
#define CLIPBOARD_ALL		5
#define CLIPBOARD_SELECTED	6

/* The windows above a frame that are looked at, at most. */
#define CLIPBOARD_FRAME_DEPTH	64

/* Why a write is refused. */
static const char clipboard_denied[] = "Write permission denied.";

/* Adds the clipboard's natives to the object the prelude is given. */
int
bind_clipboard_natives(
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

	/* Each native, as a method. */
	for (index = 0; index < sizeof(clipboard_natives) / sizeof(clipboard_natives[0]); index++) {
		status = js_builtin_function(realm, clipboard_natives[index].name, clipboard_natives[index].length, clipboard_natives[index].function, NULL, &function);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		status = js_builtin_value(realm, vm_object_of(natives_value), clipboard_natives[index].name, vm_value_cell(function), JS_BUILTIN_METHOD);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* Succeeded: the prelude has them. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Fires the events of a clipboard's command for the person (bind.h). */
int
bind_clipboard_fire(
	struct bind_window *window,
	struct dom_node *target,
	int command,
	const struct wb_units *text,
	struct wb_units *written_text,
	int *written,
	int *handled)
{
	struct vm_string *string;
	vm_value place;
	vm_value given;
	vm_value left;
	vm_value selected;
	int skipped;
	int canceled;
	size_t mark;
	int status;

	/* A window without the prelude's hook leaves the command to the host. */
	*written = 0;
	*handled = 0;
	if (window == NULL || window->detached || window->clipboard_hook == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &left);
	vm_pin_local(window->realm->heap, &place);
	vm_pin_local(window->realm->heap, &selected);

	/* A select-all of the document has no event. */
	if (command == BIND_CLIPBOARD_SELECT_ALL) {
		*handled = 1;
		status = clipboard_call(window, CLIPBOARD_ALL, VM_VALUE_NULL, VM_VALUE_NULL, &left);
		return vm_pin_return(window->realm->heap, mark, status);
	}

	/* A paste into a control that nobody hears stays out of the page's heap. */
	if (command == BIND_CLIPBOARD_PASTE && target != NULL) {
		skipped = bind_event_skip(window, target, clipboard_events[command]);
		if (skipped)
			return vm_pin_return(window->realm->heap, mark, 0);
	}

	/* Where the events go: the control, or where the page's selection is. */
	selected = VM_VALUE_TRUE;
	status = clipboard_place(window, target, &place);
	if (status == 0 && target == NULL)
		status = clipboard_call(window, CLIPBOARD_SELECTED, VM_VALUE_NULL, VM_VALUE_NULL, &selected);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	if (!vm_value_is_object(place)) {
		*handled = 1;
		return vm_pin_return(window->realm->heap, mark, 0);
	}

	/* The event before a copy or a cut, whose cancel stops nothing (none before a cut without a selection). */
	if (clipboard_before[command] != NULL && (command != BIND_CLIPBOARD_CUT || selected == VM_VALUE_TRUE)) {
		status = clipboard_event(window, place, clipboard_before[command], VM_VALUE_NULL, &canceled, &left);
		if (status != 0)
			return vm_pin_return(window->realm->heap, mark, status);
	}

	/* The text a paste gives: a string, or null for none; a copy's event has a place to write to. */
	given = VM_VALUE_UNDEFINED;
	if (command == BIND_CLIPBOARD_PASTE) {
		given = VM_VALUE_NULL;
		if (text != NULL) {
			string = vm_string_from_units(window->realm->heap, text->data, text->length);
			if (string == NULL)
				return vm_pin_return(window->realm->heap, mark, ENOMEM);
			given = vm_value_cell(string);
		}
	}

	/* The event itself: canceled, what the page left there is what goes on the clipboard, and nothing else is done. */
	status = clipboard_event(window, place, clipboard_events[command], given, &canceled, &left);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	if (canceled) {
		*handled = 1;
		status = clipboard_take(left, written_text, written);
		return vm_pin_return(window->realm->heap, mark, status);
	}

	/* The page's selection: a copy reads it here, while a cut leaves the editing host to the page. */
	if (target != NULL)
		return vm_pin_return(window->realm->heap, mark, 0);
	if (command == BIND_CLIPBOARD_PASTE || command == BIND_CLIPBOARD_CUT)
		return vm_pin_return(window->realm->heap, mark, 0);
	*handled = 1;
	status = clipboard_call(window, CLIPBOARD_TEXT, VM_VALUE_NULL, VM_VALUE_NULL, &left);
	if (status == 0)
		status = clipboard_take(left, written_text, written);
	if (status == 0 && written_text->length == 0)
		*written = 0;
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* Succeeded: the page heard of the command. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* Tells whether anybody would hear a paste event (bind.h). */
int
bind_clipboard_wants_paste(
	struct bind_window *window,
	struct dom_node *target,
	int *wants)
{
	struct dom_node *node;
	vm_value place;
	size_t mark;
	int status;

	/* A window without the prelude's hook fires none. */
	*wants = 0;
	if (window == NULL || window->detached || window->clipboard_hook == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &place);

	/* Where it would go. */
	status = clipboard_place(window, target, &place);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	node = bind_node_of(place);
	if (node == NULL)
		return vm_pin_return(window->realm->heap, mark, 0);

	/* Succeeded: a listener on the way wants it. */
	*wants = bind_event_wanted(window, node, clipboard_events[BIND_CLIPBOARD_PASTE]);
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* The program's answer to a write (bind.h). */
int
bind_clipboard_written(
	struct bind_window *window,
	uint64_t id,
	int error)
{
	struct bind_clipboard_pending *pending;
	vm_value settle;
	vm_value argument;
	vm_value returned;
	size_t mark;
	int status;

	/* The write of that number: it may be one still being started, or an older one answered from inside a later one's start. */
	pending = window->clipboard_writes;
	while (pending != NULL && pending->id != id)
		pending = pending->next;
	if (pending == NULL || window->detached)
		return 0;

	/* clipboardWrite tells the script of one that is over as it returns. */
	if (pending->starting) {
		pending->answered = 1;
		pending->error = error;
		return 0;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &argument);
	vm_pin_local(window->realm->heap, &returned);

	/* The promise settles: with nothing, or with why it failed. */
	argument = VM_VALUE_NULL;
	if (error != 0) {
		argument = clipboard_message(window->realm, clipboard_denied);
		if (argument == VM_VALUE_NULL)
			return vm_pin_return(window->realm->heap, mark, ENOMEM);
	}
	settle = vm_value_cell(pending->settle);
	clipboard_pending_free(window, pending);
	status = vm_call(window->realm, settle, VM_VALUE_UNDEFINED, &argument, 1U, &returned);
	status = bind_callback_status(window, status, "the clipboard");
	if (status == 0)
		status = bind_checkpoint(window);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* Succeeded: the script knows. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* Lets go of a window's writes, as it goes. */
void
bind_clipboard_end(
	struct bind_window *window)
{
	struct bind_clipboard_pending *pending;
	uint64_t id;

	/* Each write, of which the host is told that nobody waits for it. */
	while (window->clipboard_writes != NULL) {
		pending = window->clipboard_writes;
		id = pending->id;
		clipboard_pending_free(window, pending);
		if (id != 0 && window->host.clipboard != NULL)
			window->host.clipboard->forget(window->host.context, id);
	}
}

/* Finds what a clipboard's event is fired at: the control, or the element the page's selection is in (or that has the focus). */
static int
clipboard_place(
	struct bind_window *window,
	struct dom_node *target,
	vm_value *place)
{
	int status;

	/* The control, or what the prelude finds. */
	if (target != NULL) {
		status = bind_wrap(window, target, place);
	} else {
		status = clipboard_call(window, CLIPBOARD_TARGET, VM_VALUE_NULL, VM_VALUE_NULL, place);
	}
	if (status != 0)
		return status;

	/* Succeeded: *place is an object, or there is nowhere to fire at. */
	return 0;
}

/*
 * Fires one event of the clipboard, then takes its data away; what a copy's
 * listener left there is in left (null: nothing).  The data is made, held
 * and emptied here, apart from the event, which the page's scripts can
 * reach.
 */
static int
clipboard_event(
	struct bind_window *window,
	vm_value target,
	const char *type,
	vm_value text,
	int *canceled,
	vm_value *left)
{
	struct vm_string *name;
	vm_value data;
	vm_value event;
	int status;
	size_t mark;
	int ended;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &data);
	vm_pin_local(window->realm->heap, &event);
	vm_pin_argument(window->realm->heap, &target);
	vm_pin_argument(window->realm->heap, &text);

	/* The data: the text, or a place for one. */
	*canceled = 0;
	*left = VM_VALUE_NULL;
	name = vm_string_from_utf8(window->realm->heap, type, strlen(type));
	if (name == NULL)
		return vm_pin_return(window->realm->heap, mark, ENOMEM);
	status = clipboard_call(window, CLIPBOARD_DATA, text, VM_VALUE_NULL, &data);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	if (!vm_value_is_object(data))
		return vm_pin_return(window->realm->heap, mark, 0);

	/* The event and its dispatch. */
	status = clipboard_call(window, CLIPBOARD_EVENT, vm_value_cell(name), data, &event);
	if (status == 0 && vm_value_is_object(event)) {
		status = bind_prelude_fire(window->realm, target, event, type, canceled);
		status = bind_callback_status(window, status, "a clipboard listener");
	}

	/* Its end, whatever became of it. */
	ended = clipboard_call(window, CLIPBOARD_END, data, VM_VALUE_NULL, left);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	if (ended != 0)
		return vm_pin_return(window->realm->heap, mark, ended);

	/* Succeeded: the page heard of it, and the data is gone. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* Asks the prelude's hook a step; one that threw is reported, and gives undefined. */
static int
clipboard_call(
	struct bind_window *window,
	int step,
	vm_value first,
	vm_value second,
	vm_value *returned)
{
	vm_value arguments[3];
	size_t mark;
	size_t slot;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	for (slot = 0; slot < 3U; slot++)
		arguments[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(window->realm->heap, arguments, 3U);

	/* The call. */
	arguments[0] = vm_value_int32(step);
	arguments[1] = first;
	arguments[2] = second;
	status = vm_call(window->realm, vm_value_cell(window->clipboard_hook), VM_VALUE_UNDEFINED, arguments, 3U, returned);
	if (status != 0)
		*returned = VM_VALUE_UNDEFINED;
	status = bind_callback_status(window, status, "the clipboard");

	/* Gives the slots back. */
	vm_pin_leave(window->realm->heap, mark);

	/* Gives the answer back. */
	return status;
}

/* Takes a text out of a string's value (another value is no text). */
static int
clipboard_take(
	vm_value value,
	struct wb_units *text,
	int *written)
{
	int status;

	/* No text. */
	if (!vm_value_is_string(value))
		return 0;

	/* Its units. */
	status = vm_string_append_units((struct vm_string *)vm_value_as_cell(value), text);
	if (status != 0)
		return status;
	*written = 1;
	return 0;
}

/* setClipboardHook(function): the prelude's function that fires the clipboard's events. */
static int
clipboard_set_hook(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value hook;
	int callable;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* Only a function can be called later. */
	hook = js_argument(args, count, 0);
	callable = vm_value_is_callable(hook);
	if (!callable)
		return vm_throw_type_error(realm, "setClipboardHook: parameter 1 is not a function.");
	window = bind_window_of(realm);
	window->clipboard_hook = vm_value_as_cell(hook);

	/* Succeeded: the hook is kept. */
	return 0;
}

/* Takes a write off its window's list and lets it go. */
static void
clipboard_pending_free(
	struct bind_window *window,
	struct bind_clipboard_pending *pending)
{
	struct bind_clipboard_pending **link;

	/* Its place in the list. */
	link = &window->clipboard_writes;
	while (*link != NULL && *link != pending)
		link = &(*link)->next;
	if (*link == pending)
		*link = pending->next;

	/* Its function is no root any more. */
	vm_heap_remove_root(window->realm->heap, &pending->settle);
	free(pending);
}

/* A message for the prelude, as a string (null: there is no memory for it). */
static vm_value
clipboard_message(
	struct vm_realm *realm,
	const char *text)
{
	struct vm_string *message;

	message = vm_string_from_utf8(realm->heap, text, strlen(text));
	if (message == NULL)
		return VM_VALUE_NULL;
	return vm_value_cell(message);
}

/*
 * Tells whether a window is a frame of another origin than its page's, or
 * within one: of another agent, sandboxed out of its origin, or kept in this
 * agent with an origin of its own.
 */
static int
clipboard_framed(
	struct bind_window *window)
{
	struct bind_window *current;
	struct bind_window *parent;
	int same;
	int depth;

	/* Every window above it in this agent has its origin. */
	current = window;
	for (depth = 0; depth < CLIPBOARD_FRAME_DEPTH; depth++) {
		parent = bind_window_frame_parent(current);
		if (parent == NULL)
			break;
		same = bind_origin_same(&window->origin, &parent->origin);
		if (!same)
			return 1;
		current = parent;
	}

	/* The outermost window of another agent's frame is under a page of another origin. */
	if (current->remote_framed)
		return 1;

	/* A frame whose parents are not all reached is taken for one of another origin. */
	if (current->parent_global != NULL && !vm_same_object_at(current->parent_global, current->realm->global))
		return 1;
	return 0;
}

/* Tells why a window's script may not write the clipboard now (NULL: it may). */
static const char *
clipboard_refusal(
	struct bind_window *window)
{
	int focused;
	int framed;
	int active;

	/* A window that is gone, or a program without a clipboard. */
	if (window->detached || window->host.clipboard == NULL)
		return clipboard_denied;

	/* The focus. */
	focused = window->host.clipboard->focused(window->host.context, window);
	if (!focused)
		return "Document is not focused.";

	/* The frame: one in a page of another agent was not given the permission. */
	framed = clipboard_framed(window);
	if (framed)
		return "The Clipboard API has been blocked because of a permissions policy applied to the current document.";

	/* The person's activation. */
	active = bind_window_activation_take(window, 0);
	if (!active)
		return clipboard_denied;

	/* It may. */
	return NULL;
}

/*
 * Starts a write of a script's text: *over is 1 when it is answered already,
 * with *failed; settle is called with the answer otherwise.
 */
static int
clipboard_begin(
	struct bind_window *window,
	struct vm_string *text,
	vm_value settle,
	int *over,
	int *failed)
{
	struct bind_clipboard_pending *pending;
	struct wb_units units;
	int error;

	/* The write, on the window's list before the host may answer it. */
	*over = 1;
	*failed = 1;
	pending = calloc(1, sizeof(*pending));
	if (pending == NULL)
		return ENOMEM;
	pending->settle = vm_value_as_cell(settle);
	pending->starting = 1;
	error = vm_heap_add_root(window->realm->heap, &pending->settle);
	if (error != 0) {
		free(pending);
		return error;
	}
	pending->next = window->clipboard_writes;
	window->clipboard_writes = pending;

	/* The host's clipboard, which puts the write's number in its place before it may answer. */
	wb_units_init(&units);
	error = vm_string_append_units(text, &units);
	if (error == 0)
		error = window->host.clipboard->write(window->host.context, window, units.data, units.length, &pending->id);
	wb_units_release(&units);

	/* It did not begin, or it is over. */
	if (error != 0 || pending->answered) {
		if (error == 0 && pending->error == 0)
			*failed = 0;
		clipboard_pending_free(window, pending);
		return 0;
	}

	/* Succeeded: the answer comes later. */
	pending->starting = 0;
	*over = 0;
	*failed = 0;
	return 0;
}

/* clipboardWrite(text, settle): puts a text a script gives on the clipboard; true when it is there, why it may not be, or null when settle is called with null or why, later. */
static int
clipboard_write(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_string *text;
	const char *refusal;
	vm_value settle;
	int callable;
	int over;
	int failed;
	int error;

	UNUSED_PARAMETER(this_value);
	window = bind_window_of(realm);
	*result = VM_VALUE_NULL;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &settle);

	/* The text and the function. */
	settle = js_argument(args, count, 1);
	callable = vm_value_is_callable(settle);
	if (!vm_value_is_string(js_argument(args, count, 0)) || !callable)
		return vm_throw_type_error(realm, "clipboardWrite: the parameters are not a string and a function.");
	text = (struct vm_string *)vm_value_as_cell(js_argument(args, count, 0));

	/* Whether it may, then the write; a text that is too long is not even copied. */
	over = 1;
	refusal = clipboard_refusal(window);
	if (refusal == NULL && text->length > BIND_CLIPBOARD_LIMIT)
		refusal = clipboard_denied;
	if (refusal == NULL) {
		error = clipboard_begin(window, text, settle, &over, &failed);
		if (error != 0)
			return error;
		if (failed)
			refusal = clipboard_denied;
	}

	/* Why not. */
	if (refusal != NULL) {
		*result = clipboard_message(realm, refusal);
		if (*result == VM_VALUE_NULL)
			return ENOMEM;
		return 0;
	}

	/* Succeeded: it is done, or the answer comes later. */
	if (over)
		*result = VM_VALUE_TRUE;
	return 0;
}

/* clipboardCommand(command, value): carries out a copy, cut, select-all, or editing command a script asks for; whether it did. */
static int
clipboard_command(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct wb_units value;
	const struct wb_units *given;
	vm_value argument;
	vm_value text_argument;
	int command;
	int focused;
	int framed;
	int active;
	int done;
	int status;

	UNUSED_PARAMETER(this_value);
	window = bind_window_of(realm);
	*result = VM_VALUE_FALSE;
	argument = js_argument(args, count, 0);
	if (!vm_value_is_int32(argument) || window->detached || window->host.clipboard == NULL)
		return 0;
	command = (int)vm_value_as_int32(argument);

	/* Rejects unsupported commands, including paste. */
	if (command != BIND_CLIPBOARD_COPY &&
	    command != BIND_CLIPBOARD_CUT &&
	    command != BIND_CLIPBOARD_SELECT_ALL &&
	    command != BIND_CLIPBOARD_DELETE &&
	    command != BIND_CLIPBOARD_FORWARD_DELETE &&
	    command != BIND_CLIPBOARD_INSERT_TEXT &&
	    command != BIND_CLIPBOARD_INSERT_HTML)
		return 0;

	/* Copy and cut require document focus, same-origin frame access, and transient user activation. */
	if (command == BIND_CLIPBOARD_COPY || command == BIND_CLIPBOARD_CUT) {
		focused = window->host.clipboard->focused(window->host.context, window);
		if (!focused)
			return 0;
		framed = clipboard_framed(window);
		if (framed)
			return 0;
		active = bind_window_activation_take(window, 0);
		if (!active)
			return 0;
	}

	/* Extracts the string value for commands that accept one. */
	wb_units_init(&value);
	given = NULL;
	if (command == BIND_CLIPBOARD_INSERT_TEXT || command == BIND_CLIPBOARD_INSERT_HTML) {
		text_argument = js_argument(args, count, 1);
		if (vm_value_is_string(text_argument)) {
			status = vm_string_append_units((struct vm_string *)vm_value_as_cell(text_argument), &value);
			if (status != 0) {
				wb_units_release(&value);
				return status;
			}
		}
		given = &value;
	}

	/* The command, as the host carries it out in the document. */
	status = window->host.clipboard->command(window->host.context, window, command, given, &done);
	wb_units_release(&value);
	if (status != 0)
		return status;

	/* Succeeded: whether the command ran. */
	*result = vm_value_boolean(done);
	return 0;
}

/* clipboardSelected(command): whether a command is enabled for the current focus or selection; null when denied. */
static int
clipboard_selected(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value argument;
	int command;
	int focused;
	int framed;
	int active;
	int selected;

	UNUSED_PARAMETER(this_value);
	window = bind_window_of(realm);
	*result = VM_VALUE_NULL;
	argument = js_argument(args, count, 0);
	if (!vm_value_is_int32(argument) || window->detached || window->host.clipboard == NULL)
		return 0;
	command = (int)vm_value_as_int32(argument);

	/* Copy and cut require focus, same-origin frame access, and transient user activation. */
	if (command == BIND_CLIPBOARD_COPY || command == BIND_CLIPBOARD_CUT) {
		focused = window->host.clipboard->focused(window->host.context, window);
		if (!focused)
			return 0;
		framed = clipboard_framed(window);
		if (framed)
			return 0;
		active = bind_window_activation_take(window, 0);
		if (!active)
			return 0;
	} else if (command != BIND_CLIPBOARD_DELETE &&
		   command != BIND_CLIPBOARD_FORWARD_DELETE &&
		   command != BIND_CLIPBOARD_INSERT_TEXT &&
		   command != BIND_CLIPBOARD_INSERT_HTML) {
		return 0;
	}

	/* Queries the host for whether the command is enabled. */
	selected = window->host.clipboard->selected(window->host.context, window, command);
	*result = vm_value_boolean(selected);

	/* Succeeded: reports whether the command is enabled. */
	return 0;
}
