/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The menus of the layer for a plain Wayland compositor: what one menu's
 * tree holds (menu-model.c), where its rows are and how the selection moves
 * among them (menu-rows.c), what the shortcuts are (menu-keys.c), and what
 * the layer's other files of the menus read of them.  The popups that show a
 * menu are menu-popup.h's.
 */

#ifndef KEIUI_MENU_PRIVATE_H
#define KEIUI_MENU_PRIVATE_H

#include <stddef.h>
#include <stdint.h>

/* The sizes of a popup, in logical units. */
#define MENU_ROW	30	/* The height of the row of an item. */
#define MENU_RULE	11	/* The height of a separator. */
#define MENU_PAD	6	/* The space above the first row and below the last. */
#define MENU_GUTTER	30	/* The space left of a label, for the check or radio mark. */
#define MENU_LEAST	200	/* The narrowest popup. */
#define MENU_MOST	480	/* The widest popup. */
#define MENU_MARGIN	16	/* The room round a popup's content for its shadow. */
#define MENU_LEVELS	8	/* The most popups open at once, a menu and its submenus. */

/*
 * How the width of a UTF-8 text is measured, in logical units.  The layer
 * measures with its own font; a test gives widths of its own.
 */
typedef int (*menu_measure)(void *context, const char *text);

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

/* Closes the popups of a menu that is being destroyed, and forgets it where a window holds it (menu-popup.c). */
void keiui_menus_forget(const struct kl_menu *menu);

/*
 * The rows of one popup, which are the shown children of one parent.  A
 * position is counted from the top edge of the popup's content; the scroll
 * is not part of it.
 */
const struct menu_item *keiui_menu_next(const struct kl_menu *menu, uint32_t parent, const struct menu_item *after);
int keiui_menu_row_height(const struct menu_item *item);
void keiui_menu_size(const struct kl_menu *menu, uint32_t parent, menu_measure measure, void *context, int *width, int *height);
int keiui_menu_row_top(const struct kl_menu *menu, uint32_t parent, uint32_t id);
uint32_t keiui_menu_row_at(const struct kl_menu *menu, uint32_t parent, int y);

/* The selection of a popup as the keys move it, and the scroll that shows it. */
int keiui_menu_selectable(const struct menu_item *item);
uint32_t keiui_menu_step(const struct kl_menu *menu, uint32_t parent, uint32_t selected, int direction);
uint32_t keiui_menu_letter(const struct kl_menu *menu, uint32_t parent, uint32_t selected, int letter);
int keiui_menu_scroll(const struct kl_menu *menu, uint32_t parent, uint32_t id, int scroll, int full, int height);

/* The shortcuts: how one is written, which key an event is, and the item it chooses (menu-keys.c). */
void keiui_menu_shortcut_text(const struct menu_item *item, char *text, size_t size);
uint32_t keiui_menu_event_keysym(uint32_t code, const char *text, unsigned *modifiers);
const struct menu_item *keiui_menu_shortcut(const struct kl_menu *menu, uint32_t keysym, unsigned modifiers);

#endif
