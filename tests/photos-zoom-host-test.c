/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The arithmetic of the zoom of Photos' photo shown whole (zoom.c): the
 * place under the pointer stays, the zoom is between fitted and 8 times,
 * no edge of the picture comes inside its area, and a fitted picture stays
 * in the middle.  The window is 1000 by 700 units, its area under the top
 * bar 56 to 664.
 *
 * The glide of a zoomed picture under a finger (pan.c, with libkeiland's
 * scroller): the picture follows the finger one to one, glides on when let
 * go at a speed, pulls past its edges and springs back, is caught by a
 * press, and stops when the view changes some other way.
 *
 *   sh tests/photos-zoom-host-test.sh [OUTDIR]
 *
 * The last line is `photos-zoom-host-test: PASS` or FAIL.
 */

#include "app.h"
#include "pan.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* The place under the pointer may move this much (logical units). */
#define TEST_NEAR	0.5

/* The first time of a test (us), and how often the glide is stepped (a frame). */
#define TEST_START	1000000U
#define TEST_FRAME	10000U

/* The most a glide is stepped before it is taken not to end. */
#define TEST_LONGEST	6000000U

static unsigned test_failures;

static void test_expect(const char *name, int truth);
static void test_close(const char *name, double found, double expected);
static void test_view(struct ph_view *view, double fit_width, double fit_height);
static void test_anchor(void);
static void test_limits(void);
static void test_edges(void);
static void test_tall(void);
static void test_nothing(void);
static void test_zoomed(struct ph_view *view, struct ph_pan *pan, double fit_width, double fit_height, double zoom);
static uint64_t test_run(struct ph_pan *pan, struct ph_view *view, uint64_t start_us, double *most_pull);
static double test_left(struct ph_view *view);
static double test_top(struct ph_view *view);
static void test_pan_drag(void);
static void test_pan_fling(void);
static void test_pan_edges(void);
static void test_pan_fixed_axis(void);
static void test_pan_catch(void);
static void test_pan_changed(void);
static void test_pan_zoom_pulled(void);
static void test_pan_cancel(void);

/* Records a check that is not true. */
static void
test_expect(
	const char *name,
	int truth)
{
	if (truth)
		return;

	printf("FAIL %s\n", name);
	test_failures++;
}

/* Checks a number within TEST_NEAR. */
static void
test_close(
	const char *name,
	double found,
	double expected)
{
	if (fabs(found - expected) <= TEST_NEAR)
		return;

	printf("FAIL %s: %.3f, expected %.3f\n", name, found, expected);
	test_failures++;
}

/* A photo shown whole, drawn once at a fitted size in the window's area. */
static void
test_view(
	struct ph_view *view,
	double fit_width,
	double fit_height)
{
	memset(view, 0, sizeof(*view));
	view->open = 0;
	view->area_x = 0.0;
	view->area_y = 56.0;
	view->area_width = 1000.0;
	view->area_height = 608.0;
	view->fit_width = fit_width;
	view->fit_height = fit_height;
	ph_view_fit(view);
}

/* Fitted, the picture is in the middle; a zoom keeps the place under the pointer. */
static void
test_anchor(void)
{
	struct ph_view view;
	double left;
	double top;
	double width;
	double height;
	unsigned step;

	/* 800 by 600 fits at 100, 60. */
	test_view(&view, 800.0, 600.0);
	ph_view_place(&view, &left, &top, &width, &height);
	test_close("anchor: fitted left", left, 100.0);
	test_close("anchor: fitted top", top, 60.0);

	/* Twice at (300, 200): the share 0.25, 0.2333 of the picture stays there. */
	ph_view_zoom(&view, 2.0, 300.0, 200.0);
	ph_view_place(&view, &left, &top, &width, &height);
	test_close("anchor: width", width, 1600.0);
	test_close("anchor: left", left + 0.25 * width, 300.0);
	test_close("anchor: top", top + (140.0 / 600.0) * height, 200.0);

	/*
	 * Three notches of the wheel from fitted, 1.25 each.  Down, the picture
	 * is taller than its area at once, so the share 340/600 stays at 400.
	 * Across, the first notch makes it just as wide as the window (1000),
	 * centred, so 700 is then over the share 0.7, which the others keep.
	 */
	test_view(&view, 800.0, 600.0);
	for (step = 0U; step < 3U; step++)
		ph_view_zoom(&view, 1.25, 700.0, 400.0);
	ph_view_place(&view, &left, &top, &width, &height);
	test_close("anchor: three notches width", width, 800.0 * 1.953125);
	test_close("anchor: three notches x", left + 0.7 * width, 700.0);
	test_close("anchor: three notches y", top + ((400.0 - 60.0) / 600.0) * height, 400.0);

	/* Back below fitted: fitted again, in the middle. */
	ph_view_zoom(&view, 0.1, 10.0, 600.0);
	ph_view_place(&view, &left, &top, &width, &height);
	test_close("anchor: fitted again left", left, 100.0);
	test_close("anchor: fitted again width", width, 800.0);
}

/* The zoom is between 1 and 8. */
static void
test_limits(void)
{
	struct ph_view view;

	test_view(&view, 800.0, 600.0);
	ph_view_zoom(&view, 0.5, 500.0, 360.0);
	test_expect("limits: not below fitted", view.zoom == 1.0);
	test_expect("limits: fitted in the middle", view.middle_x == 0.5 && view.middle_y == 0.5);

	ph_view_zoom(&view, 100.0, 500.0, 360.0);
	test_expect("limits: not above 8", view.zoom == 8.0);
}

/* A pan stops at the edges of the picture. */
static void
test_edges(void)
{
	struct ph_view view;
	double left;
	double top;
	double width;
	double height;

	test_view(&view, 800.0, 600.0);
	ph_view_zoom(&view, 2.0, 500.0, 360.0);

	ph_view_pan(&view, 5000.0, 5000.0);
	ph_view_place(&view, &left, &top, &width, &height);
	test_close("edges: left edge", left, 0.0);
	test_close("edges: top edge", top, 56.0);

	ph_view_pan(&view, -5000.0, -5000.0);
	ph_view_place(&view, &left, &top, &width, &height);
	test_close("edges: right edge", left + width, 1000.0);
	test_close("edges: bottom edge", top + height, 664.0);

	/* A small pan moves by as much. */
	ph_view_pan(&view, 30.0, 20.0);
	ph_view_place(&view, &left, &top, &width, &height);
	test_close("edges: pan right", left + width, 1030.0);
	test_close("edges: pan down", top + height, 684.0);

	/* A fitted picture does not move. */
	ph_view_fit(&view);
	ph_view_pan(&view, 30.0, 20.0);
	ph_view_place(&view, &left, &top, &width, &height);
	test_close("edges: fitted stays", left, 100.0);
}

/* A tall picture narrower than the window stays in the middle across, and pans up and down. */
static void
test_tall(void)
{
	struct ph_view view;
	double left;
	double top;
	double width;
	double height;

	test_view(&view, 400.0, 600.0);
	ph_view_zoom(&view, 2.0, 320.0, 100.0);
	ph_view_place(&view, &left, &top, &width, &height);
	test_close("tall: centred across", left, 100.0);
	test_close("tall: place kept down", top + ((100.0 - 60.0) / 600.0) * height, 100.0);

	ph_view_pan(&view, 100.0, -5000.0);
	ph_view_place(&view, &left, &top, &width, &height);
	test_close("tall: no pan across", left, 100.0);
	test_close("tall: bottom edge", top + height, 664.0);
}

/* Nothing happens without a picture drawn or in the grid. */
static void
test_nothing(void)
{
	struct ph_view view;

	test_view(&view, 0.0, 0.0);
	ph_view_zoom(&view, 2.0, 300.0, 200.0);
	test_expect("nothing: no picture", view.zoom == 1.0);

	test_view(&view, 800.0, 600.0);
	view.open = -1;
	ph_view_zoom(&view, 2.0, 300.0, 200.0);
	test_expect("nothing: the grid", view.zoom == 1.0);
}

/* Stands in for the window's log. */
void
ph_log(
	const char *format,
	...)
{
	(void)format;
}

/* A picture zoomed about the middle of its area, and the pan's scroller for it. */
static void
test_zoomed(
	struct ph_view *view,
	struct ph_pan *pan,
	double fit_width,
	double fit_height,
	double zoom)
{
	int error;

	test_view(view, fit_width, fit_height);
	ph_view_zoom(view, zoom, 500.0, 360.0);
	error = ph_pan_open(pan);
	test_expect("pan: opened", error == 0);
}

/* Steps the glide, a frame at a time, until it rests; returns how long it moved and the most it was pulled across. */
static uint64_t
test_run(
	struct ph_pan *pan,
	struct ph_view *view,
	uint64_t start_us,
	double *most_pull)
{
	uint64_t now;
	uint64_t moved;
	int animating;
	double left;
	double top;
	double width;
	double height;

	moved = 0U;
	if (most_pull != NULL)
		*most_pull = 0.0;
	for (now = start_us; now < start_us + TEST_LONGEST; now += TEST_FRAME) {
		animating = ph_pan_step(pan, view, now);
		if (most_pull != NULL && fabs(view->pull_x) > *most_pull)
			*most_pull = fabs(view->pull_x);

		/* The frame draws where the view says, as the window does. */
		ph_view_place(view, &left, &top, &width, &height);
		if (!animating)
			return moved;
		moved = now - start_us;
	}
	test_expect("pan: the glide ends", 0);
	return moved;
}

/* Where the picture's left edge is drawn. */
static double
test_left(
	struct ph_view *view)
{
	double left;
	double top;
	double width;
	double height;

	ph_view_place(view, &left, &top, &width, &height);
	return left;
}

/* Where the picture's top edge is drawn. */
static double
test_top(
	struct ph_view *view)
{
	double left;
	double top;
	double width;
	double height;

	ph_view_place(view, &left, &top, &width, &height);
	return top;
}

/* At 4 times, a finger moving 100 right moves the picture 100 right. */
static void
test_pan_drag(void)
{
	struct ph_view view;
	struct ph_pan pan;
	int caught;

	/* 3200 by 2400 in the middle: left 500 - 1600, top 360 - 1200. */
	test_zoomed(&view, &pan, 800.0, 600.0, 4.0);
	test_close("drag: left before", test_left(&view), -1100.0);
	test_close("drag: top before", test_top(&view), -840.0);

	caught = ph_pan_press(&pan, &view, TEST_START);
	test_expect("drag: a press at rest catches nothing", caught == 0);

	/* The picture stays 1.5 px behind the finger (its trembling is not followed). */
	ph_pan_drag(&pan, 101.5, 0.0);
	(void)ph_pan_step(&pan, &view, TEST_START + TEST_FRAME);
	test_close("drag: left follows", test_left(&view), -1000.0);
	test_close("drag: top stays", test_top(&view), -840.0);
	test_close("drag: no pull", view.pull_x, 0.0);
	ph_pan_close(&pan);
}

/*
 * Let go at 1500 px/s the picture glides on: a fling keeps 0.998 of its speed
 * each millisecond in steps of 1/60 s and ends at 10 px/s, so it goes
 * 1500 * 0.4995 * (1 - 0.00648) = 744.4 further, from 50 right of where it was.
 */
static void
test_pan_fling(void)
{
	struct ph_view view;
	struct ph_pan pan;
	uint64_t moved;

	test_zoomed(&view, &pan, 800.0, 600.0, 4.0);
	(void)ph_pan_press(&pan, &view, TEST_START);
	ph_pan_drag(&pan, 51.5, 0.0);
	(void)ph_pan_step(&pan, &view, TEST_START);
	ph_pan_release(&pan, TEST_START, 1500.0, 0.0);
	moved = test_run(&pan, &view, TEST_START, NULL);
	test_expect("fling: glides 200 ms or more", moved >= 200000U);
	test_expect("fling: rests", pan.moving == 0);
	test_expect("fling: ends", moved < 4000000U);
	test_close("fling: where it ends", test_left(&view), -305.6);
	test_close("fling: top stays", test_top(&view), -840.0);
	ph_pan_close(&pan);
}

/* Past an edge the picture follows less than the finger, and springs back when let go. */
static void
test_pan_edges(void)
{
	struct ph_view view;
	struct ph_pan pan;
	double most;

	/* At the left edge, 200 right (and the 1.5 it stays behind): the rubber band shows 1000*0.55*200/(0.55*200+1000) = 99.1. */
	test_zoomed(&view, &pan, 800.0, 600.0, 4.0);
	ph_view_pan(&view, 5000.0, 0.0);
	test_close("edge: at the left edge", test_left(&view), 0.0);
	(void)ph_pan_press(&pan, &view, TEST_START);
	ph_pan_drag(&pan, 201.5, 0.0);
	(void)ph_pan_step(&pan, &view, TEST_START);
	test_expect("edge: pulled 5 or more", view.pull_x >= 5.0);
	test_close("edge: the pull", view.pull_x, 99.1);
	test_close("edge: drawn pulled", test_left(&view), 99.1);
	ph_pan_release(&pan, TEST_START, 0.0, 0.0);
	(void)test_run(&pan, &view, TEST_START, NULL);
	test_close("edge: back", view.pull_x, 0.0);
	test_close("edge: back at the edge", test_left(&view), 0.0);
	test_expect("edge: rests", pan.moving == 0);

	/* At the right edge the pull is the other way. */
	ph_view_pan(&view, -9000.0, 0.0);
	(void)ph_pan_press(&pan, &view, TEST_START);
	ph_pan_drag(&pan, -201.5, 0.0);
	(void)ph_pan_step(&pan, &view, TEST_START);
	test_close("edge: the right pull", view.pull_x, -99.1);
	ph_pan_release(&pan, TEST_START, 0.0, 0.0);
	(void)test_run(&pan, &view, TEST_START, NULL);
	test_close("edge: right back", view.pull_x, 0.0);
	test_close("edge: right back at the edge", test_left(&view) + 3200.0, 1000.0);

	/* Thrown into an edge from near it, it goes past and comes back, the frames' drawing not stopping it. */
	ph_view_pan(&view, 9000.0, 0.0);
	ph_view_pan(&view, -100.0, 0.0);
	(void)ph_pan_press(&pan, &view, TEST_START);
	ph_pan_release(&pan, TEST_START, 1500.0, 0.0);
	(void)test_run(&pan, &view, TEST_START, &most);
	test_expect("edge: thrown past", most >= 5.0);
	test_close("edge: thrown back", view.pull_x, 0.0);
	test_close("edge: thrown to the edge", test_left(&view), 0.0);
	ph_pan_close(&pan);
}

/* A picture no taller than its area does not move up or down, even thrown across. */
static void
test_pan_fixed_axis(void)
{
	struct ph_view view;
	struct ph_pan pan;

	/* 1600 by 400 in the area 608 high: left 500 - 800, top 360 - 200. */
	test_zoomed(&view, &pan, 800.0, 200.0, 2.0);
	test_close("fixed: top before", test_top(&view), 160.0);
	(void)ph_pan_press(&pan, &view, TEST_START);
	ph_pan_drag(&pan, 101.5, 101.5);
	(void)ph_pan_step(&pan, &view, TEST_START);
	test_close("fixed: across", test_left(&view), -200.0);
	test_close("fixed: top stays", test_top(&view), 160.0);
	test_close("fixed: no pull down", view.pull_y, 0.0);
	ph_pan_release(&pan, TEST_START, 1000.0, 1000.0);
	(void)test_run(&pan, &view, TEST_START, NULL);
	test_close("fixed: top after", test_top(&view), 160.0);
	test_close("fixed: pull after", view.pull_y, 0.0);
	ph_pan_close(&pan);
}

/*
 * A press on a glide catches it; one on a slow glide does not.  Let go at
 * 1500 px/s, after 100 ms it goes about 1225 px/s; let go at 120 px/s, after
 * 500 ms about 44 px/s, under the 50 that is caught.
 */
static void
test_pan_catch(void)
{
	struct ph_view view;
	struct ph_pan pan;
	int caught;
	double left;

	test_zoomed(&view, &pan, 800.0, 600.0, 4.0);
	(void)ph_pan_press(&pan, &view, TEST_START);
	ph_pan_release(&pan, TEST_START, 1500.0, 0.0);
	(void)ph_pan_step(&pan, &view, TEST_START + 100000U);
	caught = ph_pan_press(&pan, &view, TEST_START + 100000U);
	test_expect("catch: a fast glide", caught == 1);
	left = test_left(&view);
	(void)ph_pan_step(&pan, &view, TEST_START + 200000U);
	test_close("catch: stopped", test_left(&view), left);
	ph_pan_release(&pan, TEST_START + 200000U, 0.0, 0.0);
	(void)test_run(&pan, &view, TEST_START + 200000U, NULL);
	caught = ph_pan_press(&pan, &view, TEST_START + 300000U);
	test_expect("catch: nothing at rest", caught == 0);
	ph_pan_release(&pan, TEST_START + 300000U, 0.0, 0.0);
	(void)test_run(&pan, &view, TEST_START + 300000U, NULL);

	ph_view_pan(&view, -9000.0, 0.0);
	ph_view_pan(&view, 1000.0, 0.0);
	(void)ph_pan_press(&pan, &view, TEST_START);
	ph_pan_release(&pan, TEST_START, 120.0, 0.0);
	(void)ph_pan_step(&pan, &view, TEST_START + 500000U);
	test_expect("catch: the slow one still moves", pan.moving == 1);
	caught = ph_pan_press(&pan, &view, TEST_START + 500000U);
	test_expect("catch: not a slow glide", caught == 0);
	ph_pan_close(&pan);

	/* A fitted picture has nothing to catch or move. */
	test_zoomed(&view, &pan, 800.0, 600.0, 1.0);
	caught = ph_pan_press(&pan, &view, TEST_START);
	test_expect("catch: not fitted", caught == 0 && pan.held == 0 && pan.moving == 0);
	ph_pan_close(&pan);
}

/* A change of the view made another way ends the glide and leaves the view as it was made. */
static void
test_pan_changed(void)
{
	struct ph_view view;
	struct ph_pan pan;
	double middle_x;
	int animating;

	/* The fit: the middle stays, the glide is over. */
	test_zoomed(&view, &pan, 800.0, 600.0, 4.0);
	(void)ph_pan_press(&pan, &view, TEST_START);
	ph_pan_release(&pan, TEST_START, 1500.0, 0.0);
	(void)ph_pan_step(&pan, &view, TEST_START + TEST_FRAME);
	ph_view_fit(&view);
	animating = ph_pan_step(&pan, &view, TEST_START + 2U * TEST_FRAME);
	test_expect("changed: fit ends it", animating == 0 && pan.moving == 0 && pan.held == 0);
	test_close("changed: fit left", test_left(&view), 100.0);
	test_expect("changed: fit middle", view.middle_x == 0.5 && view.middle_y == 0.5);
	(void)ph_pan_step(&pan, &view, TEST_START + 100000U);
	test_close("changed: fit stays", test_left(&view), 100.0);
	ph_pan_close(&pan);

	/* A zoom: the glide is over, the zoom's middle holds. */
	test_zoomed(&view, &pan, 800.0, 600.0, 4.0);
	(void)ph_pan_press(&pan, &view, TEST_START);
	ph_pan_release(&pan, TEST_START, 1500.0, 0.0);
	(void)ph_pan_step(&pan, &view, TEST_START + TEST_FRAME);
	ph_view_zoom(&view, 1.25, 500.0, 360.0);
	middle_x = view.middle_x;
	animating = ph_pan_step(&pan, &view, TEST_START + 2U * TEST_FRAME);
	test_expect("changed: zoom ends it", animating == 0 && view.middle_x == middle_x);
	ph_pan_close(&pan);

	/* The window's size: the glide is over. */
	test_zoomed(&view, &pan, 800.0, 600.0, 4.0);
	(void)ph_pan_press(&pan, &view, TEST_START);
	ph_pan_release(&pan, TEST_START, 1500.0, 0.0);
	(void)ph_pan_step(&pan, &view, TEST_START + TEST_FRAME);
	view.area_width = 900.0;
	animating = ph_pan_step(&pan, &view, TEST_START + 2U * TEST_FRAME);
	test_expect("changed: a new size ends it", animating == 0 && pan.moving == 0);
	ph_pan_close(&pan);
}

/* A zoom while the picture is pulled past an edge keeps the place under the point. */
static void
test_pan_zoom_pulled(void)
{
	struct ph_view view;
	struct ph_pan pan;
	double share;
	double left;
	double top;
	double width;
	double height;

	test_zoomed(&view, &pan, 800.0, 600.0, 4.0);
	ph_view_pan(&view, 5000.0, 0.0);
	(void)ph_pan_press(&pan, &view, TEST_START);
	ph_pan_drag(&pan, 200.0, 0.0);
	(void)ph_pan_step(&pan, &view, TEST_START);
	ph_view_place(&view, &left, &top, &width, &height);
	share = (600.0 - left) / width;
	ph_view_zoom(&view, 1.5, 600.0, 360.0);
	ph_view_place(&view, &left, &top, &width, &height);
	test_close("pulled zoom: the point", left + share * width, 600.0);
	test_close("pulled zoom: no pull", view.pull_x, 0.0);
	ph_pan_close(&pan);
}

/* Fingers taken away throw nothing; a pulled picture comes back. */
static void
test_pan_cancel(void)
{
	struct ph_view view;
	struct ph_pan pan;

	test_zoomed(&view, &pan, 800.0, 600.0, 4.0);
	ph_view_pan(&view, 5000.0, 0.0);
	(void)ph_pan_press(&pan, &view, TEST_START);
	ph_pan_drag(&pan, 200.0, 0.0);
	(void)ph_pan_step(&pan, &view, TEST_START);
	ph_pan_cancel(&pan, TEST_START);
	(void)test_run(&pan, &view, TEST_START, NULL);
	test_close("cancel: back", view.pull_x, 0.0);
	test_close("cancel: at the edge", test_left(&view), 0.0);
	test_expect("cancel: rests", pan.moving == 0 && pan.held == 0);
	ph_pan_close(&pan);
}

int
main(void)
{
	test_anchor();
	test_limits();
	test_edges();
	test_tall();
	test_nothing();
	test_pan_drag();
	test_pan_fling();
	test_pan_edges();
	test_pan_fixed_axis();
	test_pan_catch();
	test_pan_changed();
	test_pan_zoom_pulled();
	test_pan_cancel();

	if (test_failures != 0U) {
		printf("photos-zoom-host-test: FAIL (%u)\n", test_failures);
		return 1;
	}

	printf("photos-zoom-host-test: PASS\n");
	return 0;
}
