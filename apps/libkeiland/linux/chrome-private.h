/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The title bar the layer for a plain Wayland compositor draws above a
 * window (chrome.h): what one bar holds, and what the layer's files of it
 * share.
 */

#ifndef KEIUI_CHROME_PRIVATE_H
#define KEIUI_CHROME_PRIVATE_H

#include "userland/desktop/libkeiland/ui/window.h"

#include "apps/libkeiland/linux/titlebar-place.h"

/* The bar's height over the window, in logical units (a whole number of pixels at 1.25, 1.5, 1.75 and 2 times). */
#define KEIUI_CHROME_HEIGHT	KEIUI_TITLEBAR_HEIGHT

/* The buffers the bar is drawn into, and the most bytes of a title kept. */
#define KEIUI_CHROME_BUFFERS	3
#define KEIUI_CHROME_TITLE	256

/* The most widgets of the bar a press is told apart from its bare ground by. */
#define KEIUI_CHROME_PLACES	32

/* The most controls of one bar, the most bytes of a label or placeholder kept, and of a box's text. */
#define KEIUI_CHROME_CONTROLS	16
#define KEIUI_CHROME_LABEL	128
#define KEIUI_CHROME_TEXT_MOST	8191U

/*
 * One control of a window's title bar, as the program declared it through
 * kl_titlebar_*: its id, role and priority, what it says and whether it
 * works and is checked, a box's value, text (a copy of its own, NULL for
 * none) and placeholder, and its place and whether the bar last drawn had
 * room for it.  It lives from its add_control to its removal.
 */
struct chrome_control {
	uint32_t id;
	unsigned role;
	unsigned priority;
	char label[KEIUI_CHROME_LABEL];
	int enabled;
	int checked;
	unsigned value;
	char *text;
	char placeholder[KEIUI_CHROME_LABEL];
	struct kl_rect place;
	int shown;
};

/*
 * The title bar of one window, from keiui_chrome_open to keiui_chrome_close:
 * its surface above the window's, what is drawn on it, and what it was last
 * told about the window.  Only the window's thread touches it.
 */
struct keiui_chrome {
	struct kl_window *window;

	/* The bar's surface over the window's: the sub-compositor (its own when the window bound none), the surface, the viewport that shows it at its logical size, and the buffers it is drawn into (made at the first draw). */
	struct wl_subcompositor *subcompositor;
	int own_subcompositor;
	struct wl_surface *surface;
	struct wl_subsurface *subsurface;
	struct wp_viewport *viewport;
	struct keiui_shm_buffer buffers[KEIUI_CHROME_BUFFERS];

	/* What it is drawn with, and the title it shows. */
	struct kl_ui *ui;
	struct kl_text text;
	char title[KEIUI_CHROME_TITLE];

	/* The window: framed by the compositor (no bar then), focused, and tiled to an edge. */
	int server;
	int active;
	int tiled;

	/* The bar's own pointer and its cursor shape, the surface of the bar's the pointer is over (NULL: none), where on it, and the serial of that enter. */
	struct wl_pointer *pointer;
	struct wp_cursor_shape_device_v1 *cursor_device;
	struct wl_surface *over;
	double pointer_x;
	double pointer_y;
	uint32_t enter_serial;

	/*
	 * The left button, held on a widget or on the bare bar (a move begins
	 * once the pointer has gone far enough), and the last press on the bare
	 * bar (its serial, place and time, 0 for none), for a move and for a
	 * second press that maximizes.
	 */
	int widget_held;
	int bare_held;
	uint32_t press_serial;
	double press_x;
	double press_y;
	uint64_t press_us;

	/* The widgets of the frame last drawn, on which a press is not the bare bar's. */
	struct kl_rect places[KEIUI_CHROME_PLACES];
	unsigned place_count;

	/* Whether the bar is to be drawn again, and the frame callback a redraw of the same size waits for. */
	int dirty;
	struct wl_callback *frame;

	/* The bar last shown: its width (0: none shown), its height over the window and the scale of its pixels (120ths). */
	uint32_t shown_width;
	uint32_t shown_top;
	unsigned shown_scale;

	/*
	 * The height over the window the last size taken was counted with,
	 * whether a bar was ever up (a window that never had one sends no
	 * geometry and keeps its sizes as before), and the geometry last sent.
	 */
	uint32_t content_top;
	int framed;
	uint32_t geometry_width;
	uint32_t geometry_height;
	uint32_t geometry_top;

	/* The size the window floated at last (0: none yet), for a configure that leaves it to the window. */
	uint32_t float_width;
	uint32_t float_height;

	/*
	 * The window's title bar as the program declares it (NULL: none): the
	 * mode it shows (KL_TITLEBAR_MENU or _CONTROLS), the controls in the
	 * order they were added, whether a transaction is open (the bar is not
	 * drawn until it ends), and the serial of the press on a control that
	 * a click reports.  titlebar.c changes them.
	 */
	struct kl_titlebar *titlebar;
	unsigned controls_mode;
	struct chrome_control controls[KEIUI_CHROME_CONTROLS];
	unsigned control_count;
	int updating;
	uint32_t click_serial;

	/* The next record of the process's bars (chrome.c's list). */
	struct keiui_chrome *next;
};

/* The height the bar takes over the window now; 0 when it has none (chrome.c). */
uint32_t keiui_chrome_top(const struct kl_window *window);

/* Finds the bar of the window a toplevel is, when the toplevel is a window of this library's with one; NULL otherwise (chrome.c). */
struct keiui_chrome *keiui_chrome_find(struct xdg_toplevel *toplevel);

/* Takes every control away and shows the menu mode again (chrome.c). */
void keiui_chrome_controls_clear(struct keiui_chrome *chrome);

/* Tells a title bar that its window's bar is gone (titlebar.c). */
void keiui_titlebar_forget(struct kl_titlebar *titlebar);

/* Tells the program that a control was clicked, with the serial of the press (titlebar.c). */
void keiui_titlebar_activate(struct kl_titlebar *titlebar, uint32_t id, struct wl_seat *seat, uint32_t serial);

/* Draws the bar, or takes it down, when what it shows changed (chrome.c). */
void keiui_chrome_draw(struct keiui_chrome *chrome);

/* Listens to the bar's pointer, once it has one (chrome-pointer.c). */
void keiui_chrome_pointer_listen(struct keiui_chrome *chrome);

/* Gives the bar's pointer and its cursor shape back, and forgets what it held (chrome-pointer.c). */
void keiui_chrome_pointer_drop(struct keiui_chrome *chrome);

#endif
