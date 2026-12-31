/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The promises of WebGPU: every one a page waits for is settled in a task of
 * its own, one task for each answer, so the microtasks between two answers run
 * as in other browsers.
 *
 * A window keeps the waits that have no answer yet and the ones whose answer
 * came, in order.  Each answer asks for one timer of the browser's own, which
 * settles the first of the queue; a wait that needs no answer (a request
 * refused before it reaches the GPU) goes to the queue at once, and so does an
 * event that answers no promise (an uncaptured error), in the order it came.  A promise of
 * an event that may never come (a device's loss) is kept in a row apart, and
 * goes to the queue when it comes.  An unmap or a destroy takes a map's wait
 * off either list and rejects its promise at once.  A window that goes
 * discards its waits and rows, whose promises wait for ever.
 */

#include "bind/webgpu-internal.h"

#include "js/builtin.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

static int gpu_wait_task(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static void gpu_waits_append(struct gpu_waits *waits, struct gpu_wait *wait);
static struct gpu_wait *gpu_waits_take_first(struct gpu_waits *waits);
static void gpu_waits_remove(struct gpu_waits *waits, const struct gpu_wait *wait);
static void gpu_wait_free(struct gpu_wait *wait);
static void gpu_waits_trace(struct vm_heap *heap, const struct gpu_waits *waits);

/*
 * Makes a promise of a realm's window that settle settles when the record's
 * answer of the number comes; with no record it is settled in a task at once.
 * A window that went keeps no wait.  0, ENOMEM or VM_THROWN.
 */
int
gpu_wait_add(
	struct vm_realm *realm,
	struct gpu_record *record,
	uint64_t number,
	vm_value subject,
	gpu_wait_function *settle,
	vm_value *promise)
{
	struct gpu_window *held;
	struct gpu_wait *wait;
	vm_value kept;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	kept = subject;
	vm_pin_argument(realm->heap, &kept);
	held = gpu_window_of(bind_window_of(realm));
	if (held == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	error = vm_promise_create(realm, NULL, promise);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* A window that went waits for ever. */
	if (held->forgotten)
		return vm_pin_return(realm->heap, mark, 0);

	/* The wait, on the list its window's trace reads before anything more is allocated. */
	wait = calloc(1U, sizeof(*wait));
	if (wait == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	wait->record = record;
	wait->record_number = record == NULL ? 0U : record->number;
	wait->number = number;
	wait->settle = settle;
	wait->promise = *promise;
	wait->subject = kept;
	error = wb_static_mutex_lock(&webgpu_lock);
	if (error != 0) {
		free(wait);
		return vm_pin_return(realm->heap, mark, ENOMEM);
	}
	if (record != NULL)
		gpu_waits_append(&held->pending, wait);
	else
		gpu_waits_append(&held->arrived, wait);
	wb_static_mutex_unlock(&webgpu_lock);

	/* A task for one that waits for no answer; one that cannot be asked for now is asked for at the next round. */
	if (record == NULL)
		(void)gpu_wait_schedule(held);

	/* Succeeded: the promise waits. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Takes the wait of a record's number off a window, whether its answer came or
 * not, and keeps its promise for gpu_wait_reject_aborted.  0 or ENOENT.
 */
int
gpu_wait_abort(
	struct gpu_window *held,
	struct gpu_record *record,
	uint64_t number)
{
	struct gpu_wait *wait;
	int pending;
	int error;

	/* The window's waits, those waiting for an answer first. */
	error = wb_static_mutex_lock(&webgpu_lock);
	if (error != 0)
		return ENOENT;
	pending = 1;
	wait = held->pending.first;
	while (wait != NULL && (wait->record_number != record->number || wait->number != number))
		wait = wait->next;
	if (wait != NULL) {
		gpu_waits_remove(&held->pending, wait);
	} else {
		pending = 0;
		wait = held->arrived.first;
		while (wait != NULL && (wait->record_number != record->number || wait->number != number))
			wait = wait->next;
		if (wait != NULL)
			gpu_waits_remove(&held->arrived, wait);
	}
	if (wait != NULL)
		gpu_waits_append(&held->aborted, wait);
	wb_static_mutex_unlock(&webgpu_lock);
	if (wait == NULL)
		return ENOENT;

	/* The client hears the page settled one it still waited for. */
	if (pending && record->client != NULL)
		webgpu_client_settle(record->client, number);
	wait->record = NULL;

	/* Succeeded: the caller rejects it once the client is done with. */
	return 0;
}

/*
 * Rejects the promises that were aborted, each with an AbortError of the
 * window's realm.  0, ENOMEM or VM_THROWN.
 */
int
gpu_wait_reject_aborted(
	struct gpu_window *held)
{
	struct vm_realm *realm;
	struct gpu_wait *wait;
	vm_value promise;
	size_t mark;
	int error;

	/* One at a time, the others staying on the list the trace reads. */
	realm = held->window->realm;
	for (;;) {
		error = wb_static_mutex_lock(&webgpu_lock);
		if (error != 0)
			return ENOMEM;
		wait = gpu_waits_take_first(&held->aborted);
		wb_static_mutex_unlock(&webgpu_lock);
		if (wait == NULL)
			break;
		mark = vm_pin_enter(realm->heap);
		promise = wait->promise;
		vm_pin_argument(realm->heap, &promise);
		gpu_wait_free(wait);
		error = gpu_reject_dom(realm, promise, "AbortError", "Failed to execute 'mapAsync' on 'GPUBuffer': The buffer was unmapped or destroyed.");
		error = vm_pin_return(realm->heap, mark, error);
		if (error != 0)
			return error;
	}

	/* Succeeded: every one is rejected. */
	return 0;
}

/*
 * Tells whether a window waits for as many promises as one may.
 */
int
gpu_wait_full(
	const struct gpu_window *held)
{
	return held->pending.count + held->arrived.count >= GPU_WAITS_MOST;
}

/*
 * Keeps a promise until an event of its subject comes (gpu_wait_row_arrive),
 * in the window of a realm; a row is no work to wait for.  A window that went
 * keeps none.  0 or ENOMEM.
 */
int
gpu_wait_row_add(
	struct vm_realm *realm,
	vm_value subject,
	gpu_wait_function *settle,
	vm_value promise)
{
	struct gpu_window *held;
	struct gpu_wait *wait;
	int error;

	/* The window's state, made already for any object of WebGPU. */
	held = gpu_window_of(bind_window_of(realm));
	if (held == NULL)
		return ENOMEM;
	if (held->forgotten)
		return 0;

	/* The row, which the window's trace reads from here on. */
	wait = calloc(1U, sizeof(*wait));
	if (wait == NULL)
		return ENOMEM;
	wait->settle = settle;
	wait->promise = promise;
	wait->subject = subject;
	error = wb_static_mutex_lock(&webgpu_lock);
	if (error != 0) {
		free(wait);
		return ENOMEM;
	}
	gpu_waits_append(&held->rows, wait);
	wb_static_mutex_unlock(&webgpu_lock);

	/* Succeeded: the row waits. */
	return 0;
}

/*
 * Moves the rows of a subject in every window of a heap to their queues, whose
 * tasks the next round asks for.
 */
void
gpu_wait_row_arrive(
	const struct vm_heap *heap,
	vm_value subject)
{
	struct gpu_window *held;
	struct gpu_wait *wait;
	struct gpu_wait *next;
	int error;

	/* Each window's rows, under the lock. */
	error = wb_static_mutex_lock(&webgpu_lock);
	if (error != 0)
		return;
	for (held = gpu_windows; held != NULL; held = held->next) {
		if (held->heap != heap)
			continue;
		for (wait = held->rows.first; wait != NULL; wait = next) {
			next = wait->next;
			if (vm_object_of(wait->subject) != vm_object_of(subject))
				continue;
			gpu_waits_remove(&held->rows, wait);
			gpu_waits_append(&held->arrived, wait);
		}
	}
	wb_static_mutex_unlock(&webgpu_lock);
}

/*
 * Puts a task of an event that answers no promise at the end of a window's
 * queue, with the event's text and data, which are taken also when this fails.
 * A window that went, or one whose queue is full, drops it.  0 or ENOMEM.
 */
int
gpu_wait_post(
	struct gpu_window *held,
	vm_value subject,
	gpu_wait_function *settle,
	struct webgpu_event *event)
{
	struct gpu_wait *wait;
	int full;
	int error;

	/* Nothing to do in a window that went, and no more than a window may wait for. */
	full = gpu_wait_full(held);
	if (held->forgotten || full) {
		free(event->text);
		free(event->data);
		return 0;
	}

	/* The wait, which the window's trace reads from here on; the round asks for its task. */
	wait = calloc(1U, sizeof(*wait));
	if (wait == NULL) {
		free(event->text);
		free(event->data);
		return ENOMEM;
	}
	wait->settle = settle;
	wait->promise = VM_VALUE_UNDEFINED;
	wait->subject = subject;
	wait->event = *event;
	wait->has_event = 1U;
	error = wb_static_mutex_lock(&webgpu_lock);
	if (error != 0) {
		gpu_wait_free(wait);
		return ENOMEM;
	}
	gpu_waits_append(&held->arrived, wait);
	wb_static_mutex_unlock(&webgpu_lock);

	/* Succeeded: the task is to come. */
	return 0;
}

/*
 * Rejects a promise with a DOMException of the realm, in a task.  0, ENOMEM
 * or VM_THROWN.
 */
int
gpu_reject_dom(
	struct vm_realm *realm,
	vm_value promise,
	const char *name,
	const char *message)
{
	vm_value reason;
	vm_value kept;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	kept = promise;
	vm_pin_argument(realm->heap, &kept);
	vm_pin_local(realm->heap, &reason);

	/* The exception, taken off the realm, is the reason. */
	error = bind_throw_dom(realm, name, message);
	if (error != VM_THROWN)
		return vm_pin_return(realm->heap, mark, error);
	reason = realm->exception;
	realm->exception = VM_VALUE_UNDEFINED;
	error = vm_promise_reject(realm, kept, reason);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the promise is rejected. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Makes a promise rejected with a reason.  0, ENOMEM or VM_THROWN.
 */
int
gpu_rejected(
	struct vm_realm *realm,
	vm_value reason,
	vm_value *promise)
{
	vm_value kept;
	size_t mark;
	int error;

	/* The promise, with the reason kept while it is made. */
	mark = vm_pin_enter(realm->heap);
	kept = reason;
	vm_pin_argument(realm->heap, &kept);
	error = vm_promise_create(realm, NULL, promise);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = vm_promise_reject(realm, *promise, kept);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the rejected promise. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Turns what an operation that gives a promise threw into its rejection; any
 * other status is given back as it came.
 */
int
gpu_rejected_thrown(
	struct vm_realm *realm,
	int status,
	vm_value *promise)
{
	vm_value reason;
	size_t mark;
	int error;

	/* Only a throw becomes a rejection. */
	if (status != VM_THROWN)
		return status;

	/* What was thrown is no longer the realm's exception. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &reason);
	reason = realm->exception;
	realm->exception = VM_VALUE_UNDEFINED;
	error = gpu_rejected(realm, reason, promise);

	/* Reports the rejecting. */
	return vm_pin_return(realm->heap, mark, error);
}

/*
 * Gives the pending wait of a record's number and the window it is of, or
 * NULL.
 */
struct gpu_wait *
gpu_wait_find(
	struct gpu_record *record,
	uint64_t number,
	struct gpu_window **owner)
{
	struct gpu_window *held;
	struct gpu_wait *wait;
	int error;

	/* Every window's pending waits of the record. */
	error = wb_static_mutex_lock(&webgpu_lock);
	if (error != 0)
		return NULL;
	wait = NULL;
	for (held = gpu_windows; held != NULL; held = held->next) {
		if (held->heap != record->heap)
			continue;
		wait = held->pending.first;
		while (wait != NULL && (wait->record != record || wait->number != number))
			wait = wait->next;
		if (wait != NULL)
			break;
	}
	wb_static_mutex_unlock(&webgpu_lock);

	/* Succeeded: the wait and its window. */
	if (wait != NULL)
		*owner = held;
	return wait;
}

/*
 * Moves a pending wait whose answer came to the queue of its window, which
 * takes the event's text and data.
 */
void
gpu_wait_arrive(
	struct gpu_window *held,
	struct gpu_wait *wait,
	struct webgpu_event *event)
{
	int error;

	/* From the pending list to the queue's end. */
	error = wb_static_mutex_lock(&webgpu_lock);
	if (error != 0) {
		free(event->text);
		free(event->data);
		return;
	}
	gpu_waits_remove(&held->pending, wait);
	wait->record = NULL;
	wait->event = *event;
	wait->has_event = 1U;
	gpu_waits_append(&held->arrived, wait);
	wb_static_mutex_unlock(&webgpu_lock);
}

/*
 * Asks for a task for every answer of a window's queue that has none yet.  0
 * or ENOMEM, with the rest asked for at a later round.
 */
int
gpu_wait_schedule(
	struct gpu_window *held)
{
	struct vm_realm *realm;
	struct vm_function *function;
	int error;

	/* A window that went has no queue. */
	if (held->forgotten)
		return 0;
	realm = held->window->realm;

	/* The function the tasks call, made once. */
	if (held->arrived.count > held->scheduled && held->task == VM_VALUE_UNDEFINED) {
		error = js_builtin_function(realm, "webgpu-task", 0U, gpu_wait_task, NULL, &function);
		if (error != 0)
			return error;
		held->task = vm_value_cell(function);
	}

	/* One timer for each answer. */
	while (held->arrived.count > held->scheduled) {
		error = bind_timer_start(realm, held->task, 0.0, BIND_TIMER_OWN);
		if (error != 0)
			return error;
		held->scheduled++;
	}

	/* Succeeded: every answer has its task. */
	return 0;
}

/*
 * Discards every wait of a window that goes; their promises wait for ever.
 */
void
gpu_wait_discard(
	struct gpu_window *held)
{
	struct gpu_wait *wait;
	int error;

	/* The pending ones, which the client is told the page let go. */
	for (;;) {
		error = wb_static_mutex_lock(&webgpu_lock);
		if (error != 0)
			return;
		wait = gpu_waits_take_first(&held->pending);
		wb_static_mutex_unlock(&webgpu_lock);
		if (wait == NULL)
			break;
		if (wait->record != NULL && wait->record->client != NULL)
			webgpu_client_settle(wait->record->client, wait->number);
		gpu_wait_free(wait);
	}

	/* The answered ones. */
	for (;;) {
		error = wb_static_mutex_lock(&webgpu_lock);
		if (error != 0)
			return;
		wait = gpu_waits_take_first(&held->arrived);
		wb_static_mutex_unlock(&webgpu_lock);
		if (wait == NULL)
			break;
		gpu_wait_free(wait);
	}
	held->scheduled = 0U;

	/* The aborted ones that were not rejected. */
	for (;;) {
		error = wb_static_mutex_lock(&webgpu_lock);
		if (error != 0)
			return;
		wait = gpu_waits_take_first(&held->aborted);
		wb_static_mutex_unlock(&webgpu_lock);
		if (wait == NULL)
			break;
		gpu_wait_free(wait);
	}

	/* The rows. */
	for (;;) {
		error = wb_static_mutex_lock(&webgpu_lock);
		if (error != 0)
			return;
		wait = gpu_waits_take_first(&held->rows);
		wb_static_mutex_unlock(&webgpu_lock);
		if (wait == NULL)
			break;
		gpu_wait_free(wait);
	}
}

/*
 * Marks the promises and subjects of a window's waits.
 */
void
gpu_wait_trace(
	struct vm_heap *heap,
	struct gpu_window *held)
{
	gpu_waits_trace(heap, &held->pending);
	gpu_waits_trace(heap, &held->arrived);
	gpu_waits_trace(heap, &held->rows);
	gpu_waits_trace(heap, &held->aborted);
}

/* The task of one answer: settles the first wait of its window's queue. */
static int
gpu_wait_task(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct gpu_window *held;
	struct gpu_wait *wait;
	vm_value promise;
	vm_value subject;
	size_t mark;
	int error;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The window's next answer; a window that went has none. */
	*result = VM_VALUE_UNDEFINED;
	held = bind_window_of(realm)->webgpu;
	if (held == NULL)
		return 0;
	if (held->scheduled != 0U)
		held->scheduled--;
	error = wb_static_mutex_lock(&webgpu_lock);
	if (error != 0)
		return 0;
	wait = gpu_waits_take_first(&held->arrived);
	wb_static_mutex_unlock(&webgpu_lock);
	if (wait == NULL)
		return 0;

	/* The values are kept in slots, as the wait is off the list the trace reads. */
	mark = vm_pin_enter(realm->heap);
	promise = wait->promise;
	subject = wait->subject;
	vm_pin_argument(realm->heap, &promise);
	vm_pin_argument(realm->heap, &subject);

	/* Settled, which may run script; what the event still holds goes after. */
	error = wait->settle(realm, wait->has_event ? &wait->event : NULL, subject, promise);
	gpu_wait_free(wait);

	/* Reports what settling did. */
	return vm_pin_return(realm->heap, mark, error);
}

/* Puts a wait at the end of a list. */
static void
gpu_waits_append(
	struct gpu_waits *waits,
	struct gpu_wait *wait)
{
	/* After the last one. */
	wait->next = NULL;
	if (waits->last != NULL)
		waits->last->next = wait;
	else
		waits->first = wait;
	waits->last = wait;
	waits->count++;
}

/* Takes the first wait off a list, or NULL. */
static struct gpu_wait *
gpu_waits_take_first(
	struct gpu_waits *waits)
{
	struct gpu_wait *wait;

	/* The head. */
	wait = waits->first;
	if (wait == NULL)
		return NULL;
	gpu_waits_remove(waits, wait);

	/* Succeeded: the wait, off the list. */
	return wait;
}

/* Takes a wait off the list it is on. */
static void
gpu_waits_remove(
	struct gpu_waits *waits,
	const struct gpu_wait *wait)
{
	struct gpu_wait **link;
	struct gpu_wait *previous;

	/* The link that leads to it, and what comes before. */
	previous = NULL;
	link = &waits->first;
	while (*link != NULL && *link != wait) {
		previous = *link;
		link = &(*link)->next;
	}
	if (*link == NULL)
		return;
	*link = wait->next;
	if (waits->last == wait)
		waits->last = previous;
	waits->count--;
}

/* Frees a wait and what its event holds. */
static void
gpu_wait_free(
	struct gpu_wait *wait)
{
	/* An event that never came is all zero. */
	free(wait->event.text);
	free(wait->event.data);
	free(wait);
}

/* Marks the promises and subjects of a list. */
static void
gpu_waits_trace(
	struct vm_heap *heap,
	const struct gpu_waits *waits)
{
	struct gpu_wait *wait;

	/* Each wait's two values. */
	for (wait = waits->first; wait != NULL; wait = wait->next) {
		vm_heap_visit_value(heap, &wait->promise);
		vm_heap_visit_value(heap, &wait->subject);
	}
}
