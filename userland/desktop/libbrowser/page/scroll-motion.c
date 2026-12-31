/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Scrolls that move by themselves: elements of the page's document, and the document itself (struct
 * page_scroll_motion, one each), go from where they are to a place, brought to each frame's time by the rendering update
 * (page_motion_step).  An element's place is held in its own pixels, the document's in CSS pixels, so that a zoom of the
 * page on the way still ends at the same place.  A scroll snapping at the end of a person's run settles as a critically
 * damped spring; a script's smooth scroll and a key take an eased curve over a time that grows with the distance.
 * Every step has its scroll event, the last one brings the scrollend.  A new input of the person or a script's scroll
 * takes the scroll over.
 */

#include "page/page.h"

#include "layout/layout.h"
#include "css/css.h"

#include <math.h>

/* The spring's rate (per second), and how near its place (CSS pixels) it stops. */
#define MOTION_OMEGA	16.0
#define MOTION_NEAR	0.5

/* The start of a motion whose first step has not come yet, and the most of the way (milliseconds) its first step counts from. */
#define MOTION_NOT_STARTED	(-1.0)
#define MOTION_FIRST_STEP	16.0

/* The longest a spring runs (seconds), and the pause (milliseconds) under which a wheel's next input is of the same run. */
#define MOTION_LONGEST	2.0
#define MOTION_SAME_RUN	100.0

/* The curve of a smooth scroll, and what its time is: the square root of the distance (CSS pixels) over this, in seconds. */
#define MOTION_CURVE	"cubic-bezier(0.4, 0, 0, 1)"
#define MOTION_PACE	60.0

/* The longest a smooth scroll runs (seconds), however far it goes. */
#define MOTION_SMOOTH_LONGEST	1.5

/* How near its place (device pixels) the page's own scroll counts as there already. */
#define MOTION_SAME_PLACE	(1.0 / 64.0)

static void motion_where(struct page *page, struct dom_node *node, double *x, double *y);
static struct page_scroll_motion *motion_slot(struct page *page);
static int motion_step(struct page *page, struct page_scroll_motion *motion, double now);
static struct dom_element *motion_element(struct page *page, const struct page_scroll_motion *motion);
static int motion_keep_in_range(struct page *page, struct page_scroll_motion *motion, const struct dom_element *element, double *x, double *y);
static int motion_at(const struct page_scroll_motion *motion, double elapsed, double *x, double *y);
static double motion_spring(double from, double to, double velocity, double elapsed);
static void motion_write(struct page *page, struct dom_element *element, double x, double y, int user);
static void motion_finish(struct page *page, struct page_scroll_motion *motion);

/*
 * Starts the scroll of an element (to a place in its own pixels) or of the page's document node (in CSS pixels) by
 * itself (PAGE_MOTION_*; input_at: when the person's last input behind it came).  Other scrolls under way go on.
 */
void
page_scroll_motion_to(
	struct page *page,
	struct dom_node *node,
	double x,
	double y,
	int kind,
	double input_at)
{
	struct page_scroll_motion *motion;
	double start;
	int under_way;

	/* The scroller's own under way, or a free place for a new one. */
	motion = page_scroll_motion_find(page, node);
	under_way = motion != NULL;
	if (motion == NULL)
		motion = motion_slot(page);

	/*
	 * The same scroller to the same place by the same kind of motion goes on as it is: a page or a held key that asks
	 * again and again does not start it over.
	 */
	if (under_way && motion->kind == kind && motion->to_x == x && motion->to_y == y) {
		bind_scroll_motion_begin(node);
		return;
	}

	/* A new motion's time starts with its first step; one under way that turns keeps counting from now. */
	start = MOTION_NOT_STARTED;
	if (under_way && motion->start != MOTION_NOT_STARTED)
		start = page->now;

	/* From where it is now. */
	motion_where(page, node, &motion->from_x, &motion->from_y);
	motion->scroller = node;
	motion->to_x = x;
	motion->to_y = y;
	motion->start = start;
	motion->began = page->now;
	motion->input_at = input_at;
	motion->velocity_x = 0.0;
	motion->velocity_y = 0.0;
	motion->kind = kind;

	/* A rendering update takes its first step. */
	bind_scroll_motion_begin(node);
}

/* Finds the scroll under way of an element or of the document (NULL: it has none). */
struct page_scroll_motion *
page_scroll_motion_find(
	struct page *page,
	const struct dom_node *node)
{
	size_t index;

	/* The one of the element. */
	for (index = 0; index < PAGE_SCROLL_MOTIONS; index++) {
		if (page->scroll_motions[index].scroller == node && node != NULL)
			return &page->scroll_motions[index];
	}

	/* The element does not move by itself. */
	return NULL;
}

/*
 * Gives the spring just started the velocity of the fingers that lifted (the element's pixels a second), on each axis
 * where it goes toward the place.
 */
void
page_scroll_motion_velocity(
	struct page *page,
	const struct dom_element *element,
	double vx,
	double vy)
{
	struct page_scroll_motion *motion;

	/* The element's spring. */
	motion = page_scroll_motion_find(page, &element->node);
	if (motion == NULL)
		return;

	/* The axes the fingers went on toward the place. */
	if (vx * (motion->to_x - motion->from_x) > 0.0)
		motion->velocity_x = vx;
	if (vy * (motion->to_y - motion->from_y) > 0.0)
		motion->velocity_y = vy;
}

/*
 * Takes a script's scroll of an element to a place (bind_host.scroll_script): a smooth one moves there by itself and
 * returns 1; otherwise one under way stops, and 0 leaves the scroll to be made at once.
 */
int
page_scroll_motion_script(
	void *context,
	struct dom_element *scroller,
	double x,
	double y,
	int smooth)
{
	struct page *page;
	struct page_scroll_motion *motion;
	int connected;
	int under_way;
	int back;

	/* A page no one sees has no frames to move in: its smooth scroll goes there at once. */
	page = context;
	if (page->background)
		smooth = 0;

	/* A person's scroll that goes on past a place made at once: the run (page_snap_place), or its settling, put back behind its start. */
	motion = page_scroll_motion_find(page, &scroller->node);
	under_way = motion != NULL;
	back = under_way && motion->kind == PAGE_MOTION_SETTLE &&
	    (x - motion->from_x) * (motion->to_x - motion->from_x) <= 0.0 &&
	    (y - motion->from_y) * (motion->to_y - motion->from_y) <= 0.0;
	if (!smooth && (back || page->snap.scroller == &scroller->node)) {
		if (x == scroller->scroll_x && y == scroller->scroll_y)
			return 0;
		motion_write(page, scroller, x, y, back ? 3 : 2);
		return 1;
	}
	if (page->snap.scroller == &scroller->node)
		page->snap.scroller = NULL;

	/* A scroll made at once, and one that nothing of this document can move, takes the element over. */
	connected = dom_is_connected(&scroller->node);
	if (!smooth || !connected || scroller->node.document != page->document) {
		if (under_way) {
			motion->scroller = NULL;
			(void)bind_note_scroll(&scroller->node, 0);
		}
		return 0;
	}

	/* Already there: nothing moves (one under way stops here). */
	if (x == scroller->scroll_x && y == scroller->scroll_y) {
		if (under_way) {
			motion->scroller = NULL;
			(void)bind_note_scroll(&scroller->node, 0);
		}
		return 0;
	}

	/* Succeeded: it moves there. */
	page_scroll_motion_to(page, &scroller->node, x, y, PAGE_MOTION_SMOOTH, 0.0);
	return 1;
}

/*
 * Takes a script's smooth scroll of the page's document to a place in CSS pixels (bind_host.scroll_smooth): returns 1
 * when the page moves there by itself; 0 leaves the scroll to be made at once, which stops one under way.
 */
int
page_scroll_motion_document(
	void *context,
	double x,
	double y)
{
	struct page *page;
	double zoom;
	double across;
	double down;

	/* A page no one sees has no frames to move in. */
	page = context;
	if (page->background)
		return 0;

	/* The place, within what the document scrolls over. */
	page_scroll_bound(page, &x, &y);

	/* Already there: nothing moves. */
	zoom = 1.0;
	if (page->device_scale > 0.0)
		zoom = page->device_scale;
	across = fabs(x * zoom - page->scroll_x);
	down = fabs(y * zoom - page->scroll_y);
	if (across < MOTION_SAME_PLACE && down < MOTION_SAME_PLACE)
		return 0;

	/* Succeeded: it moves there. */
	page_scroll_motion_to(page, &page->document->node, x, y, PAGE_MOTION_SMOOTH, 0.0);
	return 1;
}

/*
 * Brings the scrolls under way to where they are at the time now; returns whether any goes on.
 */
int
page_scroll_motion_step(
	struct page *page,
	double now)
{
	size_t index;
	int more;
	int moving;

	/* Every element that moves by itself. */
	moving = 0;
	for (index = 0; index < PAGE_SCROLL_MOTIONS; index++) {
		if (page->scroll_motions[index].scroller == NULL)
			continue;
		more = motion_step(page, &page->scroll_motions[index], now);
		if (more)
			moving = 1;
	}

	/* Succeeded: whether any goes on. */
	return moving;
}

/*
 * A person's input that moves an element (by a distance of the layout's pixels; gesture: a finger's or a pad's) while
 * its scroll is under way.  Returns 1 when the input is the tail of the run that scroll ends, and is dropped; otherwise
 * the scroll under way stops where it is, and the input moves the element from there.
 */
int
page_scroll_motion_input(
	struct page *page,
	struct dom_node *node,
	double delta_x,
	double delta_y,
	int gesture)
{
	struct page_scroll_motion *motion;
	int same;

	/* Only an element that moves by itself. */
	motion = page_scroll_motion_find(page, node);
	if (motion == NULL)
		return 0;

	/* A wheel that goes on the same way right after the run that settles now is its tail. */
	same = delta_x * (motion->to_x - motion->from_x) > 0.0 || delta_y * (motion->to_y - motion->from_y) > 0.0;
	if (motion->kind == PAGE_MOTION_SETTLE && !gesture && same && page->now - motion->input_at < MOTION_SAME_RUN) {
		motion->input_at = page->now;
		return 1;
	}

	/* Another input takes the element over. */
	page_scroll_motion_stop(page, node);

	/* Succeeded: the input moves it. */
	return 0;
}

/* Stops the scroll under way of an element where it is, as the person takes it (a finger down, an input). */
void
page_scroll_motion_stop(
	struct page *page,
	struct dom_node *node)
{
	struct page_scroll_motion *motion;

	/* The element's own. */
	motion = page_scroll_motion_find(page, node);
	if (motion == NULL)
		return;
	motion->scroller = NULL;

	/* Its scrollend comes as a person's scroll's does, when nothing more moves it. */
	(void)bind_note_scroll(node, 1);
}

/*
 * Tells where the page's own scroll goes (device pixels): where it is, or the end of the scroll under way.  The scroll
 * to a URL's fragment is told from another one by it.
 */
double
page_scroll_goal_y(
	struct page *page)
{
	const struct page_scroll_motion *motion;
	double zoom;
	double goal;

	/* A page that does not move by itself stays where it is. */
	motion = page_scroll_motion_find(page, &page->document->node);
	if (motion == NULL)
		return page->scroll_y;

	/* The end of the motion, in device pixels. */
	zoom = 1.0;
	if (page->device_scale > 0.0)
		zoom = page->device_scale;
	goal = motion->to_y * zoom;

	/* Succeeded: where it goes. */
	return goal;
}

/* Finds where a scroller is now: an element in its own pixels, the page's document in CSS pixels. */
static void
motion_where(
	struct page *page,
	struct dom_node *node,
	double *x,
	double *y)
{
	const struct dom_element *element;

	/* The page's own scroll. */
	if (node == &page->document->node) {
		page_scroll(page, x, y);
		return;
	}

	/* An element's. */
	element = (const struct dom_element *)node;
	*x = element->scroll_x;
	*y = element->scroll_y;
}

/* Gives a free place for a scroll under way; with none left, the one asked for first goes to its place at once. */
static struct page_scroll_motion *
motion_slot(
	struct page *page)
{
	struct page_scroll_motion *motion;
	struct page_scroll_motion *oldest;
	size_t index;

	/* A free one, or the oldest. */
	oldest = &page->scroll_motions[0];
	for (index = 0; index < PAGE_SCROLL_MOTIONS; index++) {
		motion = &page->scroll_motions[index];
		if (motion->scroller == NULL)
			return motion;
		if (motion->began < oldest->began)
			oldest = motion;
	}

	/* Succeeded: the oldest one's place, now free. */
	motion_finish(page, oldest);
	return oldest;
}

/* Brings one scroll under way to where it is at the time now; returns whether it goes on. */
static int
motion_step(
	struct page *page,
	struct page_scroll_motion *motion,
	double now)
{
	struct dom_element *element;
	double elapsed;
	double x;
	double y;
	double waited;
	int document;
	int done;
	int held;

	/* The page's own scroll, or an element that can still scroll. */
	document = motion->scroller == &page->document->node;
	element = NULL;
	if (!document) {
		element = motion_element(page, motion);
		if (element == NULL) {
			motion->scroller = NULL;
			return 0;
		}
	}

	/*
	 * The first step starts the time, at most a frame's worth back: what held the page up before it does not eat the
	 * way, and a finger's glide goes on at once.
	 */
	if (motion->start == MOTION_NOT_STARTED) {
		waited = now - motion->began;
		if (waited > MOTION_FIRST_STEP)
			waited = MOTION_FIRST_STEP;
		if (waited < 0.0)
			waited = 0.0;
		motion->start = now - waited;
	}

	/* Where it is at this time, within what the scroller scrolls over now. */
	elapsed = (now - motion->start) / 1000.0;
	if (elapsed < 0.0)
		elapsed = 0.0;
	done = motion_at(motion, elapsed, &x, &y);
	if (!document) {
		held = motion_keep_in_range(page, motion, element, &x, &y);
		if (held)
			done = 1;
	}
	if (done)
		motion->scroller = NULL;

	/* The page's own scroll is held within its range where it is placed. */
	if (document) {
		page_scroll_motion_place(page, x, y, done);
	} else if (done) {
		motion_write(page, element, x, y, 0);
	} else {
		motion_write(page, element, x, y, 3);
	}

	/* Succeeded: whether it goes on. */
	return !done;
}

/* Gives the element of a scroll under way, or NULL when it left the document or scrolls no more. */
static struct dom_element *
motion_element(
	struct page *page,
	const struct page_scroll_motion *motion)
{
	struct dom_node *node;
	const struct layout_box *box;
	int connected;
	int clips;

	node = motion->scroller;
	if (node == NULL || node->type != DOM_ELEMENT || node->document != page->document)
		return NULL;
	connected = dom_is_connected(node);
	if (!connected)
		return NULL;
	(void)page_layout_current(page);
	box = page_first_box(page, node);
	if (box == NULL || box->kind != LAYOUT_BLOCK)
		return NULL;
	clips = layout_clips(box);
	if (!clips)
		return NULL;

	/* Succeeded: the element. */
	return (struct dom_element *)node;
}

/*
 * Holds a step's place, and the destination, within what the element scrolls over (its content may have shrunk on
 * the way).  Returns whether the destination was out of it, which ends the motion at its edge.
 */
static int
motion_keep_in_range(
	struct page *page,
	struct page_scroll_motion *motion,
	const struct dom_element *element,
	double *x,
	double *y)
{
	struct page_scroll_state state;
	double to_x;
	double to_y;
	int ranged;
	int out;

	/* The range as it is laid out now, with a hidden axis's (a script's scroll moves it); an element with none is left as it is. */
	ranged = page_script_scroll_range(&page->layout, element, &state);
	if (!ranged || !(state.zoom > 0.0))
		return 0;

	/* The destination, in the element's pixels (a part of a pixel out is the snap's rounding). */
	to_x = motion->to_x;
	to_y = motion->to_y;
	page_scroll_clamp(&to_x, state.low_x / state.zoom, state.high_x / state.zoom);
	page_scroll_clamp(&to_y, state.low_y / state.zoom, state.high_y / state.zoom);
	out = 0;
	if (fabs(to_x - motion->to_x) > MOTION_NEAR)
		out = 1;
	if (fabs(to_y - motion->to_y) > MOTION_NEAR)
		out = 1;
	if (out) {
		motion->to_x = to_x;
		motion->to_y = to_y;
		*x = to_x;
		*y = to_y;
		return 1;
	}

	/* The way there stays inside too. */
	page_scroll_clamp(x, state.low_x / state.zoom, state.high_x / state.zoom);
	page_scroll_clamp(y, state.low_y / state.zoom, state.high_y / state.zoom);

	/* The motion goes on. */
	return 0;
}

/* Finds where a scroll under way is after a time (seconds); returns whether it has arrived. */
static int
motion_at(
	const struct page_scroll_motion *motion,
	double elapsed,
	double *x,
	double *y)
{
	double duration;
	double progress;
	double left_x;
	double left_y;

	*x = motion->to_x;
	*y = motion->to_y;

	/* The eased curve, over a time by the distance. */
	if (motion->kind == PAGE_MOTION_SMOOTH) {
		duration = sqrt(fmax(fabs(motion->to_x - motion->from_x), fabs(motion->to_y - motion->from_y))) / MOTION_PACE;
		if (duration > MOTION_SMOOTH_LONGEST)
			duration = MOTION_SMOOTH_LONGEST;
		if (elapsed >= duration)
			return 1;
		progress = (double)css_timing_ease((float)(elapsed / duration), MOTION_CURVE);
		*x = motion->from_x + (motion->to_x - motion->from_x) * progress;
		*y = motion->from_y + (motion->to_y - motion->from_y) * progress;
		return 0;
	}

	/* The spring, until what is left of both axes is too small to see. */
	left_x = motion_spring(motion->from_x, motion->to_x, motion->velocity_x, elapsed);
	left_y = motion_spring(motion->from_y, motion->to_y, motion->velocity_y, elapsed);
	if (elapsed >= MOTION_LONGEST)
		return 1;
	if (fabs(left_x) < MOTION_NEAR && fabs(left_y) < MOTION_NEAR)
		return 1;
	*x = motion->to_x + left_x;
	*y = motion->to_y + left_y;

	/* Succeeded: still on the way. */
	return 0;
}

/*
 * The part of one axis's way left (where it is less its place) after a time (seconds) of a critically damped spring,
 * which starts with a velocity toward the place (0: at rest).  A velocity too high for the spring's rate to stop there
 * raises the rate so that it arrives without passing it.
 */
static double
motion_spring(
	double from,
	double to,
	double velocity,
	double elapsed)
{
	double distance;
	double omega;
	double left;

	/* No way to go. */
	distance = from - to;
	if (distance == 0.0)
		return 0.0;

	/* The rate. */
	omega = MOTION_OMEGA;
	if (fabs(velocity) > omega * fabs(distance))
		omega = fabs(velocity) / fabs(distance);

	/* Succeeded: (d + (v + w d) t) e^(-w t). */
	left = (distance + (velocity + omega * distance) * elapsed) * exp(-omega * elapsed);
	return left;
}

/* Writes an element's place with its events (user: as bind_note_scroll's). */
static void
motion_write(
	struct page *page,
	struct dom_element *element,
	double x,
	double y,
	int user)
{
	element->scroll_x = x;
	element->scroll_y = y;
	dom_note_change(&element->node, DOM_CHANGE_SCROLL, NULL, NULL);
	(void)bind_note_scroll(&element->node, user);
	page_scroll_shown_note(page, &element->node);
}

/* Puts the scroller of a scroll under way at its place at once. */
static void
motion_finish(
	struct page *page,
	struct page_scroll_motion *motion)
{
	struct dom_element *element;

	/* The page's own scroll. */
	if (motion->scroller == &page->document->node) {
		motion->scroller = NULL;
		page_scroll_motion_place(page, motion->to_x, motion->to_y, 1);
		return;
	}

	/* An element's. */
	element = motion_element(page, motion);
	motion->scroller = NULL;
	if (element != NULL)
		motion_write(page, element, motion->to_x, motion->to_y, 0);
}
