/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the touch of PDF Viewer's sidebar (touch-sidebar.c and
 * touch.c): fingers and a touch pad's two, given to pv_touch_event,
 * pv_touch_pad and pv_touch_tick, with libkeiland's gestures and scroller,
 * over a document of 40 tall pages, each with a row of the table of
 * contents (tests/pdfviewer-sidebar-touch-host-test.sh makes it, and one of
 * two pages whose column fits the window).
 *
 *   pdfviewer-sidebar-touch-host-test LONG.pdf SHORT.pdf LOG
 *
 * The viewer's log goes to LOG, where the chosen thumbnails are counted.
 */

#include "touch.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The window, and a point over the sidebar and one over the pages. */
#define WINDOW_WIDTH		1000
#define WINDOW_HEIGHT		560
#define SIDEBAR_X		80.0
#define PAGES_X			600.0

/* How long between the fingers' events and the ticks, in microseconds. */
#define FRAME_US		8000U

static int failures;
static unsigned checks;
static const char *long_path;
static const char *short_path;
static const char *log_path;

#define CHECK(ok, ...) do { checks++; if (!(ok)) { failures++; printf("FAIL %s:%d ", __func__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static struct pv_app app;
static struct pv_touch touch;
static uint64_t now_us = 1000000U;

/* The words the view asks libkeiland to translate, as they are. */
const char *
kl_tr(
	const char *text)
{
	return text;
}

const char *
kl_trn(
	const char *one,
	const char *many,
	unsigned long count)
{
	return count == 1UL ? one : many;
}

int
kl_tr_format(
	char *out,
	size_t size,
	const char *format,
	...)
{
	(void)snprintf(out, size, "%s", format);
	return 0;
}

/* How many times the log says a thumbnail was chosen. */
static unsigned
chosen_count(void)
{
	char line[512];
	unsigned count;
	FILE *file;

	fflush(stderr);
	count = 0U;
	file = fopen(log_path, "r");
	if (file == NULL)
		return 0U;
	while (fgets(line, sizeof(line), file) != NULL) {
		if (strstr(line, "THUMBNAIL chose") != NULL)
			count++;
	}
	fclose(file);
	return count;
}

/* Lets time pass, with the view's and the fingers' ticks. */
static void
pass(
	unsigned milliseconds)
{
	unsigned at;

	for (at = 0; at < milliseconds; at += FRAME_US / 1000U) {
		now_us += FRAME_US;
		(void)pv_app_tick(&app, now_us / 1000U);
		(void)pv_touch_tick(&touch, &app, now_us);
	}
}

/* One finger's event now. */
static void
finger(
	unsigned kind,
	int32_t id,
	double x,
	double y)
{
	struct kl_window_event event;

	memset(&event, 0, sizeof(event));
	event.kind = kind;
	event.id = id;
	event.x = x;
	event.y = y;
	event.time_us = now_us;
	event.arrival_us = now_us;
	pv_touch_event(&touch, &app, &event);
}

/* A finger down at (x, y), moved by step each frame for frames, without lifting. */
static void
drag(
	double x,
	double y,
	double step,
	unsigned frames)
{
	unsigned at;

	finger(KL_WINDOW_TOUCH_DOWN, 1, x, y);
	for (at = 1; at <= frames; at++) {
		pass(FRAME_US / 1000U);
		finger(KL_WINDOW_TOUCH_MOTION, 1, x, y + step * (double)at);
	}
}

/* A drag as above, then the lift. */
static void
flick(
	double x,
	double y,
	double step,
	unsigned frames)
{
	drag(x, y, step, frames);
	finger(KL_WINDOW_TOUCH_UP, 1, x, y + step * (double)frames);
}

/* A finger down and up without moving. */
static void
tap(
	double x,
	double y)
{
	finger(KL_WINDOW_TOUCH_DOWN, 1, x, y);
	pass(40U);
	finger(KL_WINDOW_TOUCH_UP, 1, x, y);
	pass(16U);
}

/* A touch pad's two fingers: a move of dy (as a wheel scrolls) with the pointer at x. */
static void
pad(
	double x,
	double dy)
{
	struct kl_window_event event;

	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_AXIS;
	event.x = x;
	event.y = 300.0;
	event.dy = dy;
	event.time_us = now_us;
	event.arrival_us = now_us;
	event.axis_source = KL_AXIS_SOURCE_FINGER;
	pv_touch_pad(&touch, &app, &event);
}

/* The pad's fingers lift. */
static void
pad_stop(void)
{
	struct kl_window_event event;

	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_AXIS_STOP;
	event.time_us = now_us;
	event.arrival_us = now_us;
	event.axis_source = KL_AXIS_SOURCE_FINGER;
	pv_touch_pad_stop(&touch, &event);
}

/* Ticks until the opening is answered, at the same time throughout. */
static void
await_open(void)
{
	unsigned waited;

	for (waited = 0; waited < 5000U; waited++) {
		(void)pv_app_tick(&app, now_us / 1000U);
		if (app.opening == NULL)
			return;
		(void)usleep(1000);
	}
}

/* The viewer anew over a document, its sidebar shown. */
static void
fresh(
	const char *path)
{
	int error;

	pv_touch_close(&touch);
	pv_app_release(&app);
	pv_app_init(&app, NULL, WINDOW_WIDTH, WINDOW_HEIGHT);
	app.now = now_us / 1000U;
	error = pv_app_open(&app, path);
	CHECK(error == 0, "open %s: %d", path, error);
	await_open();
	CHECK(app.has_document, "no document %s", path);
	pv_app_action(&app, PV_ACTION_THUMBNAILS);
	error = pv_touch_open(&touch);
	CHECK(error == 0, "touch open: %d", error);
	pass(400U);
}

/* The column, where it is drawn: its scroll and its pull. */
static double
column(void)
{
	double *scroll;

	scroll = pv_sidebar_scroll(&app);
	return *scroll + app.sidebar_pull;
}

/* Thumbnails are thrown: they glide on after the lift, and the pages stay. */
static void
test_fling(void)
{
	double released;
	double before;
	double after;

	fresh(long_path);
	flick(SIDEBAR_X, 450.0, -16.0, 12U);
	released = app.thumbnail_scroll;
	CHECK(released > 100.0 && released < 260.0, "1:1 drag %.1f", released);
	pass(192U);
	before = app.thumbnail_scroll;
	pass(16U);
	after = app.thumbnail_scroll;
	CHECK(after > before, "still gliding 200 ms after: %.1f then %.1f", before, after);
	CHECK(app.touching == 1, "touching while gliding");
	CHECK(app.scroll_y == 0.0, "pages moved %.1f", app.scroll_y);
	pass(8000U);
	CHECK(app.touching == 0 && app.sidebar_pull == 0.0, "at rest: touching %d pull %.2f", app.touching, app.sidebar_pull);
}

/* Past the top and past the bottom the column stretches and comes back. */
static void
test_rubber(void)
{
	double largest;
	int x;
	int y;
	int width;
	int height;
	int rest_y;

	fresh(long_path);
	pv_thumbnail_place(&app, 0, &x, &rest_y, &width, &height);
	drag(SIDEBAR_X, 100.0, 10.0, 10U);
	pass(16U);
	CHECK(app.thumbnail_scroll == 0.0, "scroll past top %.1f", app.thumbnail_scroll);
	CHECK(app.sidebar_pull <= -5.0 && app.sidebar_pull > -100.0, "pull %.1f", app.sidebar_pull);
	pv_thumbnail_place(&app, 0, &x, &y, &width, &height);
	CHECK(y > rest_y, "drawn lower: %d rest %d", y, rest_y);
	finger(KL_WINDOW_TOUCH_UP, 1, SIDEBAR_X, 200.0);
	pass(2000U);
	CHECK(app.sidebar_pull == 0.0 && app.thumbnail_scroll == 0.0, "back: pull %.2f scroll %.1f", app.sidebar_pull, app.thumbnail_scroll);

	/* The bottom end. */
	largest = pv_sidebar_largest(&app);
	app.thumbnail_scroll = largest;
	drag(SIDEBAR_X, 400.0, -10.0, 10U);
	pass(16U);
	CHECK(app.thumbnail_scroll == largest && app.sidebar_pull >= 5.0, "bottom: scroll %.1f pull %.1f", app.thumbnail_scroll, app.sidebar_pull);
	finger(KL_WINDOW_TOUCH_CANCEL, 1, SIDEBAR_X, 300.0);
	pass(2000U);
	CHECK(app.sidebar_pull == 0.0 && app.thumbnail_scroll == largest, "cancel: pull %.2f scroll %.1f", app.sidebar_pull, app.thumbnail_scroll);
}

/* A finger stops a gliding column and chooses nothing; moved, it scrolls on. */
static void
test_catch(void)
{
	unsigned chosen;
	double caught;
	double dragged;

	fresh(long_path);
	chosen = chosen_count();
	flick(SIDEBAR_X, 450.0, -16.0, 12U);
	pass(96U);
	tap(SIDEBAR_X, 300.0);
	caught = app.thumbnail_scroll;
	pass(600U);
	CHECK(app.thumbnail_scroll == caught, "stopped: %.1f then %.1f", caught, app.thumbnail_scroll);
	CHECK(pv_app_current_page(&app) == 0U && app.scroll_y == 0.0, "page changed %zu", pv_app_current_page(&app));
	CHECK(chosen_count() == chosen, "chose after a catch");

	/* Touched while gliding and moved: the column follows. */
	flick(SIDEBAR_X, 450.0, -16.0, 12U);
	pass(96U);
	finger(KL_WINDOW_TOUCH_DOWN, 1, SIDEBAR_X, 450.0);
	pass(16U);
	caught = app.thumbnail_scroll;
	finger(KL_WINDOW_TOUCH_MOTION, 1, SIDEBAR_X, 350.0);
	pass(48U);
	dragged = app.thumbnail_scroll;
	CHECK(dragged - caught > 60.0, "scrolls on: %.1f then %.1f", caught, dragged);
	finger(KL_WINDOW_TOUCH_UP, 1, SIDEBAR_X, 350.0);
}

/* A finger that does not move chooses the thumbnail under it, once. */
static void
test_tap(void)
{
	unsigned chosen;
	int x;
	int y;
	int width;
	int height;

	fresh(long_path);
	chosen = chosen_count();
	pv_thumbnail_place(&app, 2, &x, &y, &width, &height);
	tap(x + width / 2.0, y + height / 2.0);
	pass(100U);
	CHECK(chosen_count() == chosen + 1U, "chose %u times", chosen_count() - chosen);
	CHECK(pv_app_current_page(&app) == 2U, "page %zu", pv_app_current_page(&app));
}

/* The table of contents is thrown, stretched and started on the switch. */
static void
test_contents(void)
{
	double before;
	double after;
	double thumbnails;

	fresh(long_path);
	tap(130.0, 18.0);
	CHECK(app.contents == 1, "switch tapped: contents %d", app.contents);
	thumbnails = app.thumbnail_scroll;

	/* A drag that starts on the switch scrolls the column and switches nothing. */
	drag(30.0, 18.0, -10.0, 10U);
	pass(16U);
	CHECK(app.contents == 1 && app.contents_scroll > 50.0, "from the switch: contents %d scroll %.1f", app.contents, app.contents_scroll);
	finger(KL_WINDOW_TOUCH_UP, 1, 30.0, -82.0);
	pass(8000U);
	CHECK(app.contents == 1, "switched after a drag");

	/* Thrown, it glides on. */
	app.contents_scroll = 0.0;
	pass(32U);
	flick(SIDEBAR_X, 450.0, -6.0, 12U);
	pass(192U);
	before = column();
	pass(16U);
	after = column();
	CHECK(after > before, "gliding: %.1f then %.1f", before, after);
	CHECK(app.thumbnail_scroll == thumbnails && app.scroll_y == 0.0, "others moved");
	pass(8000U);

	/* Past its top. */
	app.contents_scroll = 0.0;
	pass(32U);
	drag(SIDEBAR_X, 100.0, 10.0, 10U);
	pass(16U);
	CHECK(app.contents_scroll == 0.0 && app.sidebar_pull <= -5.0, "scroll %.1f pull %.1f", app.contents_scroll, app.sidebar_pull);
	finger(KL_WINDOW_TOUCH_UP, 1, SIDEBAR_X, 200.0);
	pass(2000U);
	CHECK(app.sidebar_pull == 0.0, "pull %.2f", app.sidebar_pull);
}

/* A touch pad's two fingers over the sidebar move the column, not the pages. */
static void
test_pad(void)
{
	double moved;
	double further;
	unsigned at;

	fresh(long_path);
	for (at = 0; at < 12U; at++) {
		pad(SIDEBAR_X, 16.0);
		pass(FRAME_US / 1000U);
	}
	moved = app.thumbnail_scroll;
	CHECK(moved > 100.0, "column %.1f", moved);
	CHECK(app.scroll_y == 0.0, "pages moved %.1f", app.scroll_y);

	/* The pointer leaves; the fingers still hold the column. */
	for (at = 0; at < 4U; at++) {
		pad(PAGES_X, 16.0);
		pass(FRAME_US / 1000U);
	}
	further = app.thumbnail_scroll;
	CHECK(further > moved && app.scroll_y == 0.0, "held: %.1f then %.1f, pages %.1f", moved, further, app.scroll_y);
	pad_stop();
	pass(200U);
	CHECK(app.thumbnail_scroll > further && app.scroll_y == 0.0, "glides: %.1f then %.1f", further, app.thumbnail_scroll);

	/* Fingers that rest on the pad over the sidebar stop it. */
	pad(SIDEBAR_X, 0.0);
	pass(16U);
	further = app.thumbnail_scroll;
	pass(300U);
	CHECK(app.thumbnail_scroll == further, "rest stops: %.1f then %.1f", further, app.thumbnail_scroll);
	pad_stop();
}

/* A move made elsewhere stops the glide. */
static void
test_elsewhere(void)
{
	struct pv_event wheel;
	double placed;

	fresh(long_path);
	flick(SIDEBAR_X, 450.0, -16.0, 12U);
	pass(96U);
	memset(&wheel, 0, sizeof(wheel));
	wheel.type = PV_EVENT_AXIS;
	wheel.x = (int)SIDEBAR_X;
	wheel.y = 300;
	wheel.scroll = -48;
	pv_app_event(&app, &wheel);
	placed = app.thumbnail_scroll;
	pass(600U);
	CHECK(app.thumbnail_scroll == placed, "wheel: %.1f then %.1f", placed, app.thumbnail_scroll);

	/* Switching the column stops it too. */
	flick(SIDEBAR_X, 450.0, -16.0, 12U);
	pass(96U);
	pv_app_action(&app, PV_ACTION_CONTENTS);
	pass(16U);
	placed = app.thumbnail_scroll;
	pass(600U);
	CHECK(app.thumbnail_scroll == placed && app.sidebar_pull == 0.0, "switch: %.1f then %.1f", placed, app.thumbnail_scroll);
}

/* A column that fits neither moves nor stretches. */
static void
test_fits(void)
{
	fresh(short_path);
	drag(SIDEBAR_X, 400.0, -20.0, 8U);
	pass(16U);
	CHECK(app.thumbnail_scroll == 0.0 && app.sidebar_pull == 0.0, "scroll %.1f pull %.1f", app.thumbnail_scroll, app.sidebar_pull);
	finger(KL_WINDOW_TOUCH_UP, 1, SIDEBAR_X, 240.0);
	pass(100U);
}

/* The pages are thrown as before, and a touch on the sidebar leaves them gliding. */
static void
test_pages(void)
{
	double before;
	double after;
	unsigned chosen;
	double column_before;

	fresh(long_path);
	flick(PAGES_X, 450.0, -16.0, 12U);
	pass(192U);
	before = app.scroll_y;
	pass(16U);
	after = app.scroll_y;
	CHECK(after > before, "pages gliding: %.1f then %.1f", before, after);

	/* A long press on the sidebar: nothing chosen, the pages glide on. */
	chosen = chosen_count();
	finger(KL_WINDOW_TOUCH_DOWN, 1, SIDEBAR_X, 300.0);
	before = app.scroll_y;
	pass(600U);
	CHECK(app.scroll_y > before, "pages stopped by the sidebar: %.1f then %.1f", before, app.scroll_y);
	finger(KL_WINDOW_TOUCH_UP, 1, SIDEBAR_X, 300.0);
	pass(16U);
	CHECK(chosen_count() == chosen, "a long press chose");

	/* A second finger does nothing while the sidebar holds the first. */
	pass(8000U);
	finger(KL_WINDOW_TOUCH_DOWN, 1, SIDEBAR_X, 300.0);
	pass(16U);
	before = app.scroll_y;
	column_before = app.thumbnail_scroll;
	finger(KL_WINDOW_TOUCH_DOWN, 2, PAGES_X, 300.0);
	pass(16U);
	finger(KL_WINDOW_TOUCH_MOTION, 2, PAGES_X, 100.0);
	pass(48U);
	CHECK(app.scroll_y == before && app.thumbnail_scroll == column_before, "second finger: pages %.1f column %.1f", app.scroll_y, app.thumbnail_scroll);
	finger(KL_WINDOW_TOUCH_UP, 2, PAGES_X, 100.0);
	finger(KL_WINDOW_TOUCH_CANCEL, 1, SIDEBAR_X, 300.0);
	pass(100U);
}

int
main(
	int argc,
	char **argv)
{
	FILE *log;

	if (argc != 4) {
		printf("usage: LONG.pdf SHORT.pdf LOG\n");
		return 2;
	}
	long_path = argv[1];
	short_path = argv[2];
	log_path = argv[3];
	log = freopen(log_path, "w", stderr);
	if (log == NULL)
		return 2;
	memset(&app, 0, sizeof(app));
	memset(&touch, 0, sizeof(touch));
	pv_app_init(&app, NULL, WINDOW_WIDTH, WINDOW_HEIGHT);

	test_fling();
	test_rubber();
	test_catch();
	test_tap();
	test_contents();
	test_pad();
	test_elsewhere();
	test_fits();
	test_pages();

	pv_touch_close(&touch);
	pv_app_release(&app);
	printf("%u checks, %d failed\n", checks, failures);
	return failures != 0;
}
