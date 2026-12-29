/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The clipboard's side of the binding: the events of a copy, a cut and a
 * paste, and what a script may ask.  A drag in a page keeps its data and
 * fires its events through the same hook (bind_drag_begin, bind_drag_fire
 * and bind_drag_forms), and so are the Files of the files a person chose
 * made (bind_input_files_choose) and of the files dropped (bind_drag_add_file).
 *
 * A script gets the clipboard's contents by asking only through the host,
 * which asks the person first (the natives clipboardRead and
 * clipboardReadState), after the focus and the permissions policy are checked
 * here.  The host also hands
 * the forms of a paste the person made to bind_clipboard_fire, which gives
 * them to the prelude's hook only when somebody hears the paste event; the
 * hook puts them into a DataTransfer, which is held here through the
 * dispatch and emptied when it has ended, whatever the page did to the
 * event or to its interface.  The natives below read, write or carry out a copy,
 * each after the checks made here, where nothing of the page's is asked:
 * the person's activation, the focus, and the frame's place.  Nothing logs
 * what is copied or pasted, nor how long it is.
 */

#include "bind/internal.h"
#include "js/builtin.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/*
 * A write or a read of the clipboard a script waits for: its number (0 while
 * the host has not given it, which it does before any answer), the function
 * that settles the promise (globally pinned), whether it is a read,
 * whether the host is still starting it, and whether the answer came during
 * that (answered; why a write failed in error, 0 when it did not; a read is
 * settled at once).
 */
struct bind_clipboard_pending {
	struct bind_clipboard_pending *next;
	uint64_t id;
	vm_value settle;
	int reading;
	int starting;
	int answered;
	int error;
};

static int clipboard_place(struct bind_window *window, struct dom_node *target, vm_value *place);
static int clipboard_call(struct bind_window *window, int step, vm_value first, vm_value second, vm_value third, vm_value *returned);
static int clipboard_event(struct bind_window *window, vm_value target, const char *type, int writable, const struct bind_clipboard_data *given, int *canceled, struct bind_clipboard_data *left);
static int clipboard_give(struct bind_window *window, const vm_value *data, const struct bind_clipboard_data *given);
static int clipboard_give_item(struct bind_window *window, const vm_value *data, int number, const struct browser_clipboard_item *item);
static int clipboard_item_values(struct bind_window *window, int number, const struct browser_clipboard_item *item, vm_value *type, vm_value *form);
static int clipboard_read_arguments(struct bind_window *window, int error, const struct bind_clipboard_data *data, vm_value *arguments, unsigned *count);
static const char *clipboard_read_refusal(struct bind_window *window);
static int clipboard_read_begin(struct bind_window *window, int all, vm_value settle, int *failed);
static int clipboard_read(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int clipboard_read_state(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int clipboard_form(struct bind_clipboard_data *data, vm_value type, vm_value value);
static int clipboard_file_collect(struct bind_window *window, vm_value *chosen, const struct bind_file *file);
static int clipboard_type_number(const char *type);
static vm_value clipboard_message(struct vm_realm *realm, const char *text);
static void clipboard_pending_free(struct bind_window *window, struct bind_clipboard_pending *pending);
static int clipboard_begin(struct bind_window *window, const struct bind_clipboard_data *data, vm_value settle, int *over, int *failed);
static int clipboard_framed(struct bind_window *window);
static const char *clipboard_refusal(struct bind_window *window);
static int clipboard_set_hook(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int clipboard_write(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int clipboard_refuse(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int clipboard_leave(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int clipboard_command(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int clipboard_selected(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int clipboard_latin1(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int clipboard_bytes(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* A native of the prelude's: its name, its length and its function. */
struct clipboard_native {
	const char *name;
	unsigned length;
	vm_native function;
};

/* The natives, constant for the life of the program. */
static const struct clipboard_native clipboard_natives[] = {
	{ "setClipboardHook", 1, clipboard_set_hook },
	{ "clipboardWrite", 4, clipboard_write },
	{ "clipboardRefusal", 0, clipboard_refuse },
	{ "clipboardLeave", 2, clipboard_leave },
	{ "clipboardCommand", 1, clipboard_command },
	{ "clipboardSelected", 1, clipboard_selected },
	{ "clipboardRead", 2, clipboard_read },
	{ "clipboardReadState", 0, clipboard_read_state },
	{ "clipboardLatin1", 1, clipboard_latin1 },
	{ "clipboardBytes", 1, clipboard_bytes }
};

/* The MIME types of the clipboard's numbers (bind.h), constant for the life of the program. */
const char *const bind_clipboard_types[BIND_CLIPBOARD_TYPES] = {
	"text/html",
	"image/png",
	"image/svg+xml",
	"application/x-keiland-web-data",
	"text/plain"
};

/* The names of the commands' events, and of the ones before them (NULL: none). */
static const char *const clipboard_events[] = { "copy", "cut", "paste" };
static const char *const clipboard_before[] = { "beforecopy", "beforecut", NULL };

/*
 * The steps the prelude's hook is asked: the event's target, the event's data, the event, the data's end, the selection's forms, select all,
 * whether there is a selection, and a form of a paste for the data; a drag's new data, one of its events, the end of that event, and the
 * forms of its data; a chosen file's name and bytes, its type and time, its path in the folder chosen, and the chosen files put into
 * their input.
 */
#define CLIPBOARD_TARGET	0
#define CLIPBOARD_DATA		1
#define CLIPBOARD_EVENT		2
#define CLIPBOARD_END		3
#define CLIPBOARD_TEXT		4
#define CLIPBOARD_ALL		5
#define CLIPBOARD_SELECTED	6
#define CLIPBOARD_ADD		7
#define CLIPBOARD_DRAG_NEW	8
#define CLIPBOARD_DRAG_EVENT	9
#define CLIPBOARD_DRAG_END	10
#define CLIPBOARD_DRAG_FORMS	11
#define CLIPBOARD_FILE_ADD	12
#define CLIPBOARD_FILE_ABOUT	13
#define CLIPBOARD_FILES_SET	14
#define CLIPBOARD_FILE_PATH	15
#define CLIPBOARD_DRAG_FILES	16

/* The bit of a drag event's number for one that goes to what the pointer is over (the mode and the effect are below it). */
#define CLIPBOARD_DRAG_OVER	256

/* The most arguments a read's answer is told with: why it failed (or null), then a type and its form for each type. */
#define CLIPBOARD_READ_ARGUMENTS	(1 + 2 * BIND_CLIPBOARD_TYPES)

/* The windows above a frame that are looked at, at most. */
#define CLIPBOARD_FRAME_DEPTH	64

/* Why a write is refused, and why a read is. */
static const char clipboard_denied[] = "Write permission denied.";
static const char clipboard_read_denied[] = "Read permission denied.";

/* Why a read or a write is refused to a frame the permissions policy does not give it. */
static const char clipboard_blocked[] = "The Clipboard API has been blocked because of a permissions policy applied to the current document.";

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
	const struct bind_clipboard_data *data,
	struct bind_clipboard_data *left,
	int *handled)
{
	struct bind_clipboard_data heard;
	const struct bind_clipboard_data *given;
	vm_value place;
	vm_value returned;
	vm_value selected;
	int writable;
	int skipped;
	int canceled;
	int object;
	size_t mark;
	int status;

	/* A window without the prelude's hook leaves the command to the host. */
	bind_clipboard_data_init(left);
	*handled = 0;
	if (window == NULL || window->detached || window->clipboard_hook == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &returned);
	vm_pin_local(window->realm->heap, &place);
	vm_pin_local(window->realm->heap, &selected);

	/* A select-all of the document has no event. */
	if (command == BIND_CLIPBOARD_SELECT_ALL) {
		*handled = 1;
		status = clipboard_call(window, CLIPBOARD_ALL, VM_VALUE_NULL, VM_VALUE_NULL, VM_VALUE_NULL, &returned);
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
		status = clipboard_call(window, CLIPBOARD_SELECTED, VM_VALUE_NULL, VM_VALUE_NULL, VM_VALUE_NULL, &selected);

	/* Where they go could not be found. */
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* Nowhere to fire at: the command is done with. */
	object = vm_value_is_object(place);
	if (!object) {
		*handled = 1;
		return vm_pin_return(window->realm->heap, mark, 0);
	}

	/* The event before a copy or a cut, whose cancel stops nothing (none before a cut without a selection). */
	if (clipboard_before[command] != NULL && (command != BIND_CLIPBOARD_CUT || selected == VM_VALUE_TRUE)) {
		status = clipboard_event(window, place, clipboard_before[command], 0, NULL, &canceled, &heard);
		bind_clipboard_data_release(&heard);

		/* A failure of the listeners' run ends the command. */
		if (status != 0)
			return vm_pin_return(window->realm->heap, mark, status);
	}

	/* A paste's event has the forms pasted to read; a copy's has a place to write to. */
	writable = 1;
	given = NULL;
	if (command == BIND_CLIPBOARD_PASTE) {
		writable = 0;
		given = data;
	}

	/* The event itself: canceled, what the page left there is what goes on the clipboard, and nothing else is done. */
	status = clipboard_event(window, place, clipboard_events[command], writable, given, &canceled, &heard);
	if (status != 0) {
		bind_clipboard_data_release(&heard);
		return vm_pin_return(window->realm->heap, mark, status);
	}

	/* What a canceling listener left goes to the caller; what another left is dropped. */
	if (canceled) {
		*handled = 1;
		*left = heard;
		return vm_pin_return(window->realm->heap, mark, 0);
	}

	/* A listener that did not cancel leaves nothing. */
	bind_clipboard_data_release(&heard);

	/* The page's selection: a copy reads it here, while a cut leaves the editing host to the page. */
	if (target != NULL)
		return vm_pin_return(window->realm->heap, mark, 0);
	if (command == BIND_CLIPBOARD_PASTE || command == BIND_CLIPBOARD_CUT)
		return vm_pin_return(window->realm->heap, mark, 0);
	*handled = 1;
	status = bind_clipboard_selection(window, left);

	/* A failure of the reading. */
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* Succeeded: the page heard of the command. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* Takes the forms of the page's selection (bind.h). */
int
bind_clipboard_selection(
	struct bind_window *window,
	struct bind_clipboard_data *left)
{
	struct bind_clipboard_data *outer;
	vm_value returned;
	size_t mark;
	int status;

	/* A window without the prelude's hook has no selection to give. */
	bind_clipboard_data_init(left);
	if (window == NULL || window->detached || window->clipboard_hook == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &returned);

	/* The hook leaves the forms through clipboardLeave, as at the end of a copy's event. */
	outer = window->clipboard_left;
	window->clipboard_left = left;
	status = clipboard_call(window, CLIPBOARD_TEXT, VM_VALUE_NULL, VM_VALUE_NULL, VM_VALUE_NULL, &returned);
	window->clipboard_left = outer;
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* Succeeded: the forms of the selection, or none. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/*
 * Puts the files the person chose into a file input, in place of those it
 * had; *changed is 0 when they are the ones it had already.
 *
 * The hook collects each file's name and bytes, then its type and time, into
 * an array of its own, and makes the Files of the input's window from it.
 */
int
bind_input_files_choose(
	struct bind_window *window,
	struct dom_element *element,
	const struct bind_file *files,
	size_t count,
	int *changed)
{
	struct vm_heap *heap;
	vm_value chosen;
	vm_value input;
	vm_value returned;
	size_t mark;
	size_t index;
	int status;

	/* A window without the prelude's hook takes no files. */
	*changed = 0;
	if (window == NULL || window->detached || window->clipboard_hook == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	heap = window->realm->heap;
	mark = vm_pin_enter(heap);
	chosen = VM_VALUE_UNDEFINED;
	input = VM_VALUE_UNDEFINED;
	returned = VM_VALUE_UNDEFINED;
	vm_pin_local(heap, &chosen);
	vm_pin_local(heap, &input);
	vm_pin_local(heap, &returned);

	/* Hands each file to the hook. */
	for (index = 0; index < count; index++) {
		status = clipboard_file_collect(window, &chosen, &files[index]);
		if (status != 0)
			return vm_pin_return(heap, mark, status);
	}

	/* The hook puts them into the input, unless they are the ones it has. */
	status = bind_wrap(window, &element->node, &input);
	if (status != 0)
		return vm_pin_return(heap, mark, status);
	status = clipboard_call(window, CLIPBOARD_FILES_SET, input, chosen, VM_VALUE_NULL, &returned);
	if (status != 0)
		return vm_pin_return(heap, mark, status);
	if (returned == VM_VALUE_TRUE)
		*changed = 1;

	/* Succeeded: the input has the chosen files. */
	return vm_pin_return(heap, mark, 0);
}

/*
 * Makes the DataTransfer that the input events of a paste carry: the forms
 * pasted, to be read only.  It is not the paste event's clipboardData, and it
 * is not emptied after any event, so a listener may keep it.  *transfer is
 * left NULL for a window without the prelude's hook.
 */
int
bind_clipboard_transfer(
	struct bind_window *window,
	const struct bind_clipboard_data *given,
	struct vm_cell **transfer)
{
	vm_value data;
	int object;
	size_t mark;
	int status;

	/* A window without the prelude's hook has no data to make. */
	*transfer = NULL;
	if (window == NULL || window->detached || window->clipboard_hook == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	data = VM_VALUE_UNDEFINED;
	vm_pin_local(window->realm->heap, &data);

	/* The hook makes a read-only one. */
	status = clipboard_call(window, CLIPBOARD_DATA, VM_VALUE_NULL, VM_VALUE_NULL, VM_VALUE_NULL, &data);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* A hook that gave none leaves the events without it. */
	object = vm_value_is_object(data);
	if (!object)
		return vm_pin_return(window->realm->heap, mark, 0);

	/* The forms of the paste. */
	status = clipboard_give(window, &data, given);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	*transfer = vm_value_as_cell(data);

	/* Succeeded: the data has the forms. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* Makes the data of a drag, which no page is given (bind.h). */
int
bind_drag_begin(
	struct bind_window *window,
	const struct bind_clipboard_data *forms,
	struct vm_cell **store)
{
	vm_value data;
	int object;
	size_t mark;
	int status;

	/* A window without the prelude's hook has no data to make. */
	*store = NULL;
	if (window == NULL || window->detached || window->clipboard_hook == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	data = VM_VALUE_UNDEFINED;
	vm_pin_local(window->realm->heap, &data);

	/* The hook makes an empty one. */
	status = clipboard_call(window, CLIPBOARD_DRAG_NEW, VM_VALUE_NULL, VM_VALUE_NULL, VM_VALUE_NULL, &data);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* A hook that gave none leaves the drag without data. */
	object = vm_value_is_object(data);
	if (!object)
		return vm_pin_return(window->realm->heap, mark, 0);

	/* The forms the drag starts with. */
	if (forms != NULL) {
		status = clipboard_give(window, &data, forms);
		if (status != 0)
			return vm_pin_return(window->realm->heap, mark, status);
	}
	*store = vm_value_as_cell(data);

	/* Succeeded: the caller keeps the data alive. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* Fires one event of a drag at a node, and takes its data away from the page after it (bind.h). */
int
bind_drag_fire(
	struct bind_window *window,
	struct dom_node *target,
	const struct bind_drag_event *event,
	struct vm_cell *store,
	unsigned *effect,
	unsigned *allowed,
	int *canceled)
{
	struct bind_event *made;
	struct vm_string *name;
	vm_value target_value;
	vm_value event_value;
	vm_value named;
	vm_value store_value;
	vm_value related;
	vm_value returned;
	unsigned left;
	int number;
	int object;
	int asked;
	int heard;
	size_t mark;
	int status;
	int ended;

	/* Nothing fired leaves the operation given and every operation allowed. */
	*canceled = 0;
	*effect = event->effect;
	*allowed = 7U;
	if (window == NULL || window->detached || window->clipboard_hook == NULL || store == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	target_value = VM_VALUE_UNDEFINED;
	event_value = VM_VALUE_UNDEFINED;
	named = VM_VALUE_UNDEFINED;
	related = VM_VALUE_UNDEFINED;
	returned = VM_VALUE_UNDEFINED;
	store_value = vm_value_cell(store);
	vm_pin_argument(window->realm->heap, &store_value);
	vm_pin_local(window->realm->heap, &target_value);
	vm_pin_local(window->realm->heap, &event_value);
	vm_pin_local(window->realm->heap, &named);
	vm_pin_local(window->realm->heap, &related);
	vm_pin_local(window->realm->heap, &returned);

	/* The target's object and the related target's. */
	status = bind_wrap(window, target, &target_value);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	related = VM_VALUE_NULL;
	if (event->related != NULL) {
		status = bind_wrap(window, event->related, &related);
		if (status != 0)
			return vm_pin_return(window->realm->heap, mark, status);
	}

	/* The event, with a DataTransfer of its own that has the drag's data. */
	name = vm_string_from_utf8(window->realm->heap, event->type, strlen(event->type));
	if (name == NULL)
		return vm_pin_return(window->realm->heap, mark, ENOMEM);
	named = vm_value_cell(name);
	number = event->mode | (int)(event->effect << 4);
	if (event->over)
		number |= CLIPBOARD_DRAG_OVER;
	status = clipboard_call(window, CLIPBOARD_DRAG_EVENT, named, store_value, vm_value_int32(number), &event_value);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* A hook that gave none fires nothing. */
	object = vm_value_is_object(event_value);
	if (!object)
		return vm_pin_return(window->realm->heap, mark, 0);

	/* Only the event asked for is dispatched, as the person's. */
	made = bind_event_of(event_value);
	asked = 0;
	if (made != NULL && made->interface == BIND_MOUSE_EVENT && !made->dispatching)
		asked = vm_string_equal_ascii(made->type, event->type);
	if (asked) {
		bind_event_set_mouse(window, made, event->mouse);
		made->detail = vm_value_int32(0);
		made->related = related;
		vm_heap_barrier_value(window->realm->heap, &made->cell, related);
		made->trusted = 1;
		heard = bind_dispatch(window, target_value, event_value, canceled);
		status = bind_callback_status(window, heard, "a drag listener");
	}

	/* Its end, whatever became of it: the data leaves the page, and the hook tells what the listeners left. */
	ended = clipboard_call(window, CLIPBOARD_DRAG_END, event_value, store_value, VM_VALUE_NULL, &returned);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	if (ended != 0)
		return vm_pin_return(window->realm->heap, mark, ended);

	/* The operation left and the operations allowed, as one number. */
	object = vm_value_is_int32(returned);
	if (object) {
		left = (unsigned)vm_value_as_int32(returned);
		*effect = left & 7U;
		*allowed = (left >> 4) & 7U;
	}

	/* Succeeded: the page heard of the event. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* Takes the data of a drag as the forms another program is given (bind.h). */
int
bind_drag_forms(
	struct bind_window *window,
	struct vm_cell *store,
	struct bind_clipboard_data *forms)
{
	struct bind_clipboard_data *outer;
	vm_value store_value;
	vm_value returned;
	size_t mark;
	int status;

	/* A window without the prelude's hook, or a drag without data, has none. */
	bind_clipboard_data_init(forms);
	if (window == NULL || window->detached || window->clipboard_hook == NULL || store == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	returned = VM_VALUE_UNDEFINED;
	store_value = vm_value_cell(store);
	vm_pin_argument(window->realm->heap, &store_value);
	vm_pin_local(window->realm->heap, &returned);

	/* The hook leaves the forms through clipboardLeave, as at the end of a copy's event. */
	outer = window->clipboard_left;
	window->clipboard_left = forms;
	status = clipboard_call(window, CLIPBOARD_DRAG_FORMS, store_value, VM_VALUE_NULL, VM_VALUE_NULL, &returned);
	window->clipboard_left = outer;
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* Succeeded: the forms of the data, or none. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* Gives a drag's data a file (NULL: one whose name and contents are not known yet) (bind.h). */
int
bind_drag_add_file(
	struct bind_window *window,
	struct vm_cell *store,
	const struct bind_file *file)
{
	vm_value store_value;
	vm_value chosen;
	vm_value data;
	vm_value returned;
	size_t mark;
	int status;

	/* A window without the prelude's hook, or a drag without data, takes none. */
	if (window == NULL || window->detached || window->clipboard_hook == NULL || store == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	chosen = VM_VALUE_UNDEFINED;
	returned = VM_VALUE_UNDEFINED;
	store_value = vm_value_cell(store);
	vm_pin_argument(window->realm->heap, &store_value);
	vm_pin_local(window->realm->heap, &chosen);
	vm_pin_local(window->realm->heap, &returned);

	/* The hook makes the File of what is collected, as for a file input. */
	data = VM_VALUE_NULL;
	if (file != NULL) {
		status = clipboard_file_collect(window, &chosen, file);
		if (status != 0)
			return vm_pin_return(window->realm->heap, mark, status);
		data = chosen;
	}
	status = clipboard_call(window, CLIPBOARD_DRAG_FILES, store_value, data, VM_VALUE_NULL, &returned);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* Succeeded: the data has the file. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* Gives a drag's data one form more, unless it has that type already (bind.h). */
int
bind_drag_add(
	struct bind_window *window,
	struct vm_cell *store,
	const char *type,
	const void *data,
	size_t length)
{
	struct vm_string *string;
	const char *bytes;
	char *copy;
	vm_value store_value;
	vm_value named;
	vm_value formed;
	vm_value returned;
	size_t count;
	size_t index;
	size_t mark;
	int differs;
	int status;

	/* A picture is no text the data holds. */
	differs = strcmp(type, bind_clipboard_types[BIND_CLIPBOARD_PNG]);
	if (!differs)
		return EINVAL;

	/* A window without the prelude's hook, or a drag without data, takes none. */
	if (window == NULL || window->detached || window->clipboard_hook == NULL || store == NULL)
		return 0;

	/* The bytes without their NULs, copied when there is one. */
	bytes = data;
	count = length;
	copy = NULL;
	if (length != 0U && memchr(data, '\0', length) != NULL) {
		copy = malloc(length);
		if (copy == NULL)
			return ENOMEM;
		count = 0U;
		for (index = 0; index < length; index++) {
			if (bytes[index] != '\0')
				copy[count++] = bytes[index];
		}
		bytes = copy;
	}
	if (count == 0U)
		bytes = "";

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	named = VM_VALUE_UNDEFINED;
	formed = VM_VALUE_UNDEFINED;
	returned = VM_VALUE_UNDEFINED;
	store_value = vm_value_cell(store);
	vm_pin_argument(window->realm->heap, &store_value);
	vm_pin_local(window->realm->heap, &named);
	vm_pin_local(window->realm->heap, &formed);
	vm_pin_local(window->realm->heap, &returned);

	/* The type and the text as strings. */
	status = ENOMEM;
	string = vm_string_from_utf8(window->realm->heap, type, strlen(type));
	if (string != NULL) {
		named = vm_value_cell(string);
		string = vm_string_from_utf8(window->realm->heap, bytes, count);
	}
	if (string != NULL) {
		formed = vm_value_cell(string);
		status = clipboard_call(window, CLIPBOARD_ADD, store_value, named, formed, &returned);
	}
	free(copy);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* Succeeded: the data has the form. */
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
	vm_pin_local(window->realm->heap, &settle);

	/* The promise settles: with nothing, or with why it failed. */
	argument = VM_VALUE_NULL;
	if (error != 0) {
		argument = clipboard_message(window->realm, clipboard_denied);
		if (argument == VM_VALUE_NULL)
			return vm_pin_return(window->realm->heap, mark, ENOMEM);
	}
	settle = pending->settle;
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

/* The program's answer to a read (bind.h). */
int
bind_clipboard_read_done(
	struct bind_window *window,
	uint64_t id,
	int error,
	const struct bind_clipboard_data *data)
{
	struct bind_clipboard_pending *pending;
	struct bind_clipboard_pending **link;
	vm_value arguments[CLIPBOARD_READ_ARGUMENTS];
	vm_value settle;
	vm_value returned;
	unsigned count;
	unsigned slot;
	size_t mark;
	int starting;
	int status;

	/* The read of that number. */
	pending = window->clipboard_writes;
	while (pending != NULL && (pending->id != id || !pending->reading))
		pending = pending->next;
	if (pending == NULL || window->detached)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	for (slot = 0; slot < CLIPBOARD_READ_ARGUMENTS; slot++)
		arguments[slot] = VM_VALUE_UNDEFINED;
	settle = VM_VALUE_UNDEFINED;
	returned = VM_VALUE_UNDEFINED;
	vm_pin_local_values(window->realm->heap, arguments, CLIPBOARD_READ_ARGUMENTS);
	vm_pin_local(window->realm->heap, &settle);
	vm_pin_local(window->realm->heap, &returned);

	/* What the prelude is told: why the read failed, or the forms read. */
	status = clipboard_read_arguments(window, error, data, arguments, &count);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	settle = pending->settle;

	/*
	 * One still being started is off the list before the prelude runs,
	 * so that a window that goes meanwhile does not free it; clipboardRead
	 * frees it.
	 */
	starting = pending->starting;
	if (starting) {
		pending->answered = 1;
		link = &window->clipboard_writes;
		while (*link != NULL && *link != pending)
			link = &(*link)->next;
		if (*link == pending)
			*link = pending->next;
	} else {
		clipboard_pending_free(window, pending);
	}

	/* The promise settles; no microtask runs inside the script that reads. */
	status = vm_call(window->realm, settle, VM_VALUE_UNDEFINED, arguments, count, &returned);
	status = bind_callback_status(window, status, "the clipboard");
	if (status == 0 && !starting)
		status = bind_checkpoint(window);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* Succeeded: the script knows. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* Lets go of a window's writes and reads, as it goes. */
void
bind_clipboard_end(
	struct bind_window *window)
{
	struct bind_clipboard_pending *pending;
	struct bind_clipboard_pending *next;
	uint64_t id;

	/* The list is taken whole first, so that nothing the host does next can settle one of them. */
	pending = window->clipboard_writes;
	window->clipboard_writes = NULL;

	/* Each write and read, of which the host is told that nobody waits for it. */
	while (pending != NULL) {
		next = pending->next;
		id = pending->id;
		clipboard_pending_free(window, pending);
		if (id != 0 && window->host.clipboard != NULL)
			window->host.clipboard->forget(window->host.context, id);
		pending = next;
	}
}

/* Starts an empty set of forms (bind.h). */
void
bind_clipboard_data_init(
	struct bind_clipboard_data *data)
{
	/* No item, and none left out. */
	memset(data, 0, sizeof(*data));
}

/* Adds a copy of a form, in place of one of the same type (bind.h). */
int
bind_clipboard_data_add(
	struct bind_clipboard_data *data,
	const char *type,
	const void *bytes,
	size_t length)
{
	char *copy;
	size_t index;
	int number;
	int placed;

	/* A type the clipboard carries. */
	number = clipboard_type_number(type);
	if (number < 0)
		return EINVAL;

	/* A form within the limit. */
	if (length > BIND_CLIPBOARD_LIMIT) {
		data->left_out = 1;
		return EFBIG;
	}

	/* The bytes, with a NUL after them. */
	copy = malloc(length + 1U);
	if (copy == NULL)
		return ENOMEM;

	/* An empty form has none to copy. */
	if (length != 0)
		memcpy(copy, bytes, length);

	/* The NUL, which the length does not count. */
	copy[length] = '\0';

	/* Its place: before the first form of a later type, or in place of the one of its own. */
	for (index = 0; index < data->count; index++) {
		placed = clipboard_type_number(data->items[index].type);
		if (placed >= number)
			break;
	}

	/* The one of its own goes, or the later ones move up for it. */
	if (index < data->count && data->items[index].type == bind_clipboard_types[number]) {
		free((void *)data->items[index].data);
	} else {
		memmove(&data->items[index + 1U], &data->items[index], (data->count - index) * sizeof(data->items[0]));
		data->count++;
	}

	/* The form in its place. */
	data->items[index].type = bind_clipboard_types[number];
	data->items[index].data = copy;
	data->items[index].length = length;

	/* Succeeded: the form is kept. */
	return 0;
}

/* Adds a text form of UTF-16 units, made UTF-8 (bind.h). */
int
bind_clipboard_data_add_units(
	struct bind_clipboard_data *data,
	const char *type,
	const uint16_t *units,
	size_t length)
{
	struct wb_buffer bytes;
	int error;

	/* A text that is too long whatever its letters are is not converted. */
	if (length > BIND_CLIPBOARD_LIMIT) {
		data->left_out = 1;
		return EFBIG;
	}

	/* The text as UTF-8, which the limit is then checked on. */
	wb_buffer_init(&bytes);
	error = wb_units_to_utf8(units, length, &bytes);
	if (error == 0)
		error = bind_clipboard_data_add(data, type, wb_buffer_string(&bytes), bytes.length);

	/* The bytes are the form's copy now. */
	wb_buffer_release(&bytes);
	if (error != 0)
		return error;

	/* Succeeded: the form is kept. */
	return 0;
}

/* Finds the form of a type (bind.h). */
const struct browser_clipboard_item *
bind_clipboard_data_find(
	const struct bind_clipboard_data *data,
	const char *type)
{
	size_t index;
	int same;

	/* Each form, of which there is one of a type at most. */
	for (index = 0; index < data->count; index++) {
		same = strcmp(data->items[index].type, type);
		if (same == 0)
			return &data->items[index];
	}

	/* None of it. */
	return NULL;
}

/* Lets the forms go (bind.h). */
void
bind_clipboard_data_release(
	struct bind_clipboard_data *data)
{
	size_t index;

	/* The bytes of each form are the holder's. */
	for (index = 0; index < data->count; index++)
		free((void *)data->items[index].data);

	/* Nothing is left, nor left out. */
	data->count = 0;
	data->left_out = 0;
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
		status = clipboard_call(window, CLIPBOARD_TARGET, VM_VALUE_NULL, VM_VALUE_NULL, VM_VALUE_NULL, place);
	}
	if (status != 0)
		return status;

	/* Succeeded: *place is an object, or there is nowhere to fire at. */
	return 0;
}

/*
 * Fires one event of the clipboard, then takes its data away; what a copy's
 * listener left there is in left (nothing when it left nothing), which the
 * caller releases.  The data, a copy's (writable) or a paste's (with the
 * forms of given), is made, held and emptied here, apart from the event,
 * which the page's scripts can reach.
 */
static int
clipboard_event(
	struct bind_window *window,
	vm_value target,
	const char *type,
	int writable,
	const struct bind_clipboard_data *given,
	int *canceled,
	struct bind_clipboard_data *left)
{
	struct bind_clipboard_data *outer;
	struct vm_string *name;
	vm_value data;
	vm_value event;
	vm_value named;
	vm_value kind;
	vm_value returned;
	int object;
	int status;
	size_t mark;
	int ended;

	/* Keeps in slots what is read after a call that may collect. */
	bind_clipboard_data_init(left);
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &data);
	vm_pin_local(window->realm->heap, &event);
	vm_pin_local(window->realm->heap, &named);
	vm_pin_local(window->realm->heap, &returned);
	vm_pin_argument(window->realm->heap, &target);

	/* The data: a copy's is asked with nothing, a paste's with null. */
	*canceled = 0;
	kind = VM_VALUE_NULL;
	if (writable)
		kind = VM_VALUE_UNDEFINED;

	/* The hook makes it. */
	status = clipboard_call(window, CLIPBOARD_DATA, kind, VM_VALUE_NULL, VM_VALUE_NULL, &data);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* A hook that gave none fires nothing. */
	object = vm_value_is_object(data);
	if (!object)
		return vm_pin_return(window->realm->heap, mark, 0);

	/* The forms of a paste. */
	if (given != NULL)
		status = clipboard_give(window, &data, given);

	/* The event and its dispatch. */
	if (status == 0) {
		name = vm_string_from_utf8(window->realm->heap, type, strlen(type));
		if (name == NULL) {
			status = ENOMEM;
		} else {
			named = vm_value_cell(name);
			status = clipboard_call(window, CLIPBOARD_EVENT, named, data, VM_VALUE_NULL, &event);
		}
	}

	/* The listeners hear the event that was made. */
	object = vm_value_is_object(event);
	if (status == 0 && object) {
		status = bind_prelude_fire(window->realm, target, event, type, canceled);
		status = bind_callback_status(window, status, "a clipboard listener");
	}

	/* Its end, whatever became of it: the hook leaves the forms of a copy through clipboardLeave. */
	outer = window->clipboard_left;
	window->clipboard_left = left;
	ended = clipboard_call(window, CLIPBOARD_END, data, VM_VALUE_NULL, VM_VALUE_NULL, &returned);
	window->clipboard_left = outer;
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	if (ended != 0)
		return vm_pin_return(window->realm->heap, mark, ended);

	/* Succeeded: the page heard of it, and the data is gone. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* Gives a paste's data the forms pasted, in the order a page sees its types: the plain text, the HTML, the page's own types, then the picture. */
static int
clipboard_give(
	struct bind_window *window,
	const vm_value *data,
	const struct bind_clipboard_data *given)
{
	static const int order[] = { BIND_CLIPBOARD_PLAIN, BIND_CLIPBOARD_HTML, BIND_CLIPBOARD_WEB, BIND_CLIPBOARD_PNG };
	const struct browser_clipboard_item *item;
	size_t index;
	int status;

	/* Each type the paste has. */
	for (index = 0; index < sizeof(order) / sizeof(order[0]); index++) {
		item = bind_clipboard_data_find(given, bind_clipboard_types[order[index]]);
		if (item == NULL)
			continue;

		/* The data takes this one. */
		status = clipboard_give_item(window, data, order[index], item);
		if (status != 0)
			return status;
	}

	/* Succeeded: the data has them. */
	return 0;
}

/* Gives a paste's data one form: the picture as a Uint8Array, the others as a string (a byte that is not UTF-8 becomes U+FFFD). */
static int
clipboard_give_item(
	struct bind_window *window,
	const vm_value *data,
	int number,
	const struct browser_clipboard_item *item)
{
	vm_value type;
	vm_value form;
	vm_value returned;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	type = VM_VALUE_UNDEFINED;
	form = VM_VALUE_UNDEFINED;
	vm_pin_local(window->realm->heap, &type);
	vm_pin_local(window->realm->heap, &form);
	vm_pin_local(window->realm->heap, &returned);

	/* The type and the form. */
	status = clipboard_item_values(window, number, item, &type, &form);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* The data takes it. */
	status = clipboard_call(window, CLIPBOARD_ADD, *data, type, form, &returned);
	return vm_pin_return(window->realm->heap, mark, status);
}

/* Makes the values of a form: its type's string, then its bytes (the picture) or its string, into slots the caller keeps. */
static int
clipboard_item_values(
	struct bind_window *window,
	int number,
	const struct browser_clipboard_item *item,
	vm_value *type,
	vm_value *form)
{
	struct vm_string *string;
	int status;

	/* The type. */
	string = vm_string_from_utf8(window->realm->heap, bind_clipboard_types[number], strlen(bind_clipboard_types[number]));
	if (string == NULL)
		return ENOMEM;
	*type = vm_value_cell(string);

	/* The picture's bytes. */
	if (number == BIND_CLIPBOARD_PNG) {
		status = js_typed_uint8_from(window->realm, item->data, item->length, form);
		status = bind_callback_status(window, status, "the clipboard");
		if (status != 0)
			return status;

		/* Succeeded: the bytes are a Uint8Array. */
		return 0;
	}

	/* A text. */
	string = vm_string_from_utf8(window->realm->heap, item->data, item->length);
	if (string == NULL)
		return ENOMEM;
	*form = vm_value_cell(string);

	/* Succeeded: both values are made. */
	return 0;
}

/*
 * Makes what a read's answer tells the prelude, into slots the caller keeps:
 * why it failed alone, or null and then each form's type and value.  A
 * clipboard with nothing to read (ENOENT) is no failure.
 */
static int
clipboard_read_arguments(
	struct bind_window *window,
	int error,
	const struct bind_clipboard_data *data,
	vm_value *arguments,
	unsigned *count)
{
	const struct browser_clipboard_item *item;
	vm_value type;
	vm_value form;
	size_t index;
	size_t mark;
	unsigned used;
	int number;
	int status;

	/* Why it failed. */
	if (error != 0 && error != ENOENT) {
		arguments[0] = clipboard_message(window->realm, clipboard_read_denied);
		if (arguments[0] == VM_VALUE_NULL)
			return ENOMEM;
		*count = 1U;

		/* Succeeded: the reason is told alone. */
		return 0;
	}

	/* Keeps each item's pair in local pinned slots until copied into the caller's array. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &type);
	vm_pin_local(window->realm->heap, &form);

	/* It read: null, then the forms there are. */
	arguments[0] = VM_VALUE_NULL;
	used = 1U;
	for (index = 0; data != NULL && index < data->count; index++) {
		item = &data->items[index];
		number = clipboard_type_number(item->type);
		if (number < 0)
			continue;
		status = clipboard_item_values(window, number, item, &type, &form);
		if (status != 0)
			return vm_pin_return(window->realm->heap, mark, status);
		arguments[used] = type;
		arguments[used + 1U] = form;
		used += 2U;
	}

	/* Succeeded: the forms are told. */
	*count = used;
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* Asks the prelude's hook a step; one that threw is reported, and gives undefined. */
static int
clipboard_call(
	struct bind_window *window,
	int step,
	vm_value first,
	vm_value second,
	vm_value third,
	vm_value *returned)
{
	vm_value arguments[4];
	size_t mark;
	size_t slot;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	for (slot = 0; slot < 4U; slot++)
		arguments[slot] = VM_VALUE_UNDEFINED;

	/* The arguments are pinned while the hook runs. */
	vm_pin_local_values(window->realm->heap, arguments, 4U);

	/* The call. */
	arguments[0] = vm_value_int32(step);
	arguments[1] = first;
	arguments[2] = second;
	arguments[3] = third;
	status = vm_call(window->realm, vm_value_cell(window->clipboard_hook), VM_VALUE_UNDEFINED, arguments, 4U, returned);
	if (status != 0)
		*returned = VM_VALUE_UNDEFINED;
	status = bind_callback_status(window, status, "the clipboard");

	/* Gives the slots back. */
	vm_pin_leave(window->realm->heap, mark);

	/* Gives the answer back. */
	return status;
}

/* Reads a type and its form (a string, or the bytes of a typed array) into data: EINVAL for another type or form, EFBIG, or ENOMEM. */
static int
clipboard_form(
	struct bind_clipboard_data *data,
	vm_value type,
	vm_value value)
{
	const struct vm_string *name;
	const char *found;
	struct vm_string *string;
	struct wb_units units;
	unsigned char *bytes;
	size_t length;
	size_t number;
	int text;
	int same;
	int typed;
	int error;

	/* The type is a string. */
	text = vm_value_is_string(type);
	if (!text)
		return EINVAL;

	/* One of the clipboard's. */
	name = (const struct vm_string *)vm_value_as_cell(type);
	found = NULL;
	for (number = 0; number < BIND_CLIPBOARD_TYPES && found == NULL; number++) {
		same = vm_string_equal_ascii(name, bind_clipboard_types[number]);
		if (same)
			found = bind_clipboard_types[number];
	}

	/* Another type is not carried. */
	if (found == NULL)
		return EINVAL;

	/* A string is made UTF-8. */
	text = vm_value_is_string(value);
	if (text) {
		/* One that is too long is not even copied. */
		string = (struct vm_string *)vm_value_as_cell(value);
		if (string->length > BIND_CLIPBOARD_LIMIT) {
			data->left_out = 1;
			return EFBIG;
		}

		/* Its units, then its bytes. */
		wb_units_init(&units);
		error = vm_string_append_units(string, &units);
		if (error == 0)
			error = bind_clipboard_data_add_units(data, found, units.data, units.length);

		/* The form has its copy. */
		wb_units_release(&units);
		return error;
	}

	/* Bytes are copied as they are. */
	typed = js_typed_bytes(value, &bytes, &length);
	if (!typed)
		return EINVAL;

	/* The copy. */
	error = bind_clipboard_data_add(data, found, bytes, length);
	if (error != 0)
		return error;

	/* Succeeded: the form is kept. */
	return 0;
}

/* The number of a clipboard's type (-1: not one of them). */
static int
clipboard_type_number(
	const char *type)
{
	int number;
	int same;

	/* Each of the types. */
	for (number = 0; number < BIND_CLIPBOARD_TYPES; number++) {
		same = strcmp(type, bind_clipboard_types[number]);
		if (same == 0)
			return number;
	}

	/* Another type. */
	return -1;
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

	/* Its function is no longer pinned globally. */
	vm_unpin_global(window->realm->heap, &pending->settle);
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
		return clipboard_blocked;

	/* The person's activation. */
	active = bind_window_activation_take(window, 0);
	if (!active)
		return clipboard_denied;

	/* It may. */
	return NULL;
}

/*
 * Starts a write of a script's forms: *over is 1 when it is answered already,
 * with *failed; settle is called with the answer otherwise.
 */
static int
clipboard_begin(
	struct bind_window *window,
	const struct bind_clipboard_data *data,
	vm_value settle,
	int *over,
	int *failed)
{
	struct bind_clipboard_pending *pending;
	int error;

	/* The write, on the window's list before the host may answer it. */
	*over = 1;
	*failed = 1;
	pending = calloc(1, sizeof(*pending));
	if (pending == NULL)
		return ENOMEM;
	pending->settle = settle;
	pending->starting = 1;
	error = vm_pin_global(window->realm->heap, &pending->settle);
	if (error != 0) {
		free(pending);
		return error;
	}
	pending->next = window->clipboard_writes;
	window->clipboard_writes = pending;

	/* The host's clipboard, which puts the write's number in its place before it may answer. */
	error = window->host.clipboard->write(window->host.context, window, data, &pending->id);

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

/*
 * clipboardWrite(settle, granted, type, form, ...): puts the forms a script
 * gives on the clipboard (a type's form is a string or bytes); true when they
 * are there, why they may not be, or null when settle is called with null or
 * why, later.  granted says that the permission was checked before, at the
 * script's call (clipboardRefusal).
 */
static int
clipboard_write(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_clipboard_data data;
	const char *refusal;
	vm_value settle;
	vm_value flag;
	unsigned index;
	int callable;
	int over;
	int failed;
	int error;

	UNUSED_PARAMETER(this_value);
	window = bind_window_of(realm);
	*result = VM_VALUE_NULL;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &settle);

	/* The function, the flag and the pairs. */
	settle = js_argument(args, count, 0);
	flag = js_argument(args, count, 1);
	callable = vm_value_is_callable(settle);
	if (!callable || count < 4U || (count & 1U) != 0U)
		return vm_throw_type_error(realm, "clipboardWrite: the parameters are not a function, a flag and pairs of a type and its form.");

	/* Whether it may; a write permitted before needs only a clipboard and a window. */
	over = 1;
	refusal = NULL;
	if (flag != VM_VALUE_TRUE)
		refusal = clipboard_refusal(window);
	else if (window->detached || window->host.clipboard == NULL)
		refusal = clipboard_denied;

	/* The forms; a script's write with one that is too long writes nothing. */
	bind_clipboard_data_init(&data);
	for (index = 2U; refusal == NULL && index + 1U < count; index += 2U) {
		error = clipboard_form(&data, js_argument(args, count, index), js_argument(args, count, index + 1U));
		if (error == EFBIG) {
			refusal = clipboard_denied;
		} else if (error == EINVAL) {
			bind_clipboard_data_release(&data);
			return vm_throw_type_error(realm, "clipboardWrite: a type or its form is not one of the clipboard's.");
		} else if (error != 0) {
			bind_clipboard_data_release(&data);
			return error;
		}
	}

	/* The write. */
	if (refusal == NULL) {
		error = clipboard_begin(window, &data, settle, &over, &failed);
		if (error != 0) {
			bind_clipboard_data_release(&data);
			return error;
		}

		/* One the host did not take is refused. */
		if (failed)
			refusal = clipboard_denied;
	}

	/* The forms are the host's copy now. */
	bind_clipboard_data_release(&data);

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

/* clipboardRefusal(): why a script may not write the clipboard now, or null when it may. */
static int
clipboard_refuse(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	const char *refusal;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	window = bind_window_of(realm);
	*result = VM_VALUE_NULL;

	/* It may, or the reason as a string. */
	refusal = clipboard_refusal(window);
	if (refusal == NULL)
		return 0;

	/* The reason. */
	*result = clipboard_message(realm, refusal);
	if (*result == VM_VALUE_NULL)
		return ENOMEM;

	/* Succeeded: the script knows why. */
	return 0;
}

/* clipboardLeave(type, form): keeps a form a copy's listener left, while the data of its event ends; whether it did (one that is too long is left out). */
static int
clipboard_leave(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int error;

	UNUSED_PARAMETER(this_value);
	window = bind_window_of(realm);
	*result = VM_VALUE_FALSE;

	/* Nothing takes a form outside the end of an event. */
	if (window->clipboard_left == NULL)
		return 0;

	/* A form the clipboard does not carry, or one too long, is left out. */
	error = clipboard_form(window->clipboard_left, js_argument(args, count, 0), js_argument(args, count, 1));
	if (error == EINVAL || error == EFBIG)
		return 0;

	/* The other failure is the memory's. */
	if (error != 0)
		return error;

	/* Succeeded: the form is kept. */
	*result = VM_VALUE_TRUE;
	return 0;
}

/* clipboardCommand(command, value): carries out a copy, cut, select-all, editing, undo or redo command a script asks for; whether it did. */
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
	    command != BIND_CLIPBOARD_INSERT_HTML &&
	    command != BIND_CLIPBOARD_UNDO &&
	    command != BIND_CLIPBOARD_REDO &&
	    command != BIND_CLIPBOARD_BOLD &&
	    command != BIND_CLIPBOARD_ITALIC &&
	    command != BIND_CLIPBOARD_UNDERLINE &&
	    command != BIND_CLIPBOARD_STRIKE &&
	    command != BIND_CLIPBOARD_PARAGRAPH &&
	    command != BIND_CLIPBOARD_LINE_BREAK)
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
		   command != BIND_CLIPBOARD_INSERT_HTML &&
		   command != BIND_CLIPBOARD_UNDO &&
		   command != BIND_CLIPBOARD_REDO &&
		   command != BIND_CLIPBOARD_BOLD &&
		   command != BIND_CLIPBOARD_ITALIC &&
		   command != BIND_CLIPBOARD_UNDERLINE &&
		   command != BIND_CLIPBOARD_STRIKE &&
		   command != BIND_CLIPBOARD_PARAGRAPH &&
		   command != BIND_CLIPBOARD_LINE_BREAK) {
		return 0;
	}

	/* Queries the host for whether the command is enabled. */
	selected = window->host.clipboard->selected(window->host.context, window, command);
	*result = vm_value_boolean(selected);

	/* Succeeded: reports whether the command is enabled. */
	return 0;
}

/*
 * Tells why a window's script may not read the clipboard now (NULL: it may
 * ask): the focus, then the permissions policy.  The person is asked by the
 * host, and no activation is needed.
 */
static const char *
clipboard_read_refusal(
	struct bind_window *window)
{
	int permitted;
	int focused;

	/* A window that is gone, or a program without a clipboard. */
	if (window->detached || window->host.clipboard == NULL)
		return clipboard_read_denied;

	/* The focus. */
	focused = window->host.clipboard->focused(window->host.context, window);
	if (!focused)
		return "Document is not focused.";

	/* The permissions policy of the frames above it and of its own document. */
	permitted = bind_window_permitted(window, BIND_PERMISSION_CLIPBOARD_READ);
	if (!permitted)
		return clipboard_blocked;

	/* It may ask. */
	return NULL;
}

/* Starts a read of a script's: *failed is 1 when the host did not begin it, else settle has been or will be called. */
static int
clipboard_read_begin(
	struct bind_window *window,
	int all,
	vm_value settle,
	int *failed)
{
	struct bind_clipboard_pending *pending;
	int error;

	/* The read, on the window's list before the host may answer it. */
	*failed = 1;
	pending = calloc(1, sizeof(*pending));
	if (pending == NULL)
		return ENOMEM;
	pending->settle = settle;
	pending->reading = 1;
	pending->starting = 1;
	error = vm_pin_global(window->realm->heap, &pending->settle);
	if (error != 0) {
		free(pending);
		return error;
	}
	pending->next = window->clipboard_writes;
	window->clipboard_writes = pending;

	/* The host's clipboard, which puts the read's number in its place before it may answer. */
	error = window->host.clipboard->read(window->host.context, window, all, &pending->id);

	/* Answered already: the promise is settled, and the read is off the list. */
	if (pending->answered) {
		*failed = 0;
		clipboard_pending_free(window, pending);
		return 0;
	}

	/* It did not begin. */
	if (error != 0) {
		clipboard_pending_free(window, pending);
		return 0;
	}

	/* Succeeded: the answer comes later. */
	pending->starting = 0;
	*failed = 0;
	return 0;
}

/*
 * clipboardRead(settle, all): asks to read the clipboard for a script (its
 * plain text, or with all every form): settle is called with null and each
 * form's type and value, or with why it is not read; returns why it may not
 * be asked, or null.
 */
static int
clipboard_read(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	const char *refusal;
	vm_value settle;
	vm_value flag;
	int callable;
	int failed;
	int all;
	int error;

	UNUSED_PARAMETER(this_value);
	window = bind_window_of(realm);
	*result = VM_VALUE_NULL;

	/* Keeps in slots what is read after a call that may collect. */
	settle = VM_VALUE_UNDEFINED;
	vm_pin_local(realm->heap, &settle);

	/* The function and the flag. */
	settle = js_argument(args, count, 0);
	flag = js_argument(args, count, 1);
	callable = vm_value_is_callable(settle);
	if (!callable)
		return vm_throw_type_error(realm, "clipboardRead: parameter 1 is not a function.");
	all = 0;
	if (flag == VM_VALUE_TRUE)
		all = 1;

	/* Whether it may ask, and the read. */
	refusal = clipboard_read_refusal(window);
	if (refusal == NULL) {
		error = clipboard_read_begin(window, all, settle, &failed);
		if (error != 0)
			return error;

		/* One the host did not take is refused. */
		if (failed)
			refusal = clipboard_read_denied;
	}

	/* Why not. */
	if (refusal != NULL) {
		*result = clipboard_message(realm, refusal);
		if (*result == VM_VALUE_NULL)
			return ENOMEM;
		return 0;
	}

	/* Succeeded: the promise is settled, or will be. */
	return 0;
}

/* clipboardReadState(): whether the person has let the page read the clipboard: "prompt", "granted" or "denied". */
static int
clipboard_read_state(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	const char *name;
	int state;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	window = bind_window_of(realm);
	*result = VM_VALUE_NULL;

	/* A window that is gone, or a program without a clipboard, may not. */
	state = BIND_CLIPBOARD_STATE_DENIED;
	if (!window->detached && window->host.clipboard != NULL)
		state = window->host.clipboard->read_state(window->host.context, window);

	/* The state's name. */
	name = "denied";
	if (state == BIND_CLIPBOARD_STATE_PROMPT)
		name = "prompt";
	else if (state == BIND_CLIPBOARD_STATE_GRANTED)
		name = "granted";
	*result = clipboard_message(realm, name);
	if (*result == VM_VALUE_NULL)
		return ENOMEM;

	/* Succeeded: the script knows. */
	return 0;
}

/*
 * clipboardLatin1(bytes): a string of one unit for each byte of a typed
 * array, which is how web data holds a web custom format; null when the bytes
 * are not there or are longer than a form of the clipboard may be.
 */
static int
clipboard_latin1(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_string *string;
	unsigned char *bytes;
	size_t length;
	int typed;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_NULL;

	/* The bytes, within the clipboard's limit. */
	typed = js_typed_bytes(js_argument(args, count, 0), &bytes, &length);
	if (!typed || length > BIND_CLIPBOARD_LIMIT)
		return 0;

	/* The string has a copy of them, a unit for each. */
	string = vm_string_from_latin1(realm->heap, bytes, length);
	if (string == NULL)
		return ENOMEM;
	*result = vm_value_cell(string);

	/* Succeeded: the text of the bytes. */
	return 0;
}

/* clipboardBytes(string): the low byte of each unit of a string as a Uint8Array, the bytes of a web custom format of web data. */
static int
clipboard_bytes(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wb_units units;
	struct vm_string *string;
	unsigned char *bytes;
	vm_value value;
	size_t index;
	int text;
	int error;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_NULL;
	value = js_argument(args, count, 0);
	text = vm_value_is_string(value);
	if (!text)
		return vm_throw_type_error(realm, "clipboardBytes: the parameter is not a string.");

	/* The string's units. */
	string = (struct vm_string *)vm_value_as_cell(value);
	wb_units_init(&units);
	error = vm_string_append_units(string, &units);
	if (error != 0) {
		wb_units_release(&units);
		return error;
	}

	/* A byte of each. */
	bytes = malloc(units.length != 0U ? units.length : 1U);
	if (bytes == NULL) {
		wb_units_release(&units);
		return ENOMEM;
	}
	for (index = 0; index < units.length; index++)
		bytes[index] = (unsigned char)(units.data[index] & 0xffU);
	error = js_typed_uint8_from(realm, bytes, units.length, result);
	free(bytes);
	wb_units_release(&units);
	if (error != 0)
		return error;

	/* Succeeded: the bytes. */
	return 0;
}

/*
 * Hands one file to the hook, which collects its name and bytes, then its type
 * and time, into *chosen, an array the first file makes (VM_VALUE_UNDEFINED
 * before it); the caller keeps *chosen pinned.
 */
static int
clipboard_file_collect(
	struct bind_window *window,
	vm_value *chosen,
	const struct bind_file *file)
{
	struct vm_heap *heap;
	struct vm_string *string;
	vm_value name;
	vm_value bytes;
	vm_value returned;
	size_t mark;
	int object;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	heap = window->realm->heap;
	mark = vm_pin_enter(heap);
	name = VM_VALUE_UNDEFINED;
	bytes = VM_VALUE_UNDEFINED;
	returned = VM_VALUE_UNDEFINED;
	vm_pin_local(heap, &name);
	vm_pin_local(heap, &bytes);
	vm_pin_local(heap, &returned);

	/* The name, with U+FFFD for what is not UTF-8. */
	string = vm_string_from_utf8(heap, file->name, strlen(file->name));
	if (string == NULL)
		return vm_pin_return(heap, mark, ENOMEM);
	name = vm_value_cell(string);

	/* The bytes, as a Uint8Array. */
	status = js_typed_uint8_from(window->realm, file->data, file->length, &bytes);
	status = bind_callback_status(window, status, "the chosen files");
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* The name and the bytes start the file in the hook's array, which the first one makes. */
	status = clipboard_call(window, CLIPBOARD_FILE_ADD, *chosen, name, bytes, chosen);
	if (status != 0)
		return vm_pin_return(heap, mark, status);
	object = vm_value_is_object(*chosen);
	if (!object)
		return vm_pin_return(heap, mark, ENOMEM);

	/* Its type and when it was changed. */
	string = vm_string_from_utf8(heap, file->type, strlen(file->type));
	if (string == NULL)
		return vm_pin_return(heap, mark, ENOMEM);
	name = vm_value_cell(string);
	status = clipboard_call(window, CLIPBOARD_FILE_ABOUT, *chosen, name, vm_value_number((double)file->modified_ms), &returned);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* Its path in the folder it was chosen with. */
	if (file->relative != NULL) {
		string = vm_string_from_utf8(heap, file->relative, strlen(file->relative));
		if (string == NULL)
			return vm_pin_return(heap, mark, ENOMEM);
		name = vm_value_cell(string);
		status = clipboard_call(window, CLIPBOARD_FILE_PATH, *chosen, name, VM_VALUE_NULL, &returned);
		if (status != 0)
			return vm_pin_return(heap, mark, status);
	}

	/* Succeeded: the hook has the file. */
	return vm_pin_return(heap, mark, 0);
}
