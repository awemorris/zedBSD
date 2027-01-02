/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A finger on the title bar the layer for a plain Wayland compositor draws
 * (apps/libkeiland/linux/chrome-touch.c), with the bar's presses
 * (chrome-pointer.c) and stand-ins for the widgets, the window and the
 * compositor: a tap clicks a widget, only the first finger is followed, a
 * cancel clicks nothing, a drag from the bare bar moves the window once it
 * has gone far enough, a second tap maximizes, a tap on the box edits it and
 * a finger on the page ends the editing.
 */

#include "apps/libkeiland/linux/chrome-private.h"

#include <stdio.h>
#include <string.h>

/* The fingers' serials and the time between two taps that are apart, in microseconds. */
#define TEST_SERIAL		70U
#define TEST_APART_US		1000000U

static void check(const char *what, int condition);
static void setup(void);
static void down(struct wl_surface *surface, int32_t id, double x, double y);
static void motion(int32_t id, double x, double y);
static void up(int32_t id);
static void test_tap(void);
static void test_second(void);
static void test_cancel(void);
static void test_drag(void);
static void test_maximize(void);
static void test_elsewhere(void);
static void test_drop(void);

/* The failures counted. */
static int failures;

/* The window and its bar, and the stand-ins for the surfaces, the widgets and the compositor's objects. */
static struct kl_window window;
static struct keiui_chrome chrome;
static struct chrome_field field;
static int fake_bar;
static int fake_page;
static int fake_strip;
static int fake_toplevel;
static int fake_seat;
static int fake_display;
static int fake_touch;
static int fake_ui;

/* The touch screen's listener, as the code registered it. */
static const struct wl_touch_listener *listener;

/* What reached the widgets: presses, releases, cancels, leaves and the last place. */
static unsigned pressed_count;
static unsigned released_count;
static unsigned cancelled_count;
static unsigned left_count;
static double seen_x;
static double seen_y;

/* What reached the compositor: moves, maximize requests (the last one) and the touch screen given back. */
static unsigned moved_count;
static uint32_t moved_serial;
static unsigned maximize_count;
static int maximize_asked;
static unsigned touch_requests;

/* The endings of the editing, the box a point is on (a rectangle from x 100 to 200), and the time told. */
static unsigned ended_count;
static unsigned ended_how;
static uint64_t now_us;

int
main(void)
{
	/* Each part. */
	test_tap();
	test_second();
	test_cancel();
	test_drag();
	test_maximize();
	test_elsewhere();
	test_drop();

	/* The result. */
	if (failures != 0) {
		printf("keiland-chrome-touch-host-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("keiland-chrome-touch-host-test: PASS\n");
	return 0;
}

/* One finger taps a control and then the box. */
static void
test_tap(void)
{
	/* The control at x 8 to 38: pressed where the finger is, clicked where it lifts. */
	setup();
	down((struct wl_surface *)&fake_bar, 3, 20.0, 20.0);
	check("the widget is pressed at the finger", pressed_count == 1U && seen_x == 20.0 && seen_y == 20.0);
	check("the press is the window's last input", window.serial == TEST_SERIAL && chrome.click_serial == TEST_SERIAL);
	up(3);
	check("the lift releases it", released_count == 1U && cancelled_count == 0U);
	check("nothing stays over the widgets", left_count == 1U && !chrome.finger_down);
	check("a tap moves nothing", moved_count == 0U);

	/* With the mouse over the bar the widgets get its place back instead. */
	setup();
	chrome.over = chrome.surface;
	chrome.pointer_x = 300.0;
	chrome.pointer_y = 10.0;
	down((struct wl_surface *)&fake_bar, 3, 20.0, 20.0);
	up(3);
	check("the mouse's place is the widgets' again", left_count == 0U && seen_x == 300.0 && seen_y == 10.0);

	/* The box: the field learns where the press went down, as from the pointer. */
	setup();
	down((struct wl_surface *)&fake_bar, 3, 150.0, 20.0);
	check("a tap on the box presses the field", field.pressed == 1 && field.press_x == 150.0);
	check("and does not end the editing", ended_count == 0U);
	up(3);
}

/* A second finger is not followed. */
static void
test_second(void)
{
	/* The second comes down on the bare bar while the first holds a widget. */
	setup();
	down((struct wl_surface *)&fake_bar, 1, 20.0, 20.0);
	down((struct wl_surface *)&fake_bar, 2, 400.0, 20.0);
	check("the second finger presses nothing", pressed_count == 1U && !chrome.bare_held);
	motion(2, 500.0, 20.0);
	check("its motion moves nothing", moved_count == 0U && seen_x == 20.0);
	up(2);
	check("its lift releases nothing", released_count == 0U && chrome.finger_down);
	up(1);
	check("the first finger's lift clicks once", released_count == 1U && !chrome.finger_down);
}

/* The compositor takes the fingers. */
static void
test_cancel(void)
{
	/* A widget held is let go unclicked, and the finger's later events are nothing. */
	setup();
	down((struct wl_surface *)&fake_bar, 1, 20.0, 20.0);
	listener->cancel(&chrome, (struct wl_touch *)&fake_touch);
	check("a cancel clicks nothing", cancelled_count == 1U && released_count == 0U && !chrome.finger_down);
	up(1);
	check("the lift after it is nothing", released_count == 0U);

	/* A bare hold cancelled does not move. */
	setup();
	down((struct wl_surface *)&fake_bar, 1, 400.0, 20.0);
	listener->cancel(&chrome, (struct wl_touch *)&fake_touch);
	motion(1, 500.0, 20.0);
	check("a cancelled bare hold moves nothing", moved_count == 0U && !chrome.bare_held);

	/* A cancel without a finger does nothing. */
	setup();
	listener->cancel(&chrome, (struct wl_touch *)&fake_touch);
	check("a cancel without a finger is nothing", cancelled_count == 0U && left_count == 0U);
}

/* A drag from the bare bar moves the window once the finger is farther than 10 units. */
static void
test_drag(void)
{
	/* 10 units is not far enough; 11 is, once. */
	setup();
	down((struct wl_surface *)&fake_bar, 1, 400.0, 20.0);
	check("the bare bar holds for a move", chrome.bare_held && pressed_count == 0U);
	motion(1, 406.0, 28.0);
	check("10 units move nothing", moved_count == 0U);
	motion(1, 411.0, 20.0);
	check("11 units move the window", moved_count == 1U && moved_serial == TEST_SERIAL);
	motion(1, 450.0, 20.0);
	up(1);
	check("once, and with no click", moved_count == 1U && released_count == 0U);

	/* A move whose finger's lift the compositor keeps does not hold off the next finger. */
	setup();
	down((struct wl_surface *)&fake_bar, 1, 400.0, 20.0);
	motion(1, 450.0, 20.0);
	check("a move ends the following of its finger", moved_count == 1U && !chrome.finger_down);
	down((struct wl_surface *)&fake_bar, 2, 20.0, 20.0);
	up(2);
	check("the next finger clicks", pressed_count == 1U && released_count == 1U);

	/* A window framed by the compositor is not moved from the bar. */
	setup();
	chrome.server = 1;
	down((struct wl_surface *)&fake_bar, 1, 400.0, 20.0);
	motion(1, 450.0, 20.0);
	up(1);
	check("a framed window is not moved", moved_count == 0U);
}

/* Two taps on the bare bar toggle the maximized state. */
static void
test_maximize(void)
{
	/* Two soon after each other maximize. */
	setup();
	down((struct wl_surface *)&fake_bar, 1, 400.0, 20.0);
	up(1);
	now_us += 100000U;
	down((struct wl_surface *)&fake_bar, 1, 400.0, 20.0);
	up(1);
	check("a second tap maximizes", maximize_count == 1U && maximize_asked == 1);

	/* Two more give the size back. */
	window.maximized = 1;
	now_us += TEST_APART_US;
	down((struct wl_surface *)&fake_bar, 1, 400.0, 20.0);
	up(1);
	down((struct wl_surface *)&fake_bar, 1, 400.0, 20.0);
	up(1);
	check("a second tap on a maximized window restores it", maximize_count == 2U && maximize_asked == 0);

	/* Taps apart do not. */
	setup();
	down((struct wl_surface *)&fake_bar, 1, 400.0, 20.0);
	up(1);
	now_us += TEST_APART_US;
	down((struct wl_surface *)&fake_bar, 1, 400.0, 20.0);
	up(1);
	check("taps apart do nothing", maximize_count == 0U);
}

/* A finger off the bar. */
static void
test_elsewhere(void)
{
	/* On the page: the box is left, and nothing of the bar's is followed. */
	setup();
	down((struct wl_surface *)&fake_page, 1, 150.0, 20.0);
	check("a finger on the page ends the editing", ended_count == 1U && ended_how == KL_TEXT_LEFT);
	check("and is not followed", !chrome.finger_down && pressed_count == 0U);
	motion(1, 500.0, 20.0);
	up(1);
	check("nor are its later events", moved_count == 0U && released_count == 0U);

	/* On a strip: nothing at all. */
	setup();
	down((struct wl_surface *)&fake_strip, 1, 5.0, 5.0);
	check("a finger on a strip does nothing", ended_count == 0U && !chrome.finger_down && pressed_count == 0U);
}

/* The touch screen goes while a finger is down. */
static void
test_drop(void)
{
	/* The widget is let go unclicked and the touch screen given back. */
	setup();
	down((struct wl_surface *)&fake_bar, 1, 20.0, 20.0);
	keiui_chrome_touch_drop(&chrome);
	check("a touch screen gone clicks nothing", cancelled_count == 1U && released_count == 0U);
	check("and is given back", chrome.touch == NULL && touch_requests == 1U && !chrome.finger_down);

	/* A second drop has nothing to do. */
	keiui_chrome_touch_drop(&chrome);
	check("a second drop is nothing", touch_requests == 1U);
}

/* Counts a failed check. */
static void
check(
	const char *what,
	int condition)
{
	/* Only failures are told. */
	if (condition)
		return;
	failures++;
	printf("FAIL: %s\n", what);
}

/* A floating window with a bar of one control, the box being edited and a touch screen. */
static void
setup(void)
{
	/* Nothing from before. */
	memset(&window, 0, sizeof(window));
	memset(&chrome, 0, sizeof(chrome));
	memset(&field, 0, sizeof(field));
	pressed_count = 0U;
	released_count = 0U;
	cancelled_count = 0U;
	left_count = 0U;
	moved_count = 0U;
	moved_serial = 0U;
	maximize_count = 0U;
	maximize_asked = -1;
	touch_requests = 0U;
	ended_count = 0U;
	now_us += TEST_APART_US;

	window.toplevel = (struct xdg_toplevel *)&fake_toplevel;
	window.seat = (struct wl_seat *)&fake_seat;
	window.display = (struct wl_display *)&fake_display;
	chrome.window = &window;
	chrome.surface = (struct wl_surface *)&fake_bar;
	chrome.ui = (struct kl_ui *)&fake_ui;
	chrome.field = &field;
	chrome.touch = (struct wl_touch *)&fake_touch;
	chrome.places[0].x = 8.0;
	chrome.places[0].y = 4.0;
	chrome.places[0].width = 30.0;
	chrome.places[0].height = 30.0;
	chrome.places[1].x = 100.0;
	chrome.places[1].y = 4.0;
	chrome.places[1].width = 100.0;
	chrome.places[1].height = 30.0;
	chrome.place_count = 2U;
	keiui_chrome_touch_listen(&chrome);
}

/* A finger comes down on a surface. */
static void
down(
	struct wl_surface *surface,
	int32_t id,
	double x,
	double y)
{
	listener->down(&chrome, (struct wl_touch *)&fake_touch, TEST_SERIAL, 0U, surface, id, wl_fixed_from_double(x), wl_fixed_from_double(y));
}

/* A finger moves. */
static void
motion(
	int32_t id,
	double x,
	double y)
{
	listener->motion(&chrome, (struct wl_touch *)&fake_touch, 0U, id, wl_fixed_from_double(x), wl_fixed_from_double(y));
}

/* A finger lifts. */
static void
up(
	int32_t id)
{
	listener->up(&chrome, (struct wl_touch *)&fake_touch, TEST_SERIAL + 1U, 0U, id);
}

/* The stand-ins for the widgets. */
int
kl_ui_pointer_motion(
	struct kl_ui *ui,
	double x,
	double y)
{
	(void)ui;
	seen_x = x;
	seen_y = y;
	return 0;
}

int
kl_ui_pointer_leave(
	struct kl_ui *ui)
{
	(void)ui;
	left_count++;
	return 0;
}

int
kl_ui_pointer_cancel(
	struct kl_ui *ui)
{
	(void)ui;
	cancelled_count++;
	return 1;
}

int
kl_ui_pointer_button(
	struct kl_ui *ui,
	int pressed,
	uint64_t now)
{
	(void)ui;
	(void)now;
	if (pressed)
		pressed_count++;
	else
		released_count++;
	return 1;
}

/* The stand-ins for the window and the other files of the bar. */
uint64_t
kl_clock_us(void)
{
	return now_us;
}

void
kl_window_set_maximized(
	struct kl_window *target,
	int maximized)
{
	(void)target;
	maximize_count++;
	maximize_asked = maximized;
}

void
keiui_chrome_draw(
	struct keiui_chrome *target)
{
	(void)target;
}

int
keiui_chrome_edit_at(
	const struct keiui_chrome *target,
	double x,
	double y)
{
	(void)target;
	(void)y;
	return x >= 100.0 && x < 200.0;
}

void
keiui_chrome_edit_end(
	struct keiui_chrome *target,
	unsigned how)
{
	(void)target;
	ended_count++;
	ended_how = how;
}

int
keiui_chrome_edge_owns(
	const struct keiui_chrome *target,
	const struct wl_surface *surface)
{
	(void)target;
	return surface == (const struct wl_surface *)&fake_strip;
}

/* The stand-ins for libwayland: the listener is kept, and the requests are counted. */
double
wl_fixed_to_double(
	wl_fixed_t fixed)
{
	return (double)fixed / 256.0;
}

wl_fixed_t
wl_fixed_from_double(
	double real)
{
	return (wl_fixed_t)(real * 256.0);
}

int
wl_touch_add_listener(
	struct wl_touch *touch,
	const struct wl_touch_listener *added,
	void *data)
{
	(void)touch;
	(void)data;
	listener = added;
	return 0;
}

uint32_t
wl_touch_get_version(
	struct wl_touch *touch)
{
	(void)touch;
	return 5U;
}

void
wl_touch_release(
	struct wl_touch *touch)
{
	(void)touch;
	touch_requests++;
}

void
wl_touch_destroy(
	struct wl_touch *touch)
{
	(void)touch;
}

void
xdg_toplevel_move(
	struct xdg_toplevel *toplevel,
	struct wl_seat *seat,
	uint32_t serial)
{
	(void)toplevel;
	(void)seat;
	moved_count++;
	moved_serial = serial;
}

void
xdg_toplevel_show_window_menu(
	struct xdg_toplevel *toplevel,
	struct wl_seat *seat,
	uint32_t serial,
	int32_t x,
	int32_t y)
{
	(void)toplevel;
	(void)seat;
	(void)serial;
	(void)x;
	(void)y;
}

int
wl_display_flush(
	struct wl_display *display)
{
	(void)display;
	return 0;
}
