/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text fragment directive of a window's document (Scroll To Text Fragment,
 * https://wicg.github.io/scroll-to-text-fragment/): what the document came
 * with, what is to be put to it now, and whether it may scroll there; then
 * the live Ranges of the text it names, which the painting marks and no
 * script sees.  A window that never had a directive holds nothing.
 */

#include "bind/internal.h"
#include "page/text-directive.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

static int text_target_mark(struct bind_window *window, const struct wb_vector *places);
static void text_target_unmark(struct bind_window *window);
static void text_target_repaint(struct bind_window *window);

/*
 * Gives the window the directive its document was loaded with and what may be
 * done with it, before any script of the document runs.  A load with no
 * directive keeps the activation it had for the document's next navigation.
 * Returns 0 or ENOMEM.
 */
int
bind_window_set_text_arrival(
	struct bind_window *window,
	const struct bind_text_arrival *arrival)
{
	char *arrived;
	int allowed;
	int error;

	/* The activation the load had, which a directive's own check uses up. */
	window->text_token = arrival->user != 0;

	/* No directive, nothing to keep. */
	if (arrival->directive == NULL)
		return 0;

	/* The document's own directive, which its history entry carries. */
	arrived = strdup(arrival->directive);
	if (arrived == NULL)
		return ENOMEM;

	/* What is to be put to the document. */
	allowed = bind_text_target_allowed(window, arrival);
	window->text_token = 0;
	error = bind_window_set_text_directive(window, arrival->directive, allowed);
	if (error != 0) {
		free(arrived);
		return error;
	}

	/* A window loads one document; a second arrival replaces the first. */
	free(window->text_target->arrived);
	window->text_target->arrived = arrived;
	window->text_target->arrived_allowed = allowed != BIND_TEXT_REFUSED;

	/* Succeeded: the window holds the directive. */
	return 0;
}

/*
 * Sets the directive to be put to the window's document (NULL: the marks of
 * the last one are taken away) and what may be done with it (a BIND_TEXT_*).
 * Returns 0 or ENOMEM.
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

	/* The marks of the last one are taken away, and this one waits to be put to the document. */
	text_target_unmark(window);
	target->seek = 0;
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

	/* The record, its Ranges and its strings. */
	free(target->ranges);
	free(target->arrived);
	free(target->directive);
	free(target);
	window->text_target = NULL;
}

/*
 * Puts a waiting directive to the window's document: finds the text it names
 * and marks it, and *scroll says that the first place is to be scrolled to.
 * A directive that is refused is dropped unsought, so that no page can
 * tell that its text is there; one whose text is not found waits for the next
 * call unless `last`.  Runs no script.  Returns 0 or ENOMEM.
 */
int
bind_text_target_apply(
	struct bind_window *window,
	int last,
	int *scroll)
{
	struct bind_text_target *target;
	struct wb_vector directives;
	struct wb_vector places;
	int error;

	/* Nothing waits. */
	*scroll = 0;
	target = window->text_target;
	if (target == NULL || !target->pending)
		return 0;
	if (target->allowed == BIND_TEXT_REFUSED || target->directive == NULL || window->document == NULL || window->detached) {
		target->pending = 0;
		return 0;
	}

	/* The directive's text directives, looked for in the document. */
	wb_vector_init(&directives, sizeof(struct text_directive));
	wb_vector_init(&places, sizeof(struct text_directive_place));
	error = text_directives_parse(target->directive, &directives);
	if (error == 0)
		error = text_directives_find(window, &directives, &places);
	if (error == 0 && places.count != 0)
		error = text_target_mark(window, &places);
	text_directives_release(&directives);
	wb_vector_release(&places);
	if (error != 0)
		return error;

	/* Found text is marked and scrolled to; else the next call looks again, unless this is the last. */
	if (target->range_count != 0) {
		target->pending = 0;
		*scroll = target->allowed == BIND_TEXT_SCROLL;
		text_target_repaint(window);
	} else if (last) {
		target->pending = 0;
	}

	/* Succeeded: the directive is put as far as it can be. */
	return 0;
}

/* Gives how many places of text the window's directive marked. */
size_t
bind_text_target_count(
	const struct bind_window *window)
{
	/* A window without a directive marks none. */
	if (window->text_target == NULL)
		return 0;

	/* Succeeded: its Ranges. */
	return window->text_target->range_count;
}

/*
 * Gives where the marked place of a number is now.  Returns 0 when there is
 * no such place, or its text has gone from the document.
 */
int
bind_text_target_range(
	struct bind_window *window,
	size_t index,
	struct bind_highlight_range *out)
{
	const struct bind_text_target *target;
	int found;
	int connected;

	/* A number past the places. */
	target = window->text_target;
	if (target == NULL || index >= target->range_count)
		return 0;

	/* A Range whose text was taken out closed up, and one in a removed tree shows nothing. */
	found = bind_range_points(target->ranges[index], &out->start, &out->start_offset, &out->end, &out->end_offset);
	if (!found || (out->start == out->end && out->start_offset == out->end_offset))
		return 0;
	connected = dom_is_connected(out->start);
	if (!connected)
		return 0;
	connected = dom_is_connected(out->end);
	if (!connected)
		return 0;

	/* Succeeded: the place. */
	return 1;
}

/* Keeps the marked Ranges alive for the window's collector. */
void
bind_text_target_trace(
	struct vm_heap *heap,
	struct bind_window *window)
{
	struct bind_text_target *target;
	size_t index;

	/* A window without a directive holds none. */
	target = window->text_target;
	if (target == NULL)
		return;
	for (index = 0; index < target->range_count; index++)
		vm_heap_visit(heap, &target->ranges[index]);
}

/*
 * Tells what may be done with a directive a document was loaded with (a
 * BIND_TEXT_*: the standard's steps to check if a text directive can be
 * scrolled), for a document whose window has its origin.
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
		return BIND_TEXT_REFUSED;

	/* Only text can be looked through. */
	if (!arrival->scrollable_type)
		return BIND_TEXT_REFUSED;

	/* A traversal or a reload only marks: the history restores the place. */
	if (arrival->history)
		return BIND_TEXT_MARK;

	/* The browser's own navigations are always allowed. */
	if (arrival->program)
		return BIND_TEXT_SCROLL;

	/* Without a user's activation behind it, a page may not move the reader. */
	if (!arrival->user)
		return BIND_TEXT_REFUSED;

	/* Nor may a document inside a frame be scrolled by its URL. */
	if (window->frame != NULL || window->remote_framed)
		return BIND_TEXT_REFUSED;

	/* A page of the same origin may point into another of its pages. */
	origin = bind_window_origin(window);
	if (arrival->initiator != NULL && origin->kind == BIND_ORIGIN_TUPLE) {
		same = strcmp(origin->text, arrival->initiator);
		if (same == 0)
			return BIND_TEXT_SCROLL;
	}

	/* Another origin may only where no other window can reach this one to watch it. */
	if (arrival->alone)
		return BIND_TEXT_SCROLL;

	/* Anything else is refused. */
	return BIND_TEXT_REFUSED;
}

/* Makes a live Range of each place found, in the window's record, which traces each as it is made. */
static int
text_target_mark(
	struct bind_window *window,
	const struct wb_vector *places)
{
	struct bind_text_target *target;
	const struct text_directive_place *place;
	vm_value range;
	size_t index;
	int error;

	/* Room for them all, filled one at a time. */
	target = window->text_target;
	target->ranges = calloc(places->count, sizeof(*target->ranges));
	if (target->ranges == NULL)
		return ENOMEM;
	for (index = 0; index < places->count; index++) {
		place = wb_vector_at(places, index);
		error = bind_range_between(window, place->start, place->start_offset, place->end, place->end_offset, &range);
		if (error != 0)
			return error;
		target->ranges[target->range_count] = vm_value_as_cell(range);
		target->range_count++;
	}

	/* Succeeded: every place has its Range. */
	return 0;
}

/* Takes the marks of the window's directive away. */
static void
text_target_unmark(
	struct bind_window *window)
{
	struct bind_text_target *target;
	size_t count;

	/* The Ranges go, and the page is painted without them. */
	target = window->text_target;
	count = target->range_count;
	free(target->ranges);
	target->ranges = NULL;
	target->range_count = 0;
	if (count != 0)
		text_target_repaint(window);
}

/* Has the page painted again, as a change of the selection does. */
static void
text_target_repaint(
	struct bind_window *window)
{
	/* A host that paints. */
	if (window->host.selection_changed != NULL)
		window->host.selection_changed(window->host.context);
}
