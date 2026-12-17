/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test: Settings' se_slider_draw (settings/widgets.c, unchanged) on
 * libkeiland's real kl_ui and kl_slider_flags.  A page's slider is dragged
 * and let go the way page-input.c does it (the page rounds the value to its
 * steps and the slider is drawn at it); in every frame the knob must be
 * where the page's value is, including the frame of the release and the
 * frames after it with the pointer not moved.
 */

#include "../userland/desktop/settings/settings.h"

#include <stdio.h>
#include <string.h>

#define TRACK_X		100
#define TRACK_Y		50
#define TRACK_WIDTH	300
#define KNOB_RADIUS	9.0f

static float knob_x;
static int knob_drawn;
static struct se_app app;
static struct kl_canvas canvas;
static struct kl_rect rect;
static int steps;
static int level;
static uint64_t now = 1;
static int bad;

/* The knob is the circle of the knob's radius (the soft edge under it is one larger). */
void
kl_canvas_circle(
	struct kl_canvas *canvas_arg,
	float cx,
	float cy,
	float radius,
	kl_color color)
{
	(void)canvas_arg;
	(void)cy;
	(void)color;
	if (radius == KNOB_RADIUS) {
		knob_x = cx;
		knob_drawn++;
	}
}

/* One frame: the slider drawn at the page's value, and the knob checked against it. */
static void
frame(
	const char *what)
{
	float want;

	want = (float)TRACK_X + (float)TRACK_WIDTH * (float)level / (float)steps;
	knob_drawn = 0;
	se_fields_begin(now * 1000U);
	se_slider_draw(&app, &canvas, TRACK_X, TRACK_Y, TRACK_WIDTH, (float)level / (float)steps, 1, 6, &rect);
	(void)se_fields_end(now * 1000U);
	if (knob_drawn != 1 || knob_x < want - 0.5f || knob_x > want + 0.5f) {
		printf("FAIL: %s: steps %d level %d want %.1f drawn %.1f\n", what, steps, level, want, knob_x);
		bad++;
	}
	now += 16;
}

/* The pointer or the button, as the window delivers it. */
static void
input(
	unsigned type,
	int x,
	int pressed)
{
	struct se_event event;

	memset(&event, 0, sizeof(event));
	event.type = type;
	event.x = x;
	event.y = TRACK_Y + 14;
	event.button = SE_BUTTON_LEFT;
	event.pressed = pressed;
	event.time = now;
	se_fields_input(&event);
}

/* The page's drag (page-input.c's se_input_drag): the value on the pointer, in the slider's steps. */
static void
page(
	int x)
{
	float fraction;

	fraction = se_slider_fraction(&rect, x);
	level = (int)(fraction * (float)steps + 0.5f);
}

/* A drag from a press to a release between two steps, then frames with the pointer still. */
static void
drag(
	int count)
{
	int x;

	steps = count;
	level = 1;
	frame("first");
	input(SE_EVENT_MOTION, TRACK_X + 100, 0);
	frame("hover");
	input(SE_EVENT_BUTTON, TRACK_X + 100, 1);
	page(TRACK_X + 100);
	frame("press");

	/* Pointers that are not on a step. */
	for (x = TRACK_X + 110; x <= TRACK_X + 290; x += 37) {
		input(SE_EVENT_MOTION, x, 0);
		page(x);
		frame("drag");
	}
	input(SE_EVENT_BUTTON, TRACK_X + 290, 0);
	page(TRACK_X + 290);
	frame("release");
	frame("after release 1");
	frame("after release 2");
	input(SE_EVENT_MOTION, TRACK_X + 20, 0);
	frame("moved after release");
}

int
main(void)
{
	if (se_fields_open(NULL) != 0) {
		puts("FAIL: se_fields_open");
		return 2;
	}
	drag(3);
	drag(10);
	se_fields_close();
	if (bad != 0) {
		printf("FAIL (%d)\n", bad);
		return 1;
	}
	puts("settings-slider-release-host-test: PASS");
	return 0;
}
