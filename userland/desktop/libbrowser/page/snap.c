/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * When a scroll container that snaps is put on one of its snap positions (layout/snap.c finds them).  A script's
 * scroll is aimed there.  The person's scroll moves as it is made: a run of inputs (struct page_snap) starts
 * where the container was, is held within the positions it may not pass (scroll-snap-stop), and settles at a
 * position when the inputs stop (200 ms without one, or the end of a gesture).  A key goes to the next position
 * at once.  The moves that take time are page/scroll-motion.c's.  Only the elements of the page's own document
 * snap; frames and the page's own scroll do not yet.
 */

#include "page/page.h"

#include "layout/layout.h"
#include "css/css.h"

#include <math.h>
#include <string.h>

/* How far (the layout's pixels, so a notch of the wheel counts the same at any zoom) a run moves an axis to go on to the next position. */
#define SNAP_FLICK	50.0

static const struct layout_box *snap_scroller_box(struct page *page, const struct dom_node *node);
static int snap_begin(struct page *page, struct dom_node *scroller);
static void snap_end(struct page *page);
static int snap_hold(double at, double *next, double low, double high);
static int snap_move(struct page *page, struct dom_element *element, double zoom, const struct layout_snap_answer *answer, int kind, double input_at);

/*
 * Holds the place a person's input wants a scroller to go (the layout's pixels; state: where it is) within the positions
 * the run may not pass, and starts a run when none is under way.  Returns whether it was held back.
 */
int
page_snap_limit(
	struct page *page,
	struct dom_node *scroller,
	const struct page_scroll_state *state,
	double *next_x,
	double *next_y)
{
	int begun;
	int held_x;
	int held_y;

	/* A scroller that snaps. */
	begun = snap_begin(page, scroller);
	if (!begun)
		return 0;
	page->snap.input_at = page->now;

	/* Each axis within its stops. */
	held_x = snap_hold(state->x, next_x, page->snap.low_x, page->snap.high_x);
	held_y = snap_hold(state->y, next_y, page->snap.low_y, page->snap.high_y);

	/* Succeeded: whether an axis was held. */
	return held_x || held_y;
}

/* Narrows the range a gesture's program is told for a scroller to the positions the run may not pass. */
void
page_snap_range(
	struct page *page,
	struct dom_node *scroller,
	struct page_scroll_state *state)
{
	int begun;

	/* A scroller that snaps. */
	begun = snap_begin(page, scroller);
	if (!begun)
		return;

	/* The range stops at a stop, and still holds where the scroller is. */
	if (page->snap.low_x > state->low_x)
		state->low_x = page->snap.low_x < state->x ? page->snap.low_x : state->x;
	if (page->snap.high_x < state->high_x)
		state->high_x = page->snap.high_x > state->x ? page->snap.high_x : state->x;
	if (page->snap.low_y > state->low_y)
		state->low_y = page->snap.low_y < state->y ? page->snap.low_y : state->y;
	if (page->snap.high_y < state->high_y)
		state->high_y = page->snap.high_y > state->y ? page->snap.high_y : state->y;
}

/*
 * Takes a key's scroll of a scroller that snaps (a distance of the layout's pixels; way: LAYOUT_SNAP_AHEAD for an arrow
 * or a page, LAYOUT_SNAP_END for Home and End, which go past every position): it goes smoothly to the position.
 * Returns whether the key was taken.
 */
int
page_snap_key(
	struct page *page,
	struct dom_node *scroller,
	double delta_x,
	double delta_y,
	int way)
{
	struct page_scroll_state state;
	struct layout_snap_query query;
	struct layout_snap_answer answer;
	const struct layout_box *box;
	struct dom_element *element;
	double zoom;
	int ranged;
	int found;

	/* A scroller that snaps, on the page as it is now. */
	box = snap_scroller_box(page, scroller);
	if (box == NULL)
		return 0;
	(void)page_layout_current(page);
	box = snap_scroller_box(page, scroller);
	if (box == NULL)
		return 0;
	element = (struct dom_element *)scroller;
	ranged = page_user_scroll_range(&page->layout, element, &state);
	if (!ranged)
		return 0;

	/* Where the key alone would take it, and the position it goes on to from here. */
	zoom = box->style->zoom_base > 0.0f ? (double)box->style->zoom_base : 1.0;
	memset(&query, 0, sizeof(query));
	query.x = state.x + delta_x;
	query.y = state.y + delta_y;
	page_scroll_clamp(&query.x, state.low_x, state.high_x);
	page_scroll_clamp(&query.y, state.low_y, state.high_y);
	query.from_x = state.x;
	query.from_y = state.y;
	query.axes = 3U;
	query.way = way;
	found = layout_snap_find(box, &query, &answer);
	if (!found)
		return 0;

	/* The key ends the run of the input before it. */
	if (page->snap.scroller == scroller)
		snap_end(page);
	(void)snap_move(page, element, zoom, &answer, PAGE_MOTION_SMOOTH, page->now);

	/* Succeeded: the key is taken. */
	return 1;
}

/*
 * Ends the run of a scroller and lets it settle on a snap position (bind_host.scroll_rest, and the end of a gesture).
 * A gesture still under way keeps the run.  Returns whether the scroller starts to move.
 */
int
page_snap_rest(
	void *context,
	struct dom_node *target)
{
	struct page *page;
	struct page_snap run;
	struct layout_snap_query query;
	struct layout_snap_answer answer;
	const struct layout_box *box;
	struct dom_element *element;
	double zoom;
	int found;
	int moved;

	/* The run under way, which a gesture that still moves it keeps. */
	page = context;
	if (page->snap.scroller == NULL || page->snap.scroller != target)
		return 0;
	if (page->scroll_latch == target && page->scroll_gesture != 0U)
		return 0;
	run = page->snap;
	snap_end(page);

	/* The scroller on the page as it is now. */
	(void)page_layout_current(page);
	box = snap_scroller_box(page, target);
	if (box == NULL)
		return 0;
	element = (struct dom_element *)target;
	zoom = box->style->zoom_base > 0.0f ? (double)box->style->zoom_base : 1.0;
	memset(&query, 0, sizeof(query));
	query.x = element->scroll_x * zoom;
	query.y = element->scroll_y * zoom;
	query.from_x = run.from_x;
	query.from_y = run.from_y;
	query.axes = 3U;

	/* The run goes on along an axis it moved far enough; along one it hardly moved it goes to the nearest. */
	if (fabs(query.x - run.from_x) < SNAP_FLICK)
		query.from_x = query.x;
	if (fabs(query.y - run.from_y) < SNAP_FLICK)
		query.from_y = query.y;
	query.way = LAYOUT_SNAP_AHEAD;
	found = layout_snap_find(box, &query, &answer);
	if (!found)
		return 0;
	moved = snap_move(page, element, zoom, &answer, PAGE_MOTION_SETTLE, run.input_at);

	/* Succeeded: whether it starts to move. */
	return moved;
}

/*
 * Puts the place a script scrolls a scroller to (CSS pixels of the element; axes: 1 across, 2 down) on a snap position
 * (bind_host.snap_place), and ends the person's run of it.  A scroll by a distance (relative) goes on to the next
 * position that way.  Returns whether the place was put on one.
 */
int
page_snap_place(
	void *context,
	struct dom_element *scroller,
	double *x,
	double *y,
	unsigned axes,
	int relative)
{
	struct page *page;
	struct layout_snap_query query;
	struct layout_snap_answer answer;
	const struct layout_box *box;
	double zoom;
	int found;

	/* The script takes the scroller over. */
	page = context;
	if (page->snap.scroller == &scroller->node)
		snap_end(page);
	box = snap_scroller_box(page, &scroller->node);
	if (box == NULL)
		return 0;

	/* The nearest position to where the script wants it. */
	zoom = box->style->zoom_base > 0.0f ? (double)box->style->zoom_base : 1.0;
	memset(&query, 0, sizeof(query));
	query.x = scroller->scroll_x * zoom;
	query.y = scroller->scroll_y * zoom;
	if ((axes & 1U) != 0U)
		query.x = *x * zoom;
	if ((axes & 2U) != 0U)
		query.y = *y * zoom;
	query.axes = axes;

	/* A scroll to a place takes the nearest position; one by a distance starts where the scroller is. */
	query.from_x = query.x;
	query.from_y = query.y;
	query.way = LAYOUT_SNAP_END;
	if (relative) {
		query.from_x = scroller->scroll_x * zoom;
		query.from_y = scroller->scroll_y * zoom;
		query.way = LAYOUT_SNAP_AHEAD;
	}
	found = layout_snap_find(box, &query, &answer);
	if (!found)
		return 0;

	/* In the element's pixels, on the axes that snapped. */
	if ((answer.axes & 1U) != 0U)
		*x = answer.x / zoom;
	if ((answer.axes & 2U) != 0U)
		*y = answer.y / zoom;

	/* Succeeded: the place is on a position. */
	return 1;
}

/* Gives the box of an element of the page's document that scrolls and snaps; NULL for any other node. */
static const struct layout_box *
snap_scroller_box(
	struct page *page,
	const struct dom_node *node)
{
	const struct layout_box *box;
	int connected;
	int clips;

	/* An element of this document. */
	if (node->type != DOM_ELEMENT || node->document != page->document)
		return NULL;
	connected = dom_is_connected(node);
	if (!connected)
		return NULL;

	/* A block that clips and has a scroll-snap-type (a list box and a textarea scroll their own content). */
	box = page_first_box(page, node);
	if (box == NULL || box->kind != LAYOUT_BLOCK || box->control != 0 || box->style->scroll_snap_type == CSS_SNAP_NONE)
		return NULL;
	clips = layout_clips(box);
	if (!clips)
		return NULL;

	/* Succeeded: it snaps. */
	return box;
}

/* Starts the run of a scroller when none of it is under way; returns whether the scroller snaps. */
static int
snap_begin(
	struct page *page,
	struct dom_node *scroller)
{
	struct page_scroll_state state;
	const struct layout_box *box;
	struct dom_element *element;
	int ranged;

	/* Under way already. */
	if (page->snap.scroller == scroller)
		return 1;
	box = snap_scroller_box(page, scroller);
	if (box == NULL)
		return 0;

	/* The run of another scroller comes to rest first. */
	if (page->snap.scroller != NULL)
		(void)page_snap_rest(page, page->snap.scroller);

	/* The positions are measured on the page as it is now. */
	(void)page_layout_current(page);
	box = snap_scroller_box(page, scroller);
	if (box == NULL)
		return 0;
	element = (struct dom_element *)scroller;
	ranged = page_user_scroll_range(&page->layout, element, &state);
	if (!ranged)
		return 0;

	/*
	 * The run starts here, and may go as far as the first stop on each side.  A side with no stop is not held: the
	 * scroll's own range holds it, which may grow while the run goes on (a list that adds items as it is scrolled).
	 */
	page->snap.scroller = scroller;
	page->snap.from_x = state.x;
	page->snap.from_y = state.y;
	page->snap.low_x = -HUGE_VAL;
	page->snap.high_x = HUGE_VAL;
	page->snap.low_y = -HUGE_VAL;
	page->snap.high_y = HUGE_VAL;
	layout_snap_stops(box, state.x, state.y, &page->snap.low_x, &page->snap.high_x, &page->snap.low_y, &page->snap.high_y);

	/* Succeeded: the scroller snaps. */
	return 1;
}

/* Ends the run under way. */
static void
snap_end(
	struct page *page)
{
	page->snap.scroller = NULL;
}

/* Holds one axis of a move from where it is within the stops in the way it moves; returns whether it was held. */
static int
snap_hold(
	double at,
	double *next,
	double low,
	double high)
{
	double held;

	/* Ahead up to the far stop, back down to the near one (a stop behind where it is does not push it). */
	held = *next;
	if (*next > at)
		page_scroll_clamp(&held, at, high > at ? high : at);
	else
		page_scroll_clamp(&held, low < at ? low : at, at);
	if (held == *next)
		return 0;
	*next = held;

	/* Succeeded: it was held. */
	return 1;
}

/* Lets a scroller move to the position found, on the axes that snapped; returns whether it starts to move. */
static int
snap_move(
	struct page *page,
	struct dom_element *element,
	double zoom,
	const struct layout_snap_answer *answer,
	int kind,
	double input_at)
{
	double next_x;
	double next_y;

	/* In the element's pixels. */
	next_x = element->scroll_x;
	next_y = element->scroll_y;
	if ((answer->axes & 1U) != 0U)
		next_x = answer->x / zoom;
	if ((answer->axes & 2U) != 0U)
		next_y = answer->y / zoom;
	if (next_x == element->scroll_x && next_y == element->scroll_y)
		return 0;
	page_scroll_motion_to(page, element, next_x, next_y, kind, input_at);

	/* Succeeded: it moves. */
	return 1;
}
