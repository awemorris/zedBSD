/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The title bar of a window on a plain Wayland compositor of Linux (chrome.h).
 * Where the compositor frames no window (no xdg-decoration, or its
 * client-side mode), a sub-surface of shared memory sits above the window's
 * surface, at negative y: the window's surface, its places and its drawing
 * stay as they are, and the window geometry counts the bar in.  There is none
 * in full screen, and none under Keiland's compositor, which draws the title
 * bar itself.  A bar of a new size is committed in step with the window's
 * surface (synchronized), any other on its own, no faster than the
 * compositor takes them.  At its right end are the window's buttons
 * (minimize, maximize or give the size back, close); what the pointer does
 * on the bar is in chrome-pointer.c, what a finger does in chrome-touch.c,
 * and the shadow round a floating window, by which it is resized, in
 * chrome-edge.c.
 *
 * A program's controls (kl_titlebar_*, titlebar.c) take the title's place:
 * the navigation, a box with the location and its load, and buttons with
 * labels, placed by titlebar-place.c.  A compositor that frames the window
 * has its own title bar; the bar under it then has the controls alone, and
 * there is no bar while the program has none.  A box pressed is edited in
 * place (chrome-edit.c).  The window's context menus (menu-popup.c) hang from
 * the record too, bar or no bar.
 */

#include "apps/libkeiland/linux/chrome-private.h"
#include "apps/libkeiland/linux/menu-popup.h"

#include "userland/desktop/libkeiland/ui/window-scale.h"
#include "userland/desktop/libwayland/viewporter-client-protocol.h"

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

/* Marks a parameter a function here has no use for. */
#define UNUSED_PARAMETER(name)	((void)(name))

/* The fonts the title is drawn with. */
#define CHROME_FONT		KEILAND_DATADIR "/fonts/keiland.ttf"
#define CHROME_FALLBACK_FONT	KEILAND_DATADIR "/fonts/keiland-fallback.ttf"

/* The title's size and its room at each side, and a floating bar's corner radius. */
#define CHROME_TITLE_SIZE	14U
#define CHROME_TITLE_MARGIN	12
#define CHROME_RADIUS		10.0f

/* The window's buttons: their side, the gap between them, the room left at the bar's right end, and the radius of the ground of the one under the pointer. */
#define CHROME_BUTTON_SIDE	32
#define CHROME_BUTTON_GAP	4
#define CHROME_BUTTON_EDGE	8
#define CHROME_BUTTON_GROUND	14.0f

/* The room the window's buttons take at the bar's right end, with the gaps between them. */
#define CHROME_BUTTONS_WIDTH	(CHROME_BUTTONS * CHROME_BUTTON_SIDE + (CHROME_BUTTONS - 1) * CHROME_BUTTON_GAP)

/* The ids the window's buttons, the picture controls, the controls with labels and the boxes have among the bar's widgets (a control's own id tells its apart). */
#define CHROME_ID_BUTTONS	1U
#define CHROME_ID_PICTURES	2U
#define CHROME_ID_LABELS	3U
#define CHROME_ID_BOXES		4U

/* The picture's side on a control, the size a label is measured at, and the box's text size and its room at each side. */
#define CHROME_PICTURE_SIZE	16
#define CHROME_LABEL_SIZE	13U
#define CHROME_BOX_SIZE		14U
#define CHROME_BOX_INSET	12

/* Values referenced: wayland-protocols xdg-decoration (mode server_side) and xdg-shell (toplevel states tiled_left to tiled_bottom). */
#define CHROME_DECORATION_SERVER	2U
#define CHROME_STATE_TILED_FIRST	5U
#define CHROME_STATE_TILED_LAST		8U

/*
 * The window's buttons from the left, which are also what a click on the bar
 * asks for, carried out once the frame that saw it is committed.
 */
enum chrome_button {
	CHROME_NO_BUTTON = -1,
	CHROME_MINIMIZE,
	CHROME_MAXIMIZE,
	CHROME_CLOSE,
	CHROME_BUTTONS
};

/*
 * The bars of the process's windows, linked through their next members from
 * keiui_chrome_open to their destruction, so that a toplevel given to
 * kl_titlebar_create can be told to be a window of this library's.  Windows
 * of several threads share it, under chrome_list_lock.
 */
static struct keiui_chrome *chrome_list;

/* Guards chrome_list and the records' next members; held only to walk or change the list. */
static pthread_mutex_t chrome_list_lock = PTHREAD_MUTEX_INITIALIZER;

static int chrome_keiland(struct kl_window *window);
static int chrome_controls_shown(const struct keiui_chrome *chrome);
static void chrome_controls(struct keiui_chrome *chrome, struct kl_style *style, int width, uint32_t *pressed);
static void chrome_box(struct keiui_chrome *chrome, const struct kl_style *style, const struct chrome_control *control);
static void chrome_control_button(struct keiui_chrome *chrome, struct kl_style *style, const struct chrome_control *control, uint32_t *pressed);
static void chrome_title_draw(struct keiui_chrome *chrome, struct kl_canvas *canvas, int width, kl_color ink);
static void chrome_list_remove(struct keiui_chrome *chrome);
static int chrome_subcompositor(struct keiui_chrome *chrome);
static void chrome_destroy(struct keiui_chrome *chrome);
static int chrome_surface(struct keiui_chrome *chrome);
static void chrome_min_size(struct keiui_chrome *chrome, uint32_t top);
static int chrome_paint(struct keiui_chrome *chrome, struct keiui_shm_buffer *buffer, unsigned scale, enum chrome_button *clicked, uint32_t *pressed);
static void chrome_buttons(struct keiui_chrome *chrome, struct kl_canvas *canvas, const struct kl_theme *theme, int width, enum chrome_button *clicked);
static void chrome_button_icon(struct kl_canvas *canvas, enum chrome_button button, int maximized, float x, float y, kl_color ink);
static int chrome_buttons_left(int width);
static void chrome_place(struct keiui_chrome *chrome, const struct kl_rect *place);
static void chrome_act(struct keiui_chrome *chrome, enum chrome_button clicked);
static void chrome_ground(struct kl_canvas *canvas, int width, int rounded, kl_color color);
static void chrome_hide(struct keiui_chrome *chrome);
static void chrome_frame_done(void *data, struct wl_callback *callback, uint32_t time);

/* The frame callback of a bar drawn on its own. */
static const struct wl_callback_listener chrome_frame_listener = {
	chrome_frame_done
};

/*
 * Makes the window's bar record.  A window without one (no toplevel, shared
 * memory or sub-compositor, Keiland's compositor, no memory or font) stays as
 * it is.  Its surface is made when a bar is first drawn.
 */
void
keiui_chrome_open(
	struct kl_window *window,
	const char *title)
{
	struct keiui_chrome *chrome;
	int keiland;
	int error;

	/* A toplevel of a compositor that draws no title bar of its own. */
	if (window->chrome != NULL ||
	    window->toplevel == NULL ||
	    window->shm == NULL)
		return;

	/* Nor Keiland's, which does. */
	keiland = chrome_keiland(window);
	if (keiland)
		return;

	/* The record and its sub-compositor. */
	chrome = calloc(1, sizeof(*chrome));
	if (chrome == NULL)
		return;

	/* The window it is of. */
	chrome->window = window;
	error = chrome_subcompositor(chrome);
	if (error != 0) {
		chrome_destroy(chrome);
		return;
	}

	/* The fonts of the title. */
	error = kl_text_open(&chrome->text, CHROME_FONT, CHROME_FALLBACK_FONT);
	if (error != 0) {
		chrome_destroy(chrome);
		return;
	}

	/* The widgets' state. */
	chrome->ui = kl_ui_create();
	if (chrome->ui == NULL) {
		chrome_destroy(chrome);
		return;
	}

	/* The compositor frames the window until its decoration's configure says otherwise. */
	if (window->decoration != NULL)
		chrome->server = 1;

	/* The window has its record. */
	window->chrome = chrome;

	/* And the process's list has it. */
	(void)pthread_mutex_lock(&chrome_list_lock);

	chrome->next = chrome_list;
	chrome_list = chrome;

	(void)pthread_mutex_unlock(&chrome_list_lock);

	/* Its title from the start. */
	keiui_chrome_title(window, title);
	chrome->dirty = 1;
}

/*
 * Gives the bar's objects back.
 */
void
keiui_chrome_close(
	struct kl_window *window)
{
	/* A window without a bar has nothing to give back. */
	if (window->chrome == NULL)
		return;

	chrome_destroy(window->chrome);
	window->chrome = NULL;
}

/*
 * Finds the bar of the window a toplevel is.  The toplevel's data is only
 * compared with the windows of the list until one matches, so another
 * library's toplevel is not looked into.
 */
struct keiui_chrome *
keiui_chrome_find(
	struct xdg_toplevel *toplevel)
{
	struct keiui_chrome *chrome;
	const void *data;

	/* What the toplevel keeps, a window of ours if it is one. */
	data = xdg_toplevel_get_user_data(toplevel);

	/* The bar whose window it is. */
	(void)pthread_mutex_lock(&chrome_list_lock);

	for (chrome = chrome_list; chrome != NULL; chrome = chrome->next) {
		if ((const void *)chrome->window == data && chrome->window->toplevel == toplevel)
			break;
	}

	(void)pthread_mutex_unlock(&chrome_list_lock);

	/* NULL when none is. */
	return chrome;
}

/*
 * Finds the bar of the window whose own surface this is; another surface is
 * only compared.
 */
struct keiui_chrome *
keiui_chrome_find_surface(
	const struct wl_surface *surface)
{
	struct keiui_chrome *chrome;

	/* The bar whose window draws on it. */
	(void)pthread_mutex_lock(&chrome_list_lock);

	for (chrome = chrome_list; chrome != NULL; chrome = chrome->next) {
		if (chrome->window->surface == surface)
			break;
	}

	(void)pthread_mutex_unlock(&chrome_list_lock);

	/* NULL when none is. */
	return chrome;
}

/*
 * Takes every control away, with its text, and shows the menu mode again.
 */
void
keiui_chrome_controls_clear(
	struct keiui_chrome *chrome)
{
	unsigned index;

	/* A box being edited is among them. */
	keiui_chrome_edit_drop(chrome);

	/* Each control's copy of its text. */
	for (index = 0U; index < chrome->control_count; index++)
		free(chrome->controls[index].text);

	/* None left. */
	chrome->control_count = 0U;
	chrome->controls_mode = KL_TITLEBAR_MENU;
}

/*
 * Keeps the window's new title; the bar is drawn with it at the next update.
 */
void
keiui_chrome_title(
	struct kl_window *window,
	const char *title)
{
	struct keiui_chrome *chrome;
	size_t length;
	int differ;

	/* A window with a bar and a title. */
	chrome = window->chrome;
	if (chrome == NULL || title == NULL)
		return;

	/* A title too long is cut before a character, not inside one. */
	length = strlen(title);
	if (length >= sizeof(chrome->title)) {
		length = sizeof(chrome->title) - 1U;
		while (length > 0U && ((unsigned char)title[length] & 0xc0U) == 0x80U)
			length--;
	}

	/* The same title draws nothing again. */
	differ = strncmp(chrome->title, title, length);
	if (differ == 0 && chrome->title[length] == '\0')
		return;

	memcpy(chrome->title, title, length);
	chrome->title[length] = '\0';
	chrome->dirty = 1;
}

/*
 * Takes the bar's height out of the size a toplevel's configure gave (the
 * geometry's, bar included), and fills a size left to the window with the one
 * it floated at last, once it had a bar.
 */
void
keiui_chrome_content(
	struct kl_window *window,
	int32_t *width,
	int32_t *height)
{
	struct keiui_chrome *chrome;
	int32_t top;

	/* A window without a bar keeps the sizes as given. */
	chrome = window->chrome;
	if (chrome == NULL)
		return;

	/* The bar's height, counted with this size. */
	top = (int32_t)keiui_chrome_top(window);
	chrome->content_top = (uint32_t)top;
	if (top > 0)
		chrome->framed = 1;

	/* The page is under the bar (at least one unit high). */
	if (*height > 0 && top > 0) {
		if (*height > top) {
			*height -= top;
		} else {
			*height = 1;
		}
	}

	/* A window that never had a bar keeps the sizes it would have had. */
	if (!chrome->framed)
		return;

	/* A width left to the window is the one it floated at. */
	if (*width <= 0 && chrome->float_width > 0U)
		*width = (int32_t)chrome->float_width;

	/* So is a height; without one, the preferred height still fits the bar under the bounds. */
	if (*height <= 0) {
		if (chrome->float_height > 0U) {
			*height = (int32_t)chrome->float_height;
		} else if (top > 0 &&
			   window->bounds_height > (uint32_t)top &&
			   window->preferred_height > window->bounds_height - (uint32_t)top) {
			*height = (int32_t)window->bounds_height - top;
		}
	}
}

/*
 * Reads the states of the configure whose size was just taken, remembers a
 * floating size, and draws the bar, so that a new size goes with the window's
 * next frame (the first one too).
 */
void
keiui_chrome_configure(
	struct kl_window *window,
	const struct wl_array *states)
{
	struct keiui_chrome *chrome;
	const uint32_t *state;
	size_t count;
	size_t index;

	/* A window with a bar. */
	chrome = window->chrome;
	if (chrome == NULL)
		return;

	/* Focused, tiled to any edge, and being resized. */
	chrome->active = 0;
	chrome->tiled = 0;
	chrome->resizing = 0;
	state = states->data;
	count = states->size / sizeof(uint32_t);
	for (index = 0; index < count; index++) {
		if (state[index] == XDG_TOPLEVEL_STATE_ACTIVATED)
			chrome->active = 1;

		/* A resize under way stretches the strips at the sides. */
		if (state[index] == XDG_TOPLEVEL_STATE_RESIZING)
			chrome->resizing = 1;

		/* A tiled edge squares the bar's corners. */
		if (state[index] >= CHROME_STATE_TILED_FIRST && state[index] <= CHROME_STATE_TILED_LAST)
			chrome->tiled = 1;
	}

	/* The size a floating window has, for a later configure that leaves the size to it. */
	if (!window->maximized &&
	    !window->fullscreen &&
	    !chrome->tiled) {
		chrome->float_width = window->width;
		chrome->float_height = window->height;
	}

	chrome->dirty = 1;
	keiui_chrome_draw(chrome);
}

/*
 * Tells the compositor the geometry that counts the bar in, when the size or
 * the bar's height changed since it was last told.
 */
void
keiui_chrome_geometry(
	struct kl_window *window)
{
	struct keiui_chrome *chrome;
	uint32_t top;

	/* A window with a bar, a role and a size. */
	chrome = window->chrome;
	if (chrome == NULL || window->role == NULL)
		return;

	/* Before the first size there is nothing to tell. */
	if (window->width == 0U || window->height == 0U)
		return;

	/* A window that never had a bar sends no geometry, as before. */
	top = keiui_chrome_top(window);
	if (top > 0U)
		chrome->framed = 1;

	/* Without one now or before, nothing is said. */
	if (!chrome->framed)
		return;

	/* The geometry sent last stays. */
	if (window->width == chrome->geometry_width &&
	    window->height == chrome->geometry_height &&
	    top == chrome->geometry_top)
		return;

	xdg_surface_set_window_geometry(window->role, 0, -(int32_t)top, (int32_t)window->width, (int32_t)(window->height + top));
	chrome->geometry_width = window->width;
	chrome->geometry_height = window->height;
	chrome->geometry_top = top;

	/* The smallest size the compositor resizes it to counts the bar too. */
	if (top != chrome->min_top)
		chrome_min_size(chrome, top);
}

/*
 * Keeps whether the compositor frames the window.
 */
void
keiui_chrome_decoration(
	struct kl_window *window,
	uint32_t mode)
{
	struct keiui_chrome *chrome;

	/* A window with a bar. */
	chrome = window->chrome;
	if (chrome == NULL)
		return;

	chrome->server = 0;
	if (mode == CHROME_DECORATION_SERVER)
		chrome->server = 1;

	/* The bar comes or goes with the next draw. */
	chrome->dirty = 1;
}

/*
 * Takes a pointer and a touch screen of the bar's own when the seat has them,
 * and gives them back when the seat no longer does.
 */
void
keiui_chrome_seat(
	struct kl_window *window,
	struct wl_seat *seat,
	uint32_t capabilities)
{
	struct keiui_chrome *chrome;

	/* A window with a bar. */
	chrome = window->chrome;
	if (chrome == NULL)
		return;

	/* The pointer, made once and heard from the start, apart from the window's. */
	if ((capabilities & WL_SEAT_CAPABILITY_POINTER) == 0U) {
		keiui_chrome_pointer_drop(chrome);
	} else if (chrome->pointer == NULL) {
		chrome->pointer = wl_seat_get_pointer(seat);
		if (chrome->pointer != NULL)
			keiui_chrome_pointer_listen(chrome);
	}

	/* So is the touch screen. */
	if ((capabilities & WL_SEAT_CAPABILITY_TOUCH) == 0U) {
		keiui_chrome_touch_drop(chrome);
	} else if (chrome->touch == NULL) {
		chrome->touch = wl_seat_get_touch(seat);
		if (chrome->touch != NULL)
			keiui_chrome_touch_listen(chrome);
	}
}

/*
 * Reports whether a surface is the window's bar, a strip round it or a popup
 * of its menu, which a compositor may give the keys and the text input.
 */
int
keiui_chrome_owns(
	struct kl_window *window,
	const struct wl_surface *surface)
{
	int strip;
	int popup;

	/* No bar, no surface. */
	if (window->chrome == NULL || surface == NULL)
		return 0;

	/* A popup of the menu, or one closing. */
	if (window->chrome->menus != NULL) {
		popup = keiui_menus_owns(window->chrome->menus, surface);
		if (popup)
			return 1;
	}

	/* The bar's. */
	if (surface == window->chrome->surface)
		return 1;

	/* A strip's, or another's. */
	strip = keiui_chrome_edge_owns(window->chrome, surface);
	return strip;
}

/*
 * Draws the bar again when what it shows changed: a bar that came or went
 * without a configure, a screen of another scale, a title or a state.
 */
void
keiui_chrome_update(
	struct kl_window *window)
{
	struct keiui_chrome *chrome;
	int told;
	uint32_t top;
	uint32_t outer;
	uint32_t height;
	uint32_t floated;
	unsigned scale;

	/* A window with a bar. */
	chrome = window->chrome;
	if (chrome == NULL)
		return;

	/* The menu is drawn even while the bar's controls are being changed; a program told that it closed may have taken the window. */
	if (chrome->menus != NULL) {
		told = keiui_menus_update(chrome->menus);
		if (told)
			return;
	}

	/* The bar waits for its first configure, and for the end of a change of its controls. */
	if (!window->configured || chrome->updating)
		return;

	/* A keyboard or a bar gone ends the editing of a box. */
	keiui_chrome_edit_update(chrome);

	/* A bar that came or went without a configure: the window keeps its outer size. */
	top = keiui_chrome_top(window);
	if (top != chrome->content_top) {
		outer = window->height + chrome->content_top;
		height = 1U;
		if (outer > top)
			height = outer - top;

		/* So does the height it floats at, for a later configure that leaves the size to it. */
		if (chrome->float_height > 0U) {
			floated = chrome->float_height + chrome->content_top;
			chrome->float_height = 1U;
			if (floated > top)
				chrome->float_height = floated - top;
		}

		/* The page takes the new height. */
		chrome->content_top = top;
		chrome->dirty = 1;
		keiui_window_content(window, window->width, height);
	}

	/* A screen of another scale draws it again. */
	if (chrome->shown_width != 0U) {
		scale = keiui_chrome_scale(chrome, chrome->viewport);
		if (scale != chrome->shown_scale)
			chrome->dirty = 1;
	}

	keiui_chrome_draw(chrome);
}

/*
 * Finds a buffer of a set that the compositor has given back, remade at the
 * size when it differs; NULL when none is free or none can be made.
 */
struct keiui_shm_buffer *
keiui_chrome_buffer(
	struct keiui_chrome *chrome,
	struct keiui_shm_buffer *buffers,
	int width,
	int height)
{
	struct keiui_shm_buffer *buffer;
	int index;
	int error;

	/* The first free one. */
	for (index = 0; index < KEIUI_CHROME_BUFFERS; index++) {
		buffer = &buffers[index];
		if (buffer->busy)
			continue;

		/* Of the size already. */
		if (buffer->buffer != NULL && buffer->width == width && buffer->height == height)
			return buffer;

		/* Remade at the size. */
		keiui_shm_free(buffer);
		error = keiui_shm_make(chrome->window, buffer, width, height);
		if (error != 0)
			return NULL;

		/* Reports the new one. */
		return buffer;
	}

	/* All are the compositor's still. */
	return NULL;
}

/*
 * Reports the height the bar takes over the window: none without a bar, in
 * full screen, or when the compositor frames the window and the program has
 * no controls.
 */
uint32_t
keiui_chrome_top(
	const struct kl_window *window)
{
	int shown;

	/* No bar for these. */
	if (window->chrome == NULL || window->fullscreen)
		return 0U;

	/* Under the compositor's frame the bar is for the controls alone. */
	if (window->chrome->server) {
		shown = chrome_controls_shown(window->chrome);
		if (!shown)
			return 0U;
	}

	/* The bar's height. */
	return KEIUI_CHROME_HEIGHT;
}

/*
 * Draws the bar and commits it, or takes it down, when it is to be drawn
 * again.  A bar of a new size is committed synchronized, to show with the
 * window's next frame; one of the same size waits for the compositor to have
 * taken the last one and is committed on its own (a synchronized commit must
 * not ask for a frame callback, which would not come before the window draws).
 */
void
keiui_chrome_draw(
	struct keiui_chrome *chrome)
{
	struct kl_window *window;
	struct keiui_shm_buffer *buffer;
	enum chrome_button clicked;
	uint32_t pressed;
	uint32_t top;
	unsigned scale;
	int resized;
	int error;
	int status;

	/* For a window with a size, and no change of the controls half made. */
	window = chrome->window;
	if (window->width == 0U || chrome->updating)
		return;

	/* The strips round a floating window follow it, whether the bar is drawn or not. */
	keiui_chrome_edges_draw(chrome);

	/* Something to draw. */
	if (!chrome->dirty)
		return;

	/* No bar now: one shown before goes with the window's next frame. */
	top = keiui_chrome_top(window);
	if (top == 0U) {
		chrome_hide(chrome);
		return;
	}

	/* A redraw of the same size waits for the last one to be taken. */
	resized = 0;
	if (window->width != chrome->shown_width || top != chrome->shown_top)
		resized = 1;

	/* The frame callback of the last draw brings it. */
	if (!resized && chrome->frame != NULL)
		return;

	/* The surface, at the first bar. */
	error = chrome_surface(chrome);
	if (error != 0)
		return;

	/* A change made while it is drawn is drawn after. */
	chrome->dirty = 0;
	scale = keiui_chrome_scale(chrome, chrome->viewport);
	buffer = keiui_chrome_buffer(chrome, chrome->buffers, (int)keiui_scale_pixels(window->width, scale), (int)keiui_scale_pixels(top, scale));
	if (buffer == NULL) {
		chrome->dirty = 1;
		return;
	}

	/* The picture, and the button or control clicked since the last one. */
	clicked = CHROME_NO_BUTTON;
	pressed = 0U;
	error = chrome_paint(chrome, buffer, scale, &clicked, &pressed);
	if (error != 0) {
		chrome->dirty = 1;
		return;
	}

	/* With the window's next frame for a new size, else on its own with a frame callback. */
	if (resized) {
		wl_subsurface_set_sync(chrome->subsurface);
	} else {
		wl_subsurface_set_desync(chrome->subsurface);
		chrome->frame = wl_surface_frame(chrome->surface);
		if (chrome->frame != NULL) {
			status = wl_callback_add_listener(chrome->frame, &chrome_frame_listener, chrome);
			if (status != 0) {
				wl_callback_destroy(chrome->frame);
				chrome->frame = NULL;
			}
		}
	}

	/* Shown at the window's width. */
	wl_surface_attach(chrome->surface, buffer->buffer, 0, 0);
	if (chrome->viewport != NULL)
		wp_viewport_set_destination(chrome->viewport, (int32_t)window->width, (int32_t)top);

	/* The whole bar is new. */
	wl_surface_damage_buffer(chrome->surface, 0, 0, buffer->width, buffer->height);
	wl_surface_commit(chrome->surface);
	buffer->busy = 1;
	chrome->shown_width = window->width;
	chrome->shown_top = top;
	chrome->shown_scale = scale;
	(void)wl_display_flush(window->display);

	/* What a click asked for changes the window only once the frame is out. */
	chrome_act(chrome, clicked);

	/* So do the field's text input, what the program hears of it, and a box pressed. */
	keiui_chrome_edit_drawn(chrome);

	/* The program hears of a clicked control last, since it may change the controls. */
	if (pressed != 0U && chrome->titlebar != NULL)
		keiui_titlebar_activate(chrome->titlebar, pressed, window->seat, chrome->click_serial);
}

/*
 * Reports the scale (120ths) pixels are drawn at for a surface of the window
 * shown through a viewport: the one the compositor prefers for the window's
 * surface, else the whole scale of the screen the window is on, else 100 %.
 */
unsigned
keiui_chrome_scale(
	const struct keiui_chrome *chrome,
	const struct wp_viewport *viewport)
{
	const struct kl_window *window;
	const struct keiui_output *screen;
	uint64_t latest;
	unsigned index;
	unsigned scale;

	/* Only a viewport shows pixels of another size than the units. */
	window = chrome->window;
	if (viewport == NULL)
		return KEIUI_SCALE_ONE;

	/* The compositor's word for the window. */
	if (window->preferred120 != 0U) {
		scale = keiui_scale_taken(window->preferred120);
		return scale;
	}

	/* A window that hears of no screen. */
	if (window->outputs == NULL)
		return KEIUI_SCALE_ONE;

	/* The screen entered last, else the first there is (as window.c picks one). */
	screen = NULL;
	latest = 0U;
	for (index = 0U; index < KEIUI_OUTPUTS; index++) {
		if (window->outputs->slots[index].output == NULL)
			continue;

		/* The first one, or one entered later. */
		if (screen == NULL || window->entered_serial[index] > latest) {
			latest = window->entered_serial[index];
			screen = &window->outputs->slots[index];
		}
	}
	if (screen == NULL || screen->scale <= 1)
		return KEIUI_SCALE_ONE;

	/* Reports the screen's whole scale. */
	scale = keiui_scale_taken((uint32_t)screen->scale * KEIUI_SCALE_ONE);
	return scale;
}

/* Reports whether the compositor is Keiland's, which draws the title bar itself. */
static int
chrome_keiland(
	struct kl_window *window)
{
	struct keiui_global_search search;
	int found;
	int error;

	/* Noted among the globals the window bound (window.c). */
	if (window->keiland)
		return 1;

	/* A library window on an application's connection binds its globals apart, and is asked here. */
	if (!window->shared || window->app != NULL)
		return 0;

	/* Looks for its title bar manager among the globals. */
	found = 0;
	error = keiui_global_find(&search, window->display, "kl_titlebar_manager_v1");
	if (error == 0 && search.name != 0U)
		found = 1;

	/* The search is over. */
	keiui_global_end(&search);

	/* Reports what was announced. */
	return found;
}

/* Reports whether the program has controls to show: a title bar in the controls mode with at least one. */
static int
chrome_controls_shown(
	const struct keiui_chrome *chrome)
{
	/* The menu mode shows the title. */
	if (chrome->controls_mode != KL_TITLEBAR_CONTROLS || chrome->control_count == 0U)
		return 0;

	/* The controls. */
	return 1;
}

/* Takes a bar's record off the process's list, if it is there. */
static void
chrome_list_remove(
	struct keiui_chrome *chrome)
{
	struct keiui_chrome **link;

	/* The link that names it. */
	(void)pthread_mutex_lock(&chrome_list_lock);

	for (link = &chrome_list; *link != NULL; link = &(*link)->next) {
		if (*link == chrome) {
			*link = chrome->next;
			break;
		}
	}

	(void)pthread_mutex_unlock(&chrome_list_lock);
}

/* Takes the window's sub-compositor, or binds one of the bar's own where the window bound none (a library window); 0 or an errno value. */
static int
chrome_subcompositor(
	struct keiui_chrome *chrome)
{
	struct keiui_global_search search;
	int error;

	/* The window's. */
	if (chrome->window->subcompositor != NULL) {
		chrome->subcompositor = chrome->window->subcompositor;
		return 0;
	}

	/* One of the bar's own. */
	error = keiui_global_find(&search, chrome->window->display, "wl_subcompositor");
	if (error == 0)
		chrome->subcompositor = keiui_global_bind(&search, &wl_subcompositor_interface, 1U);

	/* The search is over; without one there can be no bar. */
	keiui_global_end(&search);
	if (chrome->subcompositor == NULL)
		return EOPNOTSUPP;

	/* Succeeded: it goes with the bar. */
	chrome->own_subcompositor = 1;
	return 0;
}

/* Destroys a bar record and everything it holds (a member not made is NULL). */
static void
chrome_destroy(
	struct keiui_chrome *chrome)
{
	int index;

	/* The menu's popups go before the surfaces they hang from, and the window's place for a menu is parted. */
	if (chrome->menus != NULL)
		keiui_menus_destroy(chrome->menus);
	chrome->menus = NULL;
	keiui_window_menu_part(chrome);

	/* The program's title bar, if it still holds one, is refused from now on. */
	if (chrome->titlebar != NULL)
		keiui_titlebar_forget(chrome->titlebar);
	chrome->titlebar = NULL;
	keiui_chrome_controls_clear(chrome);

	/* The process's list no longer finds it. */
	chrome_list_remove(chrome);

	/* The pointer and the touch screen, whose events name the surfaces. */
	keiui_chrome_pointer_drop(chrome);
	keiui_chrome_touch_drop(chrome);

	/* The strips round the window. */
	keiui_chrome_edges_drop(chrome);

	/* The surface's objects, then the surface and the buffers. */
	if (chrome->frame != NULL)
		wl_callback_destroy(chrome->frame);

	/* The viewport goes before its surface. */
	if (chrome->viewport != NULL)
		wp_viewport_destroy(chrome->viewport);

	/* So does the sub-surface role. */
	if (chrome->subsurface != NULL)
		wl_subsurface_destroy(chrome->subsurface);

	/* The surface itself. */
	if (chrome->surface != NULL)
		wl_surface_destroy(chrome->surface);

	/* The shared memory of the buffers. */
	for (index = 0; index < KEIUI_CHROME_BUFFERS; index++)
		keiui_shm_free(&chrome->buffers[index]);

	/* What it was drawn with, and the record. */
	if (chrome->own_subcompositor)
		wl_subcompositor_destroy(chrome->subcompositor);

	/* The field of the boxes edited. */
	free(chrome->field);

	/* The widgets' state and the fonts. */
	kl_ui_destroy(chrome->ui);
	kl_text_close(&chrome->text);
	free(chrome);
}

/*
 * Tells the compositor the smallest size it may resize the window to: the
 * window's own smallest size of its page, or the layer's, with the bar.
 */
static void
chrome_min_size(
	struct keiui_chrome *chrome,
	uint32_t top)
{
	struct kl_window *window;
	uint32_t width;
	uint32_t height;

	/* The page's smallest, then the bar's height on it. */
	window = chrome->window;
	width = window->min_width;
	if (width == 0U)
		width = KEIUI_CHROME_MIN_WIDTH;
	height = window->min_height;
	if (height == 0U)
		height = KEIUI_CHROME_MIN_HEIGHT;

	xdg_toplevel_set_min_size(window->toplevel, (int32_t)width, (int32_t)(height + top));
	chrome->min_top = top;
}

/* Makes the bar's surface above the window's, once; 0 or an errno value. */
static int
chrome_surface(
	struct keiui_chrome *chrome)
{
	struct kl_window *window;

	/* Made already. */
	if (chrome->surface != NULL)
		return 0;

	/* A surface of its own. */
	window = chrome->window;
	chrome->surface = wl_compositor_create_surface(window->compositor);
	if (chrome->surface == NULL)
		return ENOMEM;

	/* A sub-surface of the window's, just above it. */
	chrome->subsurface = wl_subcompositor_get_subsurface(chrome->subcompositor, chrome->surface, window->surface);
	if (chrome->subsurface == NULL) {
		wl_surface_destroy(chrome->surface);
		chrome->surface = NULL;
		return ENOMEM;
	}
	wl_subsurface_set_position(chrome->subsurface, 0, -KEIUI_CHROME_HEIGHT);

	/* Its viewport, where the compositor has them (without one the bar is drawn at 100 %). */
	if (window->viewporter != NULL)
		chrome->viewport = wp_viewporter_get_viewport(window->viewporter, chrome->surface);

	/* Succeeded: a bar can be shown. */
	return 0;
}

/*
 * Draws the bar into a buffer: its ground, the line under it, the program's
 * controls or the title, and the window's buttons.  A clicked button goes to
 * *clicked and a clicked control's id to *pressed; 0 or an errno value.
 */
static int
chrome_paint(
	struct keiui_chrome *chrome,
	struct keiui_shm_buffer *buffer,
	unsigned scale,
	enum chrome_button *clicked,
	uint32_t *pressed)
{
	struct kl_canvas canvas;
	struct kl_style style;
	const struct kl_theme *theme;
	struct kl_rect line;
	kl_color ink;
	int width;
	int rounded;
	int controls;
	int moving;
	int error;

	/* A clear canvas, drawn in logical units. */
	memset(buffer->pixels, 0, buffer->size);
	error = kl_canvas_init(&canvas, buffer->pixels, (size_t)buffer->width, buffer->width, buffer->height);
	if (error != 0)
		return error;

	/* Units to the screen's pixels. */
	kl_canvas_set_scale(&canvas, keiui_scale_96(scale));
	width = (int)chrome->window->width;
	theme = kl_theme_default();

	/* The ground: rounded at the top of a floating window the bar frames; a window not focused is tinted as a sidebar (over the ground, which the tint alone would let show through). */
	rounded = 0;
	if (!chrome->window->maximized && !chrome->tiled && !chrome->server)
		rounded = 1;

	/* The focused window's colour, then the tint over it. */
	chrome_ground(&canvas, width, rounded, theme->ground_top);
	ink = theme->text;
	if (!chrome->active) {
		chrome_ground(&canvas, width, rounded, theme->sidebar);
		ink = theme->text_faint;
	}

	/* The line between the bar and the window. */
	line.x = 0;
	line.y = KEIUI_CHROME_HEIGHT - 1;
	line.width = width;
	line.height = 1;
	kl_canvas_fill(&canvas, &line, theme->separator);

	/* What the widgets draw with. */
	style.canvas = &canvas;
	style.text = &chrome->text;
	style.theme = theme;
	style.glass = 0;

	/* The widgets of this frame, which a press is told apart from the bare bar by, and what it sees of the boxes. */
	chrome->place_count = 0U;
	chrome->box_clicked = 0U;
	chrome->edit_drawn = 0;
	chrome->edit_changes = 0U;
	kl_ui_begin(chrome->ui, kl_clock_us());

	/* The program's controls, else the title. */
	controls = chrome_controls_shown(chrome);
	if (controls) {
		chrome_controls(chrome, &style, width, pressed);
	} else {
		chrome_title_draw(chrome, &canvas, width, ink);
	}

	/* The window's buttons, where the bar frames the window. */
	if (!chrome->server)
		chrome_buttons(chrome, &canvas, theme, width, clicked);

	/* A widget lit or dark under a still pointer is drawn in the next frame. */
	moving = kl_ui_end(chrome->ui, kl_clock_us());
	if (moving)
		chrome->dirty = 1;

	/* The drawing is done. */
	kl_canvas_release(&canvas);

	/* Succeeded: the buffer holds the bar. */
	return 0;
}

/* Draws the title in the middle of a bar without controls, ending before the window's buttons. */
static void
chrome_title_draw(
	struct keiui_chrome *chrome,
	struct kl_canvas *canvas,
	int width,
	kl_color ink)
{
	size_t length;
	int text_width;
	int right;
	int x;
	int baseline;

	/* The title ends before the buttons. */
	right = chrome_buttons_left(width) - CHROME_BUTTON_EDGE;

	/* The title in the middle, moved left off the buttons, or from the left margin when it does not fit, cut with an ellipsis. */
	length = strlen(chrome->title);
	text_width = kl_text_width(&chrome->text, chrome->title, length, CHROME_TITLE_SIZE, 1);
	x = (width - text_width) / 2;
	if (x + text_width > right)
		x = right - text_width;
	if (x < CHROME_TITLE_MARGIN)
		x = CHROME_TITLE_MARGIN;

	/* The baseline in the middle of the bar, and the title up to the right end. */
	baseline = kl_text_center(CHROME_TITLE_SIZE, 0, KEIUI_CHROME_HEIGHT);
	if (right > x)
		(void)kl_text_draw_fit(&chrome->text, canvas, x, baseline, chrome->title, CHROME_TITLE_SIZE, 1, right - x, ink);
}

/* Places the program's controls and draws the ones there is room for; a clicked one's id goes to *pressed. */
static void
chrome_controls(
	struct keiui_chrome *chrome,
	struct kl_style *style,
	int width,
	uint32_t *pressed)
{
	struct keiui_titlebar_item items[KEIUI_CHROME_CONTROLS];
	struct chrome_control *control;
	unsigned index;
	size_t length;
	int buttons;
	int picture;
	int box;

	/* What the placing needs of each one: a labelled button's width comes from its label. */
	memset(items, 0, sizeof(items));
	for (index = 0U; index < chrome->control_count; index++) {
		control = &chrome->controls[index];
		items[index].role = control->role;
		items[index].priority = control->priority;
		picture = keiui_titlebar_is_picture(control->role);
		if (!picture) {
			length = strlen(control->label);
			items[index].label_width = kl_text_width(&chrome->text, control->label, length, CHROME_LABEL_SIZE, 0);
		}
	}

	/* The window's buttons are the bar's where it frames the window. */
	buttons = 0;
	if (!chrome->server)
		buttons = CHROME_BUTTONS_WIDTH;

	keiui_titlebar_place(items, chrome->control_count, width, buttons);

	/* Each one shown, drawn in its place, which a press is not the bare bar's on. */
	for (index = 0U; index < chrome->control_count; index++) {
		control = &chrome->controls[index];
		control->place = items[index].place;
		control->shown = items[index].shown;
		if (!control->shown)
			continue;

		/* Remembered for the pointer. */
		chrome_place(chrome, &control->place);

		/* A box, or a button. */
		box = 0;
		if (control->role == KL_CONTROL_BREADCRUMB || control->role == KL_CONTROL_SEARCH)
			box = 1;
		if (box) {
			chrome_box(chrome, style, control);
		} else {
			chrome_control_button(chrome, style, control, pressed);
		}
	}
}

/*
 * Draws a box: its ground, filled from the left as far as a load has come,
 * its edge, and its text (or faint placeholder); a press on it edits it.
 * The box being edited is a field (chrome-edit.c).
 */
static void
chrome_box(
	struct keiui_chrome *chrome,
	const struct kl_style *style,
	const struct chrome_control *control)
{
	const struct kl_theme *theme;
	struct kl_canvas *canvas;
	const struct kl_rect *place;
	struct kl_rect loaded;
	const char *string;
	kl_color ink;
	unsigned share;
	unsigned hit;
	int baseline;

	/* The field takes the box's place while it is edited. */
	if (chrome->editing && chrome->edit_id == control->id) {
		keiui_chrome_edit_field(chrome, style, control);
		return;
	}

	/* A press on a box that works edits it, once this frame is out. */
	place = &control->place;
	canvas = style->canvas;
	theme = style->theme;
	hit = kl_ui_hit(chrome->ui, CHROME_ID_BOXES, control->id, place);
	if ((hit & KL_HIT_CLICKED) != 0U && control->enabled)
		chrome->box_clicked = control->id;

	/* The ground. */
	kl_canvas_round(canvas, (float)place->x, (float)place->y, (float)place->width, (float)place->height, theme->control_radius, theme->control);

	/* The load, a share in thousandths plus one (0: none), clipped from the left into the ground's shape. */
	share = (control->value & KL_BREADCRUMB_PROGRESS_MASK) >> KL_BREADCRUMB_PROGRESS_SHIFT;
	if (share > 1U) {
		loaded = *place;
		loaded.width = (int)((unsigned)place->width * (share - 1U) / 1000U);
		kl_canvas_clip_push(canvas, &loaded);
		kl_canvas_round(canvas, (float)place->x, (float)place->y, (float)place->width, (float)place->height, theme->control_radius, theme->selection);
		kl_canvas_clip_pop(canvas);
	}

	/* The edge over both. */
	kl_canvas_round_border(canvas, (float)place->x, (float)place->y, (float)place->width, (float)place->height, theme->control_radius, 1.0f, theme->control_edge);

	/* The text in the main ink (faint on a window not focused), else the placeholder, faint. */
	string = control->text;
	ink = theme->text;
	if (!chrome->active)
		ink = theme->text_faint;
	if (string == NULL || string[0] == '\0') {
		string = control->placeholder;
		ink = theme->text_faint;
	}

	/* Cut with an ellipsis when it is longer than the box. */
	baseline = kl_text_center(CHROME_BOX_SIZE, place->y, place->height);
	(void)kl_text_draw_fit(&chrome->text, canvas, place->x + CHROME_BOX_INSET, baseline, string, CHROME_BOX_SIZE, 0, place->width - 2 * CHROME_BOX_INSET, ink);
}

/* Draws a picture or labelled button and notes a click of it; a checked one has a ground. */
static void
chrome_control_button(
	struct keiui_chrome *chrome,
	struct kl_style *style,
	const struct chrome_control *control,
	uint32_t *pressed)
{
	const struct kl_rect *place;
	enum kl_icon icon;
	unsigned flags;
	int picture;
	int clicked;

	/* Faded, and never pressed, when it does nothing now. */
	place = &control->place;
	flags = 0U;
	if (!control->enabled)
		flags = KL_BUTTON_DISABLED;

	/* A labelled one: the main colour is its ground when checked. */
	picture = keiui_titlebar_is_picture(control->role);
	if (!picture) {
		if (control->checked)
			flags |= KL_BUTTON_PRIMARY;
		clicked = keiui_button(chrome->ui, style, CHROME_ID_LABELS, control->id, place, control->label, flags);
		if (clicked)
			*pressed = control->id;
		return;
	}

	/* The picture of the role. */
	switch (control->role) {
	case KL_CONTROL_BACK:
		icon = KL_ICON_BACK;
		break;
	case KL_CONTROL_FORWARD:
		icon = KL_ICON_FORWARD;
		break;
	case KL_CONTROL_HOME:
		icon = KL_ICON_HOME;
		break;
	case KL_CONTROL_UP:
		icon = KL_ICON_UP;
		break;
	default:
		icon = KL_ICON_REFRESH;
		break;
	}

	/* A checked one's ground under the quiet button. */
	if (control->checked)
		kl_canvas_round(style->canvas, (float)place->x, (float)place->y, (float)place->width, (float)place->height, style->theme->control_radius, style->theme->selection);

	/* The quiet button, lit only under the pointer or while held. */
	clicked = kl_icon_button(chrome->ui, style, CHROME_ID_PICTURES, control->id, place, icon, CHROME_PICTURE_SIZE, flags | KL_BUTTON_QUIET);
	if (clicked)
		*pressed = control->id;
}

/* Draws the window's buttons at the bar's right end and hears their clicks. */
static void
chrome_buttons(
	struct keiui_chrome *chrome,
	struct kl_canvas *canvas,
	const struct kl_theme *theme,
	int width,
	enum chrome_button *clicked)
{
	struct kl_rect place;
	kl_color ink;
	kl_color ground;
	float x;
	float y;
	unsigned hit;
	int button;

	/* Each button from the left. */
	for (button = CHROME_MINIMIZE; button < CHROME_BUTTONS; button++) {
		place.x = chrome_buttons_left(width) + button * (CHROME_BUTTON_SIDE + CHROME_BUTTON_GAP);
		place.y = (KEIUI_CHROME_HEIGHT - CHROME_BUTTON_SIDE) / 2;
		place.width = CHROME_BUTTON_SIDE;
		place.height = CHROME_BUTTON_SIDE;
		hit = kl_ui_hit(chrome->ui, CHROME_ID_BUTTONS, (uint32_t)button, &place);
		chrome_place(chrome, &place);
		x = (float)place.x + (float)CHROME_BUTTON_SIDE / 2.0f;
		y = (float)place.y + (float)CHROME_BUTTON_SIDE / 2.0f;

		/* The ink of a focused window's bar, or of one not focused. */
		ink = theme->icon;
		if (!chrome->active)
			ink = theme->text_faint;

		/* The button under the pointer has a ground; the close one's is the danger colour, with a white cross. */
		if ((hit & KL_HIT_HOT) != 0U) {
			ground = theme->hover;
			if (button == CHROME_CLOSE) {
				ground = theme->danger;
				ink = KL_RGB(0xffffff);
			}
			kl_canvas_circle(canvas, x, y, CHROME_BUTTON_GROUND, ground);
		}

		/* The button's picture. */
		chrome_button_icon(canvas, (enum chrome_button)button, chrome->window->maximized, x, y, ink);

		/* Pressed and let go on it. */
		if ((hit & KL_HIT_CLICKED) != 0U)
			*clicked = (enum chrome_button)button;
	}
}

/* Draws one button's picture around its middle: a line, a square (two when maximized) or a cross. */
static void
chrome_button_icon(
	struct kl_canvas *canvas,
	enum chrome_button button,
	int maximized,
	float x,
	float y,
	kl_color ink)
{
	/* Each button's own picture. */
	switch (button) {
	case CHROME_MINIMIZE:
		kl_canvas_line(canvas, x - 5.0f, y + 4.0f, x + 5.0f, y + 4.0f, 1.5f, ink);
		break;
	case CHROME_MAXIMIZE:
		/* A square, or, to give the size back, a square with the edges of another behind it. */
		if (!maximized) {
			kl_canvas_round_border(canvas, x - 5.0f, y - 5.0f, 10.0f, 10.0f, 2.0f, 1.5f, ink);
			break;
		}
		kl_canvas_round_border(canvas, x - 5.0f, y - 2.0f, 8.0f, 8.0f, 1.0f, 1.5f, ink);
		kl_canvas_line(canvas, x - 2.0f, y - 5.0f, x + 6.0f, y - 5.0f, 1.5f, ink);
		kl_canvas_line(canvas, x + 6.0f, y - 5.0f, x + 6.0f, y + 3.0f, 1.5f, ink);
		kl_canvas_line(canvas, x - 2.0f, y - 5.0f, x - 2.0f, y - 2.0f, 1.5f, ink);
		kl_canvas_line(canvas, x + 3.0f, y + 3.0f, x + 6.0f, y + 3.0f, 1.5f, ink);
		break;
	case CHROME_CLOSE:
		kl_canvas_line(canvas, x - 5.0f, y - 5.0f, x + 5.0f, y + 5.0f, 1.5f, ink);
		kl_canvas_line(canvas, x - 5.0f, y + 5.0f, x + 5.0f, y - 5.0f, 1.5f, ink);
		break;
	default:
		break;
	}
}

/* Reports where the leftmost of the window's buttons starts on a bar of a width. */
static int
chrome_buttons_left(
	int width)
{
	/* The buttons with the gaps between them, from the right end. */
	return width - CHROME_BUTTON_EDGE - CHROME_BUTTONS_WIDTH;
}

/* Keeps the rectangle of a widget of the frame being drawn. */
static void
chrome_place(
	struct keiui_chrome *chrome,
	const struct kl_rect *place)
{
	/* A bar with too many widgets keeps no more. */
	if (chrome->place_count >= KEIUI_CHROME_PLACES)
		return;

	/* The next one of the frame. */
	chrome->places[chrome->place_count] = *place;
	chrome->place_count++;
}

/* Asks for what a clicked button stands for. */
static void
chrome_act(
	struct keiui_chrome *chrome,
	enum chrome_button clicked)
{
	struct kl_window *window;
	int maximize;

	/* Each button's request. */
	window = chrome->window;
	switch (clicked) {
	case CHROME_MINIMIZE:
		kl_window_minimize(window);
		break;
	case CHROME_MAXIMIZE:
		/* The other state of the one the window is in. */
		maximize = 1;
		if (window->maximized)
			maximize = 0;
		kl_window_set_maximized(window, maximize);
		break;
	case CHROME_CLOSE:
		/* The program hears it and decides; the library closes nothing itself. */
		(void)keiui_window_push(window, KL_WINDOW_CLOSE);
		break;
	default:
		/* No button was clicked. */
		return;
	}

	/* The request goes out at once. */
	(void)wl_display_flush(window->display);
}

/* Fills the bar's shape with a colour; a rounded one has its bottom corners below the bar, clipped away. */
static void
chrome_ground(
	struct kl_canvas *canvas,
	int width,
	int rounded,
	kl_color color)
{
	struct kl_rect whole;

	/* The rounded top. */
	if (rounded) {
		kl_canvas_round(canvas, 0.0f, 0.0f, (float)width, (float)KEIUI_CHROME_HEIGHT + CHROME_RADIUS, CHROME_RADIUS, color);
		return;
	}

	/* The square one. */
	whole.x = 0;
	whole.y = 0;
	whole.width = width;
	whole.height = KEIUI_CHROME_HEIGHT;
	kl_canvas_fill(canvas, &whole, color);
}

/* Takes a shown bar down, with the window's next frame. */
static void
chrome_hide(
	struct keiui_chrome *chrome)
{
	/* Nothing is on a bar that is not shown. */
	chrome->dirty = 0;
	chrome->place_count = 0U;

	/* Nothing was shown: nothing goes. */
	if (chrome->shown_width == 0U)
		return;

	/* A frame asked of the surface may never come once it is empty. */
	if (chrome->frame != NULL) {
		wl_callback_destroy(chrome->frame);
		chrome->frame = NULL;
	}
	wl_subsurface_set_sync(chrome->subsurface);
	wl_surface_attach(chrome->surface, NULL, 0, 0);
	wl_surface_commit(chrome->surface);
	chrome->shown_width = 0U;
	chrome->shown_top = 0U;
}

/* The compositor took the last bar: a change that waited is drawn now (a library window has no update of its own). */
static void
chrome_frame_done(
	void *data,
	struct wl_callback *callback,
	uint32_t time)
{
	struct keiui_chrome *chrome;

	/* The callback is used up. */
	UNUSED_PARAMETER(time);
	chrome = data;
	wl_callback_destroy(callback);
	chrome->frame = NULL;

	keiui_chrome_draw(chrome);
}
