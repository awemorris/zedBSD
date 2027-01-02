/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A window's place for a menu, of the layer for a plain Wayland compositor:
 * the menu a program gives its window is kept, and not shown yet.  A window
 * with a title bar record takes one place at a time, so that a program that
 * declares its menu has its context menus too; a window without a record
 * (Keiland's compositor, no shared memory) has none, as the program expects
 * where there is no menu.
 */

#include "apps/libkeiland/linux/menu-popup.h"

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>

/*
 * One window's place for a menu, from kl_window_menu_create to
 * kl_window_menu_destroy.  The window may go first, and so may the menu.
 */
struct kl_window_menu {
	struct keiui_chrome *chrome;	/* The window's record; NULL once the window went. */
	const struct kl_menu *menu;	/* The menu it holds; NULL for none. */
	const struct kl_window_menu_listener *listener;
	void *data;
	struct kl_window_menu *next;	/* The next place of the process (window_menus). */
};

/*
 * The places of the process, linked through their next members from their
 * creation to their destruction, so that a menu destroyed is forgotten by
 * them.  Windows of several threads share it, under window_menus_lock.
 */
static struct kl_window_menu *window_menus;

/* Guards window_menus and the records' menu and next members. */
static pthread_mutex_t window_menus_lock = PTHREAD_MUTEX_INITIALIZER;

/*
 * Makes the place on a window that holds its menu; NULL with errno set:
 * EINVAL, ENOTSUP for a window the layer cannot show menus on, EBUSY for a
 * window that has one, ENOMEM.
 */
struct kl_window_menu *
kl_window_menu_create(
	struct kl_menu_service *service,
	struct xdg_toplevel *toplevel,
	const struct kl_window_menu_listener *listener,
	void *data)
{
	struct keiui_chrome *chrome;
	struct kl_window_menu *place;

	/* A service, a window and who hears of the choices. */
	if (service == NULL || toplevel == NULL || listener == NULL) {
		errno = EINVAL;
		return NULL;
	}

	/* Only a window with a title bar record has menus. */
	chrome = keiui_chrome_find(toplevel);
	if (chrome == NULL) {
		errno = ENOTSUP;
		return NULL;
	}

	/* One place per window. */
	if (chrome->window_menu != NULL) {
		errno = EBUSY;
		return NULL;
	}

	/* The record. */
	place = calloc(1, sizeof(*place));
	if (place == NULL) {
		errno = ENOMEM;
		return NULL;
	}
	place->chrome = chrome;
	place->listener = listener;
	place->data = data;
	chrome->window_menu = place;

	/* The process's list has it. */
	(void)pthread_mutex_lock(&window_menus_lock);

	place->next = window_menus;
	window_menus = place;

	(void)pthread_mutex_unlock(&window_menus_lock);

	/* Succeeded: the window's place, with no menu yet. */
	return place;
}

/*
 * Keeps the menu a window shows (NULL for none).
 */
int
kl_window_menu_set(
	struct kl_window_menu *window_menu,
	struct kl_menu *menu)
{
	/* A place to keep it in. */
	if (window_menu == NULL)
		return EINVAL;

	(void)pthread_mutex_lock(&window_menus_lock);

	window_menu->menu = menu;

	(void)pthread_mutex_unlock(&window_menus_lock);

	/* Succeeded: kept. */
	return 0;
}

/*
 * Destroys a window's place for a menu.
 */
void
kl_window_menu_destroy(
	struct kl_window_menu *window_menu)
{
	struct kl_window_menu **link;

	/* No place, nothing to destroy. */
	if (window_menu == NULL)
		return;

	/* The window has none again. */
	if (window_menu->chrome != NULL)
		window_menu->chrome->window_menu = NULL;

	/* The process's list no longer finds it. */
	(void)pthread_mutex_lock(&window_menus_lock);

	for (link = &window_menus; *link != NULL; link = &(*link)->next) {
		if (*link == window_menu) {
			*link = window_menu->next;
			break;
		}
	}

	(void)pthread_mutex_unlock(&window_menus_lock);

	free(window_menu);
}

/*
 * Forgets a menu that is being destroyed in every place that holds it.
 */
void
keiui_window_menus_forget(
	const struct kl_menu *menu)
{
	struct kl_window_menu *place;

	(void)pthread_mutex_lock(&window_menus_lock);

	for (place = window_menus; place != NULL; place = place->next) {
		if (place->menu == menu)
			place->menu = NULL;
	}

	(void)pthread_mutex_unlock(&window_menus_lock);
}

/*
 * Parts a window's place for a menu from a window that goes; the program
 * still destroys the place.
 */
void
keiui_window_menu_part(
	struct keiui_chrome *chrome)
{
	/* A window without one has nothing to part. */
	if (chrome->window_menu == NULL)
		return;

	chrome->window_menu->chrome = NULL;
	chrome->window_menu = NULL;
}
