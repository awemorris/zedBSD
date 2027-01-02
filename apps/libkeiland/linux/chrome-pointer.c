/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pointer over the title bar of a window on a plain Wayland compositor of
 * Linux (chrome.h).  The bar has a pointer of its own from the seat and hears
 * only what is over its own surface; the window's pointer drops everything
 * else, so the page never hears of the bar.  A press on a widget of the frame
 * last drawn is the widget's (a click is let go over it); a press on the bare
 * bar moves the window once the pointer has gone a few units, maximizes it
 * when it is the second within a moment, and with the right button asks for
 * the compositor's window menu.  A compositor that frames the window has its
 * own title bar, so the bare bar does none of that then.  Coordinates are the
 * bar's logical units, which are the window geometry's from its top left.
 * A press anywhere but on the box being edited ends its editing, a press on
 * another surface of the program's (the page) included.
 */

#include "apps/libkeiland/linux/chrome-private.h"

#include "userland/desktop/libwayland/cursor-shape-v1-client-protocol.h"

#include <stddef.h>

/* Marks a parameter a function here has no use for. */
#define UNUSED_PARAMETER(name)	((void)(name))

/* How far (logical units, squared) the pointer goes with the button held before the window is moved. */
#define CHROME_MOVE_DISTANCE_SQUARED	16.0

/* The longest time between two presses on the bare bar for the second to maximize, in microseconds. */
#define CHROME_DOUBLE_US	400000U

static void chrome_pointer_enter(void *data, struct wl_pointer *pointer, uint32_t serial, struct wl_surface *surface, wl_fixed_t x, wl_fixed_t y);
static void chrome_pointer_leave(void *data, struct wl_pointer *pointer, uint32_t serial, struct wl_surface *surface);
static void chrome_pointer_motion(void *data, struct wl_pointer *pointer, uint32_t time, wl_fixed_t x, wl_fixed_t y);
static void chrome_pointer_button(void *data, struct wl_pointer *pointer, uint32_t serial, uint32_t time, uint32_t button, uint32_t state);
static void chrome_pointer_axis(void *data, struct wl_pointer *pointer, uint32_t time, uint32_t axis, wl_fixed_t value);
static void chrome_pointer_frame(void *data, struct wl_pointer *pointer);
static void chrome_pointer_axis_source(void *data, struct wl_pointer *pointer, uint32_t source);
static void chrome_pointer_axis_stop(void *data, struct wl_pointer *pointer, uint32_t time, uint32_t axis);
static void chrome_pointer_axis_discrete(void *data, struct wl_pointer *pointer, uint32_t axis, int32_t discrete);
static void chrome_pointer_cursor(struct keiui_chrome *chrome);
static void chrome_pointer_press(struct keiui_chrome *chrome, uint32_t serial, uint32_t button);
static void chrome_pointer_bare_press(struct keiui_chrome *chrome, uint32_t serial, uint32_t button);
static void chrome_pointer_release(struct keiui_chrome *chrome);
static void chrome_pointer_cancel(struct keiui_chrome *chrome);
static int chrome_pointer_on_widget(const struct keiui_chrome *chrome);

/* The events of a pointer of versions 1 to 5, which is all the seat's version gives (the later members are never called). */
static const struct wl_pointer_listener chrome_pointer_listener = {
	chrome_pointer_enter, chrome_pointer_leave, chrome_pointer_motion, chrome_pointer_button,
	chrome_pointer_axis, chrome_pointer_frame, chrome_pointer_axis_source, chrome_pointer_axis_stop,
	chrome_pointer_axis_discrete, NULL, NULL
};

/*
 * Listens to the pointer the bar has just taken from the seat.
 */
void
keiui_chrome_pointer_listen(
	struct keiui_chrome *chrome)
{
	(void)wl_pointer_add_listener(chrome->pointer, &chrome_pointer_listener, chrome);
}

/*
 * Gives the bar's pointer and its cursor shape back; what the pointer held
 * is let go without a click.
 */
void
keiui_chrome_pointer_drop(
	struct keiui_chrome *chrome)
{
	uint32_t version;

	/* A bar without a pointer holds nothing. */
	if (chrome->pointer == NULL)
		return;

	/* A press held and a widget lit end with it. */
	chrome_pointer_cancel(chrome);
	(void)kl_ui_pointer_leave(chrome->ui);
	chrome->over = NULL;
	chrome->dirty = 1;

	/* The cursor shape's device goes before the pointer it names. */
	if (chrome->cursor_device != NULL) {
		wp_cursor_shape_device_v1_destroy(chrome->cursor_device);
		chrome->cursor_device = NULL;
	}

	/* The pointer itself, as its version allows. */
	version = wl_pointer_get_version(chrome->pointer);
	if (version >= WL_POINTER_RELEASE_SINCE_VERSION) {
		wl_pointer_release(chrome->pointer);
	} else {
		wl_pointer_destroy(chrome->pointer);
	}

	/* The bar has none until the seat offers one again. */
	chrome->pointer = NULL;
}

/* The pointer comes over one of the program's surfaces; only the bar's is the bar's. */
static void
chrome_pointer_enter(
	void *data,
	struct wl_pointer *pointer,
	uint32_t serial,
	struct wl_surface *surface,
	wl_fixed_t x,
	wl_fixed_t y)
{
	struct keiui_chrome *chrome;
	int lit;

	UNUSED_PARAMETER(pointer);

	/* Another surface of the program's. */
	chrome = data;
	if (surface == NULL || surface != chrome->surface) {
		chrome->over = NULL;
		return;
	}

	/* The place on the bar and the enter's serial, which the cursor shape needs. */
	chrome->over = surface;
	chrome->enter_serial = serial;
	chrome->pointer_x = wl_fixed_to_double(x);
	chrome->pointer_y = wl_fixed_to_double(y);
	chrome_pointer_cursor(chrome);

	/* The widget under it lights. */
	lit = kl_ui_pointer_motion(chrome->ui, chrome->pointer_x, chrome->pointer_y);
	if (lit)
		chrome->dirty = 1;

	keiui_chrome_draw(chrome);
}

/* The pointer leaves a surface; a press the compositor took over from is let go without a click. */
static void
chrome_pointer_leave(
	void *data,
	struct wl_pointer *pointer,
	uint32_t serial,
	struct wl_surface *surface)
{
	struct keiui_chrome *chrome;
	int lit;

	UNUSED_PARAMETER(pointer);
	UNUSED_PARAMETER(serial);

	/* Only leaving the bar matters. */
	chrome = data;
	if (surface == NULL || surface != chrome->over)
		return;

	/* Nothing is over it or held any more. */
	chrome->over = NULL;
	chrome_pointer_cancel(chrome);

	/* The lit widget goes dark. */
	lit = kl_ui_pointer_leave(chrome->ui);
	if (lit)
		chrome->dirty = 1;

	keiui_chrome_draw(chrome);
}

/* The pointer moves over the bar, and a press held on the bare bar moves the window once far enough. */
static void
chrome_pointer_motion(
	void *data,
	struct wl_pointer *pointer,
	uint32_t time,
	wl_fixed_t x,
	wl_fixed_t y)
{
	struct keiui_chrome *chrome;
	struct kl_window *window;
	double across;
	double down;
	int lit;

	UNUSED_PARAMETER(pointer);
	UNUSED_PARAMETER(time);

	/* Only over the bar. */
	chrome = data;
	if (chrome->over == NULL)
		return;

	/* The new place, and the widget lit there. */
	chrome->pointer_x = wl_fixed_to_double(x);
	chrome->pointer_y = wl_fixed_to_double(y);
	lit = kl_ui_pointer_motion(chrome->ui, chrome->pointer_x, chrome->pointer_y);
	if (lit)
		chrome->dirty = 1;

	/* The compositor moves the window, and keeps the button's release for itself. */
	if (chrome->bare_held) {
		across = chrome->pointer_x - chrome->press_x;
		down = chrome->pointer_y - chrome->press_y;
		if (across * across + down * down > CHROME_MOVE_DISTANCE_SQUARED) {
			window = chrome->window;
			chrome->bare_held = 0;
			chrome->press_us = 0U;
			xdg_toplevel_move(window->toplevel, window->seat, chrome->press_serial);
			(void)wl_display_flush(window->display);
		}
	}

	keiui_chrome_draw(chrome);
}

/* A button is pressed or let go over the bar. */
static void
chrome_pointer_button(
	void *data,
	struct wl_pointer *pointer,
	uint32_t serial,
	uint32_t time,
	uint32_t button,
	uint32_t state)
{
	struct keiui_chrome *chrome;

	UNUSED_PARAMETER(pointer);
	UNUSED_PARAMETER(time);

	/* Elsewhere only a press counts: it leaves a box being edited. */
	chrome = data;
	if (chrome->over == NULL) {
		if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
			keiui_chrome_edit_end(chrome, KL_TEXT_LEFT);
			keiui_chrome_draw(chrome);
		}
		return;
	}

	/* A press, or the release of the left one. */
	if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
		chrome_pointer_press(chrome, serial, button);
	} else if (button == KL_BUTTON_LEFT) {
		chrome_pointer_release(chrome);
	}

	keiui_chrome_draw(chrome);
}

/* The wheel over the bar does nothing. */
static void
chrome_pointer_axis(
	void *data,
	struct wl_pointer *pointer,
	uint32_t time,
	uint32_t axis,
	wl_fixed_t value)
{
	UNUSED_PARAMETER(data);
	UNUSED_PARAMETER(pointer);
	UNUSED_PARAMETER(time);
	UNUSED_PARAMETER(axis);
	UNUSED_PARAMETER(value);
}

/* The end of a pointer's events needs nothing: each one is taken as it comes. */
static void
chrome_pointer_frame(
	void *data,
	struct wl_pointer *pointer)
{
	UNUSED_PARAMETER(data);
	UNUSED_PARAMETER(pointer);
}

/* The wheel's source does not matter to the bar. */
static void
chrome_pointer_axis_source(
	void *data,
	struct wl_pointer *pointer,
	uint32_t source)
{
	UNUSED_PARAMETER(data);
	UNUSED_PARAMETER(pointer);
	UNUSED_PARAMETER(source);
}

/* So does the wheel's end. */
static void
chrome_pointer_axis_stop(
	void *data,
	struct wl_pointer *pointer,
	uint32_t time,
	uint32_t axis)
{
	UNUSED_PARAMETER(data);
	UNUSED_PARAMETER(pointer);
	UNUSED_PARAMETER(time);
	UNUSED_PARAMETER(axis);
}

/* And its notches. */
static void
chrome_pointer_axis_discrete(
	void *data,
	struct wl_pointer *pointer,
	uint32_t axis,
	int32_t discrete)
{
	UNUSED_PARAMETER(data);
	UNUSED_PARAMETER(pointer);
	UNUSED_PARAMETER(axis);
	UNUSED_PARAMETER(discrete);
}

/*
 * Gives the pointer the arrow while it is over the bar, where the compositor
 * has cursor shapes; without them the cursor stays as the compositor keeps it.
 * The bar's own device leaves the window's cursor as the program chose it.
 */
static void
chrome_pointer_cursor(
	struct keiui_chrome *chrome)
{
	struct kl_window *window;

	/* A compositor with named shapes, and the bar's pointer. */
	window = chrome->window;
	if (window->cursor_manager == NULL || chrome->pointer == NULL)
		return;

	/* The device of the bar's pointer, made at the first enter. */
	if (chrome->cursor_device == NULL) {
		chrome->cursor_device = wp_cursor_shape_manager_v1_get_pointer(window->cursor_manager, chrome->pointer);
		if (chrome->cursor_device == NULL)
			return;
	}

	/* The arrow, at this enter's serial. */
	wp_cursor_shape_device_v1_set_shape(chrome->cursor_device, chrome->enter_serial, WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT);
	(void)wl_display_flush(window->display);
}

/*
 * A press: the widget's under the pointer, else the bare bar's.  Its serial
 * is the window's last input, for the selections and the text input.
 */
static void
chrome_pointer_press(
	struct keiui_chrome *chrome,
	uint32_t serial,
	uint32_t button)
{
	int on_widget;
	int on_field;

	/* The window's last input. */
	chrome->window->serial = serial;

	/* A press off the box being edited leaves it; on it, its selection starts from where the button went down. */
	on_field = keiui_chrome_edit_at(chrome, chrome->pointer_x, chrome->pointer_y);
	if (!on_field) {
		keiui_chrome_edit_end(chrome, KL_TEXT_LEFT);
	} else if (button == KL_BUTTON_LEFT) {
		chrome->field->press_x = chrome->pointer_x;
		chrome->field->pressed = 1;
	}

	/* A press on the bare bar. */
	on_widget = chrome_pointer_on_widget(chrome);
	if (!on_widget) {
		chrome_pointer_bare_press(chrome, serial, button);
		return;
	}

	/* A widget takes the left button only; a press on it ends the wait for a second bare press. */
	if (button != KL_BUTTON_LEFT)
		return;

	/* The widget holds the press until the button is let go; a control's click reports this serial. */
	chrome->press_us = 0U;
	chrome->click_serial = serial;
	chrome->widget_held = 1;
	(void)kl_ui_pointer_button(chrome->ui, 1, kl_clock_us());
	chrome->dirty = 1;
}

/*
 * A press on the bare bar: the right button asks for the window menu, and
 * the left one holds for a move, or maximizes (or gives the size back) when
 * it is the second within a moment.  A framed window's own title bar does
 * all that, so the bar does nothing then.
 */
static void
chrome_pointer_bare_press(
	struct keiui_chrome *chrome,
	uint32_t serial,
	uint32_t button)
{
	struct kl_window *window;
	uint64_t now;
	int maximize;

	/* The compositor's frame has the title bar. */
	if (chrome->server)
		return;

	/* The window menu, at the place on the bar (the geometry starts at the bar's top left). */
	window = chrome->window;
	if (button == KL_BUTTON_RIGHT) {
		xdg_toplevel_show_window_menu(window->toplevel, window->seat, serial, (int32_t)chrome->pointer_x, (int32_t)chrome->pointer_y);
		(void)wl_display_flush(window->display);
		return;
	}

	/* Only the left button moves and maximizes. */
	if (button != KL_BUTTON_LEFT)
		return;

	/* A second press soon after the last one toggles the maximized state, and starts no move. */
	now = kl_clock_us();
	if (chrome->press_us != 0U && now - chrome->press_us <= CHROME_DOUBLE_US) {
		/* The other state of the one the window is in. */
		maximize = 1;
		if (window->maximized)
			maximize = 0;

		/* The press is used up. */
		chrome->press_us = 0U;
		kl_window_set_maximized(window, maximize);
		(void)wl_display_flush(window->display);
		return;
	}

	/* A first press: a move may follow it, or a second press. */
	chrome->press_serial = serial;
	chrome->press_x = chrome->pointer_x;
	chrome->press_y = chrome->pointer_y;
	chrome->press_us = now;
	chrome->bare_held = 1;
}

/* The left button is let go: a widget held is clicked when the pointer is still over it. */
static void
chrome_pointer_release(
	struct keiui_chrome *chrome)
{
	/* A move no longer waits. */
	chrome->bare_held = 0;

	/* Only a press a widget took. */
	if (!chrome->widget_held)
		return;

	/* The click is seen by the next frame drawn. */
	chrome->widget_held = 0;
	(void)kl_ui_pointer_button(chrome->ui, 0, kl_clock_us());
	chrome->dirty = 1;
}

/* Lets go of what the button holds, without a click. */
static void
chrome_pointer_cancel(
	struct keiui_chrome *chrome)
{
	int held;

	/* The bare bar's move is not waited for. */
	chrome->bare_held = 0;

	/* A widget held is let go unclicked. */
	if (!chrome->widget_held)
		return;

	/* The widget's lighting as a press is drawn again. */
	chrome->widget_held = 0;
	held = kl_ui_pointer_cancel(chrome->ui);
	if (held)
		chrome->dirty = 1;
}

/* Reports whether the pointer is over a widget of the frame last drawn. */
static int
chrome_pointer_on_widget(
	const struct keiui_chrome *chrome)
{
	const struct kl_rect *place;
	unsigned index;

	/* Each widget's rectangle. */
	for (index = 0U; index < chrome->place_count; index++) {
		place = &chrome->places[index];
		if (chrome->pointer_x >= place->x &&
		    chrome->pointer_x < place->x + place->width &&
		    chrome->pointer_y >= place->y &&
		    chrome->pointer_y < place->y + place->height)
			return 1;
	}

	/* The bare bar. */
	return 0;
}
