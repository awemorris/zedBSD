/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The four strips round a floating window of a plain Wayland compositor of
 * Linux that draws no frame (chrome.h): sub-surfaces outside the window
 * geometry that show a soft shadow and take a press that resizes the window.
 * The strips above and below are as wide as the window and its corners, the
 * ones at the sides as high as the window with the bar.  All four draw the
 * shadow of the same rectangle, so that they look like one.  There are none
 * for a maximized, full screen or tiled window, or under the compositor's own
 * frame.
 *
 * A strip whose size or place changed is committed in step with the window's
 * surface (synchronized), a change of colour on its own.  While the window is
 * resized, the strips at the sides are stretched by their viewport instead of
 * being drawn again, and drawn once when the resize ends.  The pictures are
 * at 100 %, which the soft edge does not show.
 */

#include "apps/libkeiland/linux/chrome-private.h"

#include "userland/desktop/libwayland/viewporter-client-protocol.h"

#include <errno.h>
#include <string.h>

/* The corner radius and softness of the shadow, how far it drops below the window, and its alpha over a focused window and another. */
#define EDGE_SHADOW_RADIUS	10.0f
#define EDGE_SHADOW_SOFTNESS	8.0f
#define EDGE_SHADOW_DROP	2
#define EDGE_SHADOW_ACTIVE	90
#define EDGE_SHADOW_INACTIVE	45

static void edge_place(const struct kl_window *window, int index, int top, struct kl_rect *place);
static int edge_show(struct keiui_chrome *chrome, int index, int top);
static int edge_hide(struct keiui_chrome *chrome, int index, int top);
static int edge_surface(struct keiui_chrome *chrome, int index);
static int edge_paint(struct keiui_chrome *chrome, struct keiui_shm_buffer *buffer, const struct kl_rect *place, int top);
static void edge_destroy(struct chrome_edge *edge);

/*
 * Shows, moves, redraws or takes down the strips round the window, as the
 * window is now.  A strip nothing changed for is not committed.
 */
void
keiui_chrome_edges_draw(
	struct keiui_chrome *chrome)
{
	struct kl_window *window;
	int shown;
	int committed;
	int changed;
	int index;
	int top;

	/* Only a floating window the bar frames has strips. */
	window = chrome->window;
	top = (int)keiui_chrome_top(window);
	shown = 1;
	if (top == 0 || chrome->server || window->maximized || window->fullscreen || chrome->tiled)
		shown = 0;

	/* Each strip. */
	committed = 0;
	for (index = 0; index < KEIUI_CHROME_EDGES; index++) {
		if (shown) {
			changed = edge_show(chrome, index, top);
		} else {
			changed = edge_hide(chrome, index, top);
		}
		if (changed)
			committed = 1;
	}

	/* What was committed goes out now. */
	if (committed)
		(void)wl_display_flush(window->display);
}

/*
 * Gives every strip's objects back.
 */
void
keiui_chrome_edges_drop(
	struct keiui_chrome *chrome)
{
	int index;

	/* Each strip. */
	for (index = 0; index < KEIUI_CHROME_EDGES; index++)
		edge_destroy(&chrome->edges[index]);
}

/*
 * Reports whether a surface is one of the window's strips.
 */
int
keiui_chrome_edge_owns(
	const struct keiui_chrome *chrome,
	const struct wl_surface *surface)
{
	int index;

	/* Each strip made. */
	for (index = 0; index < KEIUI_CHROME_EDGES; index++) {
		if (surface != NULL && chrome->edges[index].surface == surface)
			return 1;
	}

	/* Not one of them. */
	return 0;
}

/*
 * Reports which edges a press at a point of a strip resizes the window by, as
 * xdg-shell's resize edges: one edge, two near a corner, none for a surface
 * that is not a strip.  The point is the strip's own.
 */
unsigned
keiui_chrome_edge_at(
	const struct keiui_chrome *chrome,
	const struct wl_surface *surface,
	double x,
	double y)
{
	const struct chrome_edge *edge;
	double across;
	double down;
	double top;
	double width;
	double height;
	unsigned edges;
	int index;

	/* The strip the surface is. */
	for (index = 0; index < KEIUI_CHROME_EDGES; index++) {
		if (surface != NULL && chrome->edges[index].surface == surface)
			break;
	}
	if (index == KEIUI_CHROME_EDGES)
		return KEIUI_EDGE_NONE;

	/* The point in the window's units, whose page starts at 0, 0 with the bar above. */
	edge = &chrome->edges[index];
	across = (double)edge->x + x;
	down = (double)edge->y + y;
	top = (double)keiui_chrome_top(chrome->window);
	width = (double)chrome->window->width;
	height = (double)chrome->window->height;

	/* The strip's own edge, and the other one within a corner's reach. */
	edges = KEIUI_EDGE_NONE;
	switch (index) {
	case KEIUI_STRIP_TOP:
	case KEIUI_STRIP_BOTTOM:
		edges = KEIUI_EDGE_TOP;
		if (index == KEIUI_STRIP_BOTTOM)
			edges = KEIUI_EDGE_BOTTOM;

		/* Near the left or the right end it is a corner. */
		if (across < (double)KEIUI_CHROME_CORNER) {
			edges |= KEIUI_EDGE_LEFT;
		} else if (across >= width - (double)KEIUI_CHROME_CORNER) {
			edges |= KEIUI_EDGE_RIGHT;
		}
		break;
	default:
		edges = KEIUI_EDGE_LEFT;
		if (index == KEIUI_STRIP_RIGHT)
			edges = KEIUI_EDGE_RIGHT;

		/* Near the top or the bottom it is a corner. */
		if (down < -top + (double)KEIUI_CHROME_CORNER) {
			edges |= KEIUI_EDGE_TOP;
		} else if (down >= height - (double)KEIUI_CHROME_CORNER) {
			edges |= KEIUI_EDGE_BOTTOM;
		}
		break;
	}

	/* Reports the edges. */
	return edges;
}

/* Gives the place and size of a strip round a window whose bar is top units high. */
static void
edge_place(
	const struct kl_window *window,
	int index,
	int top,
	struct kl_rect *place)
{
	int width;
	int height;

	/* The page's size, which the bar's height adds to. */
	width = (int)window->width;
	height = (int)window->height;

	/* Above and below, over the corners too. */
	if (index == KEIUI_STRIP_TOP || index == KEIUI_STRIP_BOTTOM) {
		place->x = -KEIUI_CHROME_MARGIN;
		place->y = -top - KEIUI_CHROME_MARGIN;
		if (index == KEIUI_STRIP_BOTTOM)
			place->y = height;
		place->width = width + 2 * KEIUI_CHROME_MARGIN;
		place->height = KEIUI_CHROME_MARGIN;
		return;
	}

	/* The sides, as high as the window with its bar. */
	place->x = -KEIUI_CHROME_MARGIN;
	if (index == KEIUI_STRIP_RIGHT)
		place->x = width;
	place->y = -top;
	place->width = KEIUI_CHROME_MARGIN;
	place->height = height + top;
}

/* Shows a strip where the window is now; 1 when something was committed. */
static int
edge_show(
	struct keiui_chrome *chrome,
	int index,
	int top)
{
	struct chrome_edge *edge;
	struct keiui_shm_buffer *buffer;
	struct kl_rect place;
	int moved;
	int sized;
	int recolored;
	int stale;
	int stretched;
	int painting;
	int error;

	/* Where the strip is, and how it differs from the one shown. */
	edge = &chrome->edges[index];
	edge_place(chrome->window, index, top, &place);
	moved = 0;
	sized = 0;
	recolored = 0;
	stale = 0;
	if (!edge->shown || place.x != edge->x || place.y != edge->y)
		moved = 1;
	if (!edge->shown || place.width != edge->width || place.height != edge->height)
		sized = 1;
	if (!edge->shown || chrome->active != edge->active)
		recolored = 1;
	if (!edge->shown || place.width != edge->buffer_width || place.height != edge->buffer_height)
		stale = 1;

	/* While the window is resized, a side strip is stretched and drawn again at the end. */
	stretched = 0;
	if (chrome->resizing &&
	    edge->shown &&
	    edge->viewport != NULL &&
	    (index == KEIUI_STRIP_LEFT || index == KEIUI_STRIP_RIGHT))
		stretched = 1;
	painting = recolored;
	if (stale && !stretched)
		painting = 1;

	/* Nothing changed. */
	if (!painting && !moved && !sized)
		return 0;

	/* The surface, at the first time. */
	error = edge_surface(chrome, index);
	if (error != 0)
		return 0;

	/* Its picture; with no buffer free the strip is tried again at the next draw. */
	buffer = NULL;
	if (painting) {
		buffer = keiui_chrome_buffer(chrome, edge->buffers, place.width, place.height);
		if (buffer == NULL)
			return 0;
		error = edge_paint(chrome, buffer, &place, top);
		if (error != 0)
			return 0;
	}

	/* A new size or place goes with the window's next frame, a new colour on its own. */
	if (moved || sized) {
		wl_subsurface_set_sync(edge->subsurface);
	} else {
		wl_subsurface_set_desync(edge->subsurface);
	}

	/* The place is the window surface's state, applied with its next commit. */
	if (moved)
		wl_subsurface_set_position(edge->subsurface, place.x, place.y);

	/* The new picture. */
	if (buffer != NULL) {
		wl_surface_attach(edge->surface, buffer->buffer, 0, 0);
		wl_surface_damage_buffer(edge->surface, 0, 0, buffer->width, buffer->height);
		buffer->busy = 1;
		edge->buffer_width = buffer->width;
		edge->buffer_height = buffer->height;
	}

	/* Shown at its size, which a stretched picture fills. */
	if (edge->viewport != NULL && (sized || painting))
		wp_viewport_set_destination(edge->viewport, place.width, place.height);

	wl_surface_commit(edge->surface);
	edge->shown = 1;
	edge->x = place.x;
	edge->y = place.y;
	edge->width = place.width;
	edge->height = place.height;
	edge->active = chrome->active;

	/* Succeeded: the strip was committed. */
	return 1;
}

/* Takes a shown strip down; 1 when something was committed. */
static int
edge_hide(
	struct keiui_chrome *chrome,
	int index,
	int top)
{
	struct chrome_edge *edge;
	struct kl_rect place;

	/* A strip that is not shown stays so. */
	edge = &chrome->edges[index];
	if (!edge->shown)
		return 0;

	/* With the window's next frame when the size changes with it, else on its own. */
	edge_place(chrome->window, index, top, &place);
	if (place.width != edge->width || place.height != edge->height) {
		wl_subsurface_set_sync(edge->subsurface);
	} else {
		wl_subsurface_set_desync(edge->subsurface);
	}

	/* No picture. */
	wl_surface_attach(edge->surface, NULL, 0, 0);
	wl_surface_commit(edge->surface);
	edge->shown = 0;
	edge->buffer_width = 0;
	edge->buffer_height = 0;

	/* Succeeded: the strip was committed. */
	return 1;
}

/* Makes a strip's surface over the window's, once; 0 or an errno value. */
static int
edge_surface(
	struct keiui_chrome *chrome,
	int index)
{
	struct chrome_edge *edge;
	struct kl_window *window;

	/* Made already. */
	edge = &chrome->edges[index];
	if (edge->surface != NULL)
		return 0;

	/* A surface of its own. */
	window = chrome->window;
	edge->surface = wl_compositor_create_surface(window->compositor);
	if (edge->surface == NULL)
		return ENOMEM;

	/* A sub-surface of the window's; its place comes with the first picture. */
	edge->subsurface = wl_subcompositor_get_subsurface(chrome->subcompositor, edge->surface, window->surface);
	if (edge->subsurface == NULL) {
		wl_surface_destroy(edge->surface);
		edge->surface = NULL;
		return ENOMEM;
	}

	/* Its viewport, where the compositor has them (without one a resize draws it again). */
	if (window->viewporter != NULL)
		edge->viewport = wp_viewporter_get_viewport(window->viewporter, edge->surface);

	/* Succeeded: the strip can be shown. */
	return 0;
}

/* Draws the shadow that falls on a strip into its buffer; 0 or an errno value. */
static int
edge_paint(
	struct keiui_chrome *chrome,
	struct keiui_shm_buffer *buffer,
	const struct kl_rect *place,
	int top)
{
	struct kl_canvas canvas;
	kl_color color;
	int alpha;
	int error;

	/* A clear canvas of the strip's own units. */
	memset(buffer->pixels, 0, buffer->size);
	error = kl_canvas_init(&canvas, buffer->pixels, (size_t)buffer->width, buffer->width, buffer->height);
	if (error != 0)
		return error;

	/* A window not focused casts a fainter shadow. */
	alpha = EDGE_SHADOW_ACTIVE;
	if (!chrome->active)
		alpha = EDGE_SHADOW_INACTIVE;
	color = KL_RGBA(0x000000, alpha);

	/* The shadow of the window with its bar, as it falls on this strip. */
	kl_canvas_shadow(&canvas,
			 (float)-place->x,
			 (float)(-top - place->y + EDGE_SHADOW_DROP),
			 (float)chrome->window->width,
			 (float)((int)chrome->window->height + top),
			 EDGE_SHADOW_RADIUS,
			 EDGE_SHADOW_SOFTNESS,
			 color);
	kl_canvas_release(&canvas);

	/* Succeeded: the buffer holds the strip. */
	return 0;
}

/* Gives a strip's objects back (a member not made is NULL). */
static void
edge_destroy(
	struct chrome_edge *edge)
{
	int index;

	/* The viewport goes before its surface. */
	if (edge->viewport != NULL)
		wp_viewport_destroy(edge->viewport);
	edge->viewport = NULL;

	/* So does the sub-surface role. */
	if (edge->subsurface != NULL)
		wl_subsurface_destroy(edge->subsurface);
	edge->subsurface = NULL;

	/* The surface itself. */
	if (edge->surface != NULL)
		wl_surface_destroy(edge->surface);
	edge->surface = NULL;
	edge->shown = 0;

	/* The shared memory of the buffers. */
	for (index = 0; index < KEIUI_CHROME_BUFFERS; index++)
		keiui_shm_free(&edge->buffers[index]);
}
