/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The zoom of the photo shown whole in Photos: how many times the fitted
 * size it is drawn (view->zoom, 1 to ZOOM_MAX) and which place of the
 * picture is at the middle of its area (view->middle_x and middle_y, shares
 * of the picture).  Only the arithmetic: view.c gives the fitted size and
 * the area of the last frame and draws the picture where ph_view_place
 * says, main.c turns the wheel, the pointer and the fingers into zooms and
 * pans.  A picture a finger pulls past an edge is drawn that far beyond the
 * middle's place (view->pull_x and pull_y, set by pan.c); a fit or a zoom
 * ends the pull.
 */

#include "app.h"

/* The most a photo is zoomed, in times its fitted size. */
#define ZOOM_MAX	8.0

static int zoom_possible(const struct ph_view *view);
static double zoom_hold(double middle, double area, double drawn);
static void zoom_settle(struct ph_view *view);

/* Shows the photo fitted again, its middle in the middle, and ends a pan. */
void
ph_view_fit(
	struct ph_view *view)
{
	view->zoom = 1.0;
	view->middle_x = 0.5;
	view->middle_y = 0.5;
	view->pull_x = 0.0;
	view->pull_y = 0.0;
	view->panning = 0;
}

/*
 * Zooms by a factor, keeping the place of the picture under x, y (logical
 * units of the window) where it is, unless the picture's edge would come
 * inside its area.
 */
void
ph_view_zoom(
	struct ph_view *view,
	double factor,
	double x,
	double y)
{
	double left;
	double top;
	double width;
	double height;
	double share_x;
	double share_y;
	double zoom;

	/* Nothing to zoom before a picture was drawn. */
	if (!zoom_possible(view) || !(factor > 0.0))
		return;

	/* The place of the picture under the point, as shares of it. */
	ph_view_place(view, &left, &top, &width, &height);
	share_x = (x - left) / width;
	share_y = (y - top) / height;

	/* The place was found where the picture is pulled to; the new middle holds it there without the pull. */
	view->pull_x = 0.0;
	view->pull_y = 0.0;

	/* The new zoom, between fitted and the most. */
	zoom = view->zoom * factor;
	if (zoom < 1.0)
		zoom = 1.0;
	if (zoom > ZOOM_MAX)
		zoom = ZOOM_MAX;
	view->zoom = zoom;

	/* The middle that keeps that place under the point. */
	width = view->fit_width * zoom;
	height = view->fit_height * zoom;
	view->middle_x = share_x + (view->area_x + view->area_width / 2.0 - x) / width;
	view->middle_y = share_y + (view->area_y + view->area_height / 2.0 - y) / height;
	zoom_settle(view);
}

/* Moves a zoomed picture by logical units (a drag); a fitted one stays. */
void
ph_view_pan(
	struct ph_view *view,
	double dx,
	double dy)
{
	if (!zoom_possible(view) || view->zoom <= 1.0)
		return;

	view->middle_x -= dx / (view->fit_width * view->zoom);
	view->middle_y -= dy / (view->fit_height * view->zoom);
	zoom_settle(view);
}

/*
 * Where the picture is drawn now (logical units of the window); the middle
 * is first held so that no edge comes inside the area, and the pull past an
 * edge is added.
 */
void
ph_view_place(
	struct ph_view *view,
	double *left,
	double *top,
	double *width,
	double *height)
{
	zoom_settle(view);
	*width = view->fit_width * view->zoom;
	*height = view->fit_height * view->zoom;
	*left = view->area_x + view->area_width / 2.0 - view->middle_x * *width + view->pull_x;
	*top = view->area_y + view->area_height / 2.0 - view->middle_y * *height + view->pull_y;
}

/* Tells whether a photo is shown whole and was drawn. */
static int
zoom_possible(
	const struct ph_view *view)
{
	return view->open >= 0 && view->fit_width > 0.0 && view->fit_height > 0.0;
}

/* The middle held along one axis: the centre while the picture is no larger than its area, else no edge inside it. */
static double
zoom_hold(
	double middle,
	double area,
	double drawn)
{
	double half;

	if (drawn <= area)
		return 0.5;

	half = area / drawn / 2.0;
	if (middle < half)
		return half;
	if (middle > 1.0 - half)
		return 1.0 - half;
	return middle;
}

/* Holds the middle within the picture's edges at the zoom now. */
static void
zoom_settle(
	struct ph_view *view)
{
	if (!zoom_possible(view))
		return;

	view->middle_x = zoom_hold(view->middle_x, view->area_width, view->fit_width * view->zoom);
	view->middle_y = zoom_hold(view->middle_y, view->area_height, view->fit_height * view->zoom);
}
