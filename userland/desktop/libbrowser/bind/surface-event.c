/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The events of the interfaces the surface table makes (surface.c): the one
 * constructor of those that new makes, the getter and the setter every
 * attribute of theirs has, initTextEvent and initCompositionEvent, and the
 * events the engine fires when the user edits a text control (beforeinput,
 * textInput, input and the composition events).
 *
 * Such an event is an ordinary event of the binding's Event or UIEvent (its
 * ancestor in the table) that also has the surface number of its interface
 * and the values of the interface's attributes.  The values are told apart by
 * their place: the attributes of the table's parents of the interface come
 * first, then its own, in the order the table holds them.  A value that was
 * not given reads as the default of its type.
 */

#include "bind/internal.h"
#include "bind/surface.h"
#include "bind/webgpu.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* The most interfaces of the table an interface and its table parents are together. */
#define SURFACE_EVENT_DEPTH	8U

static int surface_event_chain(uint32_t number, uint32_t *chain, uint32_t *count);
static int surface_event_is_attribute(const struct surface_member *member);
static int surface_event_slot(uint32_t number, uint32_t index, uint32_t *slot);
static int surface_event_named(uint32_t number, const char *name, uint32_t *slot);
static int surface_event_this(struct vm_realm *realm, vm_value this_value, uint32_t number, struct bind_event **event);
static int surface_event_init(struct vm_realm *realm, vm_value init, uint32_t number, struct bind_event *event);
static int surface_event_init_entry(struct vm_realm *realm, vm_value init, const struct surface_interface *entry, uint32_t first_slot, struct bind_event *event);
static int surface_event_convert(struct vm_realm *realm, const struct surface_interface *entry, const struct surface_member *member, vm_value given, vm_value *value);
static int surface_event_task_priority(struct vm_realm *realm, const struct surface_interface *entry, const struct surface_member *member, vm_value given, vm_value *value);
static int surface_event_default(struct vm_realm *realm, const struct surface_member *member, vm_value *value);
static int surface_event_audio_buffer(vm_value value);
static int surface_event_retarget(struct vm_realm *realm, const struct bind_event *event, vm_value *value);
static int surface_event_range_seen(const struct bind_event *event);
static int surface_event_legacy_init(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, const char *missing);
static int surface_event_prepare(struct bind_window *window, struct dom_node *target, const char *interface, const char *type, unsigned flags, vm_value *event_value, vm_value *target_value, struct bind_event **event);
static int surface_event_put(struct bind_window *window, struct bind_event *event, const char *name, vm_value value);
static int surface_event_fire_data(struct bind_window *window, struct dom_node *target, const char *interface, const char *type, unsigned flags, const uint16_t *data, size_t length, int *canceled);

/*
 * The constructor of the table's event interfaces that new makes: an event of
 * the interface's ancestor (its type, flags and, for a UIEvent, view and
 * detail), then the interface's own members from the init.
 */
int
bind_surface_event_construct(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct surface_interface *entry;
	char text[192];
	uint32_t number;
	uint32_t index;
	int is_object;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Which interface of the table this function constructs. */
	status = bind_surface_callee(realm, &number, &index);
	if (status != 0)
		return status;
	entry = bind_surface_entry(number);
	if (entry == NULL)
		return EINVAL;

	/* An interface whose init has a required member requires the init too. */
	if (entry->length >= 2U && count < entry->length) {
		snprintf(text, sizeof(text), "Failed to construct '%s': %u arguments required, but only %u present.", entry->name, (unsigned)entry->length, count);
		status = vm_throw_type_error(realm, text);
		return status;
	}

	/* A required member's init is an object: null and undefined are not one either. */
	if (entry->length >= 2U) {
		is_object = vm_value_is_object(args[1]);
		if (!is_object) {
			snprintf(text, sizeof(text), "Failed to construct '%s': The provided value is not of type '%sInit'.", entry->name, entry->name);
			status = vm_throw_type_error(realm, text);
			return status;
		}
	}

	/* The event, as any other use makes it. */
	status = bind_surface_event_make(realm, number, args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: the event is made. */
	return 0;
}

/*
 * Makes an event of the table's interface of a surface number from the
 * arguments of its constructor (the type and the init), in the realm's
 * window.  The arguments are pinned by the caller; new.target is the
 * realm's.
 */
int
bind_surface_event_make(
	struct vm_realm *realm,
	uint32_t number,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_event *event;
	struct vm_object *prototype;
	struct vm_cell *event_root;
	int ancestor;
	int status;

	/* The ancestor of the interface the binding makes the event of. */
	status = bind_surface_bind_ancestor(number, &ancestor);
	if (status != 0)
		return status;

	/* The interface's prototype is what new.target may replace. */
	window = bind_window_of(realm);
	status = bind_surface_prototype(window, number, &prototype);
	if (status != 0)
		return status;

	/* The ancestor's part of the event, which checks the arguments. */
	status = bind_event_construct_prototype(realm, ancestor, prototype, args, count, result, &event);
	if (status != 0)
		return status;

	/* The interface's members from the init, while the event is kept alive across the page's getters. */
	event_root = vm_value_as_cell(*result);
	status = vm_heap_add_root(realm->heap, &event_root);
	if (status != 0)
		return status;
	event->surface_interface = number + 1U;
	status = surface_event_init(realm, js_argument(args, count, 1), number, event);
	vm_heap_remove_root(realm->heap, &event_root);
	if (status != 0)
		return status;

	/* Succeeded: the event is made. */
	return 0;
}

/* The getter of every attribute of the table's event interfaces: the value given, or the type's default. */
int
bind_surface_event_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct surface_interface *entry;
	const struct surface_member *member;
	struct bind_event *event;
	uint32_t number;
	uint32_t index;
	uint32_t slot;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Which member the getter is, and the receiver that must be an event of its interface. */
	*result = VM_VALUE_UNDEFINED;
	status = bind_surface_callee(realm, &number, &index);
	if (status != 0)
		return status;
	status = surface_event_this(realm, this_value, number, &event);
	if (status != 0)
		return status;

	/* The member's place among the values. */
	entry = bind_surface_entry(number);
	member = bind_surface_entry_member(entry, index);
	if (member == NULL)
		return EINVAL;
	status = surface_event_slot(number, index, &slot);
	if (status != 0)
		return status;

	/* The value given, or what a missing member of its type is. */
	if (event->surface_value[slot] == VM_VALUE_UNDEFINED) {
		status = surface_event_default(realm, member, result);
		if (status != 0)
			return status;

		/* Succeeded: the default is read. */
		return 0;
	}
	*result = event->surface_value[slot];

	/* An element (a source) is seen as the node the current listener may see. */
	if (member->idl == SURFACE_IDL_ELEMENT) {
		status = surface_event_retarget(realm, event, result);
		if (status != 0)
			return status;
	}

	/* Succeeded: the attribute is read. */
	return 0;
}

/* The setter of a writable attribute of the table's event interfaces (BeforeUnloadEvent's returnValue). */
int
bind_surface_event_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct surface_interface *entry;
	const struct surface_member *member;
	struct bind_event *event;
	vm_value value;
	uint32_t number;
	uint32_t index;
	uint32_t slot;
	size_t mark;
	int status;

	/* Which member the setter is, and the receiver that must be an event of its interface. */
	*result = VM_VALUE_UNDEFINED;
	status = bind_surface_callee(realm, &number, &index);
	if (status != 0)
		return status;
	status = surface_event_this(realm, this_value, number, &event);
	if (status != 0)
		return status;

	/* The member's place among the values. */
	entry = bind_surface_entry(number);
	member = bind_surface_entry_member(entry, index);
	if (member == NULL)
		return EINVAL;
	status = surface_event_slot(number, index, &slot);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);

	/* The value as the attribute's type, and nothing else happens (the event is not canceled by it). */
	status = surface_event_convert(realm, entry, member, js_argument(args, count, 0), &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	event->surface_value[slot] = value;
	vm_heap_barrier_value(realm->heap, &event->cell, value);

	/* Succeeded: the attribute holds the value. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* TextEvent.initTextEvent(type, bubbles, cancelable, view, data). */
int
bind_surface_event_init_text(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* A data that was left out is the text "undefined". */
	*result = VM_VALUE_UNDEFINED;
	status = surface_event_legacy_init(realm, this_value, args, count, "undefined");
	if (status != 0)
		return status;

	/* Succeeded: the event is initialized. */
	return 0;
}

/* CompositionEvent.initCompositionEvent(type, bubbles, cancelable, view, data). */
int
bind_surface_event_init_composition(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* A data that was left out is the empty text. */
	*result = VM_VALUE_UNDEFINED;
	status = surface_event_legacy_init(realm, this_value, args, count, "");
	if (status != 0)
		return status;

	/* Succeeded: the event is initialized. */
	return 0;
}

/*
 * InputEvent.getTargetRanges(): the range an edit of an editing host reaches,
 * while the event is dispatched and to a listener that may see the node it
 * starts at; none otherwise.
 */
int
bind_surface_event_target_ranges(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	vm_value range;
	uint32_t number;
	uint32_t index;
	uint32_t count_ranges;
	int seen;
	size_t mark;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The receiver must be an InputEvent. */
	*result = VM_VALUE_UNDEFINED;
	status = bind_surface_callee(realm, &number, &index);
	if (status != 0)
		return status;
	status = surface_event_this(realm, this_value, number, &event);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &range);

	/* A new array each time, with the edit's range when it has one. */
	range = VM_VALUE_UNDEFINED;
	count_ranges = 0U;
	seen = surface_event_range_seen(event);
	if (seen) {
		range = vm_value_cell(event->target_range);
		count_ranges = 1U;
	}
	status = js_builtin_array(realm, &range, count_ranges, result);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the ranges are given. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Makes an event of the ancestor's interface one of the interface of a
 * surface number: the number, and the interface's prototype.  A window that
 * let its table go keeps the ancestor's prototype.
 */
int
bind_surface_event_attach(
	struct bind_window *window,
	uint32_t number,
	vm_value value,
	struct bind_event *event)
{
	vm_value object;
	struct vm_object *prototype;
	struct vm_cell *event_root;
	size_t mark;
	int status;

	/* The interface of the event, which its attributes' getters ask for. */
	event->surface_interface = number + 1U;
	if (window->surface_objects == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &object);

	/* The prototype, made while the event is kept alive. */
	object = vm_value_cell(vm_object_of(value));
	event_root = vm_value_as_cell(object);
	status = vm_heap_add_root(window->realm->heap, &event_root);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	status = bind_surface_prototype(window, number, &prototype);
	if (status == 0) {
		vm_object_put_prototype(window->realm->heap, vm_object_now(vm_object_of(object)), prototype);
	}
	vm_heap_remove_root(window->realm->heap, &event_root);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* Succeeded: the event is of the interface. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/*
 * Makes a trusted PromiseRejectionEvent of a window, unhandledrejection or
 * rejectionhandled by its type, with its promise and reason.  The caller
 * keeps the slot of *value the event is put in alive (pinned); *event is
 * the event's state, good while the value is.  Nothing is dispatched.
 */
int
bind_surface_rejection_event(
	struct bind_window *window,
	const char *type,
	int cancelable,
	vm_value promise,
	vm_value reason,
	vm_value *value,
	struct bind_event **event)
{
	struct vm_string *atom;
	struct vm_heap *heap;
	uint32_t number;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	heap = window->realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_argument(heap, &promise);
	vm_pin_argument(heap, &reason);

	/* The interface the event is of, and its type. */
	status = bind_surface_number("PromiseRejectionEvent", &number);
	if (status != 0)
		return vm_pin_return(heap, mark, status);
	atom = vm_atom_from_ascii(heap, type);
	if (atom == NULL)
		return vm_pin_return(heap, mark, ENOMEM);

	/* The Event the binding makes, then of the table's interface. */
	status = bind_event_create(window, BIND_EVENT, atom, value, event);
	if (status != 0)
		return vm_pin_return(heap, mark, status);
	(*event)->trusted = 1;
	(*event)->cancelable = cancelable;
	status = bind_surface_event_attach(window, number, *value, *event);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* What was rejected, and why. */
	status = surface_event_put(window, *event, "promise", promise);
	if (status == 0)
		status = surface_event_put(window, *event, "reason", reason);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* Succeeded: the event is made. */
	return vm_pin_return(heap, mark, 0);
}

/*
 * Makes a trusted WebGLContextEvent of a window, webglcontextlost or the
 * others by its type, with its status message.  It does not bubble.  The
 * caller keeps the slot of *value the event is put in alive (pinned); *event
 * is the event's state, good while the value is.  Nothing is dispatched.
 */
int
bind_surface_webgl_event(
	struct bind_window *window,
	const char *type,
	int cancelable,
	const char *message,
	vm_value *value,
	struct bind_event **event)
{
	struct vm_string *atom;
	struct vm_heap *heap;
	vm_value text;
	uint32_t number;
	size_t mark;
	int status;

	/* Keeps in a slot the message, read after calls that may collect. */
	heap = window->realm->heap;
	mark = vm_pin_enter(heap);
	text = VM_VALUE_UNDEFINED;
	vm_pin_local(heap, &text);

	/* The interface the event is of, and its type. */
	status = bind_surface_number("WebGLContextEvent", &number);
	if (status != 0)
		return vm_pin_return(heap, mark, status);
	atom = vm_atom_from_ascii(heap, type);
	if (atom == NULL)
		return vm_pin_return(heap, mark, ENOMEM);

	/* The Event the binding makes, then of the table's interface. */
	status = bind_event_create(window, BIND_EVENT, atom, value, event);
	if (status != 0)
		return vm_pin_return(heap, mark, status);
	(*event)->trusted = 1;
	(*event)->cancelable = cancelable;
	status = bind_surface_event_attach(window, number, *value, *event);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* The status message. */
	status = bind_string(window->realm, message, &text);
	if (status == 0)
		status = surface_event_put(window, *event, "statusMessage", text);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* Succeeded: the event is made. */
	return vm_pin_return(heap, mark, 0);
}

/*
 * Makes a trusted GPUUncapturedErrorEvent of a window, uncapturederror, with
 * its GPUError.  It does not bubble, and a listener may cancel it.  The caller
 * keeps the slot of *value the event is put in alive (pinned), and the error;
 * *event is the event's state, good while the value is.  Nothing is
 * dispatched.
 */
int
bind_surface_gpu_event(
	struct bind_window *window,
	vm_value error,
	vm_value *value,
	struct bind_event **event)
{
	struct vm_string *atom;
	struct vm_heap *heap;
	vm_value kept;
	uint32_t number;
	size_t mark;
	int status;

	/* Keeps in a slot the error, read after calls that may collect. */
	heap = window->realm->heap;
	mark = vm_pin_enter(heap);
	kept = error;
	vm_pin_argument(heap, &kept);

	/* The interface the event is of, and its type. */
	status = bind_surface_number("GPUUncapturedErrorEvent", &number);
	if (status != 0)
		return vm_pin_return(heap, mark, status);
	atom = vm_atom_from_ascii(heap, "uncapturederror");
	if (atom == NULL)
		return vm_pin_return(heap, mark, ENOMEM);

	/* The Event the binding makes, then of the table's interface. */
	status = bind_event_create(window, BIND_EVENT, atom, value, event);
	if (status != 0)
		return vm_pin_return(heap, mark, status);
	(*event)->trusted = 1;
	(*event)->cancelable = 1;
	status = bind_surface_event_attach(window, number, *value, *event);
	if (status == 0)
		status = surface_event_put(window, *event, "error", kept);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* Succeeded: the event is made. */
	return vm_pin_return(heap, mark, 0);
}

/*
 * Fires contentvisibilityautostatechange, a ContentVisibilityAutoStateChangeEvent that bubbles, at an element's wrapper:
 * skipped says whether the element's content is skipped now.  The caller keeps the wrapper alive.
 */
int
bind_fire_visibility_event(
	struct vm_cover cover,
	struct bind_window *window,
	vm_value target,
	int skipped)
{
	struct bind_event *event;
	struct vm_string *atom;
	struct vm_heap *heap;
	vm_value value;
	uint32_t number;
	size_t mark;
	int canceled;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	heap = window->realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_argument(heap, &target);
	vm_pin_local(heap, &value);

	/* The interface the event is of, and its type. */
	status = bind_surface_number("ContentVisibilityAutoStateChangeEvent", &number);
	if (status != 0)
		return vm_pin_return(heap, mark, status);
	atom = vm_atom_from_ascii(heap, "contentvisibilityautostatechange");
	if (atom == NULL)
		return vm_pin_return(heap, mark, ENOMEM);

	/* The Event the binding makes, then of the table's interface. */
	status = bind_event_create(window, BIND_EVENT, atom, &value, &event);
	if (status != 0)
		return vm_pin_return(heap, mark, status);
	event->trusted = 1;
	event->bubbles = 1;
	event->cancelable = 1;
	status = bind_surface_event_attach(window, number, value, event);
	if (status == 0)
		status = surface_event_put(window, event, "skipped", vm_value_boolean(skipped));
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* The dispatch (canceling does nothing). */
	status = bind_dispatch_covered(cover, window, target, value, &canceled);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* Succeeded: the page heard of the element. */
	return vm_pin_return(heap, mark, 0);
}

/*
 * Fires beforeinput or input for an edit of the user's: an InputEvent that
 * bubbles and is composed, with the kind of the edit, the text put in (NULL:
 * none), the DataTransfer of a paste into rich text and whether an input
 * method composes it.  Only a beforeinput that says so can be canceled;
 * *canceled says whether one was.
 */
int
bind_fire_input_event(
	struct bind_window *window,
	struct dom_node *target,
	const struct bind_input *input,
	int *canceled)
{
	struct bind_event *event;
	struct dom_node *start;
	struct dom_node *tree;
	struct vm_cell *event_root;
	struct vm_cell *target_root;
	vm_value event_value;
	vm_value target_value;
	vm_value transfer;
	vm_value target_range;
	vm_value kind;
	vm_value text;
	unsigned flags;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(target->document->heap);
	vm_pin_local(target->document->heap, &event_value);
	vm_pin_local(target->document->heap, &kind);
	vm_pin_local(target->document->heap, &target_range);
	vm_pin_local(target->document->heap, &target_value);
	vm_pin_local(target->document->heap, &text);
	vm_pin_local(target->document->heap, &transfer);

	/* Copies optional caller objects into pinned slots before preparation can collect. */
	if (input->transfer != NULL)
		transfer = vm_value_cell(input->transfer);
	if (input->target_range != NULL)
		target_range = vm_value_cell(input->target_range);

	/* The event; its view stays null, as browsers leave it for the user's edits. */
	*canceled = 0;
	flags = BIND_EVENT_BUBBLES | BIND_EVENT_COMPOSED;
	if (input->cancelable)
		flags |= BIND_EVENT_CANCELABLE;
	status = surface_event_prepare(window, target, "InputEvent", input->type, flags, &event_value, &target_value, &event);
	if (status != 0)
		return vm_pin_return(target->document->heap, mark, status);

	/* Both are kept alive while the strings are made. */
	event_root = vm_value_as_cell(event_value);
	status = vm_heap_add_root(window->realm->heap, &event_root);
	if (status != 0)
		return vm_pin_return(target->document->heap, mark, status);
	target_root = vm_value_as_cell(target_value);
	status = vm_heap_add_root(window->realm->heap, &target_root);
	if (status != 0) {
		vm_heap_remove_root(window->realm->heap, &event_root);
		return vm_pin_return(target->document->heap, mark, status);
	}

	/* The kind of the edit. */
	status = bind_string(window->realm, input->input_type, &kind);
	if (status == 0)
		status = surface_event_put(window, event, "inputType", kind);

	/* The text put in, or null. */
	text = VM_VALUE_NULL;
	if (status == 0 && input->data != NULL)
		status = bind_units(window->realm, input->data, input->length, &text);
	if (status == 0)
		status = surface_event_put(window, event, "data", text);

	/* The forms of a paste into rich text, or null. */
	if (status == 0 && transfer != VM_VALUE_UNDEFINED)
		status = surface_event_put(window, event, "dataTransfer", transfer);

	/* The range of an editing host's edit. */
	start = NULL;
	if (status == 0 && target_range != VM_VALUE_UNDEFINED) {
		event->target_range = vm_value_as_cell(target_range);
		vm_heap_barrier(window->realm->heap, &event->cell, event->target_range);
		status = bind_editing_range_start(window, target, vm_value_as_cell(target_range), &start);
	}

	/* The tree the range starts in, as it is when the event is made, tells who may be given the range. */
	if (status == 0 && start != NULL) {
		tree = dom_tree_root(start);
		event->target_root = &tree->cell;
		vm_heap_barrier(window->realm->heap, &event->cell, &tree->cell);
	}

	/* Whether it is part of a composition. */
	if (status == 0)
		status = surface_event_put(window, event, "isComposing", vm_value_boolean(input->composing));
	vm_heap_remove_root(window->realm->heap, &target_root);
	vm_heap_remove_root(window->realm->heap, &event_root);
	if (status != 0)
		return vm_pin_return(target->document->heap, mark, status);

	/* The dispatch. */
	status = bind_dispatch(window, target_value, event_value, canceled);
	if (status != 0)
		return vm_pin_return(target->document->heap, mark, status);

	/* Succeeded: the page heard of the edit. */
	return vm_pin_return(target->document->heap, mark, 0);
}

/*
 * Fires textInput, the TextEvent that offers the text about to go into a
 * control (after beforeinput, before the value changes); *canceled says
 * whether a listener refused it.
 */
int
bind_fire_text_event(
	struct bind_window *window,
	struct dom_node *target,
	const uint16_t *data,
	size_t length,
	int *canceled)
{
	int status;

	/* The event, which can be canceled. */
	status = surface_event_fire_data(window, target, "TextEvent", "textInput", BIND_EVENT_BUBBLES | BIND_EVENT_CANCELABLE | BIND_EVENT_COMPOSED, data, length, canceled);
	if (status != 0)
		return status;

	/* Succeeded: the page heard of the text. */
	return 0;
}

/*
 * Fires compositionstart, compositionupdate or compositionend with the text
 * an input method composes.  They say they can be canceled, as in browsers,
 * and canceling does nothing.
 */
int
bind_fire_composition_event(
	struct bind_window *window,
	struct dom_node *target,
	const char *type,
	const uint16_t *data,
	size_t length)
{
	int canceled;
	int status;

	/* The event. */
	status = surface_event_fire_data(window, target, "CompositionEvent", type, BIND_EVENT_BUBBLES | BIND_EVENT_CANCELABLE | BIND_EVENT_COMPOSED, data, length, &canceled);
	if (status != 0)
		return status;

	/* Succeeded: the page heard of the composition. */
	return 0;
}

/* Makes a trusted event of an interface of the table whose ancestor is UIEvent, for the engine to fill in and dispatch. */
static int
surface_event_prepare(
	struct bind_window *window,
	struct dom_node *target,
	const char *interface,
	const char *type,
	unsigned flags,
	vm_value *event_value,
	vm_value *target_value,
	struct bind_event **event)
{
	struct vm_cell *target_root;
	uint32_t number;
	int status;

	/* The interface the event is of. */
	status = bind_surface_number(interface, &number);
	if (status != 0)
		return status;

	/* The UIEvent the binding makes, which the table's interface builds on. */
	status = bind_event_prepare(window, target, BIND_UI_EVENT, type, flags, event_value, target_value, event);
	if (status != 0)
		return status;

	/* The interface, made while the target is kept alive (the event keeps itself). */
	target_root = vm_value_as_cell(*target_value);
	status = vm_heap_add_root(window->realm->heap, &target_root);
	if (status != 0)
		return status;
	status = bind_surface_event_attach(window, number, *event_value, *event);
	vm_heap_remove_root(window->realm->heap, &target_root);
	if (status != 0)
		return status;

	/* Succeeded: the event is of the interface. */
	return 0;
}

/* Gives an event the value of the attribute of a name of its interface. */
static int
surface_event_put(
	struct bind_window *window,
	struct bind_event *event,
	const char *name,
	vm_value value)
{
	uint32_t slot;
	int status;

	/* The attribute's place among the values. */
	status = surface_event_named(event->surface_interface - 1U, name, &slot);
	if (status != 0)
		return status;

	/* The value, which the event keeps alive. */
	event->surface_value[slot] = value;
	vm_heap_barrier_value(window->realm->heap, &event->cell, value);

	/* Succeeded: the attribute has the value. */
	return 0;
}

/* Fires a UIEvent of an interface of the table whose only attribute is data, with the window as its view; *canceled says whether it was canceled. */
static int
surface_event_fire_data(
	struct bind_window *window,
	struct dom_node *target,
	const char *interface,
	const char *type,
	unsigned flags,
	const uint16_t *data,
	size_t length,
	int *canceled)
{
	struct bind_event *event;
	struct vm_cell *event_root;
	struct vm_cell *target_root;
	vm_value event_value;
	vm_value target_value;
	vm_value text;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(target->document->heap);
	vm_pin_local(target->document->heap, &event_value);
	vm_pin_local(target->document->heap, &target_value);
	vm_pin_local(target->document->heap, &text);

	/* The event, seen from the window. */
	*canceled = 0;
	status = surface_event_prepare(window, target, interface, type, flags, &event_value, &target_value, &event);
	if (status != 0)
		return vm_pin_return(target->document->heap, mark, status);
	event->view = vm_value_cell(window->realm->global);
	vm_heap_barrier_value(window->realm->heap, &event->cell, event->view);

	/* Both are kept alive while the text is made. */
	event_root = vm_value_as_cell(event_value);
	status = vm_heap_add_root(window->realm->heap, &event_root);
	if (status != 0)
		return vm_pin_return(target->document->heap, mark, status);
	target_root = vm_value_as_cell(target_value);
	status = vm_heap_add_root(window->realm->heap, &target_root);
	if (status != 0) {
		vm_heap_remove_root(window->realm->heap, &event_root);
		return vm_pin_return(target->document->heap, mark, status);
	}

	/* The text. */
	status = bind_units(window->realm, data, length, &text);
	if (status == 0)
		status = surface_event_put(window, event, "data", text);
	vm_heap_remove_root(window->realm->heap, &target_root);
	vm_heap_remove_root(window->realm->heap, &event_root);
	if (status != 0)
		return vm_pin_return(target->document->heap, mark, status);

	/* The dispatch. */
	status = bind_dispatch(window, target_value, event_value, canceled);
	if (status != 0)
		return vm_pin_return(target->document->heap, mark, status);

	/* Succeeded: the event is dispatched. */
	return vm_pin_return(target->document->heap, mark, 0);
}

/* Lists an interface and its parents in the table, the interface first; EINVAL for a number the table does not have or too long a chain. */
static int
surface_event_chain(
	uint32_t number,
	uint32_t *chain,
	uint32_t *count)
{
	const struct surface_interface *entry;
	uint32_t current;

	/* Follows the parents that are in the table. */
	*count = 0;
	current = number;
	for (;;) {
		entry = bind_surface_entry(current);
		if (entry == NULL || *count >= SURFACE_EVENT_DEPTH)
			return EINVAL;
		chain[*count] = current;
		(*count)++;
		if (entry->parent_kind != SURFACE_PARENT_SURFACE)
			break;
		current = (uint32_t)entry->parent;
	}

	/* Succeeded: the chain is listed. */
	return 0;
}

/* Tells whether a member is an attribute of the prototype, which holds a value of an event. */
static int
surface_event_is_attribute(
	const struct surface_member *member)
{
	/* A read-only and a writable attribute. */
	if (member->kind == SURFACE_ATTRIBUTE)
		return 1;
	if (member->kind == SURFACE_ATTRIBUTE_WRITABLE)
		return 1;

	/* An operation or a constant holds none. */
	return 0;
}

/* Gives the place among an event's values of the attribute at an index of an interface's members. */
static int
surface_event_slot(
	uint32_t number,
	uint32_t index,
	uint32_t *slot)
{
	const struct surface_interface *entry;
	const struct surface_member *member;
	uint32_t chain[SURFACE_EVENT_DEPTH];
	uint32_t count;
	uint32_t level;
	uint32_t position;
	uint32_t end;
	int status;

	/* The interface and its table parents. */
	status = surface_event_chain(number, chain, &count);
	if (status != 0)
		return status;

	/* The attributes of the parents, the farthest first, then those of the interface before the index. */
	*slot = 0;
	for (level = count; level > 0; level--) {
		entry = bind_surface_entry(chain[level - 1U]);
		end = entry->member_count;
		if (level == 1U)
			end = index;
		for (position = 0; position < end; position++) {
			member = bind_surface_entry_member(entry, position);
			if (member == NULL)
				return EINVAL;
			if (surface_event_is_attribute(member))
				(*slot)++;
		}
	}

	/* An event holds only so many values. */
	if (*slot >= BIND_EVENT_SURFACE_SLOTS)
		return EINVAL;

	/* Succeeded: the place is found. */
	return 0;
}

/* Gives the place of the value of the attribute of a name of an interface itself (ENOENT when it has none). */
static int
surface_event_named(
	uint32_t number,
	const char *name,
	uint32_t *slot)
{
	const struct surface_interface *entry;
	const struct surface_member *member;
	uint32_t index;
	int status;

	/* The interface's members, looked through by name. */
	entry = bind_surface_entry(number);
	if (entry == NULL)
		return EINVAL;
	for (index = 0; index < entry->member_count; index++) {
		member = bind_surface_entry_member(entry, index);
		if (!surface_event_is_attribute(member))
			continue;
		if (strcmp(member->name, name) != 0)
			continue;
		status = surface_event_slot(number, index, slot);
		if (status != 0)
			return status;

		/* Succeeded: the place is found. */
		return 0;
	}

	/* The interface has no attribute of the name. */
	return ENOENT;
}

/*
 * Finds the event a member of an interface of the table is used on: an event
 * of that interface or of one that inherits it, or a TypeError.
 */
static int
surface_event_this(
	struct vm_realm *realm,
	vm_value this_value,
	uint32_t number,
	struct bind_event **event)
{
	uint32_t chain[SURFACE_EVENT_DEPTH];
	uint32_t count;
	uint32_t level;
	int status;

	/* Only an event of an interface of the table has any of its members. */
	*event = bind_event_of(this_value);
	if (*event == NULL || (*event)->surface_interface == 0U) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* The member's interface is the event's or a parent of it. */
	status = surface_event_chain((*event)->surface_interface - 1U, chain, &count);
	if (status != 0)
		return status;
	for (level = 0; level < count; level++) {
		if (chain[level] == number)
			return 0;
	}

	/* An event of another interface is the wrong kind of object. */
	status = bind_throw_illegal(realm);
	return status;
}

/* Takes the members of the init of an interface's chain, the farthest parent's first. */
static int
surface_event_init(
	struct vm_realm *realm,
	vm_value init,
	uint32_t number,
	struct bind_event *event)
{
	const struct surface_interface *entry;
	const struct surface_member *member;
	uint32_t chain[SURFACE_EVENT_DEPTH];
	uint32_t count;
	uint32_t level;
	uint32_t position;
	uint32_t first_slot;
	size_t mark;
	int status;

	/* The interface and its table parents. */
	status = surface_event_chain(number, chain, &count);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &init);

	/* Each one's dictionary in turn, its values after the parents'. */
	first_slot = 0;
	for (level = count; level > 0; level--) {
		entry = bind_surface_entry(chain[level - 1U]);
		status = surface_event_init_entry(realm, init, entry, first_slot, event);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		for (position = 0; position < entry->member_count; position++) {
			member = bind_surface_entry_member(entry, position);
			if (surface_event_is_attribute(member))
				first_slot++;
		}
	}

	/* Succeeded: the event has the init's values. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Takes the members of one interface from the init, read in the order of
 * their names (as a dictionary's are), each converted as its type says; a
 * member that is not there is left to the default.
 */
static int
surface_event_init_entry(
	struct vm_realm *realm,
	vm_value init,
	const struct surface_interface *entry,
	uint32_t first_slot,
	struct bind_event *event)
{
	const struct surface_member *member;
	const struct surface_member *next;
	const char *last;
	char text[256];
	vm_value given;
	vm_value value;
	uint32_t position;
	uint32_t slot;
	uint32_t next_slot;
	int present;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &given);
	vm_pin_argument(realm->heap, &init);
	vm_pin_local(realm->heap, &value);

	/* The name that was read last, so that the next one is the smallest after it. */
	last = "";
	for (;;) {
		/* The attribute with the smallest name not yet read, and its place among the values. */
		next = NULL;
		next_slot = 0;
		slot = first_slot;
		for (position = 0; position < entry->member_count; position++) {
			member = bind_surface_entry_member(entry, position);
			if (!surface_event_is_attribute(member))
				continue;
			if (strcmp(member->name, last) > 0 && (next == NULL || strcmp(member->name, next->name) < 0)) {
				next = member;
				next_slot = slot;
			}
			slot++;
		}

		/* All are read. */
		if (next == NULL)
			break;
		last = next->name;
		if (next_slot >= BIND_EVENT_SURFACE_SLOTS)
			return vm_pin_return(realm->heap, mark, EINVAL);

		/* The member of the init, when it has one. */
		status = bind_get_option(realm, init, next->name, &present, &given);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		if (!present) {
			/* A TaskPriority, promise, AudioBuffer, GPUError or double member of an init is a required one (the
			 * generator takes a double of an event only when its member is required). */
			if (next->idl == SURFACE_IDL_TASK_PRIORITY || next->idl == SURFACE_IDL_PROMISE || next->idl == SURFACE_IDL_AUDIO_BUFFER ||
			    next->idl == SURFACE_IDL_GPU_ERROR || next->idl == SURFACE_IDL_DOUBLE) {
				snprintf(text, sizeof(text), "Failed to construct '%s': Failed to read the '%s' property from '%sInit': Required member is undefined.",
				    entry->name, next->name, entry->name);
				status = vm_throw_type_error(realm, text);
				return vm_pin_return(realm->heap, mark, status);
			}
			continue;
		}

		/* The value of its type, kept by the event. */
		status = surface_event_convert(realm, entry, next, given, &value);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		event->surface_value[next_slot] = value;
		vm_heap_barrier_value(realm->heap, &event->cell, value);
	}

	/* Succeeded: the interface's members are taken. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Converts a value given for an attribute to what the event keeps, by the attribute's IDL type. */
static int
surface_event_convert(
	struct vm_realm *realm,
	const struct surface_interface *entry,
	const struct surface_member *member,
	vm_value given,
	vm_value *value)
{
	struct vm_string *text;
	struct dom_node *node;
	uint32_t number;
	double real;
	int flag;
	int nullish;
	int status;

	/* A nullable member keeps null for null and undefined. */
	nullish = 0;
	if (given == VM_VALUE_NULL || given == VM_VALUE_UNDEFINED)
		nullish = 1;
	if (nullish && member->nullable != 0U) {
		*value = VM_VALUE_NULL;
		return 0;
	}

	/* The conversion of the type. */
	switch (member->idl) {
	case SURFACE_IDL_BOOLEAN:
		flag = vm_to_boolean(given);
		*value = vm_value_boolean(flag);
		break;
	case SURFACE_IDL_DOMSTRING:
		status = bind_to_string(realm, given, &text);
		if (status != 0)
			return status;
		*value = vm_value_cell(text);
		break;
	case SURFACE_IDL_USVSTRING:
		status = bind_event_scalar_string(realm, given, &text);
		if (status != 0)
			return status;
		*value = vm_value_cell(text);
		break;
	case SURFACE_IDL_TASK_PRIORITY:
		status = surface_event_task_priority(realm, entry, member, given, value);
		if (status != 0)
			return status;
		break;
	case SURFACE_IDL_ANY:
		*value = given;
		break;
	case SURFACE_IDL_PROMISE:
		/* The engine's own Promise, never the one a page may have put in its place. */
		status = vm_promise_coerce(realm, given, value);
		if (status != 0)
			return status;
		break;
	case SURFACE_IDL_AUDIO_BUFFER:
		flag = surface_event_audio_buffer(given);
		if (!flag) {
			status = vm_throw_type_error(realm, "Failed to construct the event: The provided value is not of type 'AudioBuffer'.");
			return status;
		}
		*value = given;
		break;
	case SURFACE_IDL_GPU_ERROR:
		flag = bind_webgpu_is_error(given);
		if (!flag) {
			status = vm_throw_type_error(realm, "Failed to construct the event: The provided value is not of type 'GPUError'.");
			return status;
		}
		*value = given;
		break;
	case SURFACE_IDL_DOUBLE:
		status = vm_to_number(realm, given, &real);
		if (status != 0)
			return status;
		flag = isfinite(real);
		if (!flag) {
			status = vm_throw_type_error(realm, "Failed to construct the event: The provided double value is non-finite.");
			return status;
		}
		*value = vm_value_number(real);
		break;
	case SURFACE_IDL_UNSIGNED_SHORT:
		status = vm_to_uint32(realm, given, &number);
		if (status != 0)
			return status;
		*value = vm_value_int32((int32_t)(number & 0xffffU));
		break;
	case SURFACE_IDL_ELEMENT:
		node = bind_node_of(given);
		if (node == NULL || node->type != DOM_ELEMENT) {
			status = vm_throw_type_error(realm, "Failed to construct the event: The provided value is not of type 'Element'.");
			return status;
		}
		*value = given;
		break;
	case SURFACE_IDL_OTHER:
		/* The only other interface is one that has no objects here (InputEvent's DataTransfer), so only nothing is taken. */
		status = vm_throw_type_error(realm, "Failed to construct the event: The provided value is not of the member's type.");
		return status;
	default:
		return EINVAL;
	}

	/* Succeeded: the value is converted. */
	return 0;
}

/* Tells whether a value is an AudioBuffer of any window: a platform object the web-audio group branded so. */
static int
surface_event_audio_buffer(
	vm_value value)
{
	struct vm_object *object;
	struct vm_string *name;
	int matched;

	/* Only objects carry a brand. */
	matched = vm_value_is_object(value);
	if (!matched)
		return 0;
	object = vm_object_of(value);
	if (object->kind != VM_KIND_PLATFORM)
		return 0;

	/* The brand is the interface's name. */
	matched = vm_value_is_string(object->internal);
	if (!matched)
		return 0;
	name = (struct vm_string *)vm_value_as_cell(object->internal);
	matched = vm_string_equal_ascii(name, "AudioBuffer");

	/* Reports whether it is one. */
	return matched;
}

/* Converts a value of a member of the type TaskPriority: its string, which must be one of the three names. */
static int
surface_event_task_priority(
	struct vm_realm *realm,
	const struct surface_interface *entry,
	const struct surface_member *member,
	vm_value given,
	vm_value *value)
{
	static const char *const priorities[] = { "user-blocking", "user-visible", "background" };
	struct vm_string *string;
	struct wb_units units;
	struct wb_buffer text;
	size_t index;
	int matched;
	int status;

	/* The value's string, as WebIDL converts an enumeration's. */
	status = bind_to_string(realm, given, &string);
	if (status != 0)
		return status;
	*value = vm_value_cell(string);

	/* Compares it with each name. */
	matched = 0;
	for (index = 0; index < sizeof(priorities) / sizeof(priorities[0]) && !matched; index++)
		matched = vm_string_equal_ascii(string, priorities[index]);

	/* A name of the enumeration. */
	if (matched)
		return 0;

	/* The refused value's units, which the message quotes. */
	wb_units_init(&units);
	status = vm_string_append_units(string, &units);
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}

	/* The message quotes the value, in UTF-8. */
	wb_buffer_init(&text);
	status = wb_buffer_append_string(&text, "Failed to construct '");
	if (status == 0)
		status = wb_buffer_append_string(&text, entry->name);
	if (status == 0)
		status = wb_buffer_append_string(&text, "': Failed to read the '");
	if (status == 0)
		status = wb_buffer_append_string(&text, member->name);
	if (status == 0)
		status = wb_buffer_append_string(&text, "' property from '");
	if (status == 0)
		status = wb_buffer_append_string(&text, entry->name);
	if (status == 0)
		status = wb_buffer_append_string(&text, "Init': The provided value '");
	if (status == 0)
		status = wb_units_to_utf8(units.data, units.length, &text);
	if (status == 0)
		status = wb_buffer_append_string(&text, "' is not a valid enum value of type TaskPriority.");
	if (status == 0)
		status = vm_throw_type_error(realm, wb_buffer_string(&text));
	wb_buffer_release(&text);
	wb_units_release(&units);
	return status;
}

/* Gives what an attribute reads when no value was given: false, the empty text, 0 or null by its type. */
static int
surface_event_default(
	struct vm_realm *realm,
	const struct surface_member *member,
	vm_value *value)
{
	int status;

	/* A nullable attribute, and one of an interface, is null. */
	if (member->nullable != 0U) {
		*value = VM_VALUE_NULL;
		return 0;
	}

	/* The others by their types. */
	switch (member->idl) {
	case SURFACE_IDL_BOOLEAN:
		*value = VM_VALUE_FALSE;
		break;
	case SURFACE_IDL_DOMSTRING:
	case SURFACE_IDL_USVSTRING:
	case SURFACE_IDL_TASK_PRIORITY:
		status = bind_string(realm, "", value);
		if (status != 0)
			return status;
		break;
	case SURFACE_IDL_UNSIGNED_SHORT:
		*value = vm_value_int32(0);
		break;
	case SURFACE_IDL_ANY:
	case SURFACE_IDL_PROMISE:
		*value = VM_VALUE_UNDEFINED;
		break;
	case SURFACE_IDL_AUDIO_BUFFER:
	case SURFACE_IDL_GPU_ERROR:
		*value = VM_VALUE_NULL;
		break;
	default:
		return EINVAL;
	}

	/* Succeeded: the default is given. */
	return 0;
}

/* Returns the DOM node stored in a surface event's source attribute (ToggleEvent, CommandEvent), or NULL. */
struct dom_node *
bind_surface_event_source(
	const struct bind_event *event)
{
	uint32_t slot;
	int status;

	if (event == NULL || event->surface_interface == 0U)
		return NULL;
	status = surface_event_named(event->surface_interface - 1U, "source", &slot);
	if (status != 0 || slot >= BIND_EVENT_SURFACE_SLOTS)
		return NULL;
	return bind_node_of(event->surface_value[slot]);
}

/*
 * Retargets the element a value holds against the event's currentTarget
 * (HTML's source getter), so that a node in a shadow tree is not shown to a
 * listener outside it: the value becomes the host the listener sees.  A
 * currentTarget that is no node (null outside a dispatch, the window) sees
 * only what is outside every shadow tree.  The value the event keeps is not
 * changed.
 */
static int
surface_event_retarget(
	struct vm_realm *realm,
	const struct bind_event *event,
	vm_value *value)
{
	struct dom_node *source;
	struct dom_node *seen;
	int status;

	/* Only a node is retargeted (a null value holds none). */
	source = bind_node_of(*value);
	if (source == NULL)
		return 0;

	/* The node the current listener may see. */
	seen = dom_retarget(source, bind_node_of(event->current_target));
	if (seen == source)
		return 0;

	/* Its object. */
	status = bind_wrap(bind_window_of(realm), seen, value);
	if (status != 0)
		return status;

	/* Succeeded: the value is the retargeted node. */
	return 0;
}

/* Tells whether the current listener of an InputEvent may be given the range of its edit. */
static int
surface_event_range_seen(
	const struct bind_event *event)
{
	struct dom_node *tree;
	struct dom_node *current;

	/* There is none after the dispatch, or without a range. */
	if (event->target_range == NULL || event->target_root == NULL || event->current_target == VM_VALUE_NULL)
		return 0;
	tree = (struct dom_node *)event->target_root;

	/* A window, which is no node, listens for its document. */
	current = bind_node_of(event->current_target);
	if (current == NULL)
		current = &tree->document->node;

	/* A shadow tree the listener is outside of hides its nodes. */
	return dom_shadow_of(tree) == NULL || dom_shadow_including_ancestor(tree, current);
}

/*
 * The body of initTextEvent and initCompositionEvent: the type, the flags, the
 * view and the data, converted before anything changes; a data that was left
 * out is missing.  A dispatch in progress is left as it is.
 */
static int
surface_event_legacy_init(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	const char *missing)
{
	struct bind_event *event;
	struct vm_string *type;
	struct vm_string *text;
	struct wb_units type_units;
	vm_value view;
	vm_value given;
	vm_value data;
	uint32_t number;
	uint32_t index;
	uint32_t slot;
	int bubbles;
	int cancelable;
	size_t mark;
	int status;

	/* The receiver must be an event of the initializer's interface. */
	status = bind_surface_callee(realm, &number, &index);
	if (status != 0)
		return status;
	status = surface_event_this(realm, this_value, number, &event);
	if (status != 0)
		return status;
	status = surface_event_named(number, "data", &slot);
	if (status != 0)
		return status;

	/* The type is required. */
	if (count < 1U) {
		status = vm_throw_type_error(realm, "Failed to initialize the event: 1 argument required, but only 0 present.");
		return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &data);
	vm_pin_local(realm->heap, &view);

	/* The arguments in their order, each converted once. */
	wb_units_init(&type_units);
	status = bind_value_to_units(realm, args[0], &type_units);
	if (status != 0) {
		wb_units_release(&type_units);
		return vm_pin_return(realm->heap, mark, status);
	}
	type = vm_atom_from_units(realm->heap, type_units.data, type_units.length);
	wb_units_release(&type_units);
	if (type == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	bubbles = vm_to_boolean(js_argument(args, count, 1));
	cancelable = vm_to_boolean(js_argument(args, count, 2));
	status = bind_event_window_value(realm, js_argument(args, count, 3), &view);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	given = js_argument(args, count, 4);
	if (given == VM_VALUE_UNDEFINED) {
		status = bind_string(realm, missing, &data);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	} else {
		status = bind_to_string(realm, given, &text);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		data = vm_value_cell(text);
	}

	/* A dispatch in progress is not rewritten. */
	if (event->dispatching)
		return vm_pin_return(realm->heap, mark, 0);

	/* The base state anew, then the view, the detail and the data. */
	bind_event_initialize(realm->heap, event, type, bubbles, cancelable);
	event->view = view;
	vm_heap_barrier_value(realm->heap, &event->cell, view);
	event->detail = vm_value_int32(0);
	event->surface_value[slot] = data;
	vm_heap_barrier_value(realm->heap, &event->cell, data);

	/* Succeeded: the event is initialized. */
	return vm_pin_return(realm->heap, mark, 0);
}
