/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of Settings' panes scrolled by a touch pad's two fingers and by
 * a finger on the screen: the compositor's real touch pad layer (wayland/touchpad.c, pointer-accel.c)
 * turns reports of 8 ms into scrolling, Settings' real interface
 * (settings/ui.c) takes it as its window hands it over, and libkeiland's real
 * scroller flies.  Where Home's cards are drawn says where the page shows.
 * The finger's events are handed over as Settings' window makes them from a
 * touch screen's (a move and a press where it lands, moves every 8 ms, a
 * release where it lifts).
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

/* A finger on the screen, at a place between two units too: hands Settings one of its events, as its window does. */
static void
finger(unsigned type, double x, double y, int pressed, int cancelled)
{
	struct se_event event;

	memset(&event, 0, sizeof(event));
	event.type = type;
	event.x = (int)lround(x);
	event.y = (int)lround(y);
	event.touch = 1;
	event.touch_x = x;
	event.touch_y = y;
	event.time = now;
	event.touch_us = now * 1000U;
	event.cancelled = cancelled;
	if (type == SE_EVENT_BUTTON) {
		event.button = SE_BUTTON_LEFT;
		event.pressed = pressed;
	}
	se_ui_event(&app, &event);
}

/* A finger lands: the pointer goes there and presses. */
static void
finger_down(int x, int y)
{
	finger(SE_EVENT_MOTION, x, y, 0, 0);
	finger(SE_EVENT_BUTTON, x, y, 1, 0);
}

/* Moves a finger from a place down the window at a speed (units/s, below 0 up) for a number of reports; returns where it is. */
static int
finger_move(int x, int y, int speed, int reports)
{
	int step;
	int place;

	place = y;
	for (step = 1; step <= reports; step++) {
		tick();
		place = y + speed * step * (int)REPORT_MS / 1000;
		finger(SE_EVENT_MOTION, x, place, 0, 0);
	}
	return place;
}

/* The finger lifts where it is, a report's time after its last move. */
static void
finger_up(int x, int y)
{
	tick();
	finger(SE_EVENT_BUTTON, x, y, 0, 0);
	tick();
}

/* The compositor takes the finger away: a release outside the window. */
static void
finger_cancel(void)
{
	tick();
	finger(SE_EVENT_BUTTON, -1, -1, 0, 1);
	tick();
}

/* Shows a page at a scroll, at rest, after a long pause, and draws it. */
static void
rest(unsigned page, int scroll)
{
	now += 5000U;
	se_ui_tick(&app, now);
	if (app.page != page)
		se_ui_go(&app, page);
	app.look.writable = 1;
	app.page_scroll = scroll;
	app.dirty = 1;
	se_ui_draw(&app, &canvas);
}

/* Gives the middle of the first tile of Home shown in the page pane, and its page; returns 0 when none shows. */
static int
tile_point(int *x, int *y, int *page)
{
	const struct kl_rect *pane;
	const struct se_hit *hit;
	int index;

	pane = &app.layout.page;
	for (index = 0; index < app.hit_count; index++) {
		hit = &app.hits[index];
		*x = hit->rect.x + hit->rect.width / 2;
		*y = hit->rect.y + hit->rect.height / 2;
		*page = hit->index;
		if (hit->kind == SE_HIT_TILE && *y > pane->y && *y < pane->y + pane->height)
			return 1;
	}
	return 0;
}

/* Gives the region of a page's control; returns 0 when it is not shown. */
static int
control_rect(int control, struct kl_rect *rect)
{
	int index;

	for (index = 0; index < app.hit_count; index++) {
		if (app.hits[index].kind == SE_HIT_CONTROL && app.hits[index].index == control) {
			*rect = app.hits[index].rect;
			return 1;
		}
	}
	return 0;
}

/* The finger's scenes on the panes. */
static void
finger_scenes(int limit)
{
	struct kl_rect rect;
	int least;
	int most;
	int moved;
	int before;
	int held;
	int row;
	int x;
	int y;
	int tile_x;
	int tile_y;
	int tile_page;
	int step;
	int highest;

	x = app.layout.page.x + 40;
	y = app.layout.page.y + 700;

	/* A quick swipe up glides on past the bottom and comes back. */
	rest(SE_PAGE_HOME, 0);
	finger_down(x, y);
	held = finger_move(x, y, -2000, 6);
	finger_up(x, held);
	moved = fly(&least, &most);
	printf("finger up 2000: moved %d ms, %d..%d\n", moved, least, most);
	check(moved >= 250, "a swipe glides on after the lift (ms)", moved);
	check(most > limit + 5, "a swipe glides past the bottom", most);
	check(shown() == limit, "a swipe comes back to the bottom", shown());
	check(app.page == SE_PAGE_HOME, "a swipe opens nothing", (int)app.page);

	/* A slow swipe glides without reaching an end. */
	rest(SE_PAGE_HOME, 0);
	finger_down(x, y);
	held = finger_move(x, y, -200, 12);
	finger_up(x, held);
	moved = fly(&least, &most);
	printf("finger up 200: moved %d ms, %d..%d\n", moved, least, most);
	check(moved >= 200, "a slow swipe glides on (ms)", moved);
	check(most < limit, "a slow swipe stops before the bottom", most);

	/* A finger held still before the lift throws nothing. */
	rest(SE_PAGE_HOME, 0);
	finger_down(x, y);
	held = finger_move(x, y, -500, 10);
	for (step = 0; step < 13; step++)
		tick();
	finger_up(x, held);
	moved = fly(&least, &most);
	check(moved == 0, "a resting finger throws nothing (ms)", moved);
	check(shown() > 0 && shown() < limit, "a resting finger leaves the page where it dragged it", shown());

	/* A pull past the bottom shows there, and comes back on the lift. */
	rest(SE_PAGE_HOME, limit);
	finger_down(x, y);
	held = finger_move(x, y, -500, 25);
	for (step = 0; step < 13; step++)
		tick();
	check(shown() > limit + 5, "a pull past the bottom shows there", shown());
	finger_up(x, held);
	(void)fly(&least, &most);
	check(shown() == limit, "a pull past the bottom comes back", shown());

	/* A touch of a gliding pane stops it and clicks nothing. */
	rest(SE_PAGE_HOME, 0);
	finger_down(x, y);
	held = finger_move(x, y, -400, 12);
	finger_up(x, held);
	before = shown();
	for (step = 0; step < 5; step++)
		tick();
	check(shown() > before, "the page glides before the catch", shown() - before);
	tile_x = 0;
	tile_y = 0;
	tile_page = 0;
	check(tile_point(&tile_x, &tile_y, &tile_page), "a tile shows during the glide", 0);
	finger_down(tile_x, tile_y);
	before = shown();
	finger_up(tile_x, tile_y);
	moved = fly(&least, &most);
	check(app.page == SE_PAGE_HOME, "a catch opens no page", (int)app.page);
	check(moved == 0 && shown() == before, "a catch stops the page", shown() - before);

	/* A touch during the way back holds it past the end; the lift lets it come back. */
	rest(SE_PAGE_HOME, limit);
	finger_down(x, y);
	held = finger_move(x, y, -2000, 6);
	finger_up(x, held);
	for (step = 0; step < 24; step++)
		tick();
	check(shown() > limit + 5, "on its way back after a swipe it is past the bottom", shown());
	finger_down(app.layout.page.x + 8, app.layout.page.y + 8);
	before = shown();
	for (step = 0; step < 10; step++)
		tick();
	check(shown() == before && before > limit + 5, "a touch holds it past the bottom", shown());
	finger_up(app.layout.page.x + 8, app.layout.page.y + 8);
	(void)fly(&least, &most);
	check(shown() == limit, "let go it comes back to the bottom", shown());
	check(app.page == SE_PAGE_HOME, "the touch opened nothing", (int)app.page);

	/* A taken finger throws nothing and clicks nothing. */
	rest(SE_PAGE_HOME, 0);
	finger_down(x, y);
	(void)finger_move(x, y, -2000, 6);
	finger_cancel();
	moved = fly(&least, &most);
	check(moved == 0, "a taken finger throws nothing (ms)", moved);
	check(app.page == SE_PAGE_HOME, "a taken finger opens nothing", (int)app.page);
	rest(SE_PAGE_HOME, limit);
	finger_down(x, y);
	(void)finger_move(x, y, -500, 25);
	check(shown() > limit + 5, "pulled past the bottom before the finger is taken", shown());
	finger_cancel();
	(void)fly(&least, &most);
	check(shown() == limit, "a taken finger's pull comes back", shown());

	/* A tap on a tile opens its page. */
	rest(SE_PAGE_HOME, 0);
	check(tile_point(&tile_x, &tile_y, &tile_page), "a tile shows at rest", 0);
	finger_down(tile_x, tile_y);
	finger_up(tile_x, tile_y);
	check((int)app.page == tile_page, "a tap opens the tile's page", (int)app.page);

	/* The list swiped down glides past its top and comes back. */
	rest(SE_PAGE_HOME, 0);
	app.sidebar_scroll = 0;
	app.dirty = 1;
	se_ui_draw(&app, &canvas);
	row = region_top(SE_HIT_PAGE_ROW);
	x = app.layout.sidebar.x + 40;
	y = app.layout.sidebar.y + 100;
	finger_down(x, y);
	held = finger_move(x, y, 2000, 6);
	finger_up(x, held);
	highest = region_top(SE_HIT_PAGE_ROW);
	for (step = 0; step < 250; step++) {
		tick();
		if (region_top(SE_HIT_PAGE_ROW) > highest)
			highest = region_top(SE_HIT_PAGE_ROW);
	}
	check(highest > row + 5, "a swiped list glides past its top", highest - row);
	check(region_top(SE_HIT_PAGE_ROW) == row, "the swiped list comes back to its top", region_top(SE_HIT_PAGE_ROW) - row);
	check(app.page == SE_PAGE_HOME, "a swiped list opens no page", (int)app.page);

	/* On a page with sliders, a finger on another control scrolls the page. */
	rest(SE_PAGE_KEYBOARD, 0);
	check(control_rect(10, &rect), "the Keyboard page's switch shows", 0);
	x = rect.x + rect.width / 2;
	y = rect.y + rect.height / 2;
	finger_down(x, y);
	(void)finger_move(x, y, -500, 15);
	check(app.page_scroll >= 40, "a drag from a switch scrolls the page", app.page_scroll);
	finger_cancel();

	/* A finger on a slider drags the slider, not the page. */
	rest(SE_PAGE_KEYBOARD, 0);
	check(control_rect(4, &rect), "the Keyboard page's repeat rate slider shows", 0);
	app.look.repeat_rate = 1;
	x = rect.x + rect.width - 14;
	y = rect.y + rect.height / 2;
	finger_down(x, y);
	held = finger_move(x, y, -500, 15);
	check(app.page_scroll == 0, "a drag from a slider leaves the page", app.page_scroll);
	check(app.look.dragging == 1, "the slider is dragged", app.look.dragging);
	check(app.look.repeat_rate > 1, "the slider takes the finger's place", app.look.repeat_rate);
	finger_up(x, held);
	check(app.look.dragging == 0, "the lift ends the slider's drag", app.look.dragging);
}

/* A finger that rests trembles by just under three units from end to end: neither the page it scrolls nor the slider it drags moves with it. */
static void
finger_rests(void)
{
	static const double trembles[] = { 0.4, -1.3, 1.45, -0.2, -1.45, 0.9, 1.45, -1.4, 0.0, -1.45 };
	struct kl_rect rect;
	double middle;
	unsigned index;
	int rate;
	int before;
	int held;
	int step;
	int x;
	int y;

	/* The page: the finger goes on up to a place between two units, and rests there. */
	rest(SE_PAGE_HOME, 0);
	x = app.layout.page.x + 40;
	y = app.layout.page.y + 700;
	finger_down(x, y);
	held = finger_move(x, y, -200, 20);
	for (step = 0; step < 4; step++) {
		middle = (double)held - 9.8 * (double)(step + 1) + 1.45;
		tick();
		finger(SE_EVENT_MOTION, x, middle - 1.45, 0, 0);
		tick();
		before = shown();
		check(before > 0, "the page follows a slow finger", before);
		for (index = 0U; index < sizeof(trembles) / sizeof(trembles[0]); index++) {
			tick();
			finger(SE_EVENT_MOTION, x, middle + trembles[index], 0, 0);
			tick();
			check(shown() == before, "the page rests under a trembling finger", shown() - before);
		}
	}
	finger_cancel();

	/* The Keyboard page's repeat rate: the finger comes from the left and rests, wherever the value turns. */
	rest(SE_PAGE_KEYBOARD, 0);
	check(control_rect(4, &rect), "the slider to rest on shows", 0);
	for (step = 0; step < 80; step++) {
		y = rect.y + rect.height / 2;
		middle = (double)(rect.x + rect.width / 2) + 0.65 * (double)step;
		finger_down((int)middle - 40, y);
		tick();
		finger(SE_EVENT_MOTION, middle + 1.45, y, 0, 0);
		rate = app.look.repeat_rate;
		for (index = 0U; index < sizeof(trembles) / sizeof(trembles[0]); index++) {
			tick();
			finger(SE_EVENT_MOTION, middle + trembles[index], y, 0, 0);
			check(app.look.repeat_rate == rate, "the slider rests under a trembling finger", app.look.repeat_rate - rate);
		}

		/* The lift leaves it, one the compositor makes too; a finger past the end takes it there. */
		if ((step & 1) == 0)
			finger_up((int)middle, y);
		else
			finger_cancel();
		check(app.look.repeat_rate == rate, "the slider stays at the lift", app.look.repeat_rate - rate);
	}
	finger_down(rect.x + rect.width / 2, y);
	tick();
	finger(SE_EVENT_MOTION, rect.x + rect.width, y, 0, 0);
	check(app.look.repeat_rate == 60, "the slider reaches its end", app.look.repeat_rate);
	finger_up(rect.x + rect.width, y);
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

	/* A finger on the screen. */
	finger_scenes(limit);
	finger_rests();

	/* The result. */
	se_ui_close(&app);
	printf("%d checks, %d failures\n", checks, failures);
	puts(failures == 0 ? "PASS" : "FAIL");
	return failures != 0;
}
