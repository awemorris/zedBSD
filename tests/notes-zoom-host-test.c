/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of Notes' zoom by the menu, the keys, the wheel and a touch pad
 * (touch.c with libkeiland's scroll and gestures).
 *
 * The layout is a window of 800 by 600 with a toolbar of 56 and a margin of
 * 16, and a page of 595 by 842 points that fits whole at the scale 0.6.  The
 * whole page is then 357 by 505.2 pixels, drawn at (221, 75), and the middle
 * of the room under the toolbar is (400, 328), the page's point
 * (298.33, 421.67).
 *
 *   notes-zoom-host-test
 */

#include "touch.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define WIDTH		800U
#define HEIGHT		600U
#define TOOLBAR		56.0f
#define MARGIN		16.0f
#define PAGE_WIDTH	595.0f
#define PAGE_HEIGHT	842.0f
#define FIT		0.6f

/* A frame's time, and the time a glide has surely ended in, in microseconds. */
#define FRAME_US	16000U
#define GLIDE_US	1000000U

static int failures;
static unsigned checks;

#define CHECK(ok, ...) do { checks++; if (!(ok)) { failures++; printf("FAIL %s:%d ", __func__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* Tells whether two numbers are within a tolerance. */
static int
near(
	double value,
	double expected,
	double tolerance)
{
	if (fabs(value - expected) <= tolerance)
		return 1;
	return 0;
}

/* Opens a touch screen at the test's layout. */
static void
start(
	struct notes_touch *touch)
{
	int error;

	error = notes_touch_open(touch);
	CHECK(error == 0, "open %d", error);
	notes_touch_layout(touch, WIDTH, HEIGHT, TOOLBAR, MARGIN, PAGE_WIDTH, PAGE_HEIGHT, FIT);
}

/* Zooms one step about the middle of the page's room, as the menu and the keys do. */
static int
zoom(
	struct notes_touch *touch,
	unsigned step)
{
	float x;
	float y;
	int changed;

	notes_touch_middle(touch, &x, &y);
	changed = notes_touch_zoom(touch, step, x, y);
	return changed;
}

/* Makes a wheel's or a touch pad's motion at a place. */
static void
axis_event(
	struct kl_window_event *event,
	unsigned kind,
	unsigned source,
	double x,
	double y,
	double dx,
	double dy,
	uint64_t at)
{
	memset(event, 0, sizeof(*event));
	event->kind = kind;
	event->axis_source = source;
	event->x = x;
	event->y = y;
	event->dx = dx;
	event->dy = dy;
	event->time_us = at;
	event->arrival_us = at;
}

/* Ticks a second of frames from a time; reports the last tick's answer. */
static int
settle(
	struct notes_touch *touch,
	uint64_t from)
{
	uint64_t now;
	int due;

	due = -1;
	for (now = from; now <= from + GLIDE_US; now += FRAME_US)
		due = notes_touch_tick(touch, now);
	return due;
}

/* Zoom In and Zoom Out: the steps, the point kept still, the ends. */
static void
test_steps(void)
{
	struct notes_touch touch;
	float x;
	float y;
	float scale;
	unsigned changes;
	unsigned turn;
	int changed;

	start(&touch);
	notes_touch_middle(&touch, &x, &y);
	CHECK(near(x, 400.0, 0.01) && near(y, 328.0, 0.01), "middle %.2f %.2f", (double)x, (double)y);
	notes_touch_view(&touch, &x, &y, &scale);
	CHECK(x == 221.0f && y == 75.0f && near(scale, 0.6, 0.001), "whole %.2f %.2f %.4f", (double)x, (double)y, (double)scale);

	/* (a) Two steps in: 1.5625 times, the middle's point of the page still in the middle. */
	changed = zoom(&touch, NOTES_ZOOM_IN);
	CHECK(changed == 1, "in 1");
	changed = zoom(&touch, NOTES_ZOOM_IN);
	CHECK(changed == 1, "in 2");
	notes_touch_view(&touch, &x, &y, &scale);
	CHECK(near(scale, 0.9375, 0.001), "scale %.4f", (double)scale);
	CHECK(near(x + 298.333 * scale, 400.0, 1.0), "middle x %.2f", x + 298.333 * scale);
	CHECK(near(y + 421.667 * scale, 328.0, 1.0), "middle y %.2f", y + 421.667 * scale);

	/* (b) Out to the whole page: two steps change, the rest do nothing. */
	changes = 0;
	for (turn = 0; turn < 5U; turn++)
		changes += (unsigned)zoom(&touch, NOTES_ZOOM_OUT);
	CHECK(changes == 2U, "out changes %u", changes);
	CHECK(touch.zoom == 1.0f, "zoom %.4f", (double)touch.zoom);
	notes_touch_view(&touch, &x, &y, &scale);
	CHECK(x == 221.0f && y == 75.0f && near(scale, 0.6, 0.001), "whole again %.2f %.2f %.4f", (double)x, (double)y, (double)scale);

	/* (c) In past the most: 1.25 six times, then 4.0, then nothing. */
	changes = 0;
	for (turn = 0; turn < 20U; turn++)
		changes += (unsigned)zoom(&touch, NOTES_ZOOM_IN);
	CHECK(changes == 7U, "in changes %u", changes);
	CHECK(touch.zoom == NOTES_TOUCH_ZOOM_MAX, "most %.4f", (double)touch.zoom);

	/* Whole Page from the most, and again does nothing. */
	changed = zoom(&touch, NOTES_ZOOM_WHOLE);
	CHECK(changed == 1 && touch.zoom == 1.0f, "whole %d %.4f", changed, (double)touch.zoom);
	changed = zoom(&touch, NOTES_ZOOM_WHOLE);
	CHECK(changed == 0, "whole twice");
	notes_touch_close(&touch);
}

/* A wheel: the scroll of a zoomed page, its ends, the toolbar and Shift. */
static void
test_wheel(void)
{
	struct notes_touch touch;
	struct kl_window_event event;
	uint64_t now;
	float x;
	float y;
	float scale;
	float before_x;
	float before_y;
	unsigned turn;
	int used;
	int due;

	start(&touch);

	/* (d) The whole page does not scroll. */
	now = notes_touch_clock();
	axis_event(&event, KL_WINDOW_AXIS, KL_AXIS_SOURCE_WHEEL, 400.0, 328.0, 0.0, 120.0, now);
	used = notes_touch_axis(&touch, &event, 0);
	CHECK(used == 0, "whole used %d", used);
	notes_touch_view(&touch, &x, &y, &scale);
	CHECK(x == 221.0f && y == 75.0f, "whole moved %.2f %.2f", (double)x, (double)y);

	/* (e) Zoomed, a wheel down slides the page up by its distance and rests. */
	for (turn = 0; turn < 4U; turn++)
		(void)zoom(&touch, NOTES_ZOOM_IN);
	notes_touch_view(&touch, &before_x, &before_y, &scale);
	now = notes_touch_clock();
	axis_event(&event, KL_WINDOW_AXIS, KL_AXIS_SOURCE_WHEEL, 400.0, 328.0, 0.0, 120.0, now);
	used = notes_touch_axis(&touch, &event, 0);
	CHECK(used == 1, "wheel used %d", used);
	due = settle(&touch, now);
	notes_touch_view(&touch, &x, &y, &scale);
	CHECK(near(y, before_y - 120.0f, 0.5), "slid %.2f from %.2f", (double)y, (double)before_y);
	CHECK(x == before_x, "slid across %.2f from %.2f", (double)x, (double)before_x);
	CHECK(due == -1, "due %d", due);

	/* Far down stops at the end: the page's bottom a margin above the window's. */
	now = notes_touch_clock();
	axis_event(&event, KL_WINDOW_AXIS, KL_AXIS_SOURCE_WHEEL, 400.0, 328.0, 0.0, 10000.0, now);
	(void)notes_touch_axis(&touch, &event, 0);
	due = settle(&touch, now);
	notes_touch_view(&touch, &x, &y, &scale);
	CHECK(near(y + PAGE_HEIGHT * scale, 584.0, 1.0), "end %.2f", y + PAGE_HEIGHT * scale);
	CHECK(due == -1, "end due %d", due);

	/* (f) Over the toolbar nothing happens, with Control too. */
	before_y = y;
	now = notes_touch_clock();
	axis_event(&event, KL_WINDOW_AXIS, KL_AXIS_SOURCE_WHEEL, 400.0, 30.0, 0.0, -120.0, now);
	used = notes_touch_axis(&touch, &event, 0);
	CHECK(used == 0, "toolbar used %d", used);
	used = notes_touch_axis(&touch, &event, 1);
	CHECK(used == 0, "toolbar zoom used %d", used);
	(void)settle(&touch, now);
	notes_touch_view(&touch, &x, &y, &scale);
	CHECK(y == before_y, "toolbar moved %.2f", (double)y);

	/* (g) With Shift the wheel slides across. */
	before_x = x;
	now = notes_touch_clock();
	axis_event(&event, KL_WINDOW_AXIS, KL_AXIS_SOURCE_WHEEL, 400.0, 328.0, 0.0, 40.0, now);
	event.modifiers = KL_MOD_SHIFT;
	used = notes_touch_axis(&touch, &event, 0);
	CHECK(used == 1, "shift used %d", used);
	(void)settle(&touch, now);
	notes_touch_view(&touch, &x, &y, &scale);
	CHECK(near(x, before_x - 40.0f, 0.5), "across %.2f from %.2f", (double)x, (double)before_x);
	CHECK(y == before_y, "across moved down %.2f", (double)y);
	notes_touch_close(&touch);
}

/* Control with a wheel and with a touch pad zooms about the pointer. */
static void
test_wheel_zoom(void)
{
	struct notes_touch touch;
	struct kl_window_event event;
	uint64_t now;
	float x;
	float y;
	float scale;
	double page_x;
	double page_y;
	int used;
	int due;

	/* (h) A wheel up: one step in about the pointer, stretched until the wheel rests. */
	start(&touch);
	notes_touch_view(&touch, &x, &y, &scale);
	page_y = (200.0 - y) / scale;
	now = notes_touch_clock();
	axis_event(&event, KL_WINDOW_AXIS, KL_AXIS_SOURCE_WHEEL, 250.0, 200.0, 0.0, -15.0, now);
	used = notes_touch_axis(&touch, &event, 1);
	CHECK(used == 1, "zoom used %d", used);
	CHECK(near(touch.zoom, 1.25, 0.001), "zoom %.4f", (double)touch.zoom);
	CHECK(touch.zooming == 1, "zooming %d", touch.zooming);
	notes_touch_view(&touch, &x, &y, &scale);
	CHECK(near(y + page_y * scale, 200.0, 1.0), "wheel pointer y %.2f", y + page_y * scale);
	due = notes_touch_tick(&touch, now + 50000U);
	CHECK(touch.zooming == 1 && due == 70, "during zooming %d due %d", touch.zooming, due);
	due = notes_touch_tick(&touch, now + 121000U);
	CHECK(touch.zooming == 0 && due == -1, "after zooming %d due %d", touch.zooming, due);

	/* A touch pad on a page that scrolls on both axes: the pointer's point stays on both. */
	(void)zoom(&touch, NOTES_ZOOM_IN);
	(void)zoom(&touch, NOTES_ZOOM_IN);
	(void)zoom(&touch, NOTES_ZOOM_IN);
	notes_touch_view(&touch, &x, &y, &scale);
	page_x = (450.0 - x) / scale;
	page_y = (300.0 - y) / scale;
	now = notes_touch_clock();
	axis_event(&event, KL_WINDOW_AXIS, KL_AXIS_SOURCE_FINGER, 450.0, 300.0, 0.0, -60.0, now);
	used = notes_touch_axis(&touch, &event, 1);
	CHECK(used == 1, "pad zoom used %d", used);
	CHECK(near(touch.zoom, 1.25 * 1.25 * 1.25 * 1.25 * 1.25, 0.001), "pad zoom %.4f", (double)touch.zoom);
	notes_touch_view(&touch, &x, &y, &scale);
	CHECK(near(x + page_x * scale, 450.0, 1.0), "pointer x %.2f", x + page_x * scale);
	CHECK(near(y + page_y * scale, 300.0, 1.0), "pointer y %.2f", y + page_y * scale);

	/* A wheel down steps out. */
	now = notes_touch_clock();
	axis_event(&event, KL_WINDOW_AXIS, KL_AXIS_SOURCE_WHEEL, 450.0, 300.0, 0.0, 15.0, now);
	(void)notes_touch_axis(&touch, &event, 1);
	CHECK(near(touch.zoom, 1.25 * 1.25 * 1.25 * 1.25, 0.001), "wheel out %.4f", (double)touch.zoom);
	notes_touch_close(&touch);
}

/* A touch pad's two fingers slide a zoomed page and it rests after they lift. */
static void
test_pad(void)
{
	struct notes_touch touch;
	struct kl_window_event event;
	uint64_t now;
	float x;
	float y;
	float scale;
	float before_y;
	unsigned turn;
	int used;
	int due;

	/* (i) Held while the fingers rest on the pad, the page stays the scroll's. */
	start(&touch);
	for (turn = 0; turn < 4U; turn++)
		(void)zoom(&touch, NOTES_ZOOM_IN);
	notes_touch_view(&touch, &x, &before_y, &scale);
	now = notes_touch_clock();
	axis_event(&event, KL_WINDOW_AXIS, KL_AXIS_SOURCE_FINGER, 400.0, 328.0, 0.0, 10.0, now);
	used = notes_touch_axis(&touch, &event, 0);
	CHECK(used == 1, "pad used %d", used);
	event.time_us += FRAME_US;
	event.arrival_us += FRAME_US;
	(void)notes_touch_axis(&touch, &event, 0);
	due = settle(&touch, now + FRAME_US);
	CHECK(touch.moving == 1, "held moving %d", touch.moving);
	CHECK(due == 16, "held due %d", due);
	notes_touch_view(&touch, &x, &y, &scale);
	CHECK(near(y, before_y - 20.0f, 1.0), "pad slid %.2f from %.2f", (double)y, (double)before_y);

	/* The fingers lift after resting: no flight, and the page rests. */
	now += 2U * GLIDE_US;
	axis_event(&event, KL_WINDOW_AXIS_STOP, KL_AXIS_SOURCE_FINGER, 400.0, 328.0, 0.0, 0.0, now);
	notes_touch_axis_stop(&touch, &event, 1);
	due = settle(&touch, now);
	CHECK(touch.moving == 0, "lifted moving %d", touch.moving);
	CHECK(due == -1, "lifted due %d", due);
	notes_touch_close(&touch);
}

/*
 * The fingers lifting from a touch pad while something is drawn: the page is
 * let go where it is drawn, without flying, though the fingers moved fast.
 */
static void
test_pad_lift_while_drawing(void)
{
	struct notes_touch touch;
	struct kl_window_event event;
	uint64_t now;
	float x;
	float y;
	float scale;
	float before_y;
	unsigned turn;
	int holding;
	int due;

	start(&touch);
	for (turn = 0; turn < 4U; turn++)
		(void)zoom(&touch, NOTES_ZOOM_IN);
	notes_touch_view(&touch, &x, &before_y, &scale);

	/* Three fast moves of 40 pixels, a frame apart, each drawn. */
	now = notes_touch_clock();
	for (turn = 0; turn < 3U; turn++) {
		axis_event(&event, KL_WINDOW_AXIS, KL_AXIS_SOURCE_FINGER, 400.0, 328.0, 0.0, 40.0, now);
		(void)notes_touch_axis(&touch, &event, 0);
		(void)notes_touch_tick(&touch, now);
		now += FRAME_US;
	}
	holding = kl_scroll_axis_holding(&touch.scroll);
	CHECK(holding == 1, "holding %d", holding);

	/* They lift at once: without flight the page stays, and nothing is due. */
	axis_event(&event, KL_WINDOW_AXIS_STOP, KL_AXIS_SOURCE_FINGER, 400.0, 328.0, 0.0, 0.0, now);
	notes_touch_axis_stop(&touch, &event, 0);
	holding = kl_scroll_axis_holding(&touch.scroll);
	CHECK(holding == 0, "still holding %d", holding);
	due = settle(&touch, now);
	notes_touch_view(&touch, &x, &y, &scale);
	CHECK(near(y, before_y - 120.0f, 1.0), "stayed %.2f from %.2f", (double)y, (double)before_y);
	CHECK(touch.moving == 0, "moving %d", touch.moving);
	CHECK(due == -1, "due %d", due);
	notes_touch_close(&touch);
}

/* While a finger is on the page or writes, the zoom and the wheel do nothing. */
static void
test_fingers(void)
{
	struct notes_touch touch;
	struct notes_touch_event finger;
	struct kl_window_event event;
	uint64_t now;
	float x;
	float y;
	float scale;
	float before_x;
	float before_y;
	int write;
	int used;

	/* (j) Once with a finger that scrolls, once with one that writes. */
	for (write = 0; write <= 1; write++) {
		start(&touch);
		(void)zoom(&touch, NOTES_ZOOM_IN);
		(void)zoom(&touch, NOTES_ZOOM_IN);
		(void)zoom(&touch, NOTES_ZOOM_IN);
		(void)zoom(&touch, NOTES_ZOOM_IN);
		now = notes_touch_clock();
		notes_touch_write_mode(&touch, write, now);
		memset(&finger, 0, sizeof(finger));
		finger.type = NOTES_TOUCH_DOWN;
		finger.id = 7;
		finger.x = 100.0f;
		finger.y = 300.0f;
		finger.time = (uint32_t)(now / 1000U);
		finger.arrival = now;
		notes_touch_event(&touch, &finger);
		notes_touch_view(&touch, &before_x, &before_y, &scale);

		used = zoom(&touch, NOTES_ZOOM_IN);
		CHECK(used == 0, "write=%d zoom %d", write, used);
		axis_event(&event, KL_WINDOW_AXIS, KL_AXIS_SOURCE_WHEEL, 400.0, 328.0, 0.0, 120.0, now);
		used = notes_touch_axis(&touch, &event, 0);
		CHECK(used == 0, "write=%d wheel %d", write, used);
		used = notes_touch_axis(&touch, &event, 1);
		CHECK(used == 0, "write=%d control wheel %d", write, used);
		notes_touch_view(&touch, &x, &y, &scale);
		CHECK(x == before_x && y == before_y, "write=%d moved %.2f %.2f", write, (double)x, (double)y);
		notes_touch_close(&touch);
	}
}

int
main(void)
{
	test_steps();
	test_wheel();
	test_wheel_zoom();
	test_pad();
	test_pad_lift_while_drawing();
	test_fingers();

	printf("%u checks, %d failures\n", checks, failures);
	if (failures != 0) {
		printf("notes-zoom-host-test: FAIL\n");
		return 1;
	}
	printf("notes-zoom-host-test: PASS\n");
	return 0;
}
