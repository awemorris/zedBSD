/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of what kl_ui_axis does with a touch pad's two fingers that come
 * to the pad and have not moved (an axis of nothing on both axes): content
 * that glides under the pointer stops there, content at rest and places with
 * nothing to scroll are left alone.  The real ui.c, ui/scroll.c and the
 * scroller.
 *
 *   sh tests/libkeiland-ui-pad-host-test.sh
 */

#include <keiland/keiland.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The part that scrolls, the content's height and the time the cases start at. */
#define PART		500
#define CONTENT		10000
#define START_US	1000000U

/* The window's input and the one scroll, drawn at the frame's time. */
static struct kl_ui *ui;
static struct kl_scroll scroll;

/* The checks done and failed. */
static unsigned checks;
static unsigned failures;

static void check(int holds, const char *what);
static void frame(uint64_t now);
static int axis(unsigned kind, double dx, double dy, uint64_t now);
static void rest(uint64_t now);
static void flick(uint64_t now);
static void case_flight(void);
static void case_resting(void);
static void case_nothing(void);
static void case_wheel_glide(void);

/* Runs the cases. */
int
main(void)
{
	/* The window's input over one scroll. */
	ui = kl_ui_create();
	if (ui == NULL || kl_scroll_init(&scroll, KL_SCROLL_Y) != 0)
		return 1;
	kl_scroll_set_size(&scroll, PART, CONTENT, PART, PART);
	frame(START_US);
	(void)kl_ui_pointer_motion(ui, 100.0, 100.0);

	case_flight();
	case_resting();
	case_nothing();
	case_wheel_glide();

	printf("libkeiland-ui-pad-host-test: %u checks, %u failed\n", checks, failures);
	kl_scroll_release(&scroll);
	kl_ui_destroy(ui);
	if (failures != 0U)
		return 1;
	return 0;
}

/* Counts one check and prints it when it fails. */
static void
check(
	int holds,
	const char *what)
{
	checks++;
	if (holds)
		return;
	failures++;
	printf("FAIL: %s (y=%.1f)\n", what, scroll.y);
}

/* Draws a frame: the one part that scrolls, at a time. */
static void
frame(
	uint64_t now)
{
	struct kl_rect rect;

	memset(&rect, 0, sizeof(rect));
	rect.width = PART;
	rect.height = PART;
	kl_ui_begin(ui, now);
	kl_ui_scroll_region(ui, 1U, &rect, &scroll);
	(void)kl_ui_end(ui, now);
}

/* Gives one of the touch pad's events to the window's input. */
static int
axis(
	unsigned kind,
	double dx,
	double dy,
	uint64_t now)
{
	struct kl_window_event event;

	memset(&event, 0, sizeof(event));
	event.kind = kind;
	event.axis_source = KL_AXIS_SOURCE_FINGER;
	event.dx = dx;
	event.dy = dy;
	event.time_us = now;
	event.arrival_us = now;
	return kl_ui_axis(ui, &event);
}

/* Two fingers come to the pad: an axis of nothing on each axis, as the compositor sends them. */
static void
rest(
	uint64_t now)
{
	(void)axis(KL_WINDOW_AXIS, 0.0, 0.0, now);
	(void)axis(KL_WINDOW_AXIS, 0.0, 0.0, now);
}

/* Ten moves of 20 px, 8 ms apart (2500 px/s at the lift), and the lift 8 ms after the last. */
static void
flick(
	uint64_t now)
{
	unsigned index;

	for (index = 0U; index < 10U; index++)
		(void)axis(KL_WINDOW_AXIS, 0.0, 20.0, now + index * 8000U);
	(void)axis(KL_WINDOW_AXIS_STOP, 0.0, 0.0, now + 80000U);
}

/* A flight stops where the fingers come to the pad, and stays when they lift without moving. */
static void
case_flight(void)
{
	uint64_t now;
	double lifted;
	double caught;

	now = START_US;
	flick(now);
	frame(now + 80000U);
	lifted = scroll.y;
	frame(now + 180000U);
	check(scroll.y > lifted + 100.0, "the flick glides on");

	rest(now + 180000U);
	caught = scroll.y;
	frame(now + 200000U);
	check(fabs(scroll.y - caught) < 1.0, "the glide stops where the fingers came");
	(void)axis(KL_WINDOW_AXIS_STOP, 0.0, 0.0, now + 300000U);
	frame(now + 600000U);
	frame(now + 900000U);
	check(fabs(scroll.y - caught) < 1.0, "fingers lifted without moving throw nothing");
}

/* Content at rest is not taken by fingers that rest. */
static void
case_resting(void)
{
	struct kl_event event;
	uint64_t now;
	double before;
	int taken;

	now = START_US + 2000000U;
	frame(now);
	before = scroll.y;
	taken = axis(KL_WINDOW_AXIS, 0.0, 0.0, now);
	check(taken == 0, "content at rest: nothing takes it");
	check(!kl_scroll_axis_holding(&scroll), "content at rest is not held");
	frame(now + 100000U);
	check(scroll.y == before, "content at rest does not move");
	check(!kl_ui_take(ui, &event), "no event for the program");
}

/* Fingers that rest where nothing scrolls send the program no wheel. */
static void
case_nothing(void)
{
	struct kl_event event;
	uint64_t now;
	int taken;

	now = START_US + 3000000U;
	frame(now);
	(void)kl_ui_pointer_motion(ui, 700.0, 700.0);
	while (kl_ui_take(ui, &event))
		;
	taken = axis(KL_WINDOW_AXIS, 0.0, 0.0, now);
	check(taken == 0, "nothing to scroll: not taken");
	check(!kl_ui_take(ui, &event), "nothing to scroll: no wheel of nothing");
	(void)kl_ui_pointer_motion(ui, 100.0, 100.0);
}

/* A wheel's glide under way stops too. */
static void
case_wheel_glide(void)
{
	uint64_t now;
	double caught;

	now = START_US + 4000000U;
	frame(now);
	(void)kl_ui_wheel(ui, 0.0, 400.0, now);
	frame(now + 16000U);
	rest(now + 20000U);
	caught = scroll.y;
	(void)axis(KL_WINDOW_AXIS_STOP, 0.0, 0.0, now + 30000U);
	frame(now + 500000U);
	check(fabs(scroll.y - caught) < 1.0, "a wheel's glide stops where the fingers came");
}
