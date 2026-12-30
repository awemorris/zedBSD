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
 *   sh tests/photos-zoom-host-test.sh [OUTDIR]
 *
 * The last line is `photos-zoom-host-test: PASS` or FAIL.
 */

#include "app.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* The place under the pointer may move this much (logical units). */
#define TEST_NEAR	0.5

static unsigned test_failures;

static void test_expect(const char *name, int truth);
static void test_close(const char *name, double found, double expected);
static void test_view(struct ph_view *view, double fit_width, double fit_height);
static void test_anchor(void);
static void test_limits(void);
static void test_edges(void);
static void test_tall(void);
static void test_nothing(void);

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

int
main(void)
{
	test_anchor();
	test_limits();
	test_edges();
	test_tall();
	test_nothing();

	if (test_failures != 0U) {
		printf("photos-zoom-host-test: FAIL (%u)\n", test_failures);
		return 1;
	}

	printf("photos-zoom-host-test: PASS\n");
	return 0;
}
