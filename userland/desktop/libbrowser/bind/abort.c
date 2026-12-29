/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The state of an AbortSignal, and the natives the prelude's abort.js calls.
 *
 * A signal's state is a cell of its own, which the signal's set of
 * listeners refers to, so a signal of any window is known by the cell's
 * type and a page cannot forge one.  A listener added with a signal option
 * refers to the signal's state strongly; the state refers to the sets that
 * hold such a listener weakly, so a long-lived signal keeps no short-lived
 * target alive, and a signal nothing but its listeners refers to stays.
 *
 * A signal made by AbortSignal.any() refers to its sources strongly, and a
 * source refers to it weakly, except that a dependent with listeners of
 * its own is kept while its source is.
 */

#include "bind/internal.h"
#include "js/builtin.h"

#include <errno.h>
#include <stddef.h>
#include <string.h>

static void abort_trace(struct vm_visitor *visitor, struct vm_cell *cell);
#if VM_HEAP_NEW
static void abort_finalize_native(struct vm_heap *heap, struct vm_native *native);
static void abort_unfollow(struct bind_abort *source, const struct bind_abort *dependent);
#else
static void abort_finalize(struct vm_heap *heap, struct vm_cell *cell);
static void abort_weak_visit(struct vm_heap *heap, struct vm_cell *cell);
static void abort_weak_clear(struct vm_heap *heap, struct vm_cell *cell);
static void abort_weak_update(struct vm_heap *heap, struct vm_cell *cell);
static void abort_forget_unmarked(struct vm_heap *heap, struct wb_vector *vector);
#endif
static struct vm_cell *abort_item(const struct wb_vector *vector, size_t index);
static int abort_contains(const struct wb_vector *vector, const struct vm_cell *cell);
static int abort_this(struct vm_realm *realm, vm_value value, struct bind_abort **state);
static int abort_follow(struct vm_heap *heap, struct bind_abort *dependent, struct bind_abort *source);
static void abort_set(struct vm_heap *heap, struct bind_abort *state, vm_value reason);
static int abort_append(struct vm_heap *heap, struct vm_object *array, struct vm_object *object);
static int abort_signal_init(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int abort_signal_aborted(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int abort_signal_reason(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int abort_is_signal(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int abort_signal_abort(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int abort_signal_detach(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int abort_signal_follow(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

#if VM_HEAP_NEW
/* The shared native body layout matches the vm_native cell and object prefix. */
_Static_assert(offsetof(struct bind_abort, cell) == offsetof(struct vm_native, cell), "bind_abort begins with vm_native cell");
_Static_assert(offsetof(struct bind_abort, native_object) == offsetof(struct vm_native, object), "bind_abort native_object matches vm_native object");

/* The shared native body class of a signal's state, fixed in place because targets and sources store its address. */
static const struct vm_native_class abort_class = {
	{ "abort-signal", abort_trace, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	abort_finalize_native,
	NULL,
	0U
};
#else
/* The cell type of a signal's state: made old and never moved, since other cells keep its address in arrays outside the heap. */
static const struct vm_cell_type abort_type = { "abort-signal", abort_trace, abort_finalize, VM_CELL_PRETENURE };

/* The weak part of a signal's state: the heap's calls to keep the dependents that are listened to and to drop the dead references. */
static const struct vm_weak_type abort_weak_part = {
	abort_weak_visit, abort_weak_clear, abort_weak_update
};
#endif

/* The natives, put on the prelude's object of natives.  The table is constant for the life of the program. */
static const struct {
	const char *name;
	unsigned length;
	vm_native native;
} abort_natives[] = {
	{ "signalInit", 1, abort_signal_init },
	{ "signalAborted", 1, abort_signal_aborted },
	{ "signalReason", 1, abort_signal_reason },
	{ "isSignal", 1, abort_is_signal },
	{ "signalAbort", 2, abort_signal_abort },
	{ "signalDetach", 1, abort_signal_detach },
	{ "signalFollow", 2, abort_signal_follow }
};

/*
 * Puts the natives of AbortSignal on the prelude's object of natives.
 */
int
bind_abort_install(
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

	/* Makes each native, as a method of the object. */
	for (index = 0; index < sizeof(abort_natives) / sizeof(abort_natives[0]); index++) {
		status = js_builtin_function(realm, abort_natives[index].name, abort_natives[index].length, abort_natives[index].native, NULL, &function);
		if (status == 0)
			status = js_builtin_value(realm, vm_object_of(natives_value), abort_natives[index].name, vm_value_cell(function), JS_BUILTIN_METHOD);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* Succeeded: installed. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Finds the state of the signal a value is, or NULL when it is not an AbortSignal.
 */
struct bind_abort *
bind_abort_of(
	struct vm_realm *realm,
	vm_value value)
{
	struct bind_listeners *listeners;
	int status;

	/* Only a target's set of listeners can carry a signal's state. */
	status = bind_listeners_of(bind_window_of(realm), value, 0, &listeners);
	if (status != 0 || listeners == NULL)
		return NULL;

	/* The signal's state, or NULL for another target. */
	return listeners->abort;
}

/*
 * Records that a set of listeners holds a listener of a signal, so that aborting the signal finds it.
 *
 * The caller has checked that the set was not recorded already.
 */
int
bind_abort_watch(
	struct vm_heap *heap,
	struct bind_abort *state,
	struct bind_listeners *listeners)
{
	struct vm_cell *cell;
	int error;

	/* Appends the set, which is referred to weakly. */
	cell = &listeners->cell;
	error = wb_vector_push(&state->targets, &cell);
	if (error != 0)
		return error;
	vm_heap_barrier(heap, &state->cell, cell);

	/* Succeeded: the signal will find the set. */
	return 0;
}

/*
 * Forgets that a set of listeners held a listener of a signal, once it holds none.
 */
void
bind_abort_unwatch(
	struct bind_abort *state,
	const struct bind_listeners *listeners)
{
	struct vm_cell **items;
	size_t index;

	/* Looks for the set from the end, where the newest are, and fills its place with the last. */
	items = (struct vm_cell **)state->targets.items;
	for (index = state->targets.count; index > 0; index--) {
		if (items[index - 1U] != &listeners->cell)
			continue;
		items[index - 1U] = items[state->targets.count - 1U];
		wb_vector_pop(&state->targets);
		return;
	}
}

/*
 * Tells the collector that a signal's own set of listeners gained one.
 *
 * A dependent with listeners is kept by its sources, and what makes it so is
 * written in the dependent, not in them, so the sources are told of it.
 */
void
bind_abort_listened(
	struct vm_heap *heap,
	struct bind_abort *state)
{
	size_t index;

	/* Tells each source of the dependent. */
	for (index = 0; index < state->sources.count; index++)
		vm_heap_barrier(heap, abort_item(&state->sources, index), &state->cell);
}

/* Marks what a signal's state refers to strongly, and keeps listened dependents alive. */
static void
abort_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct bind_abort *state;
#if VM_HEAP_NEW
	struct bind_abort *dependent;
#endif
	size_t index;

	/* The signal's object, its set of listeners and its reason. */
	state = (struct bind_abort *)cell;
	VM_HEAP_VISIT_FIELD(visitor->heap, state->object);
	if (state->events != NULL)
		vm_visit_fixed(visitor, &state->events->cell);
	vm_visit_value(visitor, &state->reason);

	/* The sources of a dependent signal. */
	for (index = 0; index < state->sources.count; index++)
		vm_visit_fixed(visitor, abort_item(&state->sources, index));

#if VM_HEAP_NEW
	/* Keeps dependents that have listeners of their own, or all of them while an abort gathers them. */
	for (index = 0; index < state->dependents.count; index++) {
		dependent = (struct bind_abort *)abort_item(&state->dependents, index);
		if (state->gathering ||
		    (!dependent->aborted &&
		     dependent->events != NULL &&
		     dependent->events->count > 0U))
			vm_visit_fixed(visitor, &dependent->cell);
	}
#else
	/* The sets listened to and the dependents are weak, settled after the strong marks. */
	vm_heap_add_weak(visitor->heap, cell, &abort_weak_part);
#endif
}

#if VM_HEAP_NEW
/* Unlinks a dead dependent from its sources and frees the arrays of a dead signal. */
static void
abort_finalize_native(
	struct vm_heap *heap,
	struct vm_native *native)
{
	struct bind_abort *state;
	struct bind_abort *source;
	size_t index;

	UNUSED_PARAMETER(heap);

	/* Removes this signal from every source's dependents list before releasing its own arrays. */
	state = (struct bind_abort *)native;
	for (index = 0; index < state->sources.count; index++) {
		source = (struct bind_abort *)abort_item(&state->sources, index);
		abort_unfollow(source, state);
	}

	/* Releases the arrays owned outside the heap. */
	wb_vector_release(&state->targets);
	wb_vector_release(&state->sources);
	wb_vector_release(&state->dependents);
}

/* Removes a dependent from a source's list of dependents while preserving creation order. */
static void
abort_unfollow(
	struct bind_abort *source,
	const struct bind_abort *dependent)
{
	struct vm_cell **items;
	size_t index;
	size_t position;

	/* Scans from the end and shifts later dependents down so abort events stay in creation order. */
	items = (struct vm_cell **)source->dependents.items;
	for (index = source->dependents.count; index > 0; index--) {
		position = index - 1U;
		if (items[position] != &dependent->cell)
			continue;
		if (position + 1U < source->dependents.count)
			memmove(&items[position], &items[position + 1U], (source->dependents.count - position - 1U) * sizeof(items[0]));
		wb_vector_pop(&source->dependents);
		return;
	}
}
#else
/* Frees the arrays of a dead signal. */
static void
abort_finalize(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct bind_abort *state;

	UNUSED_PARAMETER(heap);

	/* The arrays are the only things outside the heap. */
	state = (struct bind_abort *)cell;
	wb_vector_release(&state->targets);
	wb_vector_release(&state->sources);
	wb_vector_release(&state->dependents);
}

/* Keeps each dependent that has a listener of its own (all of them while an abort gathers them). */
static void
abort_weak_visit(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct bind_abort *state;
	struct bind_abort *dependent;
	size_t index;
	int keep;

	/* A dependent is kept while its source is, if someone would hear it abort. */
	state = (struct bind_abort *)cell;
	for (index = 0; index < state->dependents.count; index++) {
		dependent = (struct bind_abort *)abort_item(&state->dependents, index);

		/* An abort that gathers the dependents keeps them all, so that none is dropped from the list under it. */
		keep = state->gathering;
		if (!dependent->aborted && dependent->events->count > 0)
			keep = 1;

		/* The mark waits on the source, which is marked already. */
		if (keep)
			vm_heap_mark_ephemeron(heap, &state->cell, vm_value_cell(dependent));
	}
}

/* Drops the references to the sets and dependents that the collection is about to free. */
static void
abort_weak_clear(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct bind_abort *state;

	/* The sets listened to, then the dependents. */
	state = (struct bind_abort *)cell;
	abort_forget_unmarked(heap, &state->targets);
	abort_forget_unmarked(heap, &state->dependents);
}

/* Nothing to write: every cell the weak references name (a set of listeners, a state) is never moved. */
static void
abort_weak_update(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	UNUSED_PARAMETER(heap);
	UNUSED_PARAMETER(cell);
}
#endif

/* Reports the cell at an index of one of a state's arrays. */
static struct vm_cell *
abort_item(
	const struct wb_vector *vector,
	size_t index)
{
	struct vm_cell **slot;

	/* The items of each array are the pointers to the cells. */
	slot = (struct vm_cell **)wb_vector_at(vector, index);

	/* The cell there. */
	return *slot;
}

/* Tells whether one of a state's arrays holds a cell. */
static int
abort_contains(
	const struct wb_vector *vector,
	const struct vm_cell *cell)
{
	size_t index;

	/* Compares each item. */
	for (index = 0; index < vector->count; index++) {
		if (vm_same_object(vm_value_cell(abort_item(vector, index)), vm_value_cell(cell)))
			return 1;
	}

	/* The cell is not held. */
	return 0;
}

#if !VM_HEAP_NEW
/* Removes the cells the collection has not marked, keeping the order of the others. */
static void
abort_forget_unmarked(
	struct vm_heap *heap,
	struct wb_vector *vector)
{
	struct vm_cell **items;
	size_t index;
	size_t kept;
	int marked;

	/* Moves each marked cell down over the dead ones; the cell of an object that was replaced stands for the one in use. */
	items = (struct vm_cell **)vector->items;
	kept = 0;
	for (index = 0; index < vector->count; index++) {
		items[index] = vm_value_as_cell(vm_value_newest(vm_value_cell(items[index])));
		marked = vm_heap_is_marked(heap, items[index]);
		if (!marked)
			continue;
		items[kept] = items[index];
		kept++;
	}
	vector->count = kept;
}
#endif

/* Finds the state of the signal a native was called with, throwing a TypeError otherwise. */
static int
abort_this(
	struct vm_realm *realm,
	vm_value value,
	struct bind_abort **state)
{
	int status;

	/* The state, or the error of a method on the wrong object. */
	*state = bind_abort_of(realm, value);
	if (*state == NULL) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the signal is found. */
	return 0;
}

/* Makes a signal follow a source, unless it does already. */
static int
abort_follow(
	struct vm_heap *heap,
	struct bind_abort *dependent,
	struct bind_abort *source)
{
	struct vm_cell *source_cell;
	struct vm_cell *dependent_cell;
	int held;
	int error;

	/* A source is followed once. */
	held = abort_contains(&dependent->sources, &source->cell);
	if (held)
		return 0;

	/* The dependent refers to the source strongly. */
	source_cell = &source->cell;
	error = wb_vector_push(&dependent->sources, &source_cell);
	if (error != 0)
		return error;
	vm_heap_barrier(heap, &dependent->cell, source_cell);

	/* The source refers to the dependent weakly. */
	dependent_cell = &dependent->cell;
	error = wb_vector_push(&source->dependents, &dependent_cell);
	if (error != 0) {
		wb_vector_pop(&dependent->sources);
		return error;
	}
	vm_heap_barrier(heap, &source->cell, dependent_cell);

	/* Succeeded: aborting the source aborts the dependent. */
	return 0;
}

/* Records that a signal is aborted, with its reason. */
static void
abort_set(
	struct vm_heap *heap,
	struct bind_abort *state,
	vm_value reason)
{
	/* The flag, and the reason, which the collector is told of. */
	state->aborted = 1;
	state->reason = reason;
	vm_heap_barrier_value(heap, &state->cell, reason);
}

/* Appends an object to an array. */
static int
abort_append(
	struct vm_heap *heap,
	struct vm_object *array,
	struct vm_object *object)
{
	int status;

	/* The next index of the array. */
	status = vm_object_define(heap, array, vm_value_int32((int32_t)vm_object_now(array)->length), vm_value_cell(object), VM_PROPERTY_DEFAULT);
	return status;
}

/* signalInit(o): gives an EventTarget the state of a new signal. */
static int
abort_signal_init(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_listeners *listeners;
	struct bind_abort *state;
	vm_value target;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Only a target of its own that is no signal yet becomes one. */
	*result = VM_VALUE_UNDEFINED;
	target = js_argument(args, count, 0);
	status = bind_listeners_of(bind_window_of(realm), target, 0, &listeners);
	if (status != 0 || listeners == NULL || listeners->abort != NULL) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Allocates the state, which the target, an argument, does not move under. */
#if VM_HEAP_NEW
	state = (struct bind_abort *)vm_native_new(realm->heap, &abort_class, sizeof(*state));
#else
	state = (struct bind_abort *)vm_heap_alloc(realm->heap, &abort_type, sizeof(*state));
#endif
	if (state == NULL)
		return ENOMEM;

	/* Initializes the state: not aborted, with no sources, dependents or targets. */
	state->object = vm_object_of(target);
	state->events = listeners;
	state->reason = VM_VALUE_UNDEFINED;
	wb_vector_init(&state->targets, sizeof(struct vm_cell *));
	wb_vector_init(&state->sources, sizeof(struct vm_cell *));
	wb_vector_init(&state->dependents, sizeof(struct vm_cell *));
	vm_heap_barrier(realm->heap, &state->cell, state->object);
	vm_heap_barrier(realm->heap, &state->cell, listeners);

	/* The set of listeners keeps the state. */
	listeners->abort = state;
	vm_heap_barrier(realm->heap, &listeners->cell, state);

	/* Succeeded: the target is a signal. */
	return 0;
}

/* signalAborted(o): whether a signal is aborted. */
static int
abort_signal_aborted(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_abort *state;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The signal. */
	status = abort_this(realm, js_argument(args, count, 0), &state);
	if (status != 0)
		return status;

	/* Succeeded: the flag is reported. */
	*result = vm_value_boolean(state->aborted);
	return 0;
}

/* signalReason(o): a signal's reason, undefined while it is not aborted. */
static int
abort_signal_reason(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_abort *state;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The signal. */
	status = abort_this(realm, js_argument(args, count, 0), &state);
	if (status != 0)
		return status;

	/* Succeeded: the reason is reported. */
	*result = state->reason;
	return 0;
}

/* isSignal(o): whether a value is an AbortSignal. */
static int
abort_is_signal(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_abort *state;

	UNUSED_PARAMETER(this_value);

	/* Looks for a signal's state. */
	state = bind_abort_of(realm, js_argument(args, count, 0));

	/* Succeeded: whether there is one is reported. */
	*result = vm_value_boolean(state != NULL);
	return 0;
}

/*
 * signalAbort(o, reason): aborts a signal and its dependents, all before any event.
 *
 * Returns null for a signal aborted already, and otherwise an array of the
 * signal and the dependents it aborted, in the order they were made, whose
 * events the prelude then fires.
 */
static int
abort_signal_abort(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_abort *state;
	struct bind_abort *dependent;
	vm_value array;
	struct vm_cell *root;
	vm_value reason;
	size_t index;
	struct vm_object *made;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The signal, which is aborted once. */
	status = abort_this(realm, js_argument(args, count, 0), &state);
	if (status != 0)
		return status;
	if (state->aborted) {
		*result = VM_VALUE_NULL;
		return 0;
	}

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &array);

	/* Makes the array of the signals to report, which survives the appends. */
	status = bind_array_create(realm, &made);
	if (status != 0)
		return status;
	array = vm_value_cell(made);
	root = vm_value_as_cell(array);
	status = vm_heap_add_root(realm->heap, &root);
	if (status != 0)
		return status;

	/* Gathers the signal and the dependents not aborted yet; the flag stops the collector from dropping one meanwhile. */
	state->gathering = 1;
	status = abort_append(realm->heap, vm_object_of(array), state->object);
	for (index = 0; status == 0 && index < state->dependents.count; index++) {
		dependent = (struct bind_abort *)abort_item(&state->dependents, index);
		if (!dependent->aborted)
			status = abort_append(realm->heap, vm_object_of(array), dependent->object);
	}
	state->gathering = 0;
	vm_heap_remove_root(realm->heap, &root);
	if (status != 0)
		return status;

	/* Marks every one of them aborted, with no allocation since the gathering. */
	reason = js_argument(args, count, 1);
	abort_set(realm->heap, state, reason);
	for (index = 0; index < state->dependents.count; index++) {
		dependent = (struct bind_abort *)abort_item(&state->dependents, index);
		if (!dependent->aborted)
			abort_set(realm->heap, dependent, reason);
	}

	/* Succeeded: the signals to fire events at are reported. */
	*result = array;
	return 0;
}

/*
 * signalDetach(o): takes the listeners added with a signal off every target.
 *
 * No script runs and nothing is allocated in the heap.
 */
static int
abort_signal_detach(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_abort *state;
	struct bind_listeners *listeners;
	size_t target;
	size_t index;
	size_t kept;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The signal. */
	*result = VM_VALUE_UNDEFINED;
	status = abort_this(realm, js_argument(args, count, 0), &state);
	if (status != 0)
		return status;

	/* Takes its listeners off each set that has some, keeping the order of the others. */
	for (target = 0; target < state->targets.count; target++) {
		listeners = (struct bind_listeners *)abort_item(&state->targets, target);
		kept = 0;
		for (index = 0; index < listeners->count; index++) {
			if (listeners->items[index].signal == state)
				continue;
			listeners->items[kept] = listeners->items[index];
			kept++;
		}
		listeners->count = kept;
	}

	/* An aborted signal is done with its targets. */
	wb_vector_clear(&state->targets);

#if VM_HEAP_NEW
	/* Unlinks this detached dependent from each source before clearing its source list. */
	for (index = 0; index < state->sources.count; index++)
		abort_unfollow((struct bind_abort *)abort_item(&state->sources, index), state);

#endif
	/* Drops the detached signal's references to its sources. */
	wb_vector_clear(&state->sources);

	/* Succeeded: the listeners are gone. */
	return 0;
}

/* signalFollow(o, source): makes a signal of AbortSignal.any() follow one of its signals, by that signal's sources when it has some. */
static int
abort_signal_follow(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_abort *state;
	struct bind_abort *source;
	size_t index;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The dependent and the signal it follows. */
	*result = VM_VALUE_UNDEFINED;
	status = abort_this(realm, js_argument(args, count, 0), &state);
	if (status != 0)
		return status;
	status = abort_this(realm, js_argument(args, count, 1), &source);
	if (status != 0)
		return status;

	/* A signal with no sources of its own is followed itself. */
	if (source->sources.count == 0) {
		status = abort_follow(realm->heap, state, source);
		return status;
	}

	/* A dependent signal is followed by its sources, so that a source's event comes before its dependents'. */
	for (index = 0; index < source->sources.count; index++) {
		status = abort_follow(realm->heap, state, (struct bind_abort *)abort_item(&source->sources, index));
		if (status != 0)
			return status;
	}

	/* Succeeded: the signal follows them. */
	return 0;
}
