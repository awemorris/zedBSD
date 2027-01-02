/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What comes under a mouse that does not move: a scroll that rested, or a
 * layout, may have put another element under it, which then gets :hover and
 * the boundary events as if the mouse had come to it (page_pointer_mouse with
 * PAGE_POINTER_OVER).  The one who runs the page (the view, or the thread of
 * a frame of another agent) notes the page at the end of each of its rounds,
 * and tells the page when the time came.
 *
 * The layout that a crossing itself asks for (the rules of :hover, and what
 * the listeners of the boundary events changed) is not looked at again: an
 * element that goes away while it is hovered would come and go for ever.
 * The next layout for another reason is.
 *
 * It runs on the page's thread, and keeps no cell of the heap.
 */

#include "base/os-time.h"
#include "page/page.h"

#include <stdint.h>

/* How long a scroll rests, and how long after a layout, before the page is told (nanoseconds): a finger's or a wheel's pause, and a frame. */
#define OVER_REST_NS 100000000ULL
#define OVER_LAYOUT_NS 16000000ULL

/* Notes the page at the end of a round: its scroll, which puts the time off, and its layouts (layouts set: a mouse rests over it), which do not. */
void
page_over_note(
	struct page *page,
	double scroll_y,
	int layouts)
{
	struct page_over *over;
	uint64_t now;

	/* A scroll since the last round, of the page or of a scroller in it (whose mark's time only ends otherwise). */
	over = &page->over;
	now = wb_os_monotonic_ns();
	if (scroll_y != over->scroll_y || page->scroll_shown_due > over->shown_due)
		over->due = now + OVER_REST_NS;
	over->scroll_y = scroll_y;
	over->shown_due = page->scroll_shown_due;

	/* The layout the last crossing asked for is none of the page's own. */
	page_over_absorb(page);
	if (over->own)
		return;

	/* A layout since then may have moved or taken away what was under the mouse. */
	if (page->layout_serial != over->layout && over->due == 0 && layouts)
		over->due = now + OVER_LAYOUT_NS;
	over->layout = page->layout_serial;
}

/* Takes the time that came: 1 once when the page is to be told what is under the mouse now, else 0. */
int
page_over_take(
	struct page *page)
{
	uint64_t now;

	/* Nothing waits, or not yet. */
	if (page->over.due == 0)
		return 0;
	now = wb_os_monotonic_ns();
	if (now < page->over.due)
		return 0;

	/* Succeeded: told once. */
	page->over.due = 0;
	return 1;
}

/* Tells when the next round is due for the mouse (wb_os_monotonic_ns; UINT64_MAX: nothing waits; layouts as page_over_note has it). */
uint64_t
page_over_next(
	struct page *page,
	int layouts)
{
	/* What was noted. */
	if (page->over.due != 0)
		return page->over.due;

	/* The layout the last crossing asked for needs no round. */
	page_over_absorb(page);
	if (!layouts || page->layout_serial == page->over.layout)
		return UINT64_MAX;

	/* The frame drawn after the last round laid the page out: a round notes that soon. */
	return wb_os_monotonic_ns() + OVER_LAYOUT_NS;
}

/*
 * Lets the layout the last crossing asked for go by, once it is made: the
 * ones after it are the page's own.  So is that one when a script changed
 * the document before it was made: it may have moved what is under the mouse.
 */
void
page_over_absorb(
	struct page *page)
{
	int needs;

	/* No crossing asked for one. */
	if (!page->over.own)
		return;

	/* A script changed the document since: the layout stands for both, and is looked at. */
	if (page->document->generation != page->over.generation) {
		page->over.own = 0;
		return;
	}

	/* It is not made yet. */
	needs = page_needs_layout(page);
	if (needs)
		return;

	/* Made: the page is as the crossing left it. */
	page->over.own = 0;
	page->over.layout = page->layout_serial;
}

/* Notes that the page was told of the mouse's place with no button held, in the boxes it has now: nothing waits, and the layout that asks for is the crossing's. */
void
page_over_told(
	struct page *page)
{
	page->over.due = 0;
	page->over.layout = page->layout_serial;
	page->over.own = page_needs_layout(page);
	page->over.generation = page->document->generation;
}
