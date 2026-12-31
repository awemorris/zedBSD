/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of Settings' panes scrolled by a touch pad's two fingers: the
 * compositor's real touch pad layer (wayland/touchpad.c, pointer-accel.c)
 * turns reports of 8 ms into scrolling, Settings' real interface
 * (settings/ui.c) takes it as its window hands it over, and libkeiland's real
 * scroller flies.  Where Home's cards are drawn says where the page shows.
 *
 * Settings' pages are little taller than their pane, so most throws reach an
 * end at once: what is seen of the throw is the pull past the end and the way
 * back.  With TRACE in the environment the places are printed, a line for
 * every frame.  Run by settings-kinetic-host-test.sh.
 */

#include "settings.h"

#include "userland/desktop/wayland/touchpad.h"

#include <keiland/keiland.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void host_network_fake(struct se_app *app, const char *scenario);
void host_cloud_fake(const char *scene, const char *result);

/* The pad's units a millimetre, and the time between its reports, a tick of the interface each (ms). */
#define PAD_RESOLUTION	40
#define REPORT_MS	8U

/* The window's size. */
#define WIDTH		SE_WIDTH
#define HEIGHT		SE_HEIGHT

static struct se_app app;
static struct kl_text text;
static struct kl_canvas canvas;
static struct kwl_touchpad pad;
static uint64_t now = 100000U;
static int32_t tracking;
static int32_t finger_y;
static int pointer_x;
static int home_top;
static int failures;
static int checks;

/* Counts a check and prints one that failed. */
static void
check(int passed, const char *what, int got)
{
	checks++;
	if (passed)
		return;
	failures++;
	printf("FAIL: %s (got %d)\n", what, got);
}

/* Gives where the first region of a kind is drawn, down the window. */
static int
region_top(unsigned kind)
{
	int index;

	for (index = 0; index < app.hit_count; index++) {
		if (app.hits[index].kind == kind)
			return app.hits[index].rect.y;
	}
	return 0;
}

/* Gives how far down Home shows now: below 0 past its top. */
static int
shown(void)
{
	return home_top - region_top(SE_HIT_TILE);
}

/* Lets the time between two reports pass: a tick of the interface, and a frame when one is due. */
static void
tick(void)
{
	now += REPORT_MS;
	se_ui_tick(&app, now);
	if (app.dirty != 0)
		se_ui_draw(&app, &canvas);
	if (getenv("TRACE") != NULL)
		printf("t=%llu shown=%d\n", (unsigned long long)now, shown());
}

/* Ends a report of the pad and hands Settings what the compositor sends of it. */
static void
report(void)
{
	struct kwl_touchpad_actions actions;
	const struct kwl_touchpad_action *action;
	struct se_event event;
	unsigned index;

	kwl_touchpad_frame(&pad, now, &actions);
	for (index = 0U; index < actions.count; index++) {
		action = &actions.actions[index];
		memset(&event, 0, sizeof(event));
		event.x = pointer_x;
		event.y = app.layout.page.y + 40;
		event.source = SE_SOURCE_FINGER;
		event.time = now;
		event.axis_ms = (uint32_t)now;
		if (action->kind == KWL_TOUCHPAD_SCROLL) {
			event.type = SE_EVENT_AXIS;
			event.distance = (double)action->vertical_fixed / 256.0;
			event.scroll = (int)event.distance;
			se_ui_event(&app, &event);
		} else if (action->kind == KWL_TOUCHPAD_GESTURE && action->gesture == KWL_TOUCHPAD_GESTURE_SWIPE2) {
			event.type = SE_EVENT_AXIS_STOP;
			se_ui_event(&app, &event);
		}
	}
	tick();
}

/* Puts both fingers on the pad, or lifts them. */
static void
fingers(int down)
{
	int slot;

	finger_y = 1200;
	for (slot = 0; slot < 2; slot++) {
		kwl_touchpad_event(&pad, 3U, 0x2fU, slot);
		if (down) {
			kwl_touchpad_event(&pad, 3U, 0x39U, ++tracking);
			kwl_touchpad_event(&pad, 3U, 0x35U, 1500 + 800 * slot);
			kwl_touchpad_event(&pad, 3U, 0x36U, finger_y);
		} else {
			kwl_touchpad_event(&pad, 3U, 0x39U, -1);
		}
	}
	report();
}

/* Moves both fingers up the pad (the page goes on down; below 0 the other way) at a speed (mm/s) for a number of reports. */
static void
move(int speed, int reports)
{
	int step;
	int slot;

	for (step = 0; step < reports; step++) {
		finger_y -= speed * PAD_RESOLUTION * (int)REPORT_MS / 1000;
		for (slot = 0; slot < 2; slot++) {
			kwl_touchpad_event(&pad, 3U, 0x2fU, slot);
			kwl_touchpad_event(&pad, 3U, 0x36U, finger_y);
		}
		report();
	}
}

/* Puts the page at a scroll, at rest, and the fingers on the pad. */
static void
throw_begin(int scroll)
{
	now += 5000U;
	se_ui_tick(&app, now);
	app.page_scroll = scroll;
	se_ui_draw(&app, &canvas);
	fingers(1);
}

/* A throw: the fingers come, move and lift, the page at a scroll before. */
static void
throw(int scroll, int speed, int reports)
{
	throw_begin(scroll);
	move(speed, reports);
	fingers(0);
}

/* Lets it fly: gives how long the page moved (ms), and the least and the most it showed. */
static int
fly(int *least, int *most)
{
	int before;
	int place;
	int moved;
	int step;

	moved = 0;
	before = shown();
	*least = before;
	*most = before;
	for (step = 1; step <= 250; step++) {
		tick();
		place = shown();
		if (place != before)
			moved = step * (int)REPORT_MS;
		if (place < *least)
			*least = place;
		if (place > *most)
			*most = place;
		before = place;
	}
	return moved;
}

int
main(void)
{
	static uint32_t pixels[WIDTH * HEIGHT];
	struct se_event wheel;
	char name[96];
	int limit;
	int speed;
	int least;
	int most;
	int moved;
	int row;

	/* Settings at Home on the host's fakes, and a pad of a plain feel. */
	if (kl_text_open(&text, "userland/desktop/fonts/mahora/Mahora-Regular.ttf", NULL) != 0 ||
	    kl_canvas_init(&canvas, pixels, WIDTH, WIDTH, HEIGHT) != 0) {
		puts("FAIL: fonts or canvas");
		return 2;
	}
	app.now = now;
	host_network_fake(&app, "wifi");
	host_cloud_fake("three", "ok");
	se_palette_set();
	se_ui_init(&app, &text, SE_PAGE_HOME);
	se_ui_draw(&app, &canvas);
	kwl_touchpad_init(&pad, PAD_RESOLUTION, PAD_RESOLUTION);
	home_top = region_top(SE_HIT_TILE);
	pointer_x = app.layout.page.x + 40;
	limit = app.page_extent - app.layout.page.height;
	printf("home limit=%d\n", limit);
	check(limit > 100, "Home is taller than its pane", limit);

	/* Throws down from the top and up from the bottom: past the end, and back to it. */
	for (speed = 150; speed <= 750; speed += 150) {
		throw(0, speed, 6);
		moved = fly(&least, &most);
		printf("down %d mm/s: moved %d ms, %d..%d\n", speed, moved, least, most);
		snprintf(name, sizeof(name), "down at %d mm/s it moves on after the lift (ms)", speed);
		check(moved >= 250, name, moved);
		check(most > limit + 5, "it shows past the bottom", most);
		check(most < limit + app.layout.page.height / 2, "it shows not far past the bottom", most);
		check(shown() == limit, "it comes back to the bottom", shown());
		check(app.page_scroll == limit, "the page is at the bottom", app.page_scroll);

		throw(limit, -speed, 6);
		moved = fly(&least, &most);
		printf("up %d mm/s: moved %d ms, %d..%d\n", speed, moved, least, most);
		snprintf(name, sizeof(name), "up at %d mm/s it moves on after the lift (ms)", speed);
		check(moved >= 250, name, moved);
		check(least < -5, "it shows past the top", least);
		check(shown() == 0, "it comes back to the top", shown());
	}

	/* A slow throw stays between the ends. */
	throw(0, 60, 6);
	moved = fly(&least, &most);
	printf("down 60 mm/s: moved %d ms, %d..%d\n", moved, least, most);
	check(moved >= 200, "a slow throw moves on", moved);
	check(most < limit, "a slow throw stops before the bottom", most);

	/* Fingers that pull past the end and rest there: it holds, and comes back when they lift. */
	throw_begin(limit);
	move(100, 10);
	move(0, 20);
	check(shown() > limit + 5, "held past the bottom it shows there", shown());
	fingers(0);
	moved = fly(&least, &most);
	check(moved >= 100, "let go at rest it comes back in time", moved);
	check(shown() == limit, "let go at rest it is at the bottom", shown());

	/* A wheel during the way back takes the page at once. */
	throw(limit, 300, 6);
	tick();
	check(shown() > limit, "on its way back it is past the bottom", shown());
	memset(&wheel, 0, sizeof(wheel));
	wheel.type = SE_EVENT_AXIS;
	wheel.x = app.layout.page.x + 40;
	wheel.y = app.layout.page.y + 40;
	wheel.scroll = -30;
	wheel.time = now;
	se_ui_event(&app, &wheel);
	tick();
	check(shown() == limit - 30, "the wheel has the page", shown());

	/* Another page during a flight is shown from its top, and stays there. */
	throw(0, 200, 6);
	se_ui_go(&app, SE_PAGE_KEYBOARD);
	(void)fly(&least, &most);
	check(app.page_scroll == 0, "another page stays at its top", app.page_scroll);

	/* The pointer leaves while the fingers hold the page past its end: it is at the end again. */
	se_ui_go(&app, SE_PAGE_HOME);
	throw_begin(limit);
	move(100, 10);
	check(shown() > limit + 5, "held past the bottom before the pointer leaves", shown());
	memset(&wheel, 0, sizeof(wheel));
	wheel.type = SE_EVENT_LEAVE;
	wheel.time = now;
	se_ui_event(&app, &wheel);
	tick();
	check(shown() == limit, "the pointer gone, it is at the bottom", shown());
	fingers(0);

	/* The list of pages is pulled past its top and comes back too. */
	pointer_x = app.layout.sidebar.x + 40;
	app.sidebar_scroll = 0;
	now += 5000U;
	se_ui_draw(&app, &canvas);
	row = region_top(SE_HIT_PAGE_ROW);
	fingers(1);
	move(-300, 6);
	fingers(0);
	tick();
	check(region_top(SE_HIT_PAGE_ROW) > row + 5, "the list shows past its top", region_top(SE_HIT_PAGE_ROW) - row);
	(void)fly(&least, &most);
	check(region_top(SE_HIT_PAGE_ROW) == row, "the list comes back to its top", region_top(SE_HIT_PAGE_ROW) - row);

	/* The result. */
	se_ui_close(&app);
	printf("%d checks, %d failures\n", checks, failures);
	puts(failures == 0 ? "PASS" : "FAIL");
	return failures != 0;
}
