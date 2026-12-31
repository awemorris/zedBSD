/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The touch of PDF Viewer's sidebar, with libkeiland's gestures and scroller
 * (touch-sidebar.h).
 *
 * The scroller owns the column from a touch until it rests: each tick sets
 * the column's scroll from it, the part past an end going to the app's
 * sidebar_pull, which the frame and the clicks add to the scroll.  A move
 * made elsewhere in the meantime (the wheel, the page in view followed, a
 * resize, a switch of the column, another document) stops the glide and is
 * taken over rather than undone.
 */

#include "touch-sidebar.h"

#include <errno.h>
#include <math.h>
#include <string.h>

/* How often the column is placed while a finger is down or it glides, in milliseconds. */
#define SIDEBAR_TICK_MS		16

static int sidebar_hidden(const struct pv_app *app);
static int sidebar_bounds(struct pv_sidebar_touch *side, struct pv_app *app);
static void sidebar_take(struct pv_sidebar_touch *side, struct pv_app *app);
static void sidebar_sync(struct pv_sidebar_touch *side, struct pv_app *app, uint64_t now);
static void sidebar_press(struct pv_sidebar_touch *side, struct pv_app *app, uint64_t now);
static void sidebar_stop(struct pv_sidebar_touch *side, struct pv_app *app);
static void sidebar_gestures(struct pv_sidebar_touch *side, struct pv_app *app, uint64_t now);
static void sidebar_click(struct pv_app *app, double x, double y, uint64_t now);

/*
 * Makes the gestures and the scroller.
 *
 * Returns 0, or ENOMEM.
 */
int
pv_sidebar_touch_open(
	struct pv_sidebar_touch *side)
{
	/* Nothing held yet. */
	memset(side, 0, sizeof(*side));

	/* The finger's gestures. */
	side->gesture = kl_gesture_create();
	if (side->gesture == NULL)
		return ENOMEM;

	/* The column's scroller. */
	side->scroller = kl_scroller_create();
	if (side->scroller == NULL) {
		kl_gesture_destroy(side->gesture);
		side->gesture = NULL;
		return ENOMEM;
	}

	/* Succeeded: a finger can be taken. */
	return 0;
}

/*
 * Frees the gestures and the scroller.
 */
void
pv_sidebar_touch_close(
	struct pv_sidebar_touch *side)
{
	/* Both, when they were made. */
	if (side->scroller != NULL)
		kl_scroller_destroy(side->scroller);
	if (side->gesture != NULL)
		kl_gesture_destroy(side->gesture);
	memset(side, 0, sizeof(*side));
}

/*
 * Takes one touch input of the sidebar's finger: the first one down, then
 * that finger's motion and lift, and a cancel.  Another finger is left alone.
 */
void
pv_sidebar_touch_event(
	struct pv_sidebar_touch *side,
	struct pv_app *app,
	const struct kl_window_event *event)
{
	uint64_t time;
	int error;

	/* Nothing without the gestures. */
	if (side->gesture == NULL)
		return;

	/* The event's time. */
	time = event->time_us;

	/* Hands the finger to the gestures. */
	switch (event->kind) {
	case KL_WINDOW_TOUCH_DOWN:
		/* Only the first finger. */
		if (side->fingers != 0U)
			return;

		/* It presses the scroller where the column is. */
		sidebar_press(side, app, event->arrival_us);
		error = kl_gesture_down(side->gesture, event->id, time, event->arrival_us, event->x, event->y);
		if (error == 0) {
			side->fingers = 1U;
			side->id = event->id;
		}
		break;
	case KL_WINDOW_TOUCH_MOTION:
		/* Only the finger the sidebar holds. */
		if (side->fingers == 0U || event->id != side->id)
			return;
		(void)kl_gesture_motion(side->gesture, event->id, time, event->arrival_us, event->x, event->y);
		break;
	case KL_WINDOW_TOUCH_UP:
		/* Only the finger the sidebar holds. */
		if (side->fingers == 0U || event->id != side->id)
			return;
		error = kl_gesture_up(side->gesture, event->id, time);
		if (error == 0)
			side->fingers = 0U;
		break;
	case KL_WINDOW_TOUCH_CANCEL:
		kl_gesture_cancel(side->gesture);
		side->fingers = 0U;
		break;
	default:
		return;
	}

	/* What the finger means so far. */
	sidebar_gestures(side, app, event->arrival_us);
}

/*
 * A touch pad's two fingers move the column by the event's dy (pixels, as a
 * wheel scrolls) at the compositor's time: the scroller takes the column at
 * their first move and follows them, as a finger on the screen does.  Fingers
 * that have not moved only stop a column that glides.
 */
void
pv_sidebar_touch_pad(
	struct pv_sidebar_touch *side,
	struct pv_app *app,
	const struct kl_window_event *event)
{
	double *scroll;
	int hidden;
	int holding;
	int caught;

	/* Nothing without a scroller, or without a column to move. */
	hidden = sidebar_hidden(app);
	if (side->scroller == NULL || hidden)
		return;

	/* A column at rest is left alone by fingers that have not moved. */
	if (event->dx == 0.0 && event->dy == 0.0 && !side->moving)
		return;

	/* The first move: the column's bounds, and its place unless the scroller owns it already. */
	holding = kl_scroller_axis_holding(side->scroller);
	if (!holding) {
		sidebar_sync(side, app, event->arrival_us);
		sidebar_take(side, app);
	}

	/* The scroller follows the fingers and owns the column until it rests. */
	caught = kl_scroller_axis(side->scroller, 0.0, event->dy, event->time_us, event->arrival_us);
	side->moving = 1;
	app->touching = 1;
	if (caught) {
		scroll = pv_sidebar_scroll(app);
		pv_log("TOUCH sidebar caught y=%.1f", *scroll);
	}
}

/*
 * The touch pad's fingers lift: the column flies on at their velocity, as
 * libkeiland's scroller throws it.
 */
void
pv_sidebar_touch_pad_stop(
	struct pv_sidebar_touch *side,
	const struct kl_window_event *event)
{
	double vx;
	double vy;
	int flung;

	/* The scroller throws the column the fingers held. */
	flung = kl_scroller_axis_stop(side->scroller, event->time_us, event->arrival_us, &vx, &vy);
	if (flung)
		pv_log("TOUCH sidebar release vy=%.0f", vy);
}

/*
 * Moves time on for the sidebar: places the column at the frame's time from
 * the finger or from the gliding scroller, and notices a move of the column
 * made elsewhere.
 *
 * Returns how many milliseconds until the column should be placed again (-1
 * when nothing moves and no finger is down).
 */
int
pv_sidebar_touch_tick(
	struct pv_sidebar_touch *side,
	struct pv_app *app,
	uint64_t now)
{
	double *scroll;
	double x;
	double y;
	double dx;
	double dy;
	double inside;
	double pull;
	int animating;
	int holding;
	int hidden;
	int error;

	/* Nothing without the gestures. */
	if (side->gesture == NULL)
		return -1;

	/* The gestures found by now (a long press, which the sidebar lets pass). */
	sidebar_gestures(side, app, now);

	/* Nothing to do while nothing is touched or moving. */
	if (!side->pressed &&
	    !side->moving &&
	    side->fingers == 0U)
		return -1;

	/* The column may have gone under the finger (the sidebar closed, the password card). */
	hidden = sidebar_hidden(app);
	if (hidden) {
		sidebar_stop(side, app);
		if (side->fingers > 0U)
			return SIDEBAR_TICK_MS;
		return -1;
	}

	/* A move made elsewhere is taken over. */
	sidebar_sync(side, app, now);

	/* A drag moves the scroller with the finger, resampled for the frame. */
	if (side->dragging && side->pressed) {
		error = kl_gesture_drag_offset(side->gesture, now, &dx, &dy);
		if (error == 0)
			kl_scroller_drag(side->scroller, 0.0, dy - side->base);
	}

	/* The column where the scroller is at the frame's time: the part past an end is the pull. */
	animating = kl_scroller_step(side->scroller, now, &x, &y);
	scroll = pv_sidebar_scroll(app);
	if (side->moving) {
		inside = y;
		if (inside < 0.0)
			inside = 0.0;
		if (inside > side->largest)
			inside = side->largest;
		pull = y - inside;
		if (inside != *scroll || pull != app->sidebar_pull) {
			*scroll = inside;
			app->sidebar_pull = pull;
			app->dirty = 1;
		}
	}

	/* What the column was set to, to see a move made elsewhere. */
	side->written = *scroll;

	/* The column rests once it stops with no finger on it. */
	holding = kl_scroller_axis_holding(side->scroller);
	if (!animating &&
	    !side->pressed &&
	    side->fingers == 0U &&
	    !holding &&
	    side->moving) {
		side->moving = 0;
		if (app->sidebar_pull != 0.0) {
			app->sidebar_pull = 0.0;
			app->dirty = 1;
		}
		pv_log("TOUCH sidebar rest y=%.1f", *scroll);
	}

	/* A finger down or a gliding column wants the next tick soon. */
	if (animating || holding || side->fingers > 0U)
		return SIDEBAR_TICK_MS;

	/* Nothing moves: no tick is due. */
	return -1;
}

/* Tells whether there is no column to move: no sidebar, or the password card in front. */
static int
sidebar_hidden(
	const struct pv_app *app)
{
	int width;

	/* The card takes every input. */
	if (app->asking_password)
		return 1;

	/* No sidebar, so no column (nor without a document). */
	width = pv_app_sidebar_width(app);
	return width == 0;
}

/*
 * Gives the scroller the column's bounds as laid out now (only when they
 * changed).  Returns 1 when they changed.
 */
static int
sidebar_bounds(
	struct pv_sidebar_touch *side,
	struct pv_app *app)
{
	double largest;
	double height;
	int switch_height;

	/* How far the column can go, and the view below the switch, at least a pixel. */
	largest = pv_sidebar_largest(app);
	switch_height = pv_contents_switch_height(app);
	height = (double)(app->height - switch_height);
	if (height < 1.0)
		height = 1.0;

	/* Unchanged bounds leave the scroller alone. */
	if (largest == side->largest && height == side->height)
		return 0;

	/* The new bounds: only up and down. */
	(void)kl_scroller_set_bounds(side->scroller, 0.0, 0.0, 0.0, largest, (double)PV_SIDEBAR_WIDTH, height);
	side->largest = largest;
	side->height = height;
	return 1;
}

/*
 * Makes the scroller's column the one shown: from where it is, unless the
 * scroller already owns it (a place set then would cut a stretch short).
 */
static void
sidebar_take(
	struct pv_sidebar_touch *side,
	struct pv_app *app)
{
	double *scroll;

	/* The place, when the scroller does not hold it. */
	scroll = pv_sidebar_scroll(app);
	(void)sidebar_bounds(side, app);
	if (!side->moving)
		kl_scroller_set_position(side->scroller, 0.0, *scroll);

	/* Which column it is, and what was last set in it. */
	side->contents = pv_contents_shown(app);
	side->document = app->document.document;
	side->written = *scroll;
}

/*
 * Stops a glide when the column was moved, switched, resized or replaced
 * elsewhere, and takes the column where it is now; a finger still down goes
 * on from there.
 */
static void
sidebar_sync(
	struct pv_sidebar_touch *side,
	struct pv_app *app,
	uint64_t now)
{
	double *scroll;
	int changed;
	int contents;

	/* The bounds as they are now, whether or not the scroller owns the column. */
	changed = sidebar_bounds(side, app);
	if (!side->moving)
		return;

	/* Nothing changed elsewhere. */
	contents = pv_contents_shown(app);
	scroll = pv_sidebar_scroll(app);
	if (!changed &&
	    contents == side->contents &&
	    app->document.document == side->document &&
	    *scroll == side->written)
		return;

	/* The glide stops, and a stretch goes with it. */
	if (app->sidebar_pull != 0.0) {
		app->sidebar_pull = 0.0;
		app->dirty = 1;
	}
	kl_scroller_set_position(side->scroller, 0.0, *scroll);
	side->moving = 0;

	/* A finger still down drags on from the new place. */
	if (side->pressed)
		sidebar_press(side, app, now);
}

/*
 * Presses the scroller where the column is: it takes the column over, and a
 * press on a gliding column catches it.
 */
static void
sidebar_press(
	struct pv_sidebar_touch *side,
	struct pv_app *app,
	uint64_t now)
{
	double *scroll;
	double dx;
	double dy;
	int caught;
	int error;

	/* A move made elsewhere since the last tick is seen first (not when a sync is pressing again). */
	if (!side->pressed)
		sidebar_sync(side, app, now);
	sidebar_take(side, app);

	/* The press; a first press on a gliding column catches it. */
	caught = kl_scroller_press(side->scroller, now);
	if (!side->pressed) {
		side->caught = caught;
		if (caught) {
			scroll = pv_sidebar_scroll(app);
			pv_log("TOUCH sidebar caught y=%.1f", *scroll);
		}
	}

	/* The scroller owns the column from here. */
	side->pressed = 1;
	side->moving = 1;

	/* A drag already going on is measured from here. */
	side->base = 0.0;
	error = kl_gesture_drag_offset(side->gesture, now, &dx, &dy);
	if (error == 0)
		side->base = dy;
}

/* Lets go of a column that is gone: no drag, no glide, no stretch. */
static void
sidebar_stop(
	struct pv_sidebar_touch *side,
	struct pv_app *app)
{
	/* The scroller drops what it holds. */
	kl_scroller_set_position(side->scroller, 0.0, 0.0);
	side->pressed = 0;
	side->dragging = 0;
	side->moving = 0;

	/* A stretch goes too. */
	if (app->sidebar_pull != 0.0) {
		app->sidebar_pull = 0.0;
		app->dirty = 1;
	}
}

/* Takes the gestures found so far and does what each means. */
static void
sidebar_gestures(
	struct pv_sidebar_touch *side,
	struct pv_app *app,
	uint64_t now)
{
	struct kl_gesture_event gesture;
	int flung;
	int found;
	int hidden;

	/* Each gesture in turn. */
	for (;;) {
		found = kl_gesture_next(side->gesture, now, &gesture);
		if (!found)
			break;

		/* Does what the gesture means; a double tap follows its tap, which clicked, and a long press does nothing. */
		switch (gesture.kind) {
		case KL_GESTURE_TAP:
			/* A tap that caught a gliding column chooses nothing. */
			hidden = sidebar_hidden(app);
			if (!side->caught && !hidden)
				sidebar_click(app, gesture.x, gesture.y, now);
			break;
		case KL_GESTURE_DRAG_BEGIN:
			side->dragging = 1;
			pv_log("TOUCH sidebar drag");
			break;
		case KL_GESTURE_DRAG_END:
			/* The column glides on at the finger's velocity. */
			if (side->dragging && side->pressed) {
				flung = kl_scroller_release(side->scroller, now, 0.0, gesture.vy);
				pv_log("TOUCH sidebar release vy=%.0f fling=%d", gesture.vy, flung);
				side->pressed = 0;
			}
			side->dragging = 0;
			break;
		case KL_GESTURE_CANCEL:
			/* The compositor took the finger: no fling; a stretch springs back. */
			if (side->pressed)
				kl_scroller_cancel(side->scroller, now);
			side->pressed = 0;
			side->dragging = 0;
			break;
		default:
			break;
		}
	}

	/* The finger lifted without a drag: the scroller is let go still (a column past an end springs back). */
	if (side->fingers == 0U && side->pressed) {
		kl_scroller_release(side->scroller, now, 0.0, 0.0);
		side->pressed = 0;
		side->dragging = 0;
	}
}

/* Clicks the pointer's left button at a place of the sidebar, choosing what is under it. */
static void
sidebar_click(
	struct pv_app *app,
	double x,
	double y,
	uint64_t now)
{
	struct pv_event pointer;

	/* The left button at the finger's place. */
	memset(&pointer, 0, sizeof(pointer));
	pointer.x = (int)floor(x);
	pointer.y = (int)floor(y);
	pointer.button = PV_BUTTON_LEFT;
	pointer.time = now / 1000U;

	/* The pointer comes, presses and lets go. */
	pointer.type = PV_EVENT_MOTION;
	pv_app_event(app, &pointer);
	pointer.type = PV_EVENT_BUTTON;
	pointer.pressed = 1;
	pv_app_event(app, &pointer);
	pointer.pressed = 0;
	pv_app_event(app, &pointer);
}
