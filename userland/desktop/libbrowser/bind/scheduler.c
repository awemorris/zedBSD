/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Prioritized task scheduling (window.scheduler): the queue of a window's
 * scheduled tasks, and the natives of the script group "scheduler"
 * (surface-js/scheduler.js), which reads a call's options and runs the
 * page's function.
 *
 * The queue is kept apart from the timers, since a task is ordered by its
 * priority first; timer.c takes the first of each and runs the one that
 * comes first in the window's round.  It is a binary heap: a task comes
 * before the two after it (places 2n + 1 and 2n + 2) by its rank, the
 * higher first, and then by its sequence, which comes from the same count
 * as the timers', so the order of a task and a timer of the same kind is
 * the order they were queued in.
 */

#include "bind/internal.h"
#include "bind/surface.h"
#include "js/builtin.h"

#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <string.h>

static int scheduler_native_set_support(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int scheduler_native_support(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int scheduler_native_enqueue(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int scheduler_native_active(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int scheduler_native_reprioritise(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int scheduler_native_priority_event(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int scheduler_native_state(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int scheduler_native_set_state(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int scheduler_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int scheduler_before(const struct bind_task *first, const struct bind_task *second);
static int scheduler_push(struct bind_window *window, const struct bind_task *task);
static void scheduler_pop(struct bind_window *window);
static void scheduler_sink(struct bind_window *window, size_t index, const struct bind_task *task);

/* The natives of the group "scheduler". */
const struct bind_group_native bind_scheduler_group_natives[] = {
	{ "support", 0, scheduler_native_support },
	{ "enqueue", 3, scheduler_native_enqueue },
	{ "active", 0, scheduler_native_active },
	{ "reprioritise", 2, scheduler_native_reprioritise },
	{ "priorityEvent", 1, scheduler_native_priority_event },
	{ "state", 0, scheduler_native_state },
	{ "setState", 1, scheduler_native_set_state },
	{ NULL, 0, NULL }
};

/* The natives of the prelude.  Constant for the life of the program. */
static const struct bind_group_native scheduler_prelude_natives[] = {
	{ "schedulerSupport", 1, scheduler_native_set_support }
};

/*
 * Adds the natives of the scheduler to the prelude's natives.
 */
int
bind_scheduler_natives(
	struct vm_realm *realm,
	struct vm_object *natives)
{
	struct vm_function *function;
	vm_value natives_value;
	size_t index;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	natives_value = vm_value_cell(natives);
	vm_pin_argument(realm->heap, &natives_value);

	/* Each native, as a method of the object. */
	status = 0;
	for (index = 0; status == 0 && index < sizeof(scheduler_prelude_natives) / sizeof(scheduler_prelude_natives[0]); index++) {
		status = js_builtin_function(realm, scheduler_prelude_natives[index].name, scheduler_prelude_natives[index].length, scheduler_prelude_natives[index].native, NULL, &function);
		if (status == 0)
			status = js_builtin_value(realm, vm_object_of(natives_value), scheduler_prelude_natives[index].name, vm_value_cell(function), JS_BUILTIN_METHOD);
	}

	/* Gives the slots back. */
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the prelude can give what the group uses. */
	return 0;
}

/*
 * Puts window.scheduler on the global object: an accessor, whose getter
 * makes the scheduler the first time and which window.c gives the setter
 * that replaces it.
 */
int
bind_scheduler_install(
	struct bind_window *window)
{
	struct vm_realm *realm;
	struct vm_function *getter;
	struct vm_accessor *accessor;
	vm_value held;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	realm = window->realm;
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &held);

	/* The getter. */
	error = js_builtin_function(realm, "get scheduler", 0, scheduler_get, NULL, &getter);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	held = vm_value_cell(getter);

	/* The accessor as the window's property. */
	accessor = vm_accessor_create(realm->heap, held, VM_VALUE_UNDEFINED);
	if (accessor == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	error = js_builtin_value(realm, realm->global, "scheduler", vm_value_cell(accessor),
	    VM_PROPERTY_ACCESSOR | VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the property is there. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Reports whether a scheduled task of the window waits (1) or none does
 * (0); a window that is gone has none.
 */
int
bind_scheduler_waits(
	const struct bind_window *window)
{
	/* A retired window runs nothing more. */
	if (window->detached)
		return 0;

	/* Succeeded: whether the queue holds a task. */
	return window->tasks.count != 0;
}

/*
 * Reports the task of the window that comes first, or NULL when none
 * waits.  The pointer is good until the queue changes.
 */
const struct bind_task *
bind_scheduler_first(
	const struct bind_window *window)
{
	/* An empty queue. */
	if (window->tasks.count == 0)
		return NULL;

	/* Succeeded: the top of the heap. */
	return wb_vector_at(&window->tasks, 0);
}

/*
 * Takes the first task of the window off its queue and runs it, then the
 * microtask checkpoint.  Returns 0, or a fatal error.  The queue must not
 * be empty.
 */
int
bind_scheduler_run_covered(
	struct vm_cover cover,
	struct bind_window *window)
{
	const struct bind_task *task;
	struct vm_realm *realm;
	vm_value run;
	vm_value this_value;
	vm_value kept_realm;
	vm_value returned;
	size_t mark;
	int status;

	/* The task, taken off the queue before anything can change it. */
	assert(window->tasks.count != 0);
	realm = window->realm;
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &run);
	vm_pin_local(realm->heap, &this_value);
	vm_pin_local(realm->heap, &kept_realm);
	vm_pin_local(realm->heap, &returned);
	task = wb_vector_at(&window->tasks, 0);
	run = task->run;
	scheduler_pop(window);

	/* Runs the group's function, which calls the page's and settles the promise. */
	this_value = VM_VALUE_UNDEFINED;
	if (realm->managed)
		vm_keep(&kept_realm, realm);
	status = vm_function_call_covered(cover, realm, &run, &this_value, NULL, 0U, &returned);

	/* The task's state was for its script alone: the microtasks it asked for have their own copy, and what runs next has none. */
	vm_set_task_state(realm->heap, VM_VALUE_UNDEFINED);
	status = bind_callback_status(window, status, "a scheduled task");
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The microtasks the task queued. */
	status = bind_checkpoint_covered(cover, window);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the task has run. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Marks the functions of a window's scheduled tasks and the prelude's
 * object the group uses.
 */
void
bind_scheduler_trace(
	struct vm_heap *heap,
	struct bind_window *window)
{
	struct bind_task *task;
	size_t index;

	/* Each waiting task's function. */
	for (index = 0; index < window->tasks.count; index++) {
		task = wb_vector_at(&window->tasks, index);
		vm_heap_visit_value(heap, &task->run);
	}

	/* What the prelude gave. */
	if (window->scheduler_support != NULL)
		VM_HEAP_TRACE_FIELD(heap, window->scheduler_support);
}

/*
 * Drops every scheduled task of a window (none runs any more); the
 * promises of the dropped tasks stay pending.
 */
void
bind_scheduler_drop(
	struct bind_window *window)
{
	window->tasks.count = 0;
}

/* The getter of window.scheduler: what the script group "scheduler" makes once for the window. */
static int
scheduler_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int error;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A window that has let its table go has none. */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	if (window == NULL || window->surface_groups == NULL)
		return 0;

	/* Asks the script group. */
	error = bind_surface_group_call(realm, "Scheduler", "__scheduler", NULL, 0U, result);
	if (error != 0)
		return error;

	/* Succeeded: window.scheduler. */
	return 0;
}

/* schedulerSupport(object): the built-ins of the prelude the group uses. */
static int
scheduler_native_set_support(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int status;

	UNUSED_PARAMETER(this_value);

	/* An object. */
	*result = VM_VALUE_UNDEFINED;
	if (!vm_value_is_object(js_argument(args, count, 0))) {
		status = vm_throw_type_error(realm, "schedulerSupport: the parameter is not an object.");
		return status;
	}

	/* Kept for the window's group; the window's trace marks it. */
	window = bind_window_of(realm);
	window->scheduler_support = vm_value_as_cell(args[0]);
	return 0;
}

/* support(): the built-ins the prelude gave. */
static int
scheduler_native_support(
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

	/* What schedulerSupport was given. */
	window = bind_window_of(realm);
	*result = VM_VALUE_UNDEFINED;
	if (window->scheduler_support != NULL)
		*result = vm_value_cell(window->scheduler_support);
	return 0;
}

/* enqueue(run, rank, group): queues a task, which run() carries out. */
static int
scheduler_native_enqueue(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_task task;
	vm_value run;
	uint32_t rank;
	uint32_t group;
	int callable;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The rank and the group, which the script gives as small numbers. */
	*result = VM_VALUE_UNDEFINED;
	status = vm_to_uint32(realm, js_argument(args, count, 1), &rank);
	if (status != 0)
		return status;
	status = vm_to_uint32(realm, js_argument(args, count, 2), &group);
	if (status != 0)
		return status;

	/* The function the task runs. */
	run = js_argument(args, count, 0);
	callable = vm_value_is_callable(run);
	if (!callable) {
		status = vm_throw_type_error(realm, "enqueue: the parameter is not a function.");
		return status;
	}

	/* A window that is gone, or a worker that closed itself, runs no more tasks. */
	window = bind_window_of(realm);
	if (window->detached || window->scope_closed)
		return 0;

	/* The task, in the order of the timers' sequence. */
	memset(&task, 0, sizeof(task));
	task.run = run;
	task.due = bind_window_current_time(window);
	task.sequence = window->next_sequence;
	task.rank = rank;
	task.group = group;
	status = scheduler_push(window, &task);
	if (status != 0)
		return status;

	/* Only a queued task takes a sequence number. */
	window->next_sequence++;
	return 0;
}

/* active(): whether the window still has its document (a task may be posted to it). */
static int
scheduler_native_active(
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

	/* A window that was taken out of its document is detached. */
	window = bind_window_of(realm);
	*result = vm_value_boolean(!window->detached);
	return 0;
}

/* reprioritise(group, rank): gives every waiting task of a group the rank of its new priority. */
static int
scheduler_native_reprioritise(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_task *task;
	struct bind_task moved;
	uint32_t group;
	uint32_t rank;
	size_t index;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The group and the new rank; no task is of the group 0. */
	*result = VM_VALUE_UNDEFINED;
	status = vm_to_uint32(realm, js_argument(args, count, 0), &group);
	if (status != 0)
		return status;
	status = vm_to_uint32(realm, js_argument(args, count, 1), &rank);
	if (status != 0)
		return status;
	if (group == 0U)
		return 0;

	/* Each task of the group takes the rank; a continuation stays one (the odd rank above its priority's). */
	window = bind_window_of(realm);
	for (index = 0; index < window->tasks.count; index++) {
		task = wb_vector_at(&window->tasks, index);
		if (task->group == group)
			task->rank = rank | (task->rank & 1U);
	}

	/* The heap is made again, the tasks keeping their sequence and so their order within a rank. */
	for (index = window->tasks.count / 2U; index > 0; index--) {
		moved = *(const struct bind_task *)wb_vector_at(&window->tasks, index - 1U);
		scheduler_sink(window, index - 1U, &moved);
	}
	return 0;
}

/* priorityEvent(init): this window's TaskPriorityChangeEvent of the type prioritychange. */
static int
scheduler_native_priority_event(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value arguments[2];
	vm_value new_target;
	uint32_t number;
	size_t mark;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	arguments[0] = VM_VALUE_UNDEFINED;
	arguments[1] = js_argument(args, count, 0);
	new_target = realm->new_target;
	vm_pin_local_values(realm->heap, arguments, 2U);
	vm_pin_local(realm->heap, &new_target);

	/* The interface, and the event's type. */
	status = bind_surface_number("TaskPriorityChangeEvent", &number);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = bind_string(realm, "prioritychange", &arguments[0]);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The event is made as new would make it, but for the interface's own prototype whatever called this. */
	realm->new_target = VM_VALUE_UNDEFINED;
	status = bind_surface_event_make(realm, number, arguments, 2U, result);
	realm->new_target = new_target;
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the event is made. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* state(): the state of the task whose script runs, undefined for none. */
static int
scheduler_native_state(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The engine carries it with each microtask. */
	*result = vm_task_state(realm->heap);

	/* Succeeded: the state is read. */
	return 0;
}

/* setState(value): the state the script that runs now, and the microtasks it asks for, have. */
static int
scheduler_native_set_state(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);

	/* The heap's trace marks what it holds. */
	*result = VM_VALUE_UNDEFINED;
	vm_set_task_state(realm->heap, js_argument(args, count, 0));

	/* Succeeded: the state is put. */
	return 0;
}

/* Whether a task runs before another: the higher rank, and the older one of the same rank. */
static int
scheduler_before(
	const struct bind_task *first,
	const struct bind_task *second)
{
	if (first->rank != second->rank)
		return first->rank > second->rank;
	return first->sequence < second->sequence;
}

/* Puts a task in the queue in its order.  Returns 0, or ENOMEM (nothing is added). */
static int
scheduler_push(
	struct bind_window *window,
	const struct bind_task *task)
{
	struct bind_task *queued;
	struct bind_task *parent;
	size_t index;
	int before;
	int status;

	/* The last place, from where it goes up past those that run after it. */
	status = wb_vector_push(&window->tasks, task);
	if (status != 0)
		return status;
	index = window->tasks.count - 1U;
	while (index != 0) {
		parent = wb_vector_at(&window->tasks, (index - 1U) / 2U);
		before = scheduler_before(task, parent);
		if (!before)
			break;
		queued = wb_vector_at(&window->tasks, index);
		*queued = *parent;
		index = (index - 1U) / 2U;
	}
	queued = wb_vector_at(&window->tasks, index);
	*queued = *task;

	/* Succeeded: the task waits its turn. */
	return 0;
}

/* Takes the first task off the queue; the last one fills its place and sinks to its own. */
static void
scheduler_pop(
	struct bind_window *window)
{
	struct bind_task last;

	last = *(const struct bind_task *)wb_vector_at(&window->tasks, window->tasks.count - 1U);
	wb_vector_pop(&window->tasks);
	if (window->tasks.count != 0)
		scheduler_sink(window, 0, &last);
}

/* Puts a task at a free place, sinking it past those below that run before it. */
static void
scheduler_sink(
	struct bind_window *window,
	size_t index,
	const struct bind_task *task)
{
	struct bind_task *queued;
	const struct bind_task *child;
	const struct bind_task *other;
	size_t next;
	int before;

	/* Down, past those that run before it. */
	for (;;) {
		next = 2U * index + 1U;
		if (next >= window->tasks.count)
			break;
		child = wb_vector_at(&window->tasks, next);
		if (next + 1U < window->tasks.count) {
			other = wb_vector_at(&window->tasks, next + 1U);
			before = scheduler_before(other, child);
			if (before) {
				next++;
				child = other;
			}
		}
		before = scheduler_before(child, task);
		if (!before)
			break;
		queued = wb_vector_at(&window->tasks, index);
		*queued = *child;
		index = next;
	}

	/* The task, at its place. */
	queued = wb_vector_at(&window->tasks, index);
	*queued = *task;
}
