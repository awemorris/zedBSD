/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The webglcontextlost and webglcontextrestored events.  A context's loss is
 * noticed where the page's calls end and where its picture or buffer is
 * refused; a task of the window that was queued then fires webglcontextlost,
 * once, on the context's canvas, its element or OffscreenCanvas.
 *
 * A context the page lost itself (loseContext) whose webglcontextlost it
 * canceled may be asked back (restoreContext): a later task makes it anew
 * and fires webglcontextrestored.  A lost device's context is never made
 * again.
 *
 * A device lost is the doing of a page's work, or may be: its window is given
 * no more contexts, its site none until a top-level page of the site is loaded
 * again, and after a second loss none for the rest of the process (the sites
 * of gpu/session.h, which the other GPU sessions share).  A context refused,
 * or one that cannot be made, is told by webglcontextcreationerror.
 *
 * The task's function is made with the context, so that noticing a loss makes
 * nothing in the heap and may come in the middle of a call.
 */

#include "bind/webgl-internal.h"

#include "bind/canvas-offscreen.h"
#include "bind/internal.h"
#include "gpu/session.h"
#include "js/js.h"

#include <errno.h>

static int webgl_loss_task(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int webgl_loss_tell(struct bind_window *window, struct bind_webgl *webgl);
static int webgl_restore_tell(struct bind_window *window, struct webgl_record *record);
static void webgl_restore_start(struct webgl_record *record);
static int webgl_event_fire(struct bind_window *window, struct dom_element *element, struct canvas_offscreen *offscreen, const char *type, int cancelable, const char *message, int *canceled);

/*
 * Makes the function of the context's task of losses and restores, which the
 * window's timers run.  0, ENOMEM or VM_THROWN.
 */
int
bind_webgl_loss_task_make(
	struct vm_realm *realm,
	struct bind_webgl *webgl)
{
	struct vm_function *function;
	int status;

	/* The function, which the context keeps; storing it makes nothing. */
	status = js_builtin_function(realm, "webglcontext task", 0U, webgl_loss_task, NULL, &function);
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
	int device;
	int status;

	/* One record after another. */
	for (;;) {
		record = webgl_record_lost_take(window->realm->heap, &queued);
		if (record == NULL)
			return;

		/* A device lost refuses its window and counts against its site. */
		device = webgl_context_device_lost(record->context);
		if (device)
			bind_webgl_loss_count(record->window);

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

/*
 * restoreContext: asks for the lost context back.  Asked while
 * webglcontextlost of the page's own loss is delivered, it waits for the end
 * of the delivery, where the canceling is known.  0, or EINVAL for a context
 * that is not lost or may not be restored.
 */
int
bind_webgl_restore_ask(
	struct bind_webgl *webgl)
{
	struct webgl_record *record;
	int lost;
	int device;

	/* Only a lost context is restored. */
	record = webgl->record;
	if (record == NULL)
		return 0;
	lost = webgl_context_lost(record->context);
	if (!lost)
		return EINVAL;

	/* A lost device's context is never made again, nor one of a window that lost one. */
	device = webgl_context_device_lost(record->context);
	if (device || record->window->webgl_refused)
		return EINVAL;

	/* Decided when the delivery ends. */
	if (record->telling && record->by_page) {
		record->restore_due = 1;
		return 0;
	}

	/* A loss the page canceled; asking twice restores once. */
	if (!record->restorable)
		return EINVAL;
	if (record->restore_due)
		return 0;
	record->restore_due = 1;
	webgl_restore_start(record);

	/* Succeeded: a later task makes the context. */
	return 0;
}

/*
 * Why the window's page or its site is given no context now: a sentence for
 * the page, or NULL when it may have one.
 */
const char *
bind_webgl_refused(
	const struct bind_window *window)
{
	char origin[WEBGL_ORIGIN_TEXT];
	int banned;
	int refused;

	/* The site's record in the process's table. */
	bind_gpu_origin_write(window, origin, sizeof(origin));
	banned = gpu_session_banned(origin);
	if (banned)
		return "WebGL is off for this site after the GPU was reset twice.";

	/* The window that lost, or the site until a page of it is loaded again. */
	refused = gpu_session_refused(origin);
	if (window->webgl_refused || refused)
		return "WebGL is off for this page after the GPU was reset.";

	/* Succeeded: it may have one. */
	return NULL;
}

/*
 * Notes that a context of the window's was lost with its device.  The window
 * is refused, and its site is counted one loss, but not again while it is
 * refused: the same reset takes the sessions of every page of the site.
 */
void
bind_webgl_loss_count(
	struct bind_window *window)
{
	char origin[WEBGL_ORIGIN_TEXT];
	int refused;

	window->webgl_refused = 1;

	/* The site's loss, once. */
	bind_gpu_origin_write(window, origin, sizeof(origin));
	refused = gpu_session_refused(origin);
	if (!refused)
		gpu_session_blame(origin);
}

/*
 * A top-level page of the window's origin was loaded, which lifts the refusal
 * of its site's first loss; a second loss stays.  The table keeps sites, not
 * pages, so that this page's load lifts it for the site's other tabs too.
 */
void
bind_webgl_page_loaded(
	struct bind_window *window)
{
	char origin[WEBGL_ORIGIN_TEXT];

	bind_gpu_origin_write(window, origin, sizeof(origin));
	gpu_session_forgive(origin);
}

/*
 * Fires webglcontextcreationerror, cancelable, with the reason as its
 * statusMessage, on the canvas a context was asked of.  0, ENOMEM or
 * VM_THROWN.
 */
int
bind_webgl_creation_error(
	struct vm_realm *realm,
	struct dom_element *element,
	struct canvas_offscreen *offscreen,
	const char *reason)
{
	struct bind_window *window;
	int canceled;
	int status;

	/* The event, fired before getContext returns. */
	window = bind_window_of(realm);
	status = webgl_event_fire(window, element, offscreen, "webglcontextcreationerror", 1, reason, &canceled);

	/* Succeeded or thrown: the page was told. */
	return status;
}

/*
 * The window's task: restores the contexts asked back, then fires
 * webglcontextlost on each context due, unless the window was detached.  The
 * restores go first, so that one asked while a loss is told comes with a
 * later task.
 */
static int
webgl_loss_task(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct webgl_record *record;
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
		record = webgl_record_restore_take(window);
		if (record == NULL)
			break;
		status = webgl_restore_tell(window, record);
		if (status != 0)
			return status;
	}

	/* The losses due, the same way. */
	for (;;) {
		webgl = webgl_record_due_take(window);
		if (webgl == NULL)
			break;
		status = webgl_loss_tell(window, webgl);
		if (status != 0)
			return status;
	}

	/* Succeeded: every restore and loss due was told. */
	return 0;
}

/* Fires webglcontextlost, cancelable, on a context's canvas; canceling it lets the page ask its own loss back. */
static int
webgl_loss_tell(
	struct bind_window *window,
	struct bind_webgl *webgl)
{
	struct webgl_record *record;
	struct vm_heap *heap;
	vm_value body;
	size_t mark;
	int canceled;
	int device;
	int status;

	/* Keeps the context in a slot: its record is read again after the event. */
	heap = window->realm->heap;
	mark = vm_pin_enter(heap);
	body = vm_value_cell(&webgl->cell);
	vm_pin_argument(heap, &body);

	/* The event, with a restoreContext of its listeners held until it ends. */
	record = webgl->record;
	if (record != NULL)
		record->telling = 1;
	canceled = 0;
	status = webgl_event_fire(window, webgl->element, webgl->offscreen, "webglcontextlost", 1, "", &canceled);

	/* The record, unless a listener closed the context. */
	record = webgl->record;
	if (record == NULL)
		return vm_pin_return(heap, mark, status);
	record->telling = 0;

	/* Restorable when the page canceled its own loss and the device is there. */
	device = webgl_context_device_lost(record->context);
	record->restorable = 0;
	if (status == 0 && canceled && record->by_page && !device)
		record->restorable = 1;

	/* A restore asked during the event starts now, or is dropped. */
	if (record->restore_due && record->restorable)
		webgl_restore_start(record);
	else
		record->restore_due = 0;

	/* Succeeded or thrown: the page was told. */
	return vm_pin_return(heap, mark, status);
}

/* Makes one context anew and fires webglcontextrestored on its canvas; one that cannot be made stays lost. */
static int
webgl_restore_tell(
	struct bind_window *window,
	struct webgl_record *record)
{
	struct bind_webgl *webgl;
	struct vm_heap *heap;
	vm_value body;
	char line[256];
	size_t mark;
	int canceled;
	int error;
	int status;

	/* Keeps the context in a slot over the making and the event. */
	webgl = record->body;
	heap = window->realm->heap;
	mark = vm_pin_enter(heap);
	body = vm_value_cell(&webgl->cell);
	vm_pin_argument(heap, &body);

	/* A new context in the record; why one cannot be made is told as a creation error. */
	error = webgl_record_restore(record, line, sizeof(line));
	if (error != 0) {
		status = webgl_event_fire(window, webgl->element, webgl->offscreen, "webglcontextcreationerror", 1, line, &canceled);
		return vm_pin_return(heap, mark, status);
	}

	/* The event, which cannot be canceled. */
	status = webgl_event_fire(window, webgl->element, webgl->offscreen, "webglcontextrestored", 0, "", &canceled);

	/* Succeeded or thrown: the page was told. */
	return vm_pin_return(heap, mark, status);
}

/* Queues the window's task for a restore; one that cannot be queued is dropped. */
static void
webgl_restore_start(
	struct webgl_record *record)
{
	int status;

	status = bind_timer_start(record->window->realm, record->body->loss_task, 0.0, BIND_TIMER_OWN);
	if (status != 0)
		record->restore_due = 0;
}

/* Fires a WebGL context event on a canvas: an element's, or an OffscreenCanvas's. */
static int
webgl_event_fire(
	struct bind_window *window,
	struct dom_element *element,
	struct canvas_offscreen *offscreen,
	const char *type,
	int cancelable,
	const char *message,
	int *canceled)
{
	struct bind_event *event;
	struct vm_heap *heap;
	vm_value target;
	vm_value value;
	size_t mark;
	int status;

	/* Keeps in slots the canvas's object and the event, over calls that may collect. */
	heap = window->realm->heap;
	mark = vm_pin_enter(heap);
	target = VM_VALUE_UNDEFINED;
	value = VM_VALUE_UNDEFINED;
	vm_pin_local(heap, &target);
	vm_pin_local(heap, &value);

	/* The canvas: the element's object, or the OffscreenCanvas. */
	if (element != NULL) {
		status = bind_wrap(window, &element->node, &target);
		if (status != 0)
			return vm_pin_return(heap, mark, status);
	} else {
		target = vm_value_cell(offscreen->object);
	}

	/* The event, fired. */
	status = bind_surface_webgl_event(window, type, cancelable, message, &value, &event);
	if (status == 0)
		status = bind_dispatch(window, target, value, canceled);

	/* Succeeded or thrown: it was fired. */
	return vm_pin_return(heap, mark, status);
}
