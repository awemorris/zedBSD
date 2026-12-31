/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The webglcontextlost event.  A context's loss is noticed where the page's
 * calls end and where its picture or buffer is refused; a task of the window
 * that was queued then fires the event, once, on the context's canvas, its
 * element or OffscreenCanvas.
 *
 * The task's function is made with the context, so that noticing a loss makes
 * nothing in the heap and may come in the middle of a call.
 */

#include "bind/webgl-internal.h"

#include "bind/canvas-offscreen.h"
#include "bind/internal.h"
#include "js/js.h"

#include <errno.h>

static int webgl_loss_task(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int webgl_loss_tell(struct bind_window *window, struct bind_webgl *webgl);

/*
 * Makes the context's function that fires webglcontextlost, a task of the
 * context's window.  0, ENOMEM or VM_THROWN.
 */
int
bind_webgl_loss_task_make(
	struct vm_realm *realm,
	struct bind_webgl *webgl)
{
	struct vm_function *function;
	int status;

	/* The function, which the context keeps; storing it makes nothing. */
	status = js_builtin_function(realm, "webglcontextlost task", 0U, webgl_loss_task, NULL, &function);
	if (status != 0)
		return status;
	vm_write(realm->heap, &webgl->cell, &webgl->loss_task, vm_value_cell(function));

	/* Succeeded: the task's function is kept. */
	return 0;
}

/*
 * Starts the task of every record of the window's heap whose context went and
 * that was not told of, one task for each window.  A task that cannot be
 * queued is left to the next look.
 */
void
bind_webgl_loss_look(
	struct bind_window *window)
{
	struct webgl_record *record;
	int queued;
	int status;

	/* One record after another. */
	for (;;) {
		record = webgl_record_lost_take(window->realm->heap, &queued);
		if (record == NULL)
			return;

		/* A window's task tells of every record due for it. */
		if (queued)
			continue;
		status = bind_timer_start(record->window->realm, record->body->loss_task, 0.0, BIND_TIMER_OWN);
		if (status != 0) {
			record->loss_due = 0;
			record->loss_told = 0;
			return;
		}
	}
}

/*
 * Looks for losses when the context's is one not told of yet, which costs a
 * call of a context that is not lost one question to the layer.
 */
void
bind_webgl_loss_notice(
	struct bind_webgl *webgl)
{
	struct webgl_record *record;
	int lost;

	/* A closed context has no page to tell. */
	record = webgl->record;
	if (record == NULL)
		return;

	/* A loss not told of. */
	lost = webgl_context_lost(record->context);
	if (!lost || record->loss_told)
		return;
	bind_webgl_loss_look(record->window);
}

/* The window's task: fires webglcontextlost on each context due, unless the window was detached. */
static int
webgl_loss_task(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_webgl *webgl;
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A window that is gone hears nothing. */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	if (window->detached)
		return 0;

	/* One context after another; a listener may close any of them meanwhile. */
	for (;;) {
		webgl = webgl_record_due_take(window);
		if (webgl == NULL)
			break;
		status = webgl_loss_tell(window, webgl);
		if (status != 0)
			return status;
	}

	/* Succeeded: every loss due was told. */
	return 0;
}

/* Fires webglcontextlost, cancelable and with no message, on a context's canvas. */
static int
webgl_loss_tell(
	struct bind_window *window,
	struct bind_webgl *webgl)
{
	struct bind_event *event;
	struct vm_heap *heap;
	vm_value body;
	vm_value target;
	vm_value value;
	size_t mark;
	int canceled;
	int status;

	/* Keeps in slots the context, its canvas's object and the event, over calls that may collect. */
	heap = window->realm->heap;
	mark = vm_pin_enter(heap);
	body = vm_value_cell(&webgl->cell);
	target = VM_VALUE_UNDEFINED;
	value = VM_VALUE_UNDEFINED;
	vm_pin_local(heap, &body);
	vm_pin_local(heap, &target);
	vm_pin_local(heap, &value);

	/* The canvas: the element's object, or the OffscreenCanvas. */
	if (webgl->element != NULL) {
		status = bind_wrap(window, &webgl->element->node, &target);
		if (status != 0)
			return vm_pin_return(heap, mark, status);
	} else {
		target = vm_value_cell(webgl->offscreen->object);
	}

	/* The event, fired; canceling it asks for a restoring, which no context has. */
	status = bind_surface_webgl_event(window, "webglcontextlost", 1, "", &value, &event);
	if (status == 0)
		status = bind_dispatch(window, target, value, &canceled);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* Succeeded: the page was told. */
	return vm_pin_return(heap, mark, 0);
}
