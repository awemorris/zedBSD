/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The menus of the layer for a plain Wayland compositor: what one menu's
 * tree holds (menu-model.c), and what the layer's other files of the menus
 * read of it.
 */

#ifndef KEIUI_MENU_PRIVATE_H
#define KEIUI_MENU_PRIVATE_H

#include <stdint.h>

/*
 * One item of a menu, as the application last described it.  It lives in
 * its menu's array until it or one of its ancestors is removed.
 */
struct menu_item {
	uint32_t id;		/* The application's number of the item; never 0. */
	uint32_t parent;	/* The submenu it is under; 0 (KL_MENU_ROOT) for the top level. */
	uint32_t action;	/* What a choice of it reports to the application. */
	uint32_t keysym;	/* The XKB keysym of its shortcut; 0 for none. */
	unsigned type;		/* KL_MENU_ITEM_*. */
	unsigned modifiers;	/* The KL_MENU_* modifiers of its shortcut. */
	unsigned enabled;	/* 1 when it can be chosen, 0 when it is shown pale. */
	unsigned visible;	/* 1 when it is shown. */
	unsigned checked;	/* 1 for a checked checkbox or radio item. */
	char label[256];	/* Its UTF-8 text, at most 255 bytes. */
};

/*
 * One menu: the tree of its items, from kl_menu_create to kl_menu_destroy.
 *
 * The tree is one array.  The order of one parent's children in the array is
 * the order they are shown in; a popup keeps IDs, not pointers, because a
 * change moves the items.
 */
struct kl_menu {
	struct menu_item *items;	/* Not in the order of adding: in the order of showing. */
	unsigned count;			/* The items in the array. */
	unsigned capacity;		/* The items the array has room for. */
	unsigned updating;		/* 1 between kl_menu_begin and kl_menu_commit. */
	unsigned changes;		/* Goes up by 1 at each commit that changed the tree. */
	unsigned touched;		/* 1 when something changed since the begin. */
};

const struct menu_item *keiui_menu_find(const struct kl_menu *menu, uint32_t id);

#endif
