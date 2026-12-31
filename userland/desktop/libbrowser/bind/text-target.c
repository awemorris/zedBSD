/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text fragment directive of a window's document (Scroll To Text Fragment,
 * https://wicg.github.io/scroll-to-text-fragment/): what the document came
 * with, what is to be put to it now, and whether it may scroll there.  A
 * window that never had a directive holds nothing.
 */

#include "bind/internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/*
 * Gives the window the directive its document was loaded with and whether it
 * may scroll, before any script of the document runs.  Returns 0 or ENOMEM.
 */
int
bind_window_set_text_arrival(
	struct bind_window *window,
	const struct bind_text_arrival *arrival)
{
	char *arrived;
	int allowed;
	int error;

	/* No directive, nothing to keep. */
	if (arrival->directive == NULL)
		return 0;

	/* The document's own directive, which its history entry carries. */
	arrived = strdup(arrival->directive);
	if (arrived == NULL)
		return ENOMEM;

	/* What is to be put to the document. */
	allowed = bind_text_target_allowed(window, arrival);
	error = bind_window_set_text_directive(window, arrival->directive, allowed);
	if (error != 0) {
		free(arrived);
		return error;
	}

	/* A window loads one document; a second arrival replaces the first. */
	free(window->text_target->arrived);
	window->text_target->arrived = arrived;

	/* Succeeded: the window holds the directive. */
	return 0;
}

/*
 * Sets the directive to be put to the window's document (NULL: the marks of
 * the last one are taken away) and whether it may scroll there.  Returns 0 or
 * ENOMEM.
 */
int
bind_window_set_text_directive(
	struct bind_window *window,
	const char *directive,
	int allowed)
{
	struct bind_text_target *target;
	char *copy;

	/* Nothing to take away in a window that never had a directive. */
	target = window->text_target;
	if (target == NULL && directive == NULL)
		return 0;

	/* The first directive makes the window's record. */
	if (target == NULL) {
		target = calloc(1, sizeof(*target));
		if (target == NULL)
			return ENOMEM;
		window->text_target = target;
	}

	/* A copy of the directive, or none. */
	copy = NULL;
	if (directive != NULL) {
		copy = strdup(directive);
		if (copy == NULL)
			return ENOMEM;
	}

	/* It waits to be put to the document. */
	free(target->directive);
	target->directive = copy;
	target->pending = 1;
	target->allowed = allowed;

	/* Succeeded: the directive is set. */
	return 0;
}

/* Releases what a window holds of its document's directive. */
void
bind_window_release_text_target(
	struct bind_window *window)
{
	struct bind_text_target *target;

	/* A window that never had one. */
	target = window->text_target;
	if (target == NULL)
		return;

	/* The record and its strings. */
	free(target->arrived);
	free(target->directive);
	free(target);
	window->text_target = NULL;
}

/*
 * Tells whether a directive a document was loaded with may scroll the
 * document to the text it names (the standard's steps to check if a text
 * directive can be scrolled), for a document whose window has its origin.
 */
int
bind_text_target_allowed(
	const struct bind_window *window,
	const struct bind_text_arrival *arrival)
{
	const struct bind_origin *origin;
	int same;

	/* No directive: nothing to scroll to. */
	if (arrival->directive == NULL)
		return 0;

	/* Only text can be looked through. */
	if (!arrival->scrollable_type)
		return 0;

	/* A traversal or a reload only marks: the history restores the place. */
	if (arrival->history)
		return 0;

	/* The browser's own navigations are always allowed. */
	if (arrival->program)
		return 1;

	/* Without a user's activation behind it, a page may not move the reader. */
	if (!arrival->user)
		return 0;

	/* Nor may a document inside a frame be scrolled by its URL. */
	if (window->frame != NULL || window->remote_framed)
		return 0;

	/* A page of the same origin may point into another of its pages. */
	origin = bind_window_origin(window);
	if (arrival->initiator != NULL && origin->kind == BIND_ORIGIN_TUPLE) {
		same = strcmp(origin->text, arrival->initiator);
		if (same == 0)
			return 1;
	}

	/* Another origin may only where no other window can reach this one to watch it. */
	if (arrival->alone)
		return 1;

	/* Anything else is refused. */
	return 0;
}
