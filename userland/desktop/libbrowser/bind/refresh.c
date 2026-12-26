/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The declarative refresh of a document: a meta element's Refresh pragma and a response's Refresh header.
 *
 * The text is handed to the prelude's hook (history.js), which reads it, starts the timer from the end of the
 * document's load and navigates the window.  The hook runs as a task of the window, so that the document's URL and
 * base are those of the whole document; the end of the load is told to it by a task with no text.  A document whose
 * sandbox forbids scripts (the automatic features) does not refresh.  A navigation that leaves the document, and
 * stopping its loading, drop the refresh.
 */

#include "bind/internal.h"
#include "js/js.h"

#include <errno.h>
#include <string.h>

static int refresh_task(struct bind_window *window, vm_value content);

/*
 * Queues the declarative refresh of a window's document from the text of a Refresh pragma or header.
 *
 * content is UTF-8.  A window whose prelude gave no hook, or whose sandbox forbids scripts, does nothing.
 * Returns 0, or ENOMEM.
 */
int
bind_refresh(
	struct bind_window *window,
	const char *content,
	size_t length)
{
	struct vm_string *string;
	int error;

	/* Nothing runs without the prelude's hook, or in a sandbox that forbids the automatic features. */
	if (window->refresh_hook == NULL || (window->sandbox & BIND_SANDBOX_SCRIPTS) != 0)
		return 0;

	/* The hook's argument is the content as a string. */
	string = vm_string_from_utf8(window->realm->heap, content, length);
	if (string == NULL)
		return ENOMEM;
	error = refresh_task(window, vm_value_cell(string));
	if (error != 0)
		return error;

	/* Succeeded: the refresh is queued, and hears when the load has completed. */
	window->refresh_queued = 1;
	return 0;
}

/*
 * Tells a window's queued refresh that its document's load has completed.  Returns 0, or ENOMEM.
 */
int
bind_refresh_loaded(
	struct bind_window *window)
{
	int error;

	/* The task with no content, after the ones that carried it. */
	error = refresh_task(window, VM_VALUE_NULL);
	return error;
}

/*
 * Drops the declarative refresh a window's document waits to run, and any it would still start: the document is
 * being left for another one, or its loading was stopped.
 */
void
bind_window_drop_refresh(
	struct bind_window *window)
{
	/* The document does not refresh from now on. */
	window->refresh_dropped = 1;
}

/* Queues a task of the window that calls the prelude's refresh hook with a content (null: the load has completed). */
static int
refresh_task(
	struct bind_window *window,
	vm_value content)
{
	struct bind_timer task;
	vm_value arguments;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &arguments);
	vm_pin_argument(window->realm->heap, &content);

	/* The hook's argument, in an array. */
	error = js_builtin_array(window->realm, &content, 1U, &arguments);
	if (error != 0) {
		vm_pin_leave(window->realm->heap, mark);
		return error;
	}

	/* The task, in the window's next round of timers (the identifier 0 is no timer's: no script can cancel it). */
	memset(&task, 0, sizeof(task));
	task.id = 0U;
	task.due = bind_window_current_time(window);
	task.sequence = window->next_sequence;
	task.callback = vm_value_cell(window->refresh_hook);
	task.arguments = arguments;
	error = bind_timer_push(window, &task);
	if (error != 0) {
		vm_pin_leave(window->realm->heap, mark);
		return error;
	}
	window->next_sequence++;

	/* Succeeded: the refresh is queued. */
	vm_pin_leave(window->realm->heap, mark);
	return 0;
}
