/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pointer over the title bar of a window on a plain Wayland compositor of
 * Linux and over the strips round it (chrome.h).  The bar has a pointer of
 * its own from the seat and hears only what is over those surfaces; the
 * window's pointer drops everything else, so the page never hears of them.  A
 * press on a widget of the frame last drawn is the widget's (a click is let
 * go over it); a press on the bare bar moves the window once the pointer has
 * gone a few units, maximizes it when it is the second within a moment, and
 * with the right button asks for the compositor's window menu; a press on a
 * strip resizes the window (chrome-edge.c).  A compositor that frames the
 * window has its own title bar, so the bare bar does none of that then.
 * Coordinates are the bar's logical units, which are the window geometry's
 * from its top left.  A press anywhere but on the box being edited ends its
 * editing, a press on another surface of the program's (the page) included; a
 * press on a strip leaves it.  A finger on the bar presses through here too
 * (chrome-touch.c).  The pointer's events over the popups of a menu, and a
 * press that closes it, are the menu's first (menu-input.c); the wheel is only
 * the menu's.
 */

#include "apps/libkeiland/linux/chrome-private.h"
#include "apps/libkeiland/linux/menu-popup.h"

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
static void chrome_pointer_cursor(struct keiui_chrome *chrome, uint32_t shape);
static uint32_t chrome_pointer_shape(unsigned edges);
static void chrome_pointer_edge_press(struct keiui_chrome *chrome, uint32_t serial, uint32_t button);
static void chrome_pointer_bare_press(struct keiui_chrome *chrome, double x, double y, uint32_t serial, uint32_t button);
static int chrome_pointer_on_widget(const struct keiui_chrome *chrome, double x, double y);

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
	keiui_chrome_cancel(chrome);
	(void)kl_ui_pointer_leave(chrome->ui);
	chrome->over = NULL;
	chrome->dirty = 1;
	if (chrome->menus != NULL)
		chrome->menus->over = -1;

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

/*
 * A press at a point of the bar, from the pointer or a finger: the widget's
 * there, else the bare bar's.  Its serial is the window's last input, for the
 * selections and the text input.
 */
void
keiui_chrome_press(
	struct keiui_chrome *chrome,
	double x,
	double y,
	uint32_t serial,
	uint32_t button)
{
	int on_widget;
	int on_field;

	/* The window's last input. */
	chrome->window->serial = serial;

	/* A press off the box being edited leaves it; on it, its selection starts from where the press went down. */
	on_field = keiui_chrome_edit_at(chrome, x, y);
	if (!on_field) {
		keiui_chrome_edit_end(chrome, KL_TEXT_LEFT);
	} else if (button == KL_BUTTON_LEFT) {
		chrome->field->press_x = x;
		chrome->field->pressed = 1;
	}

	/* A press on the bare bar. */
	on_widget = chrome_pointer_on_widget(chrome, x, y);
	if (!on_widget) {
		chrome_pointer_bare_press(chrome, x, y, serial, button);
		return;
	}

	/* A widget takes the left button only; a press on it ends the wait for a second bare press. */
	if (button != KL_BUTTON_LEFT)
		return;

	/* The widget holds the press until it is let go; a control's click reports this serial. */
	chrome->press_us = 0U;
	chrome->click_serial = serial;
	chrome->widget_held = 1;
	(void)kl_ui_pointer_button(chrome->ui, 1, kl_clock_us());
	chrome->dirty = 1;
}

/*
 * Moves the window once a press held on the bare bar has gone far enough (the
 * compositor keeps the button's release then).
 */
void
keiui_chrome_drag(
	struct keiui_chrome *chrome,
	double x,
	double y,
	double distance_squared)
{
	struct kl_window *window;
	double across;
	double down;

	/* Only a press on the bare bar moves the window. */
	if (!chrome->bare_held)
		return;

	/* Far enough from where it went down. */
	across = x - chrome->press_x;
	down = y - chrome->press_y;
	if (across * across + down * down <= distance_squared)
		return;

	window = chrome->window;
	chrome->bare_held = 0;
	chrome->press_us = 0U;
	xdg_toplevel_move(window->toplevel, window->seat, chrome->press_serial);
	(void)wl_display_flush(window->display);
}

/*
 * Lets go of what holds the bar: a widget held is clicked when the pointer,
 * which the widgets know, is still over it.
 */
void
keiui_chrome_release(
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

/*
 * Lets go of what holds the bar, without a click.
 */
void
keiui_chrome_cancel(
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

/*
 * The pointer comes over one of the program's surfaces: the bar's or a
 * strip's are the layer's.  Over the page the window's own pointer sets the
 * cursor only when the program chose a shape, so a resize shape left from a
 * strip is given back here for an arrow.
 */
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
	unsigned edges;
	int strip;
	int lit;
	int menu;

	UNUSED_PARAMETER(pointer);

	/* A popup of the menu has the arrow, and the bar is not under the pointer. */
	chrome = data;
	if (chrome->menus != NULL && surface != NULL) {
		menu = keiui_menus_enter(chrome->menus, surface, wl_fixed_to_double(x), wl_fixed_to_double(y));

		/* The program was told the menu closed, and may have taken the window. */
		if (menu == 2)
			return;

		if (menu) {
			chrome->over = NULL;
			chrome->enter_serial = serial;
			chrome_pointer_cursor(chrome, WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT);
			return;
		}
	}

	/* Another surface of the program's. */
	strip = keiui_chrome_edge_owns(chrome, surface);
	if (surface == NULL || (surface != chrome->surface && !strip)) {
		chrome->over = NULL;
		if (surface == chrome->window->surface &&
		    chrome->shape != WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT &&
		    chrome->window->cursor_shape == KL_CURSOR_ARROW) {
			chrome->enter_serial = serial;
			chrome_pointer_cursor(chrome, WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT);
		}
		return;
	}

	/* The place on it and the enter's serial, which the cursor shape needs. */
	chrome->over = surface;
	chrome->enter_serial = serial;
	chrome->pointer_x = wl_fixed_to_double(x);
	chrome->pointer_y = wl_fixed_to_double(y);

	/* A strip shows the resize it does. */
	if (strip) {
		edges = keiui_chrome_edge_at(chrome, surface, chrome->pointer_x, chrome->pointer_y);
		chrome_pointer_cursor(chrome, chrome_pointer_shape(edges));
		return;
	}

	/* The bar has the arrow, and the widget under it lights. */
	chrome_pointer_cursor(chrome, WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT);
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
	int menu;

	UNUSED_PARAMETER(pointer);
	UNUSED_PARAMETER(serial);

	/* A popup of the menu left. */
	chrome = data;
	if (chrome->menus != NULL && surface != NULL) {
		menu = keiui_menus_leave(chrome->menus, surface);
		if (menu)
			return;
	}

	/* Only leaving the bar matters. */
	if (surface == NULL || surface != chrome->over)
		return;

	/* Nothing is over it or held any more. */
	chrome->over = NULL;
	keiui_chrome_cancel(chrome);

	/* The lit widget goes dark. */
	lit = kl_ui_pointer_leave(chrome->ui);
	if (lit)
		chrome->dirty = 1;

	keiui_chrome_draw(chrome);
}

/* The pointer moves over the bar or a strip, and a press held on the bare bar moves the window once far enough. */
static void
chrome_pointer_motion(
	void *data,
	struct wl_pointer *pointer,
	uint32_t time,
	wl_fixed_t x,
	wl_fixed_t y)
{
	struct keiui_chrome *chrome;
	unsigned edges;
	uint32_t shape;
	int lit;
	int menu;

	UNUSED_PARAMETER(pointer);
	UNUSED_PARAMETER(time);

	/* Over a popup of the menu. */
	chrome = data;
	if (chrome->menus != NULL) {
		menu = keiui_menus_motion(chrome->menus, wl_fixed_to_double(x), wl_fixed_to_double(y));
		if (menu)
			return;
	}

	/* Only over the layer's surfaces. */
	if (chrome->over == NULL)
		return;

	/* The new place. */
	chrome->pointer_x = wl_fixed_to_double(x);
	chrome->pointer_y = wl_fixed_to_double(y);

	/* A strip's shape follows the corners. */
	if (chrome->over != chrome->surface) {
		edges = keiui_chrome_edge_at(chrome, chrome->over, chrome->pointer_x, chrome->pointer_y);
		shape = chrome_pointer_shape(edges);
		if (shape != chrome->shape)
			chrome_pointer_cursor(chrome, shape);
		return;
	}

	/* The widget lit there. */
	lit = kl_ui_pointer_motion(chrome->ui, chrome->pointer_x, chrome->pointer_y);
	if (lit)
		chrome->dirty = 1;

	/* The compositor moves the window. */
	keiui_chrome_drag(chrome, chrome->pointer_x, chrome->pointer_y, CHROME_MOVE_DISTANCE_SQUARED);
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
	int pressed;
	int on_page;
	int menu;

	UNUSED_PARAMETER(pointer);
	UNUSED_PARAMETER(time);

	/* An open menu has its buttons and the press that closes it. */
	chrome = data;
	if (chrome->menus != NULL) {
		pressed = 0;
		if (state == WL_POINTER_BUTTON_STATE_PRESSED)
			pressed = 1;
		on_page = 0;
		if (chrome->over == NULL)
			on_page = 1;
		menu = keiui_menus_button(chrome->menus, serial, button, pressed, on_page);
		if (menu)
			return;
	}

	/* Elsewhere only a press counts: it leaves a box being edited. */
	if (chrome->over == NULL) {
		if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
			keiui_chrome_edit_end(chrome, KL_TEXT_LEFT);
			keiui_chrome_draw(chrome);
		}
		return;
	}

	/* A strip resizes the window, which keeps the box being edited as it is. */
	if (chrome->over != chrome->surface) {
		if (state == WL_POINTER_BUTTON_STATE_PRESSED)
			chrome_pointer_edge_press(chrome, serial, button);
		return;
	}

	/* A press, or the release of the left one. */
	if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
		keiui_chrome_press(chrome, chrome->pointer_x, chrome->pointer_y, serial, button);
	} else if (button == KL_BUTTON_LEFT) {
		keiui_chrome_release(chrome);
	}

	keiui_chrome_draw(chrome);
}

/* The wheel scrolls a popup of the menu; over the bar it does nothing. */
static void
chrome_pointer_axis(
	void *data,
	struct wl_pointer *pointer,
	uint32_t time,
	uint32_t axis,
	wl_fixed_t value)
{
	struct keiui_chrome *chrome;

	UNUSED_PARAMETER(pointer);
	UNUSED_PARAMETER(time);

	/* Only the menu scrolls. */
	chrome = data;
	if (chrome->menus != NULL)
		keiui_menus_axis(chrome->menus, axis, wl_fixed_to_double(value));
}

/* The end of a group of the pointer's events, whose scrolling source goes with it. */
static void
chrome_pointer_frame(
	void *data,
	struct wl_pointer *pointer)
{
	struct keiui_chrome *chrome;

	UNUSED_PARAMETER(pointer);

	/* Only the menu scrolls. */
	chrome = data;
	if (chrome->menus != NULL)
		keiui_menus_frame(chrome->menus);
}

/* What the group's scrolling comes from, which the menu scales by. */
static void
chrome_pointer_axis_source(
	void *data,
	struct wl_pointer *pointer,
	uint32_t source)
{
	struct keiui_chrome *chrome;

	UNUSED_PARAMETER(pointer);

	/* Only the menu scrolls. */
	chrome = data;
	if (chrome->menus != NULL)
		keiui_menus_axis_source(chrome->menus, source);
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
 * Gives the pointer a shape while it is over the bar or a strip, where the
 * compositor has cursor shapes; without them the cursor stays as the
 * compositor keeps it.  The bar's own device leaves the window's cursor as
 * the program chose it.
 */
static void
chrome_pointer_cursor(
	struct keiui_chrome *chrome,
	uint32_t shape)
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

	/* The shape, at this enter's serial. */
	wp_cursor_shape_device_v1_set_shape(chrome->cursor_device, chrome->enter_serial, shape);
	chrome->shape = shape;
	(void)wl_display_flush(window->display);
}

/* Reports the cursor shape for the edges a strip resizes. */
static uint32_t
chrome_pointer_shape(
	unsigned edges)
{
	/* The corners are diagonals; a single edge is its side. */
	switch (edges) {
	case KEIUI_EDGE_TOP | KEIUI_EDGE_LEFT:
		return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NW_RESIZE;
	case KEIUI_EDGE_TOP | KEIUI_EDGE_RIGHT:
		return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NE_RESIZE;
	case KEIUI_EDGE_BOTTOM | KEIUI_EDGE_LEFT:
		return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_SW_RESIZE;
	case KEIUI_EDGE_BOTTOM | KEIUI_EDGE_RIGHT:
		return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_SE_RESIZE;
	case KEIUI_EDGE_TOP:
		return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_N_RESIZE;
	case KEIUI_EDGE_BOTTOM:
		return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_S_RESIZE;
	case KEIUI_EDGE_LEFT:
		return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_W_RESIZE;
	case KEIUI_EDGE_RIGHT:
		return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_E_RESIZE;
	default:
		break;
	}

	/* No edge: the arrow. */
	return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT;
}

/*
 * A press on a strip: the left button asks the compositor to resize the
 * window by the strip's edges, which keeps the button's release.
 */
static void
chrome_pointer_edge_press(
	struct keiui_chrome *chrome,
	uint32_t serial,
	uint32_t button)
{
	struct kl_window *window;
	unsigned edges;

	/* Only the left button resizes. */
	if (button != KL_BUTTON_LEFT)
		return;

	/* The edges under the pointer. */
	edges = keiui_chrome_edge_at(chrome, chrome->over, chrome->pointer_x, chrome->pointer_y);
	if (edges == KEIUI_EDGE_NONE)
		return;

	window = chrome->window;
	window->serial = serial;
	xdg_toplevel_resize(window->toplevel, window->seat, serial, edges);
	(void)wl_display_flush(window->display);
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
	double x,
	double y,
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
		xdg_toplevel_show_window_menu(window->toplevel, window->seat, serial, (int32_t)x, (int32_t)y);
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
	chrome->press_x = x;
	chrome->press_y = y;
	chrome->press_us = now;
	chrome->bare_held = 1;
}

/* Reports whether a point of the bar is on a widget of the frame last drawn. */
static int
chrome_pointer_on_widget(
	const struct keiui_chrome *chrome,
	double x,
	double y)
{
	const struct kl_rect *place;
	unsigned index;

	/* Each widget's rectangle. */
	for (index = 0U; index < chrome->place_count; index++) {
		place = &chrome->places[index];
		if (x >= place->x &&
		    x < place->x + place->width &&
		    y >= place->y &&
		    y < place->y + place->height)
			return 1;
	}

	/* The bare bar. */
	return 0;
}
