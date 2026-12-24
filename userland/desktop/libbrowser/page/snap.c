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
 * position when the inputs stop (200 ms without one, or the end of a gesture).  Fingers that lift at a velocity
 * end the run at the position that a glide of that velocity would come to.  A key goes to the next position at
 * once.  The moves that take time are page/scroll-motion.c's.  Only the elements of the page's own document
 * snap; frames and the page's own scroll do not yet.
 */

#include "page/page.h"

#include "layout/layout.h"
#include "css/css.h"

#include <math.h>
#include <string.h>

/* How far (the layout's pixels, so a notch of the wheel counts the same at any zoom) a run moves an axis to go on to the next position. */
#define SNAP_FLICK	50.0

/*
 * The glide that fingers lifting at a velocity start, as the program's scroller coasts (libkeiland's): the velocity
 * decays over SNAP_GLIDE_TAU seconds and a friction (pixels a second squared) on it; below SNAP_GLIDE_MIN there is
 * none, and none is faster than SNAP_GLIDE_MAX (pixels a second).
 */
#define SNAP_GLIDE_TAU		0.45
#define SNAP_GLIDE_FRICTION	300.0
#define SNAP_GLIDE_MIN		300.0
#define SNAP_GLIDE_MAX		8000.0

static const struct layout_box *snap_scroller_box(struct page *page, const struct dom_node *node);
static int snap_begin(struct page *page, struct dom_node *scroller);
static void snap_end(struct page *page);
static int snap_hold(double at, double *next, double low, double high);
static void snap_reach(double *value, double at, double low, double high);
static double snap_glide(double velocity, double speed);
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

/*
 * Narrows the range a gesture's program is told for a scroller to the positions the run may not pass.  Returns whether
 * the scroller snaps.
 */
int
page_snap_range(
	struct page *page,
	struct dom_node *scroller,
	struct page_scroll_state *state)
{
	int begun;

	/* A scroller that snaps. */
	begun = snap_begin(page, scroller);
	if (!begun)
		return 0;

	/* The range stops at a stop, and still holds where the scroller is. */
	if (page->snap.low_x > state->low_x)
		state->low_x = page->snap.low_x < state->x ? page->snap.low_x : state->x;
	if (page->snap.high_x < state->high_x)
		state->high_x = page->snap.high_x > state->x ? page->snap.high_x : state->x;
	if (page->snap.low_y > state->low_y)
		state->low_y = page->snap.low_y < state->y ? page->snap.low_y : state->y;
	if (page->snap.high_y < state->high_y)
		state->high_y = page->snap.high_y > state->y ? page->snap.high_y : state->y;

	/* Succeeded: it snaps. */
	return 1;
}

/*
 * Ends the run of a scroller whose fingers lifted at a velocity (the layout's pixels a second, positive down and
 * right): it settles on the snap position that a glide from here at that velocity would come to, and not past one it
 * may not pass.  Where nothing snaps along an axis, it goes where the glide would.  Returns whether it starts to move.
 */
int
page_snap_release(
	struct page *page,
	struct dom_node *scroller,
	double vx,
	double vy)
{
	struct page_scroll_state state;
	struct page_snap run;
	struct layout_snap_query query;
	struct layout_snap_answer answer;
	const struct layout_box *box;
	struct dom_element *element;
	double zoom;
	double speed;
	double scale;
	double next_x;
	double next_y;
	int flung;
	int ranged;

	/* A velocity that is no number is none (the program's, over the public API). */
	if (!isfinite(vx))
		vx = 0.0;
	if (!isfinite(vy))
		vy = 0.0;

	/* The run under way of that scroller. */
	if (page->snap.scroller == NULL || page->snap.scroller != scroller)
		return 0;
	run = page->snap;
	snap_end(page);

	/* The scroller on the page as it is now. */
	(void)page_layout_current(page);
	box = snap_scroller_box(page, scroller);
	if (box == NULL)
		return 0;
	element = (struct dom_element *)scroller;
	ranged = page_user_scroll_range(&page->layout, element, &state);
	if (!ranged)
		return 0;
	zoom = box->style->zoom_base > 0.0f ? (double)box->style->zoom_base : 1.0;

	/* The glide's velocity, no faster than the fastest. */
	speed = hypot(vx, vy);
	if (speed > SNAP_GLIDE_MAX) {
		scale = SNAP_GLIDE_MAX / speed;
		vx *= scale;
		vy *= scale;
		speed = SNAP_GLIDE_MAX;
	}
	flung = speed >= SNAP_GLIDE_MIN;

	/* Where the glide would come to rest, held within the stops and the scroll's range. */
	memset(&query, 0, sizeof(query));
	query.x = state.x;
	query.y = state.y;
	if (flung) {
		query.x += snap_glide(vx, speed);
		query.y += snap_glide(vy, speed);
	}
	(void)snap_hold(state.x, &query.x, run.low_x, run.high_x);
	(void)snap_hold(state.y, &query.y, run.low_y, run.high_y);
	snap_reach(&query.x, state.x, state.low_x, state.high_x);
	snap_reach(&query.y, state.y, state.low_y, state.high_y);

	/*
	 * A glide goes on to a position the way it goes; fingers that rested take the nearest.  An axis that the run and
	 * the glide together hardly move goes to the nearest too.
	 */
	query.from_x = state.x;
	query.from_y = state.y;
	if (fabs(query.x - run.from_x) < SNAP_FLICK)
		query.from_x = query.x;
	if (fabs(query.y - run.from_y) < SNAP_FLICK)
		query.from_y = query.y;
	query.axes = 3U;
	query.way = flung ? LAYOUT_SNAP_AHEAD : LAYOUT_SNAP_END;
	(void)layout_snap_find(box, &query, &answer);

	/* The position (where the glide would rest on an axis that did not snap), not past a stop. */
	next_x = answer.x;
	next_y = answer.y;
	page_scroll_clamp(&next_x, run.low_x < state.x ? run.low_x : state.x, run.high_x > state.x ? run.high_x : state.x);
	page_scroll_clamp(&next_y, run.low_y < state.y ? run.low_y : state.y, run.high_y > state.y ? run.high_y : state.y);

	/* An axis the person cannot move stays where it is. */
	if (!(state.high_x > state.low_x))
		next_x = state.x;
	if (!(state.high_y > state.low_y))
		next_y = state.y;
	next_x /= zoom;
	next_y /= zoom;
	if (next_x == element->scroll_x && next_y == element->scroll_y)
		return 0;

	/* It settles there, starting with the fingers' velocity. */
	page_scroll_motion_to(page, element, next_x, next_y, PAGE_MOTION_SETTLE, 0.0);
	page_scroll_motion_velocity(page, vx / zoom, vy / zoom);

	/* Succeeded: it moves. */
	return 1;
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
	snap_reach(&query.x, state.x, state.low_x, state.high_x);
	snap_reach(&query.y, state.y, state.low_y, state.high_y);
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

	/* What a script took back is still a way the person went. */
	query.x += run.lost_x;
	query.y += run.lost_y;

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
 *
 * A run of the wheel goes on when the script puts the scroller back where the run started: a page that writes its
 * current item's place in answer to the first scroll event does not undo the turn.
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
	int own;

	/* The script takes the scroller over. */
	page = context;
	own = page->snap.scroller == &scroller->node;
	if (own)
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

	/* Back where the wheel's run started, which goes on (a finger's goes on by its next move). */
	if (own && page->scroll_gesture == 0U && fabs(answer.x - page->snap.from_x) < 1.0 && fabs(answer.y - page->snap.from_y) < 1.0) {
		page->snap.scroller = &scroller->node;
		page->snap.lost_x += scroller->scroll_x * zoom - answer.x;
		page->snap.lost_y += scroller->scroll_y * zoom - answer.y;
	}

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
	page->snap.lost_x = 0.0;
	page->snap.lost_y = 0.0;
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

/*
 * Holds the place one axis wants within the range the person may scroll; an axis with none keeps the place it is at
 * (a script may have scrolled it where the person cannot).
 */
static void
snap_reach(
	double *value,
	double at,
	double low,
	double high)
{
	/* Nothing to move along. */
	if (!(high > low)) {
		*value = at;
		return;
	}

	/* Held within the range. */
	page_scroll_clamp(value, low, high);
}

/* How far a glide at speed goes along the axis of one part of its velocity (the friction is shared by the axes). */
static double
snap_glide(
	double velocity,
	double speed)
{
	double friction;
	double distance;

	/* An axis with no velocity does not move. */
	if (velocity == 0.0)
		return 0.0;

	/* The velocity decays over tau and by the friction until it stops. */
	friction = SNAP_GLIDE_FRICTION * fabs(velocity) / speed;
	distance = SNAP_GLIDE_TAU * (fabs(velocity) - friction * SNAP_GLIDE_TAU * log(1.0 + fabs(velocity) / (friction * SNAP_GLIDE_TAU)));

	/* Succeeded: the way of the velocity. */
	return velocity > 0.0 ? distance : -distance;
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
