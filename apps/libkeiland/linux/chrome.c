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
 * compositor takes them.
 */

#include "apps/libkeiland/linux/chrome-private.h"

#include "userland/desktop/libkeiland/ui/window-scale.h"
#include "userland/desktop/libwayland/viewporter-client-protocol.h"

#include <errno.h>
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

/* Values referenced: wayland-protocols xdg-decoration (mode server_side) and xdg-shell (toplevel states tiled_left to tiled_bottom). */
#define CHROME_DECORATION_SERVER	2U
#define CHROME_STATE_TILED_FIRST	5U
#define CHROME_STATE_TILED_LAST		8U

static int chrome_keiland(struct kl_window *window);
static int chrome_subcompositor(struct keiui_chrome *chrome);
static void chrome_destroy(struct keiui_chrome *chrome);
static int chrome_surface(struct keiui_chrome *chrome);
static unsigned chrome_scale(const struct keiui_chrome *chrome);
static struct keiui_shm_buffer *chrome_buffer(struct keiui_chrome *chrome, int width, int height);
static int chrome_paint(struct keiui_chrome *chrome, struct keiui_shm_buffer *buffer, unsigned scale);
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

	/* Focused, and tiled to any edge. */
	chrome->active = 0;
	chrome->tiled = 0;
	state = states->data;
	count = states->size / sizeof(uint32_t);
	for (index = 0; index < count; index++) {
		if (state[index] == XDG_TOPLEVEL_STATE_ACTIVATED)
			chrome->active = 1;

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
 * Takes no input device: the bar only shows.
 */
void
keiui_chrome_seat(
	struct kl_window *window,
	struct wl_seat *seat,
	uint32_t capabilities)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(seat);
	UNUSED_PARAMETER(capabilities);
}

/*
 * Reports whether a surface is the window's bar, which a compositor may give
 * the keys and the text input.
 */
int
keiui_chrome_owns(
	struct kl_window *window,
	const struct wl_surface *surface)
{
	/* No bar, no surface, or another's. */
	if (window->chrome == NULL || surface == NULL)
		return 0;

	/* Another surface of the window's. */
	if (surface != window->chrome->surface)
		return 0;

	/* The bar's. */
	return 1;
}

/*
 * Takes no input: every one is the program's.
 */
int
keiui_chrome_take(
	struct kl_window *window,
	const struct kl_window_event *event)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(event);

	/* The program's. */
	return 0;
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
	uint32_t top;
	uint32_t outer;
	uint32_t height;
	unsigned scale;

	/* A window with a bar that has had its first configure. */
	chrome = window->chrome;
	if (chrome == NULL || !window->configured)
		return;

	/* A bar that came or went without a configure: the window keeps its outer size. */
	top = keiui_chrome_top(window);
	if (top != chrome->content_top) {
		outer = window->height + chrome->content_top;
		height = 1U;
		if (outer > top)
			height = outer - top;

		/* The page takes the new height. */
		chrome->content_top = top;
		chrome->dirty = 1;
		keiui_window_content(window, window->width, height);
	}

	/* A screen of another scale draws it again. */
	if (chrome->shown_width != 0U) {
		scale = chrome_scale(chrome);
		if (scale != chrome->shown_scale)
			chrome->dirty = 1;
	}

	keiui_chrome_draw(chrome);
}

/*
 * Reports that the bar never holds the text input.
 */
int
keiui_chrome_held(
	struct kl_window *window)
{
	UNUSED_PARAMETER(window);

	/* The program has it. */
	return 0;
}

/*
 * Reports the height the bar takes over the window: none without a bar, in
 * full screen, or when the compositor frames the window.
 */
uint32_t
keiui_chrome_top(
	const struct kl_window *window)
{
	/* No bar for these. */
	if (window->chrome == NULL ||
	    window->fullscreen ||
	    window->chrome->server)
		return 0U;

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
	uint32_t top;
	unsigned scale;
	int resized;
	int error;
	int status;

	/* Something to draw, for a window with a size. */
	window = chrome->window;
	if (!chrome->dirty || window->width == 0U)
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
	scale = chrome_scale(chrome);
	buffer = chrome_buffer(chrome, (int)keiui_scale_pixels(window->width, scale), (int)keiui_scale_pixels(top, scale));
	if (buffer == NULL) {
		chrome->dirty = 1;
		return;
	}

	/* The picture. */
	error = chrome_paint(chrome, buffer, scale);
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

	/* The widgets' state and the fonts. */
	kl_ui_destroy(chrome->ui);
	kl_text_close(&chrome->text);
	free(chrome);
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
 * Reports the scale the bar's pixels are drawn at (120ths): the one the
 * compositor prefers for the window's surface, else the whole scale of the
 * screen the window is on, else 100 %.
 */
static unsigned
chrome_scale(
	const struct keiui_chrome *chrome)
{
	const struct kl_window *window;
	const struct keiui_output *screen;
	uint64_t latest;
	unsigned index;
	unsigned scale;

	/* Only a viewport shows pixels of another size than the units. */
	window = chrome->window;
	if (chrome->viewport == NULL)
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

/* Finds a buffer of the bar the compositor has given back, remade at the size when it differs; NULL when none is free or none can be made. */
static struct keiui_shm_buffer *
chrome_buffer(
	struct keiui_chrome *chrome,
	int width,
	int height)
{
	struct keiui_shm_buffer *buffer;
	int index;
	int error;

	/* The first free one. */
	for (index = 0; index < KEIUI_CHROME_BUFFERS; index++) {
		buffer = &chrome->buffers[index];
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

/* Draws the bar into a buffer: its ground, the line under it and the title; 0 or an errno value. */
static int
chrome_paint(
	struct keiui_chrome *chrome,
	struct keiui_shm_buffer *buffer,
	unsigned scale)
{
	struct kl_canvas canvas;
	const struct kl_theme *theme;
	struct kl_rect line;
	size_t length;
	kl_color ink;
	int width;
	int rounded;
	int text_width;
	int x;
	int baseline;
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

	/* The ground: rounded at the top of a floating window; a window not focused is tinted as a sidebar (over the ground, which the tint alone would let show through). */
	rounded = 0;
	if (!chrome->window->maximized && !chrome->tiled)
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

	/* The title in the middle, or from the left margin when it does not fit, cut with an ellipsis. */
	length = strlen(chrome->title);
	text_width = kl_text_width(&chrome->text, chrome->title, length, CHROME_TITLE_SIZE, 1);
	x = (width - text_width) / 2;
	if (x < CHROME_TITLE_MARGIN)
		x = CHROME_TITLE_MARGIN;

	/* The baseline in the middle of the bar, and the title up to the right margin. */
	baseline = kl_text_center(CHROME_TITLE_SIZE, 0, KEIUI_CHROME_HEIGHT);
	(void)kl_text_draw_fit(&chrome->text, &canvas, x, baseline, chrome->title, CHROME_TITLE_SIZE, 1, width - x - CHROME_TITLE_MARGIN, ink);
	kl_canvas_release(&canvas);

	/* Succeeded: the buffer holds the bar. */
	return 0;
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
	/* Nothing was shown: nothing goes. */
	chrome->dirty = 0;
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
