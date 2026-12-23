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
 * base are those of the whole document.  A document whose sandbox forbids scripts (the automatic features) does
 * not refresh.
 */

#include "bind/internal.h"
#include "js/js.h"

#include <errno.h>
#include <string.h>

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
	struct bind_timer task;
	vm_value value;
	vm_value arguments;
	int error;

	/* Nothing runs without the prelude's hook, or in a sandbox that forbids the automatic features. */
	if (window->refresh_hook == NULL || (window->sandbox & BIND_SANDBOX_SCRIPTS) != 0)
		return 0;

	/* The hook's argument is the content as a string, in an array. */
	string = vm_string_from_utf8(window->realm->heap, content, length);
	if (string == NULL)
		return ENOMEM;
	value = vm_value_cell(string);
	error = js_builtin_array(window->realm, &value, 1U, &arguments);
	if (error != 0)
		return error;

	/* The task, in the window's next round of timers (the identifier 0 is no timer's: no script can cancel it). */
	memset(&task, 0, sizeof(task));
	task.id = 0U;
	task.due = bind_window_current_time(window);
	task.sequence = window->next_sequence;
	task.callback = vm_value_cell(window->refresh_hook);
	task.arguments = arguments;
	error = bind_timer_push(window, &task);
	if (error != 0)
		return error;
	window->next_sequence++;

	/* Succeeded: the refresh is queued. */
	return 0;
}
