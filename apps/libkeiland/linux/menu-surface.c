/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The surfaces of the popups of a context menu of the layer for a plain
 * Wayland compositor.  Each level of a menu is an xdg_popup that the
 * compositor keeps on the screen as its positioner asks; the first one takes
 * the grab of the press that opened it, so that a click on another program
 * closes the menu.  A closed popup's surface is kept until the compositor has
 * answered a sync, so that the events its closing caused still name it.
 */

#include "apps/libkeiland/linux/menu-popup.h"

#include "userland/desktop/libwayland/viewporter-client-protocol.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* Marks a parameter a function here has no use for. */
#define UNUSED_PARAMETER(name)	((void)(name))

/* Values referenced: xdg-shell's xdg_positioner anchor, gravity and constraint_adjustment. */
#define MENU_ANCHOR_BOTTOM_LEFT		6U
#define MENU_ANCHOR_TOP_RIGHT		7U
#define MENU_GRAVITY_BOTTOM_RIGHT	8U
#define MENU_SLIDE_X			1U
#define MENU_SLIDE_Y			2U
#define MENU_FLIP_X			4U
#define MENU_FLIP_Y			8U
#define MENU_RESIZE_Y			32U

static int menus_surface(struct keiui_menus *menus, struct menu_popup *popup, struct xdg_surface *parent_role, struct xdg_positioner *positioner);
static void menus_retire(struct keiui_menus *menus, struct wl_surface *surface);
static void menus_surface_configure(void *data, struct xdg_surface *surface, uint32_t serial);
static void menus_popup_configure(void *data, struct xdg_popup *object, int32_t x, int32_t y, int32_t width, int32_t height);
static void menus_popup_done(void *data, struct xdg_popup *object);
static void menus_popup_repositioned(void *data, struct xdg_popup *object, uint32_t token);
static void menus_closed(void *data, struct wl_callback *callback, uint32_t serial);

/* What a popup's xdg_surface tells: that a configure is complete. */
static const struct xdg_surface_listener menus_surface_listener = {
	menus_surface_configure
};

/* What the popup itself tells: its place and size, and that the compositor dismissed it. */
static const struct xdg_popup_listener menus_popup_listener = {
	menus_popup_configure,
	menus_popup_done,
	menus_popup_repositioned
};

/* The answer of the sync a closed popup's surface waits for. */
static const struct wl_callback_listener menus_closed_listener = {
	menus_closed
};

/*
 * Opens the popup of one parent's items at an anchor of the popup or window
 * it belongs to; the first level takes the grab of the press's serial.
 * Returns 0 or an errno value.
 */
int
keiui_menu_surface_open(
	struct keiui_menus *menus,
	uint32_t parent,
	struct xdg_surface *parent_role,
	const struct kl_rect *anchor,
	uint32_t serial)
{
	struct menu_popup *popup;
	struct kl_window *window;
	struct xdg_positioner *positioner;
	uint32_t anchor_edge;
	uint32_t adjustment;
	int error;

	/* A clean record at the next level, of the size its rows ask for. */
	window = menus->chrome->window;
	popup = &menus->popups[menus->depth];
	memset(popup, 0, sizeof(*popup));
	popup->menus = menus;
	popup->parent = parent;
	keiui_menus_size(menus, parent, &popup->wanted, &popup->full);
	popup->width = popup->wanted;
	popup->height = popup->full;

	/* The first level hangs from the press, a submenu from the side of its row. */
	anchor_edge = MENU_ANCHOR_BOTTOM_LEFT;
	adjustment = MENU_FLIP_Y;
	if (menus->depth > 0U) {
		anchor_edge = MENU_ANCHOR_TOP_RIGHT;
		adjustment = MENU_FLIP_X;
	}
	adjustment |= MENU_SLIDE_X | MENU_SLIDE_Y | MENU_RESIZE_Y;

	/* Where the compositor may put it. */
	positioner = xdg_wm_base_create_positioner(window->shell);
	if (positioner == NULL)
		return ENOMEM;
	xdg_positioner_set_size(positioner, popup->width, popup->height);
	xdg_positioner_set_anchor_rect(positioner, anchor->x, anchor->y, anchor->width, anchor->height);
	xdg_positioner_set_anchor(positioner, anchor_edge);
	xdg_positioner_set_gravity(positioner, MENU_GRAVITY_BOTTOM_RIGHT);
	xdg_positioner_set_constraint_adjustment(positioner, adjustment);

	/* The surface and its roles. */
	error = menus_surface(menus, popup, parent_role, positioner);
	xdg_positioner_destroy(positioner);
	if (error != 0)
		return error;

	/* The shadow is outside the geometry. */
	xdg_surface_set_window_geometry(popup->role, MENU_MARGIN, MENU_MARGIN, popup->width, popup->height);

	/* A click outside the first level, on another program too, closes the menu; the grab goes before the first commit. */
	if (menus->depth == 0U)
		xdg_popup_grab(popup->popup, window->seat, serial);

	/* The first commit, without a buffer, asks for the configure. */
	wl_surface_commit(popup->surface);
	menus->depth++;
	(void)wl_display_flush(window->display);

	/* Succeeded: the popup is on its way. */
	return 0;
}

/*
 * Takes a popup down: its roles, its picture and its buffers; the surface
 * waits for a sync.
 */
void
keiui_menu_surface_close(
	struct keiui_menus *menus,
	struct menu_popup *popup)
{
	int index;

	/* The roles before the surface, and the viewport with them. */
	xdg_popup_destroy(popup->popup);
	xdg_surface_destroy(popup->role);
	if (popup->viewport != NULL)
		wp_viewport_destroy(popup->viewport);

	/* An empty commit takes the picture off the screen. */
	wl_surface_attach(popup->surface, NULL, 0, 0);
	wl_surface_commit(popup->surface);

	/* The shared memory. */
	for (index = 0; index < MENU_BUFFERS; index++)
		keiui_shm_free(&popup->buffers[index]);

	menus_retire(menus, popup->surface);
}

/*
 * Destroys at once the surfaces that wait for a sync's answer, when the
 * window goes.
 */
void
keiui_menu_surface_forget(
	struct keiui_menus *menus)
{
	struct menu_closing *closing;

	/* The callback first, so that a late answer finds no record. */
	while (menus->closing != NULL) {
		closing = menus->closing;
		menus->closing = closing->next;
		wl_callback_destroy(closing->sync);
		wl_surface_destroy(closing->surface);
		free(closing);
	}
}

/* Makes a popup's surface, xdg_surface, xdg_popup and viewport; 0 or an errno value, with nothing left behind. */
static int
menus_surface(
	struct keiui_menus *menus,
	struct menu_popup *popup,
	struct xdg_surface *parent_role,
	struct xdg_positioner *positioner)
{
	struct kl_window *window;
	int status;

	/* The surface. */
	window = menus->chrome->window;
	popup->surface = wl_compositor_create_surface(window->compositor);
	if (popup->surface == NULL)
		return ENOMEM;

	/* Its xdg_surface, whose configures are heard. */
	popup->role = xdg_wm_base_get_xdg_surface(window->shell, popup->surface);
	if (popup->role == NULL) {
		wl_surface_destroy(popup->surface);
		return ENOMEM;
	}
	status = xdg_surface_add_listener(popup->role, &menus_surface_listener, popup);
	if (status != 0) {
		xdg_surface_destroy(popup->role);
		wl_surface_destroy(popup->surface);
		return EINVAL;
	}

	/* The popup role under its parent. */
	popup->popup = xdg_surface_get_popup(popup->role, parent_role, positioner);
	if (popup->popup == NULL) {
		xdg_surface_destroy(popup->role);
		wl_surface_destroy(popup->surface);
		return ENOMEM;
	}
	status = xdg_popup_add_listener(popup->popup, &menus_popup_listener, popup);
	if (status != 0) {
		xdg_popup_destroy(popup->popup);
		xdg_surface_destroy(popup->role);
		wl_surface_destroy(popup->surface);
		return EINVAL;
	}

	/* Its viewport, where the compositor has them (without one it is drawn at 100 %). */
	if (window->viewporter != NULL)
		popup->viewport = wp_viewporter_get_viewport(window->viewporter, popup->surface);

	/* Succeeded: the popup's objects are made. */
	return 0;
}

/* Keeps a closed popup's surface until the compositor has answered a sync; without memory it goes at once. */
static void
menus_retire(
	struct keiui_menus *menus,
	struct wl_surface *surface)
{
	struct menu_closing *closing;
	int status;

	/* The record of the wait. */
	closing = calloc(1, sizeof(*closing));
	if (closing == NULL) {
		wl_surface_destroy(surface);
		return;
	}

	/* The sync, whose answer comes after the events the closing caused. */
	closing->sync = wl_display_sync(menus->chrome->window->display);
	if (closing->sync == NULL) {
		wl_surface_destroy(surface);
		free(closing);
		return;
	}
	status = wl_callback_add_listener(closing->sync, &menus_closed_listener, closing);
	if (status != 0) {
		wl_callback_destroy(closing->sync);
		wl_surface_destroy(surface);
		free(closing);
		return;
	}

	/* Kept with the window's menu state. */
	closing->menus = menus;
	closing->surface = surface;
	closing->next = menus->closing;
	menus->closing = closing;

	/* Until the answer is taken at an update, the keyboard's moves are the menu's. */
	menus->settling++;
}

/* A configure of a popup is complete: it is acknowledged and the popup drawn. */
static void
menus_surface_configure(
	void *data,
	struct xdg_surface *surface,
	uint32_t serial)
{
	struct menu_popup *popup;
	struct kl_window *window;
	struct wl_region *region;

	popup = data;
	window = popup->menus->chrome->window;
	xdg_surface_ack_configure(surface, serial);

	/* The geometry again: a compositor takes one sent before the first picture for empty. */
	xdg_surface_set_window_geometry(surface, MENU_MARGIN, MENU_MARGIN, popup->width, popup->height);

	/* A press on the shadow goes past the popup. */
	region = wl_compositor_create_region(window->compositor);
	if (region != NULL) {
		wl_region_add(region, MENU_MARGIN, MENU_MARGIN, popup->width, popup->height);
		wl_surface_set_input_region(popup->surface, region);
		wl_region_destroy(region);
	}

	/* Drawn, or at the next update when both buffers are the compositor's. */
	popup->configured = 1U;
	popup->dirty = 1U;
	keiui_menu_paint(popup);
}

/* The compositor says where a popup is, from its parent's geometry, and how large. */
static void
menus_popup_configure(
	void *data,
	struct xdg_popup *object,
	int32_t x,
	int32_t y,
	int32_t width,
	int32_t height)
{
	struct menu_popup *popup;
	const struct menu_popup *parent;
	unsigned level;

	UNUSED_PARAMETER(object);

	/* A submenu's place is counted from the window's geometry through its parents'. */
	popup = data;
	popup->x = x;
	popup->y = y;
	level = (unsigned)(popup - popup->menus->popups);
	if (level > 0U) {
		parent = &popup->menus->popups[level - 1U];
		popup->x += parent->x;
		popup->y += parent->y;
	}

	/* A size left open keeps the one there is. */
	if (width > 0)
		popup->width = width;
	if (height > 0)
		popup->height = height;

	/* The scroll stays within a height the compositor made smaller, with a row selected by a key in sight. */
	popup->scroll = keiui_menu_scroll(popup->menus->menu, popup->parent, popup->selected, popup->scroll, popup->full, popup->height);
}

/* The compositor dismissed the menu: a press on another program, or it was refused. */
static void
menus_popup_done(
	void *data,
	struct xdg_popup *object)
{
	struct menu_popup *popup;

	UNUSED_PARAMETER(object);

	popup = data;
	keiui_menus_finish(popup->menus);
}

/* No popup is repositioned, so nothing answers one. */
static void
menus_popup_repositioned(
	void *data,
	struct xdg_popup *object,
	uint32_t token)
{
	UNUSED_PARAMETER(data);
	UNUSED_PARAMETER(object);
	UNUSED_PARAMETER(token);
}

/* The compositor has taken the closing of a popup: its surface goes now. */
static void
menus_closed(
	void *data,
	struct wl_callback *callback,
	uint32_t serial)
{
	struct menu_closing *closing;
	struct menu_closing **link;

	UNUSED_PARAMETER(serial);

	/* Taken at the next update. */
	closing = data;
	closing->menus->settled++;

	/* Off the list it waits on. */
	for (link = &closing->menus->closing; *link != NULL; link = &(*link)->next) {
		if (*link == closing) {
			*link = closing->next;
			break;
		}
	}

	wl_callback_destroy(callback);
	wl_surface_destroy(closing->surface);
	free(closing);
}
