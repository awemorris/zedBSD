/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The context menus of the layer for a plain Wayland compositor: the service
 * and kl_menu_popup, and the popups that show a menu.  Each level of a menu is
 * an xdg_popup of shared memory that the compositor keeps on the screen as
 * its positioner asks; the first one takes the grab of the press that opened
 * it, so that a click elsewhere closes the menu.  The popups are drawn by
 * menu-paint.c and driven by menu-input.c.  Under Keiland's compositor, or
 * without shared memory, a window has no title bar record and no context menu.
 */

#include "apps/libkeiland/linux/menu-popup.h"

#include "userland/desktop/libwayland/viewporter-client-protocol.h"

#include <errno.h>
#include <pthread.h>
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

/* How far a submenu's anchor is narrowed on each side of its row, so that the submenu overlaps its parent a little. */
#define MENU_SUBMENU_INSET		4

/* A connection's menu service, which this layer needs nothing of but its being there. */
struct kl_menu_service {
	struct wl_display *display;
};

/*
 * The menu states of the process's windows, linked through their next members
 * from their creation to their destruction, so that a menu destroyed can be
 * closed where it is open.  Windows of several threads share it, under
 * menus_list_lock; a menu itself is used by the thread of its window.
 */
static struct keiui_menus *menus_list;

/* Guards menus_list and the records' next members; held only to walk or change the list. */
static pthread_mutex_t menus_list_lock = PTHREAD_MUTEX_INITIALIZER;

static int menus_open(struct keiui_menus *menus, uint32_t parent, struct xdg_surface *parent_role, const struct kl_rect *anchor, uint32_t serial);
static int menus_surface(struct keiui_menus *menus, struct menu_popup *popup, struct xdg_surface *parent_role, struct xdg_positioner *positioner);
static void menus_popup_close(struct keiui_menus *menus, struct menu_popup *popup);
static void menus_retire(struct keiui_menus *menus, struct wl_surface *surface);
static void menus_size(const struct keiui_menus *menus, uint32_t parent, int *width, int *height);
static int menus_measure(void *context, const char *text);
static void menus_relayout(struct keiui_menus *menus);
static int menus_clamp(int value, int last);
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
 * Opens the connection's menu service; a window without a title bar record
 * still refuses its menus with ENOTSUP.
 */
struct kl_menu_service *
kl_menu_service_open(
	struct wl_display *display)
{
	struct kl_menu_service *service;

	/* The record. */
	service = calloc(1, sizeof(*service));
	if (service == NULL) {
		errno = ENOMEM;
		return NULL;
	}

	/* Succeeded: the service of the connection. */
	service->display = display;
	return service;
}

/*
 * Closes a menu service; the menus made from it stay.
 */
void
kl_menu_service_close(
	struct kl_menu_service *service)
{
	/* The record alone. */
	free(service);
}

/*
 * Opens a menu as a context menu at a point of a window's surface, for a
 * press of the window's seat; a context menu already open on the window is
 * closed first.  NULL with errno set: ENOTSUP for a window without a title
 * bar record, EINVAL without a listener or a row to show, ENOMEM.
 */
struct kl_context_menu *
kl_menu_popup(
	struct kl_menu_service *service,
	struct kl_menu *menu,
	struct wl_surface *surface,
	int32_t x,
	int32_t y,
	struct wl_seat *seat,
	uint32_t serial,
	const struct kl_context_menu_listener *listener,
	void *data)
{
	struct keiui_chrome *chrome;
	struct keiui_menus *menus;
	struct kl_context_menu *context;
	struct kl_window *window;
	const struct menu_item *first;
	struct kl_rect anchor;
	int top;
	int error;

	/* The window's own seat takes the grab. */
	UNUSED_PARAMETER(service);
	UNUSED_PARAMETER(seat);

	/* A menu, a surface and who hears of the choice. */
	if (menu == NULL || surface == NULL || listener == NULL) {
		errno = EINVAL;
		return NULL;
	}

	/* Only a window the layer draws on has popups of the layer. */
	chrome = keiui_chrome_find_surface(surface);
	if (chrome == NULL) {
		errno = ENOTSUP;
		return NULL;
	}

	/* A popup needs the window's role, the shell and a seat. */
	window = chrome->window;
	if (window->role == NULL || window->shell == NULL || window->seat == NULL) {
		errno = ENOTSUP;
		return NULL;
	}

	/* The window's menu state, made at its first context menu. */
	if (chrome->menus == NULL) {
		chrome->menus = keiui_menus_create(chrome);
		if (chrome->menus == NULL) {
			errno = ENOMEM;
			return NULL;
		}
	}
	menus = chrome->menus;

	/* A context menu still open is closed, and the program told. */
	keiui_menus_finish(menus);
	(void)keiui_menus_detach(menus);

	/* A menu with nothing to show opens nothing. */
	first = keiui_menu_next(menu, KL_MENU_ROOT, NULL);
	if (first == NULL) {
		errno = EINVAL;
		return NULL;
	}

	/* The context menu the program holds. */
	context = calloc(1, sizeof(*context));
	if (context == NULL) {
		errno = ENOMEM;
		return NULL;
	}
	context->listener = listener;
	context->data = data;
	context->menus = menus;
	menus->menu = menu;
	menus->context = context;
	menus->changes = menu->changes;

	/* The press's point, under the bar, inside the window's geometry. */
	top = (int)keiui_chrome_top(window);
	anchor.x = menus_clamp(x, (int)window->width - 1);
	anchor.y = menus_clamp(y + top, (int)window->height + top - 1);
	anchor.width = 1;
	anchor.height = 1;

	/* The pointer is known to be there, and has not moved since. */
	menus->known = 1;
	menus->seen_x = anchor.x;
	menus->seen_y = anchor.y;
	menus->open_x = anchor.x;
	menus->open_y = anchor.y;
	menus->moved = 0;
	menus->opened_us = kl_clock_us();

	/* The first level, with the press's grab. */
	error = menus_open(menus, KL_MENU_ROOT, window->role, &anchor, serial);
	if (error != 0) {
		menus->menu = NULL;
		menus->context = NULL;
		free(context);
		errno = error;
		return NULL;
	}

	/* Succeeded: the menu shows once the compositor configures it. */
	return context;
}

/*
 * Destroys a context menu; one still open closes without telling.
 */
void
kl_context_menu_destroy(
	struct kl_context_menu *context_menu)
{
	/* No context menu, nothing to destroy. */
	if (context_menu == NULL)
		return;

	/* Its popups go first. */
	if (context_menu->menus != NULL)
		(void)keiui_menus_detach(context_menu->menus);

	free(context_menu);
}

/*
 * Makes the menu state of a window, with no menu open; NULL without memory.
 */
struct keiui_menus *
keiui_menus_create(
	struct keiui_chrome *chrome)
{
	struct keiui_menus *menus;

	/* The record, with the pointer over none of its popups. */
	menus = calloc(1, sizeof(*menus));
	if (menus == NULL)
		return NULL;
	menus->chrome = chrome;
	menus->over = -1;

	/* The process's list has it. */
	(void)pthread_mutex_lock(&menus_list_lock);

	menus->next = menus_list;
	menus_list = menus;

	(void)pthread_mutex_unlock(&menus_list_lock);

	/* Succeeded: ready for a context menu. */
	return menus;
}

/*
 * Gives a window's menu state back: an open menu closes without telling, and
 * the surfaces kept for a sync's answer go now.
 */
void
keiui_menus_destroy(
	struct keiui_menus *menus)
{
	struct keiui_menus **link;
	struct menu_closing *closing;

	/* The popups go first. */
	(void)keiui_menus_detach(menus);

	/* No answer is waited for any more: the callback first, so that a late one finds no record. */
	while (menus->closing != NULL) {
		closing = menus->closing;
		menus->closing = closing->next;
		wl_callback_destroy(closing->sync);
		wl_surface_destroy(closing->surface);
		free(closing);
	}

	/* The process's list no longer finds it. */
	(void)pthread_mutex_lock(&menus_list_lock);

	for (link = &menus_list; *link != NULL; link = &(*link)->next) {
		if (*link == menus) {
			*link = menus->next;
			break;
		}
	}

	(void)pthread_mutex_unlock(&menus_list_lock);

	free(menus);
}

/*
 * Lays the popups out again after a change of the menu, and draws the ones
 * that are to be drawn.
 */
void
keiui_menus_update(
	struct keiui_menus *menus)
{
	unsigned level;

	/* A change of the menu shown; it may close the menu altogether. */
	if (menus->menu != NULL && menus->menu->changes != menus->changes)
		menus_relayout(menus);

	/* Each popup that waits for a drawing. */
	for (level = 0U; level < menus->depth; level++)
		keiui_menu_paint(&menus->popups[level]);
}

/*
 * Reports whether a surface is one of the window's popups, open or closed and
 * not yet destroyed.
 */
int
keiui_menus_owns(
	const struct keiui_menus *menus,
	const struct wl_surface *surface)
{
	const struct menu_closing *closing;
	unsigned level;

	/* No surface is none of them. */
	if (surface == NULL)
		return 0;

	/* An open popup's. */
	for (level = 0U; level < menus->depth; level++) {
		if (menus->popups[level].surface == surface)
			return 1;
	}

	/* A closed one's, kept for the sync. */
	for (closing = menus->closing; closing != NULL; closing = closing->next) {
		if (closing->surface == surface)
			return 1;
	}

	/* Another surface. */
	return 0;
}

/*
 * Closes the popups from a level on, the deepest first, as the protocol asks.
 */
void
keiui_menus_close(
	struct keiui_menus *menus,
	unsigned level)
{
	struct menu_popup *popup;

	/* Nothing is open there. */
	if (menus->depth <= level)
		return;

	/* Each popup, from the last one opened. */
	while (menus->depth > level) {
		menus->depth--;
		popup = &menus->popups[menus->depth];
		if (menus->over == (int)menus->depth)
			menus->over = -1;
		menus_popup_close(menus, popup);
	}

	(void)wl_display_flush(menus->chrome->window->display);
}

/*
 * Opens the submenu of an item of a level, closing the deeper popups; one
 * already open stays.
 */
void
keiui_menus_open_child(
	struct keiui_menus *menus,
	unsigned level,
	uint32_t id)
{
	const struct menu_popup *popup;
	const struct menu_item *first;
	struct kl_rect anchor;
	int top;

	/* The submenu is open already. */
	if (menus->depth > level + 1U && menus->popups[level + 1U].parent == id)
		return;

	/* Another submenu goes, and nothing opens past the last level or for a submenu without a row. */
	keiui_menus_close(menus, level + 1U);
	if (menus->depth >= MENU_LEVELS)
		return;
	first = keiui_menu_next(menus->menu, id, NULL);
	if (first == NULL)
		return;

	/* The row of the item, narrowed and reaching up by the top space, so that the first rows of both line up. */
	popup = &menus->popups[level];
	top = keiui_menu_row_top(menus->menu, popup->parent, id);
	if (top < 0)
		return;
	anchor.x = MENU_SUBMENU_INSET;
	anchor.width = popup->width - 2 * MENU_SUBMENU_INSET;
	anchor.y = top - popup->scroll - MENU_PAD;
	anchor.height = MENU_ROW + MENU_PAD;

	/* Kept inside the parent's geometry, as the protocol asks. */
	if (anchor.y < 0) {
		anchor.height += anchor.y;
		anchor.y = 0;
	}
	if (anchor.y + anchor.height > popup->height)
		anchor.height = popup->height - anchor.y;
	if (anchor.height < 1) {
		anchor.y = popup->height - 1;
		anchor.height = 1;
	}

	/* A popup the compositor refuses memory for is simply not there. */
	(void)menus_open(menus, id, popup->role, &anchor, 0U);
}

/*
 * Closes every popup and hands over the context menu that was open, which
 * names them no more; NULL when none was open.
 */
struct kl_context_menu *
keiui_menus_detach(
	struct keiui_menus *menus)
{
	struct kl_context_menu *context;

	/* The popups go. */
	keiui_menus_close(menus, 0U);

	/* The menu is no longer shown, and the context menu is on its own. */
	context = menus->context;
	menus->context = NULL;
	menus->menu = NULL;
	if (context != NULL)
		context->menus = NULL;

	/* Succeeded: what was open. */
	return context;
}

/*
 * Closes an open menu and tells the program that it closed, as the last thing:
 * the program may destroy the context menu and open another.
 */
void
keiui_menus_finish(
	struct keiui_menus *menus)
{
	struct kl_context_menu *context;

	/* What was open, if anything. */
	context = keiui_menus_detach(menus);
	if (context == NULL || context->listener->done == NULL)
		return;

	context->listener->done(context->data, context);
}

/*
 * Closes the popups of a menu that is being destroyed, without telling, and
 * forgets it where a window's place for a menu holds it.
 */
void
keiui_menus_forget(
	const struct kl_menu *menu)
{
	struct keiui_menus *menus;

	/* Each window that shows it; closing one takes the menu from it. */
	for (;;) {
		(void)pthread_mutex_lock(&menus_list_lock);

		for (menus = menus_list; menus != NULL; menus = menus->next) {
			if (menus->menu == menu)
				break;
		}

		(void)pthread_mutex_unlock(&menus_list_lock);

		/* None shows it any more. */
		if (menus == NULL)
			break;

		(void)keiui_menus_detach(menus);
	}

	/* Nor does a window's place for a menu keep it. */
	keiui_window_menus_forget(menu);
}

/*
 * Opens the popup of one parent's items at an anchor of the popup or window
 * it belongs to; the first level takes the grab of the press's serial.
 * Returns 0 or an errno value.
 */
static int
menus_open(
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
	menus_size(menus, parent, &popup->wanted, &popup->full);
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

/* Takes a popup down: its roles, its picture and its buffers; the surface waits for a sync. */
static void
menus_popup_close(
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
}

/* Measures the size the popup of a parent asks for, with the bar's font. */
static void
menus_size(
	const struct keiui_menus *menus,
	uint32_t parent,
	int *width,
	int *height)
{
	keiui_menu_size(menus->menu, parent, menus_measure, menus->chrome, width, height);
}

/* Measures the width of a text in the menu's font. */
static int
menus_measure(
	void *context,
	const char *text)
{
	struct keiui_chrome *chrome;
	size_t length;
	int width;

	/* The bar's fonts are the menu's. */
	chrome = context;
	length = strlen(text);
	width = kl_text_width(&chrome->text, text, length, MENU_TEXT_SIZE, 0);

	/* Succeeded: the width in logical units. */
	return width;
}

/*
 * Shows a changed menu: popups of the same size are drawn again; a level whose
 * size changed, or whose submenu went, closes with the deeper ones, and a
 * change of the first level's size closes the menu.
 */
static void
menus_relayout(
	struct keiui_menus *menus)
{
	struct menu_popup *popup;
	const struct menu_item *item;
	unsigned level;
	int selectable;
	int width;
	int height;
	int top;

	/* The change is taken. */
	menus->changes = menus->menu->changes;

	/* Each level from the first. */
	for (level = 0U; level < menus->depth; level++) {
		popup = &menus->popups[level];

		/* A submenu whose item went, or can no longer be chosen, closes. */
		if (level > 0U) {
			item = keiui_menu_find(menus->menu, popup->parent);
			selectable = 0;
			if (item != NULL && item->type == KL_MENU_ITEM_SUBMENU)
				selectable = keiui_menu_selectable(item);
			if (!selectable) {
				keiui_menus_close(menus, level);
				return;
			}
		}

		/* Another size cannot be shown in the popup that is there. */
		menus_size(menus, popup->parent, &width, &height);
		if (width != popup->wanted || height != popup->full) {
			if (level == 0U) {
				keiui_menus_finish(menus);
				return;
			}
			keiui_menus_close(menus, level);
			return;
		}

		/* A row selected that can no longer be chosen is not selected. */
		top = keiui_menu_row_top(menus->menu, popup->parent, popup->selected);
		if (top < 0) {
			popup->selected = 0U;
		} else {
			item = keiui_menu_find(menus->menu, popup->selected);
			selectable = keiui_menu_selectable(item);
			if (!selectable)
				popup->selected = 0U;
		}

		popup->dirty = 1U;
	}
}

/* Keeps a coordinate between 0 and the last one there is (0 when there is none). */
static int
menus_clamp(
	int value,
	int last)
{
	/* The far end first, so that an empty range gives 0. */
	if (value > last)
		value = last;
	if (value < 0)
		value = 0;

	/* Succeeded: the coordinate inside. */
	return value;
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

	/* The scroll stays within a height the compositor made smaller. */
	popup->scroll = keiui_menu_scroll(popup->menus->menu, popup->parent, 0U, popup->scroll, popup->full, popup->height);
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

	/* Off the list it waits on. */
	closing = data;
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
