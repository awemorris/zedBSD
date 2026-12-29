/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The custom highlights of a window's document, as the engine reads them.
 *
 * The registry and the highlights are the prelude's own objects
 * (bind/prelude/highlight.js).  Each change of them only marks the window's
 * copy old and has the page painted again; the copy is made again from them
 * the next time it is read, so a script that adds many ranges costs one copy.
 * The copy holds no root of its own: what it points to is kept by the
 * registry, and what a script takes out of the registry is never read, since
 * the copy is old by then.  The ends of a live Range are read at each use,
 * since changes of the document move them.
 */

#include "bind/internal.h"
#include "js/builtin.h"
#include "vm/vm.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The longest highlight name kept; a longer one is left out of the copy. */
#define HIGHLIGHT_NAME_LIMIT 256U

/* One registered highlight of the copy, whose ranges are the count of them from first. */
struct highlight_entry {
	const struct vm_string *name;
	int priority;
	int type;
	size_t first;
	size_t count;
};

/* One range of the copy: a live Range's object (whose ends are read at each use), or a StaticRange's ends. */
struct highlight_range {
	struct vm_cell *live;
	struct dom_node *start;
	struct dom_node *end;
	uint32_t start_offset;
	uint32_t end_offset;
};

/* A window's copy, its entries in the order the names were registered. */
struct bind_highlights {
	int dirty;
	int failed;
	struct wb_vector entries;
	struct wb_vector ranges;
};

/* Makes the window's copy when it has none. */
static struct bind_highlights *
highlights_of(
	struct bind_window *window)
{
	struct bind_highlights *copy;

	if (window->highlights != NULL)
		return window->highlights;
	copy = calloc(1, sizeof(*copy));
	if (copy == NULL)
		return NULL;
	wb_vector_init(&copy->entries, sizeof(struct highlight_entry));
	wb_vector_init(&copy->ranges, sizeof(struct highlight_range));
	window->highlights = copy;
	return copy;
}

/* Frees the window's copy. */
void
bind_highlights_release(
	struct bind_window *window)
{
	if (window->highlights == NULL)
		return;
	wb_vector_release(&window->highlights->entries);
	wb_vector_release(&window->highlights->ranges);
	free(window->highlights);
	window->highlights = NULL;
}

/*
 * Marks what the window's copy refers to: the names, the live ranges (whose
 * objects may move) and the nodes of the others.
 */
void
bind_highlights_trace(
	struct vm_heap *heap,
	struct bind_window *window)
{
	struct highlight_entry *entry;
	struct highlight_range *range;
	size_t index;

	/* A window whose highlights never changed has no copy. */
	if (window->highlights == NULL)
		return;

	/* The names, which nothing else need keep. */
	for (index = 0; index < window->highlights->entries.count; index++) {
		entry = wb_vector_at(&window->highlights->entries, index);
		VM_HEAP_VISIT_FIELD(heap, entry->name);
	}

	/* The ranges: an object, or the nodes of the two ends. */
	for (index = 0; index < window->highlights->ranges.count; index++) {
		range = wb_vector_at(&window->highlights->ranges, index);
		vm_heap_visit(heap, &range->live);
		if (range->start != NULL)
			vm_heap_mark(heap, &range->start->cell);
		if (range->end != NULL)
			vm_heap_mark(heap, &range->end->cell);
	}
}

/*
 * highlightsChanged(snapshot): the registry or a highlight changed.  Keeps the
 * function that hands the highlights over, marks the copy old and has what is
 * painted over the page painted again.
 */
int
bind_highlights_changed(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_highlights *copy;
	vm_value hook;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	hook = js_argument(args, count, 0);
	if (!vm_value_is_callable(hook))
		return 0;
	window = bind_window_of(realm);
	if (window == NULL)
		return 0;
	copy = highlights_of(window);
	if (copy == NULL)
		return ENOMEM;
	window->highlight_hook = vm_value_as_cell(hook);
	copy->dirty = 1;
	if (window->host.selection_changed != NULL)
		window->host.selection_changed(window->host.context);
	return 0;
}

/* highlightEntry(name, priority, type): one registered highlight, whose ranges the next highlightRange calls give. */
int
bind_highlights_entry(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_highlights *copy;
	struct highlight_entry entry;
	const struct vm_string *string;
	uint16_t units[HIGHLIGHT_NAME_LIMIT];
	vm_value name;
	size_t index;
	int error;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	if (window == NULL || window->highlights == NULL)
		return 0;
	copy = window->highlights;

	/* The name as an atom, which the cascade compares a ::highlight() rule's with. */
	name = js_argument(args, count, 0);
	if (!vm_value_is_string(name))
		return 0;
	string = (const struct vm_string *)vm_value_as_cell(name);
	entry.name = NULL;
	if (string->length <= HIGHLIGHT_NAME_LIMIT) {
		for (index = 0; index < string->length; index++)
			units[index] = vm_string_at(string, index);
		entry.name = vm_atom_from_units(realm->heap, units, string->length);
		if (entry.name == NULL)
			return ENOMEM;
	}

	error = vm_to_int32(realm, js_argument(args, count, 1), &entry.priority);
	if (error == 0)
		error = vm_to_int32(realm, js_argument(args, count, 2), &entry.type);
	if (error != 0)
		return error;
	entry.first = copy->ranges.count;
	entry.count = 0;
	if (wb_vector_push(&copy->entries, &entry) != 0) {
		copy->failed = 1;
		return ENOMEM;
	}
	return 0;
}

/* highlightRange(range), of a live Range, or highlightRange(startNode, startOffset, endNode, endOffset): a range of the last highlight. */
int
bind_highlights_range_given(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_highlights *copy;
	struct highlight_entry *entry;
	struct highlight_range range;
	vm_value given;
	int32_t offsets[2];
	int error;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	if (window == NULL || window->highlights == NULL || window->highlights->entries.count == 0)
		return 0;
	copy = window->highlights;
	memset(&range, 0, sizeof(range));
	if (count >= 4U) {
		range.start = bind_node_of(args[0]);
		range.end = bind_node_of(args[2]);
		if (range.start == NULL || range.end == NULL)
			return 0;
		error = vm_to_int32(realm, args[1], &offsets[0]);
		if (error == 0)
			error = vm_to_int32(realm, args[3], &offsets[1]);
		if (error != 0)
			return error;
		range.start_offset = (uint32_t)offsets[0];
		range.end_offset = (uint32_t)offsets[1];
	} else {
		given = js_argument(args, count, 0);
		if (!vm_value_is_object(given))
			return 0;
		range.live = vm_value_as_cell(given);
	}
	if (wb_vector_push(&copy->ranges, &range) != 0) {
		copy->failed = 1;
		return ENOMEM;
	}
	entry = wb_vector_at(&copy->entries, copy->entries.count - 1U);
	entry->count++;
	return 0;
}

/*
 * The ends of a registered range may have moved, so what is painted over the
 * page is painted again.  The copy stays as it is: the ends of a live Range
 * are read at each use.
 */
void
bind_highlights_moved(
	struct bind_window *window)
{
	const struct bind_highlights *copy;

	/* A document whose highlights hold no range is not painted again. */
	if (window == NULL || window->highlights == NULL)
		return;
	copy = window->highlights;
	if (copy->ranges.count == 0 && !copy->dirty)
		return;

	/* The page's picture is old. */
	if (window->host.selection_changed != NULL)
		window->host.selection_changed(window->host.context);
}

/* Whether a change marked the window's copy old, so that bind_highlights_refresh makes it again. */
int
bind_highlights_stale(
	const struct bind_window *window)
{
	const struct bind_highlights *copy;

	/* A window without a copy, or whose document is gone, has nothing to bring up to date. */
	copy = window->highlights;
	if (copy == NULL || !copy->dirty)
		return 0;
	if (window->highlight_hook == NULL || window->detached)
		return 0;

	/* Succeeded: the copy is old. */
	return 1;
}

/*
 * Makes the window's copy again when a change marked it old.  A window that
 * cannot make it keeps no highlights until the next change.  0, ENOMEM or
 * VM_THROWN.
 */
int
bind_highlights_refresh(
	struct bind_window *window)
{
	struct bind_highlights *copy;
	vm_value returned;
	int stale;
	int error;

	stale = bind_highlights_stale(window);
	if (!stale)
		return 0;
	copy = window->highlights;

	/* Marked fresh first, so that a read from within the hand-over takes what is there. */
	copy->dirty = 0;
	copy->failed = 0;
	wb_vector_clear(&copy->entries);
	wb_vector_clear(&copy->ranges);
	returned = VM_VALUE_UNDEFINED;
	error = vm_call(window->realm, vm_value_cell(window->highlight_hook), VM_VALUE_UNDEFINED, NULL, 0, &returned);
	if (error != 0 || copy->failed) {
		wb_vector_clear(&copy->entries);
		wb_vector_clear(&copy->ranges);
	}
	return error;
}

/* The count of the registered highlights, making the copy again when it is old. */
int
bind_highlights_count(
	struct bind_window *window)
{
	if (window->highlights == NULL || bind_highlights_refresh(window) != 0)
		return 0;
	return (int)window->highlights->entries.count;
}

/* Gives a highlight of the copy, in the order the names were registered; 0 when there is none at the index. */
int
bind_highlights_at(
	struct bind_window *window,
	int index,
	struct bind_highlight *out)
{
	const struct highlight_entry *entry;

	if (index < 0 || window->highlights == NULL || (size_t)index >= window->highlights->entries.count)
		return 0;
	entry = wb_vector_at(&window->highlights->entries, (size_t)index);
	out->name = entry->name;
	out->priority = entry->priority;
	out->type = entry->type;
	out->ranges = entry->count;
	return 1;
}

/* Gives the ends of a range of a highlight as they are now; 0 when there is none at the indexes. */
int
bind_highlights_range(
	struct bind_window *window,
	int index,
	size_t at,
	struct bind_highlight_range *out)
{
	const struct highlight_entry *entry;
	const struct highlight_range *range;

	if (index < 0 || window->highlights == NULL || (size_t)index >= window->highlights->entries.count)
		return 0;
	entry = wb_vector_at(&window->highlights->entries, (size_t)index);
	if (at >= entry->count)
		return 0;
	range = wb_vector_at(&window->highlights->ranges, entry->first + at);
	if (range->live != NULL)
		return bind_range_points(range->live, &out->start, &out->start_offset, &out->end, &out->end_offset);
	out->start = range->start;
	out->start_offset = range->start_offset;
	out->end = range->end;
	out->end_offset = range->end_offset;
	return 1;
}
