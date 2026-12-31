/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The glide of the zoomed photo under a finger (pan.h).  libkeiland's
 * scroller, the inertia of every program, holds how far the area's left top
 * corner is from the picture's: the range is what of the picture the area
 * cannot show, nothing along an axis the picture fits.  Each step writes the
 * view from it: the middle within the edges, and what the rubber band shows
 * past an edge as the view's pull (zoom.c).  A view changed another way (a
 * key, a button, another photo, the grid, the window's size) ends the glide.
 */

#include "pan.h"

#include <errno.h>

static int pan_zoomed(const struct ph_view *view);
static int pan_changed(const struct ph_pan *pan, const struct ph_view *view);
static void pan_note(struct ph_pan *pan, const struct ph_view *view);
static double pan_range(double drawn, double area);
static void pan_axis(double position, double drawn, double area, double *middle, double *pull);

/*
 * Makes the scroller of the zoomed photo.
 */
int
ph_pan_open(
	struct ph_pan *pan)
{
	/* Nothing held or moving yet. */
	pan->held = 0;
	pan->moving = 0;

	/* The inertia. */
	pan->scroller = kl_scroller_create();
	if (pan->scroller == NULL)
		return ENOMEM;

	/* Succeeded: the photo can glide. */
	return 0;
}

/*
 * Frees the scroller.
 */
void
ph_pan_close(
	struct ph_pan *pan)
{
	/* The scroller alone is owned; destroying none is nothing. */
	kl_scroller_destroy(pan->scroller);
	pan->scroller = NULL;
	pan->held = 0;
	pan->moving = 0;
}

/*
 * A finger touches the area of a zoomed photo: the scroller takes the
 * picture from where it is, or catches its glide.
 */
int
ph_pan_press(
	struct ph_pan *pan,
	struct ph_view *view,
	uint64_t now_us)
{
	double width;
	double height;
	double range_x;
	double range_y;
	int changed;
	int zoomed;
	int caught;

	/* A glide whose view changed since the last step is over: the view is taken as it is now. */
	changed = 0;
	if (pan->moving)
		changed = pan_changed(pan, view);
	if (changed)
		ph_pan_stop(pan, view);

	/* Only a zoomed photo moves under the finger. */
	zoomed = pan_zoomed(view);
	if (pan->scroller == NULL || !zoomed) {
		ph_pan_stop(pan, view);
		return 0;
	}

	/* The range is what of the picture the area cannot show. */
	width = view->fit_width * view->zoom;
	height = view->fit_height * view->zoom;
	range_x = pan_range(width, view->area_width);
	range_y = pan_range(height, view->area_height);
	(void)kl_scroller_set_bounds(pan->scroller, 0.0, range_x, 0.0, range_y, view->area_width, view->area_height);

	/* At rest it starts from where the picture is; gliding it keeps its own place. */
	if (!pan->moving) {
		kl_scroller_set_position(pan->scroller,
					 view->middle_x * width - view->area_width / 2.0,
					 view->middle_y * height - view->area_height / 2.0);
	}

	/* The press, which stops a glide. */
	caught = kl_scroller_press(pan->scroller, now_us);
	pan->held = 1;
	pan->moving = 1;
	pan_note(pan, view);
	if (caught)
		ph_log("PAN caught");

	/* Succeeded: whether a glide was caught. */
	return caught;
}

/*
 * The finger on the photo has moved by dx, dy since it touched.
 */
void
ph_pan_drag(
	struct ph_pan *pan,
	double dx,
	double dy)
{
	/* A finger that did not press it moves nothing. */
	if (!pan->held)
		return;

	kl_scroller_drag(pan->scroller, dx, dy);
}

/*
 * The finger lifts: the picture glides on at its speed, or settles.
 */
void
ph_pan_release(
	struct ph_pan *pan,
	uint64_t now_us,
	double vx,
	double vy)
{
	int flung;

	/* Only a finger that pressed it. */
	if (!pan->held)
		return;

	/* The scroller throws it. */
	pan->held = 0;
	flung = kl_scroller_release(pan->scroller, now_us, vx, vy);
	if (flung)
		ph_log("PAN fling vx=%.0f vy=%.0f", vx, vy);
}

/*
 * The compositor took the finger: nothing is thrown, a pull springs back.
 */
void
ph_pan_cancel(
	struct ph_pan *pan,
	uint64_t now_us)
{
	/* Only a finger that pressed it. */
	if (!pan->held)
		return;

	pan->held = 0;
	kl_scroller_cancel(pan->scroller, now_us);
}

/*
 * Moves the view on to a time from the scroller; a view changed another way
 * ends the glide and stays as it was made.
 */
int
ph_pan_step(
	struct ph_pan *pan,
	struct ph_view *view,
	uint64_t now_us)
{
	double left;
	double top;
	double width;
	double height;
	double x;
	double y;
	int changed;
	int animating;

	/* Nothing moves. */
	if (!pan->moving)
		return 0;

	/* A view changed another way. */
	changed = pan_changed(pan, view);
	if (changed) {
		ph_pan_stop(pan, view);
		return 0;
	}

	/* The scroller's place at the time: the middle within the edges, the rest the pull. */
	x = 0.0;
	y = 0.0;
	animating = kl_scroller_step(pan->scroller, now_us, &x, &y);
	pan_axis(x, view->fit_width * view->zoom, view->area_width, &view->middle_x, &view->pull_x);
	pan_axis(y, view->fit_height * view->zoom, view->area_height, &view->middle_y, &view->pull_y);

	/* The middle as the view holds it (the drawing would only hold it so again), which is what was written. */
	ph_view_place(view, &left, &top, &width, &height);
	pan_note(pan, view);

	/* At rest the scroller lets the view go. */
	if (!animating && !pan->held) {
		pan->moving = 0;
		ph_log("PAN rest");
	}

	/* Succeeded: whether to draw another frame. */
	return animating;
}

/*
 * Ends a glide and the pull where they are.
 */
void
ph_pan_stop(
	struct ph_pan *pan,
	struct ph_view *view)
{
	/* The scroller's place is read again at the next press. */
	pan->held = 0;
	pan->moving = 0;
	view->pull_x = 0.0;
	view->pull_y = 0.0;
}

/* Tells whether a drawn photo is shown whole and zoomed. */
static int
pan_zoomed(
	const struct ph_view *view)
{
	if (view->open < 0 || view->zoom <= 1.0)
		return 0;
	if (view->fit_width <= 0.0 || view->fit_height <= 0.0)
		return 0;
	return 1;
}

/* Tells whether the view is no longer as the last step left it. */
static int
pan_changed(
	const struct ph_pan *pan,
	const struct ph_view *view)
{
	if (view->open != pan->written_open || view->zoom != pan->written_zoom)
		return 1;
	if (view->middle_x != pan->written_middle_x || view->middle_y != pan->written_middle_y)
		return 1;
	if (view->fit_width != pan->written_fit_width || view->fit_height != pan->written_fit_height)
		return 1;
	if (view->area_width != pan->written_area_width || view->area_height != pan->written_area_height)
		return 1;
	return 0;
}

/* Keeps the view as it is, to see a change made another way. */
static void
pan_note(
	struct ph_pan *pan,
	const struct ph_view *view)
{
	pan->written_open = view->open;
	pan->written_zoom = view->zoom;
	pan->written_middle_x = view->middle_x;
	pan->written_middle_y = view->middle_y;
	pan->written_fit_width = view->fit_width;
	pan->written_fit_height = view->fit_height;
	pan->written_area_width = view->area_width;
	pan->written_area_height = view->area_height;
}

/* How far a picture drawn so long moves in an area: none when it fits. */
static double
pan_range(
	double drawn,
	double area)
{
	if (drawn <= area)
		return 0.0;
	return drawn - area;
}

/* Writes one axis of the view from the scroller's place: the middle within the edges, the pull past them. */
static void
pan_axis(
	double position,
	double drawn,
	double area,
	double *middle,
	double *pull)
{
	double within;
	double range;

	/* The place within the edges. */
	range = pan_range(drawn, area);
	within = position;
	if (within < 0.0)
		within = 0.0;
	if (within > range)
		within = range;

	/* The middle of the area there; the picture is drawn the other way past it. */
	*middle = (within + area / 2.0) / drawn;
	*pull = within - position;
}
