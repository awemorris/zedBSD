/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The context menus of the layer for a plain Wayland compositor: the service
 * and kl_menu_popup, and what one window's menu shows.  Each level of a menu
 * is a popup (its surface and roles are menu-surface.c's), drawn by
 * menu-paint.c and driven by menu-input.c.  While a menu is open the window's
 * text input is off, so that a letter chooses a row and composes nothing; and
 * the keyboard moving to the popups and back is not told to the program, only
 * a focus lost for good, once the popups are gone.  Under Keiland's compositor, or
 * without shared memory, a window has no title bar record and no context menu.
 */

#include "apps/libkeiland/linux/menu-popup.h"

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

/* Marks a parameter a function here has no use for. */
#define UNUSED_PARAMETER(name)	((void)(name))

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

static int menus_measure(void *context, const char *text);
static int menus_relayout(struct keiui_menus *menus);
static int menus_clamp(int value, int last);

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

	/* A box of the bar being edited is left first: the menu borrows the text input it has. */
	if (chrome->editing)
		keiui_chrome_edit_end(chrome, KL_TEXT_LEFT);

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
	error = keiui_menu_surface_open(menus, KL_MENU_ROOT, window->role, &anchor, serial);
	if (error != 0) {
		menus->menu = NULL;
		menus->context = NULL;
		free(context);
		errno = error;
		return NULL;
	}

	/* The text input is off while the menu is open, and what the program asks of it meanwhile is kept. */
	keiui_chrome_text_lend(chrome);
	chrome->menu_text = 1;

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

	/* A choice being told hears no end of a menu destroyed meanwhile. */
	if (context_menu->destroyed != NULL)
		*context_menu->destroyed = 1;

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

	/* The popups go first. */
	(void)keiui_menus_detach(menus);

	/* No answer is waited for any more. */
	keiui_menu_surface_forget(menus);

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
 * Brings a window's menus up to date, at the start of a dispatch: the closed
 * popups the compositor has answered for are settled, the popups are drawn
 * again where needed, and a window whose keyboard left while a menu had it,
 * and did not come back, is told so.  Returns 1 when a change of the menu
 * closed it and the program was told: it may have taken the menus away in
 * that, so the caller touches nothing of them after; 0 otherwise.
 */
int
keiui_menus_update(
	struct keiui_menus *menus)
{
	struct kl_window_event *event;
	int told;

	/*
	 * Counted here and not as the answers come: a focus queued in the same
	 * dispatch as an answer is still to be taken with its popup settling.
	 */
	menus->settling -= menus->settled;
	menus->settled = 0U;

	/* The popups as the menu is now. */
	told = keiui_menus_draw(menus);
	if (told)
		return 1;

	/* Nothing of the keyboard is held back any more, so a loss taken meanwhile is told. */
	if (menus->depth == 0U && menus->settling == 0U && menus->lost != 0U) {
		menus->lost = 0U;
		event = keiui_window_push(menus->chrome->window, KL_WINDOW_FOCUS);
		if (event != NULL)
			event->pressed = 0;
	}

	/* Succeeded: the menus are up to date. */
	return 0;
}

/*
 * Lays the popups out again after a change of the menu, and draws the ones
 * that are to be drawn.  Returns 1 when the change closed the menu and the
 * program was told: it may have taken the menus away in that, so the caller
 * touches nothing of them after; 0 otherwise.
 */
int
keiui_menus_draw(
	struct keiui_menus *menus)
{
	unsigned level;
	int told;

	/* A change of the menu shown; it may close the menu altogether. */
	if (menus->menu != NULL && menus->menu->changes != menus->changes) {
		told = menus_relayout(menus);
		if (told)
			return 1;
	}

	/* Each popup that waits for a drawing. */
	for (level = 0U; level < menus->depth; level++)
		keiui_menu_paint(&menus->popups[level]);

	/* Succeeded: the menus are as they were or drawn again. */
	return 0;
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
		keiui_menu_surface_close(menus, popup);
	}

	/* With the last popup gone, the text input is the program's again. */
	if (menus->depth == 0U && menus->chrome->menu_text) {
		menus->chrome->menu_text = 0;
		keiui_chrome_text_return(menus->chrome);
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
	(void)keiui_menu_surface_open(menus, id, popup->role, &anchor, 0U);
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
 * Measures the size the popup of a parent asks for, with the bar's font.
 */
void
keiui_menus_size(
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
 * change of the first level's size closes the menu and tells the program, when
 * 1 is returned and the menus may be gone.
 */
static int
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
				return 0;
			}
		}

		/* Another size cannot be shown in the popup that is there. */
		keiui_menus_size(menus, popup->parent, &width, &height);
		if (width != popup->wanted || height != popup->full) {
			if (level == 0U) {
				keiui_menus_finish(menus);
				return 1;
			}
			keiui_menus_close(menus, level);
			return 0;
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

	/* Succeeded: the popups show the menu as it is. */
	return 0;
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
