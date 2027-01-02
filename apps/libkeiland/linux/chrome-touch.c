/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A finger on the title bar of a window on a plain Wayland compositor of
 * Linux (chrome.h).  The bar has a touch screen of its own from the seat and
 * follows one finger at a time, the first to touch the bar's surface; the
 * window's touch leaves the bar's fingers alone.  The finger presses as the
 * pointer's left button does (chrome-pointer.c): a tap on a widget clicks
 * it, a tap on the box edits it, a second tap on the bare bar maximizes the
 * window or gives its size back, and a drag from the bare bar moves the
 * window.  A finger on the page ends the editing of a box, as a press there
 * does.  A finger on a strip round the window does nothing.
 */

#include "apps/libkeiland/linux/chrome-private.h"

#include <stddef.h>

/* Marks a parameter a function here has no use for. */
#define UNUSED_PARAMETER(name)	((void)(name))

/* How far (logical units, squared) a finger goes from where it touched the bare bar before the window is moved. */
#define CHROME_TOUCH_DISTANCE_SQUARED	100.0

static void chrome_touch_down(void *data, struct wl_touch *touch, uint32_t serial, uint32_t time, struct wl_surface *surface, int32_t id, wl_fixed_t x, wl_fixed_t y);
static void chrome_touch_up(void *data, struct wl_touch *touch, uint32_t serial, uint32_t time, int32_t id);
static void chrome_touch_motion(void *data, struct wl_touch *touch, uint32_t time, int32_t id, wl_fixed_t x, wl_fixed_t y);
static void chrome_touch_frame(void *data, struct wl_touch *touch);
static void chrome_touch_cancel(void *data, struct wl_touch *touch);
static void chrome_touch_forget(struct keiui_chrome *chrome);

/* The events of a touch screen up to version 5, which is all the seat's version gives (the later members are never called). */
static const struct wl_touch_listener chrome_touch_listener = {
	chrome_touch_down, chrome_touch_up, chrome_touch_motion, chrome_touch_frame, chrome_touch_cancel, NULL, NULL
};

/*
 * Listens to the touch screen the bar has just taken from the seat.
 */
void
keiui_chrome_touch_listen(
	struct keiui_chrome *chrome)
{
	(void)wl_touch_add_listener(chrome->touch, &chrome_touch_listener, chrome);
}

/*
 * Gives the bar's touch screen back; a finger it holds is let go without a
 * click.
 */
void
keiui_chrome_touch_drop(
	struct keiui_chrome *chrome)
{
	uint32_t version;

	/* A bar without a touch screen holds nothing. */
	if (chrome->touch == NULL)
		return;

	/* A finger held ends with it. */
	if (chrome->finger_down) {
		keiui_chrome_cancel(chrome);
		chrome_touch_forget(chrome);
	}

	/* The touch screen itself, as its version allows. */
	version = wl_touch_get_version(chrome->touch);
	if (version >= WL_TOUCH_RELEASE_SINCE_VERSION) {
		wl_touch_release(chrome->touch);
	} else {
		wl_touch_destroy(chrome->touch);
	}

	/* The bar has none until the seat offers one again. */
	chrome->touch = NULL;
}

/* A finger touches one of the program's surfaces; the first on the bar is followed. */
static void
chrome_touch_down(
	void *data,
	struct wl_touch *touch,
	uint32_t serial,
	uint32_t time,
	struct wl_surface *surface,
	int32_t id,
	wl_fixed_t x,
	wl_fixed_t y)
{
	struct keiui_chrome *chrome;
	int strip;

	UNUSED_PARAMETER(touch);
	UNUSED_PARAMETER(time);

	/* A finger away from the bar and its strips leaves a box being edited. */
	chrome = data;
	strip = keiui_chrome_edge_owns(chrome, surface);
	if (surface == NULL || surface != chrome->surface) {
		if (!strip) {
			keiui_chrome_edit_end(chrome, KL_TEXT_LEFT);
			keiui_chrome_draw(chrome);
		}
		return;
	}

	/* One finger at a time. */
	if (chrome->finger_down)
		return;

	/* The finger, at its place, which the widgets learn before the press. */
	chrome->finger_down = 1;
	chrome->finger = id;
	chrome->finger_x = wl_fixed_to_double(x);
	chrome->finger_y = wl_fixed_to_double(y);
	(void)kl_ui_pointer_motion(chrome->ui, chrome->finger_x, chrome->finger_y);
	keiui_chrome_press(chrome, chrome->finger_x, chrome->finger_y, serial, KL_BUTTON_LEFT);
	chrome->dirty = 1;

	keiui_chrome_draw(chrome);
}

/* A finger lifts: a widget it is still on is clicked, and nothing stays lit. */
static void
chrome_touch_up(
	void *data,
	struct wl_touch *touch,
	uint32_t serial,
	uint32_t time,
	int32_t id)
{
	struct keiui_chrome *chrome;

	UNUSED_PARAMETER(touch);
	UNUSED_PARAMETER(serial);
	UNUSED_PARAMETER(time);

	/* Only the finger followed. */
	chrome = data;
	if (!chrome->finger_down || id != chrome->finger)
		return;

	/* The widgets know where it was last. */
	keiui_chrome_release(chrome);
	chrome_touch_forget(chrome);
	keiui_chrome_draw(chrome);
}

/* A finger moves: a selection follows it, and a drag from the bare bar moves the window. */
static void
chrome_touch_motion(
	void *data,
	struct wl_touch *touch,
	uint32_t time,
	int32_t id,
	wl_fixed_t x,
	wl_fixed_t y)
{
	struct keiui_chrome *chrome;
	int lit;
	int waiting;

	UNUSED_PARAMETER(touch);
	UNUSED_PARAMETER(time);

	/* Only the finger followed. */
	chrome = data;
	if (!chrome->finger_down || id != chrome->finger)
		return;

	/* The new place, and the widget lit there. */
	chrome->finger_x = wl_fixed_to_double(x);
	chrome->finger_y = wl_fixed_to_double(y);
	lit = kl_ui_pointer_motion(chrome->ui, chrome->finger_x, chrome->finger_y);
	if (lit)
		chrome->dirty = 1;

	waiting = chrome->bare_held;
	keiui_chrome_drag(chrome, chrome->finger_x, chrome->finger_y, CHROME_TOUCH_DISTANCE_SQUARED);

	/* Once the window moves the finger is the compositor's, and its lift may never be told. */
	if (waiting && !chrome->bare_held)
		chrome_touch_forget(chrome);
	keiui_chrome_draw(chrome);
}

/* The end of a frame of touch events: each event was taken as it came. */
static void
chrome_touch_frame(
	void *data,
	struct wl_touch *touch)
{
	UNUSED_PARAMETER(data);
	UNUSED_PARAMETER(touch);
}

/* The compositor took the fingers (a move it carries out, a gesture). */
static void
chrome_touch_cancel(
	void *data,
	struct wl_touch *touch)
{
	struct keiui_chrome *chrome;

	UNUSED_PARAMETER(touch);

	/* Nothing held goes with it. */
	chrome = data;
	if (!chrome->finger_down)
		return;

	keiui_chrome_cancel(chrome);
	chrome_touch_forget(chrome);
	keiui_chrome_draw(chrome);
}

/* Forgets the finger: the widgets' pointer goes back to the mouse, or away when the mouse is not over the bar. */
static void
chrome_touch_forget(
	struct keiui_chrome *chrome)
{
	int lit;

	chrome->finger_down = 0;

	/* The mouse's place is the widgets' again, else nothing is over them. */
	if (chrome->over != NULL && chrome->over == chrome->surface) {
		lit = kl_ui_pointer_motion(chrome->ui, chrome->pointer_x, chrome->pointer_y);
	} else {
		lit = kl_ui_pointer_leave(chrome->ui);
	}
	if (lit)
		chrome->dirty = 1;
}
