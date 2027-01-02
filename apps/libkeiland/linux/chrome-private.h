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

#include "apps/libkeiland/linux/edit-text.h"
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

/* The most keys taken for the field whose release is taken too. */
#define KEIUI_CHROME_TAKEN	8

/* The width of the strips round a floating window that take a resize, and how far from a corner a press resizes both edges, in logical units. */
#define KEIUI_CHROME_MARGIN	12
#define KEIUI_CHROME_CORNER	16

/* The four strips, and their places in keiui_chrome's edges. */
#define KEIUI_CHROME_EDGES	4
#define KEIUI_STRIP_TOP		0
#define KEIUI_STRIP_BOTTOM	1
#define KEIUI_STRIP_LEFT	2
#define KEIUI_STRIP_RIGHT	3

/* Values referenced: xdg-shell's toplevel resize edges (xdg_toplevel.resize), added for a corner. */
#define KEIUI_EDGE_NONE		0U
#define KEIUI_EDGE_TOP		1U
#define KEIUI_EDGE_BOTTOM	2U
#define KEIUI_EDGE_LEFT		4U
#define KEIUI_EDGE_RIGHT	8U

/* The smallest page a floating window is resized to, unless the window has a smallest size of its own. */
#define KEIUI_CHROME_MIN_WIDTH	360
#define KEIUI_CHROME_MIN_HEIGHT	120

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
 * What kl_ui_window_text keeps on the window about the field its widgets
 * have, kept apart for the bar's field so that the program's is not lost.
 */
struct chrome_field_text {
	int valid;
	uint32_t id;
	uint32_t index;
	int secret;
	int told;
};

/*
 * The field of the box being edited (chrome-field.c), made at the first
 * editing and kept as long as the bar: its text; how far it is scrolled
 * across (units); where on the bar the button last went down on it, and
 * whether that press is yet to be taken; and room for what does not go on
 * the stack: the text before an input for the history, the clipboard's text
 * (with room for the control characters taken out of it), and the text with
 * what the input method composes.
 */
struct chrome_field {
	struct chrome_text text;
	int scroll;
	double press_x;
	int pressed;
	char before[KEIUI_CHROME_TEXT_SIZE];
	char pasted[2U * KEIUI_CHROME_TEXT_SIZE];
	char shown[KEIUI_CHROME_TEXT_SIZE + KL_WINDOW_PREEDIT_MAX];
};

/*
 * One of the four strips round a floating window (chrome-edge.c): its surface
 * outside the window, the pictures it is drawn into, and what was last shown
 * of it (place and size in the window's units, the size of the picture
 * attached and the focus it was drawn for), so that only a change is sent.
 */
struct chrome_edge {
	struct wl_surface *surface;
	struct wl_subsurface *subsurface;
	struct wp_viewport *viewport;
	struct keiui_shm_buffer buffers[KEIUI_CHROME_BUFFERS];
	int shown;
	int x;
	int y;
	int width;
	int height;
	int buffer_width;
	int buffer_height;
	int active;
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

	/* The window: framed by the compositor (no bar then), focused, tiled to an edge, and being resized. */
	int server;
	int active;
	int tiled;
	int resizing;

	/* The strips round a floating window, made when first shown. */
	struct chrome_edge edges[KEIUI_CHROME_EDGES];

	/* The bar's own pointer and its cursor shape, the surface of the bar's or of a strip the pointer is over (NULL: none), where on it, the serial of that enter, and the shape last asked for. */
	struct wl_pointer *pointer;
	struct wp_cursor_shape_device_v1 *cursor_device;
	struct wl_surface *over;
	double pointer_x;
	double pointer_y;
	uint32_t enter_serial;
	uint32_t shape;

	/* The bar's own touch screen, and the one finger on the bar that it follows: whether one is down, its number and where it is. */
	struct wl_touch *touch;
	int finger_down;
	int32_t finger;
	double finger_x;
	double finger_y;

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

	/* The bar's height the smallest size last sent to the compositor counts (0: none sent). */
	uint32_t min_top;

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

	/*
	 * The box being edited (chrome-edit.c): whether one is, its control's
	 * ID, the field that holds the text typed and its widget ID (a new one
	 * for each editing, so that no input and no undo step of the last one
	 * reaches it), and what kl_ui_window_text keeps for it.  The field is
	 * NULL until the first editing.
	 */
	int editing;
	uint32_t edit_id;
	uint32_t edit_widget;
	uint32_t edit_count;
	struct chrome_field *field;
	struct chrome_field_text field_text;

	/*
	 * Whether Enter or Esc waits for the field (no further input goes to
	 * it), whether the bar is asking the text input itself (it is held for
	 * the program otherwise), and whether the window lost the keyboard and
	 * has not had it back.
	 */
	int edit_closing;
	int edit_own_text;
	int edit_focus_lost;

	/* The keys pressed that the field took, whose releases it takes too, also after the editing ended. */
	uint32_t taken[KEIUI_CHROME_TAKEN];
	unsigned taken_count;

	/* What the frame being drawn saw: the box pressed to be edited (0: none), whether it drew the field, and what the field reported. */
	uint32_t box_clicked;
	int edit_drawn;
	unsigned edit_changes;

	/* The window's context menus, made at the first one (menu-popup.c), and its place for a menu (menu-window.c); NULL without. */
	struct keiui_menus *menus;
	struct kl_window_menu *window_menu;

	/* 1 while an open context menu has the text input, whose requests are kept as while a box is edited. */
	int menu_text;

	/* The next record of the process's bars (chrome.c's list). */
	struct keiui_chrome *next;
};

/* The height the bar takes over the window now; 0 when it has none (chrome.c). */
uint32_t keiui_chrome_top(const struct kl_window *window);

/* Finds the bar of the window a toplevel is, when the toplevel is a window of this library's with one; NULL otherwise (chrome.c). */
struct keiui_chrome *keiui_chrome_find(struct xdg_toplevel *toplevel);

/* Finds the bar of the window whose own surface this is; NULL otherwise (chrome.c). */
struct keiui_chrome *keiui_chrome_find_surface(const struct wl_surface *surface);

/* Reports the scale (120ths) pixels are drawn at for a surface of the window shown through a viewport; 100 % without one (chrome.c). */
unsigned keiui_chrome_scale(const struct keiui_chrome *chrome, const struct wp_viewport *viewport);

/* Takes every control away and shows the menu mode again (chrome.c). */
void keiui_chrome_controls_clear(struct keiui_chrome *chrome);

/* Tells a title bar that its window's bar is gone (titlebar.c). */
void keiui_titlebar_forget(struct kl_titlebar *titlebar);

/* Tells the program that a control was clicked, with the serial of the press (titlebar.c). */
void keiui_titlebar_activate(struct kl_titlebar *titlebar, uint32_t id, struct wl_seat *seat, uint32_t serial);

/* Tells the program that the text of the box being edited changed (titlebar.c). */
void keiui_titlebar_text_changed(struct kl_titlebar *titlebar, uint32_t id, const char *text);

/* Tells the program that the editing of a box ended, with its text and how (KL_TEXT_*) (titlebar.c). */
void keiui_titlebar_text_done(struct kl_titlebar *titlebar, uint32_t id, const char *text, unsigned how);

/* Starts editing a box with its whole text selected, or selects it all again when it is edited already (chrome-edit.c). */
void keiui_chrome_edit_begin(struct keiui_chrome *chrome, uint32_t id);

/* Ends the editing and tells the program how (KL_TEXT_*) (chrome-edit.c). */
void keiui_chrome_edit_end(struct keiui_chrome *chrome, unsigned how);

/* Ends the editing without telling the program, whose box goes (chrome-edit.c). */
void keiui_chrome_edit_drop(struct keiui_chrome *chrome);

/* Reports whether a point of the bar is on the box being edited (chrome-edit.c). */
int keiui_chrome_edit_at(const struct keiui_chrome *chrome, double x, double y);

/* Draws the field of the box being edited into the frame and takes its input (chrome-edit.c). */
void keiui_chrome_edit_field(struct keiui_chrome *chrome, const struct kl_style *style, const struct chrome_control *control);

/* Carries out what the frame just drawn saw: the text input, what the program hears, and a box pressed (chrome-edit.c). */
void keiui_chrome_edit_drawn(struct keiui_chrome *chrome);

/* Ends the editing when the window lost the keyboard or the bar is gone; before a draw (chrome-edit.c). */
void keiui_chrome_edit_update(struct keiui_chrome *chrome);

/*
 * Keeps the program's requests of the text input and turns it off, for the
 * bar's field or an open menu, and gives it back with them (chrome-edit.c).
 */
void keiui_chrome_text_lend(struct keiui_chrome *chrome);
void keiui_chrome_text_return(struct keiui_chrome *chrome);

/* Draws the field of the box being edited in a rectangle and takes its input; reports KL_FIELD_* bits (chrome-field.c). */
unsigned keiui_chrome_field(struct kl_ui *ui, const struct kl_style *style, uint32_t id, const struct kl_rect *rect, struct chrome_field *field, const char *placeholder);

/* Draws the bar, or takes it down, when what it shows changed, and the strips round the window (chrome.c). */
void keiui_chrome_draw(struct keiui_chrome *chrome);

/* Finds a buffer of a set that the compositor has given back, remade at the size when it differs (chrome.c). */
struct keiui_shm_buffer *keiui_chrome_buffer(struct keiui_chrome *chrome, struct keiui_shm_buffer *buffers, int width, int height);

/* Shows, moves, redraws or takes down the strips round the window (chrome-edge.c). */
void keiui_chrome_edges_draw(struct keiui_chrome *chrome);

/* Gives every strip's objects back (chrome-edge.c). */
void keiui_chrome_edges_drop(struct keiui_chrome *chrome);

/* Reports whether a surface is one of the window's strips (chrome-edge.c). */
int keiui_chrome_edge_owns(const struct keiui_chrome *chrome, const struct wl_surface *surface);

/* Reports the resize edges (KEIUI_EDGE_*) at a point of a strip, none for another surface (chrome-edge.c). */
unsigned keiui_chrome_edge_at(const struct keiui_chrome *chrome, const struct wl_surface *surface, double x, double y);

/* Listens to the bar's pointer, once it has one (chrome-pointer.c). */
void keiui_chrome_pointer_listen(struct keiui_chrome *chrome);

/* Gives the bar's pointer and its cursor shape back, and forgets what it held (chrome-pointer.c). */
void keiui_chrome_pointer_drop(struct keiui_chrome *chrome);

/* A press at a point of the bar by the button (KL_BUTTON_*) with its serial, the pointer's or a finger's (chrome-pointer.c). */
void keiui_chrome_press(struct keiui_chrome *chrome, double x, double y, uint32_t serial, uint32_t button);

/* Moves the window once what holds the bare bar has gone far enough (chrome-pointer.c). */
void keiui_chrome_drag(struct keiui_chrome *chrome, double x, double y, double distance_squared);

/* Lets go of what the left button or a finger holds, clicking a widget held where it is (chrome-pointer.c). */
void keiui_chrome_release(struct keiui_chrome *chrome);

/* Lets go of what the left button or a finger holds without a click (chrome-pointer.c). */
void keiui_chrome_cancel(struct keiui_chrome *chrome);

/* Listens to the bar's touch screen, once it has one (chrome-touch.c). */
void keiui_chrome_touch_listen(struct keiui_chrome *chrome);

/* Gives the bar's touch screen back and forgets the finger it follows (chrome-touch.c). */
void keiui_chrome_touch_drop(struct keiui_chrome *chrome);

#endif
