/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The trees of the menus of the layer for a plain Wayland compositor: what
 * the application's kl_menu_* calls build.  A plain compositor holds no menu,
 * so the tree is kept here, and every call is checked as libkeiland checks
 * it for the Keiland compositor (userland/desktop/libkeiland/menu.c), so that
 * an application gets the same answers on both.  Nothing here touches
 * Wayland: a menu's destruction only tells the popups (menu-popup.c).
 */

#include <keiland/keiland.h>

#include "apps/libkeiland/linux/menu-private.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The bounds of one menu, the same as the Keiland compositor's. */
#define MENU_ITEMS_MAX		1024U
#define MENU_DEPTH_MAX		8U
#define MENU_TEXT_MAX		255U
#define MENU_ROLE_LAST		19U
#define MENU_MODIFIERS_ALL	15U

static int menu_index(const struct kl_menu *menu, uint32_t id);
static unsigned menu_depth(const struct kl_menu *menu, uint32_t id);
static int menu_check_add(const struct kl_menu *menu, uint32_t id, uint32_t parent, uint32_t before, unsigned type, const char *label);
static int menu_room(struct kl_menu *menu);
static int menu_change(const struct kl_menu *menu, uint32_t id);
static void menu_set_state(struct kl_menu *menu, unsigned *state, int value);

/*
 * Makes an empty menu; this layer's menus need no service.
 */
struct kl_menu *
kl_menu_create(
	struct kl_menu_service *service)
{
	struct kl_menu *menu;

	(void)service;

	/* The record, with an empty tree. */
	menu = calloc(1, sizeof(*menu));
	if (menu == NULL) {
		errno = ENOMEM;
		return NULL;
	}

	/* Succeeded: the menu is empty until its first commit. */
	return menu;
}

/*
 * Destroys a menu and its tree.
 */
void
kl_menu_destroy(
	struct kl_menu *menu)
{
	/* No menu, nothing to destroy. */
	if (menu == NULL)
		return;

	/* A popup showing it closes, and no window keeps it. */
	keiui_menus_forget(menu);

	/* The tree, then the record. */
	free(menu->items);
	free(menu);
}

/*
 * Starts a transaction.
 */
int
kl_menu_begin(
	struct kl_menu *menu)
{
	/* One at a time. */
	if (menu->updating)
		return EBUSY;

	/* The transaction is open until its commit, with nothing changed yet. */
	menu->updating = 1;
	menu->touched = 0;

	/* Succeeded: changes may follow. */
	return 0;
}

/*
 * Ends a transaction, and counts its changes as one change of the tree.
 */
int
kl_menu_commit(
	struct kl_menu *menu)
{
	/* Only an open transaction ends. */
	if (!menu->updating)
		return EINVAL;

	/* A popup that sees the count move lays the menu out again; a commit of the same values leaves it. */
	if (menu->touched)
		menu->changes++;

	/* The transaction is closed. */
	menu->updating = 0;
	menu->touched = 0;

	/* Succeeded: the changes are shown together. */
	return 0;
}

/*
 * Adds an item as the last child of a parent.
 */
int
kl_menu_append(
	struct kl_menu *menu,
	uint32_t id,
	uint32_t parent,
	unsigned type,
	const char *label,
	uint32_t action)
{
	int error;

	/* The same as an insert before nothing. */
	error = kl_menu_insert(menu, id, parent, 0U, type, label, action);
	if (error != 0)
		return error;

	/* Succeeded: the item is the parent's last child. */
	return 0;
}

/*
 * Adds an item before one of a parent's children (0 appends).
 */
int
kl_menu_insert(
	struct kl_menu *menu,
	uint32_t id,
	uint32_t parent,
	uint32_t before,
	unsigned type,
	const char *label,
	uint32_t action)
{
	struct menu_item *item;
	size_t length;
	unsigned place;
	int error;

	/* No label is an empty one. */
	if (label == NULL)
		label = "";

	/* What the Keiland compositor would refuse is refused here. */
	error = menu_check_add(menu, id, parent, before, type, label);
	if (error != 0)
		return error;

	/* Room in the array. */
	error = menu_room(menu);
	if (error != 0)
		return error;

	/* The item's place: the end, or that of the sibling it goes before. */
	place = menu->count;
	if (before != 0U)
		place = (unsigned)menu_index(menu, before);

	/* The items from that place on move up by one, keeping their order. */
	memmove(&menu->items[place + 1U], &menu->items[place], (menu->count - place) * sizeof(menu->items[0]));

	/* The new item, usable and shown until the application says otherwise. */
	item = &menu->items[place];
	memset(item, 0, sizeof(*item));
	item->id = id;
	item->parent = parent;
	item->action = action;
	item->type = type;
	item->enabled = 1;
	item->visible = 1;

	/* Its label, whose length the check above bounded. */
	length = strlen(label);
	memcpy(item->label, label, length + 1U);

	/* The tree holds one more item. */
	menu->count++;
	menu->touched = 1;

	/* Succeeded: the item is in the transaction. */
	return 0;
}

/*
 * Removes an item and everything under it.
 */
int
kl_menu_remove(
	struct kl_menu *menu,
	uint32_t id)
{
	unsigned char *doomed;
	unsigned index;
	unsigned kept;
	unsigned more;
	int found;
	int error;

	/* The item must be there, in a transaction. */
	error = menu_change(menu, id);
	if (error != 0)
		return error;

	/* A mark for each item that goes. */
	doomed = calloc(menu->count, 1);
	if (doomed == NULL)
		return ENOMEM;

	/* The item goes first (menu_change found it). */
	found = menu_index(menu, id);
	doomed[found] = 1;

	/* The marks spread to children until no new one is made. */
	more = 1;
	while (more) {
		more = 0;

		/* One pass over the items marks the children of those marked so far. */
		for (index = 0; index < menu->count; index++) {
			/* An item already marked is passed. */
			if (doomed[index])
				continue;

			/* A child of a doomed item goes too, and another pass follows. */
			found = menu_index(menu, menu->items[index].parent);
			if (found >= 0 && doomed[found]) {
				doomed[index] = 1;
				more = 1;
			}
		}
	}

	/* The rest close up. */
	kept = 0;
	for (index = 0; index < menu->count; index++) {
		/* A doomed item is dropped. */
		if (doomed[index])
			continue;

		/* The others are kept, in order. */
		menu->items[kept] = menu->items[index];
		kept++;
	}

	/* The tree keeps the rest, and the marks go. */
	menu->count = kept;
	menu->touched = 1;
	free(doomed);

	/* Succeeded: the item and its subtree are gone. */
	return 0;
}

/*
 * Sets an item's label.
 */
int
kl_menu_set_label(
	struct kl_menu *menu,
	uint32_t id,
	const char *label)
{
	struct menu_item *item;
	size_t length;
	int difference;
	int found;
	int error;

	/* The item must be there, in a transaction. */
	error = menu_change(menu, id);
	if (error != 0)
		return error;

	/* No label is an empty one. */
	if (label == NULL)
		label = "";

	/* A label has a bound. */
	length = strlen(label);
	if (length > MENU_TEXT_MAX)
		return E2BIG;

	/* The same label, as every reload of a page may send, changes nothing. */
	found = menu_index(menu, id);
	item = &menu->items[found];
	difference = strcmp(item->label, label);
	if (difference == 0)
		return 0;

	/* The new label. */
	memcpy(item->label, label, length + 1U);
	menu->touched = 1;

	/* Succeeded: the item has its label. */
	return 0;
}

/*
 * Sets the action an item's choice reports.
 */
int
kl_menu_set_action(
	struct kl_menu *menu,
	uint32_t id,
	uint32_t action)
{
	struct menu_item *item;
	int found;
	int error;

	/* The item must be there, in a transaction. */
	error = menu_change(menu, id);
	if (error != 0)
		return error;

	/* The same action changes nothing. */
	found = menu_index(menu, id);
	item = &menu->items[found];
	if (item->action == action)
		return 0;

	/* The new action. */
	item->action = action;
	menu->touched = 1;

	/* Succeeded: a choice reports the action. */
	return 0;
}

/*
 * Sets whether an item can be chosen.
 */
int
kl_menu_set_enabled(
	struct kl_menu *menu,
	uint32_t id,
	int enabled)
{
	int found;
	int error;

	/* The item must be there, in a transaction. */
	error = menu_change(menu, id);
	if (error != 0)
		return error;

	/* Keeps whether it can be chosen. */
	found = menu_index(menu, id);
	menu_set_state(menu, &menu->items[found].enabled, enabled);

	/* Succeeded: the item is usable or pale. */
	return 0;
}

/*
 * Sets whether an item is shown.
 */
int
kl_menu_set_visible(
	struct kl_menu *menu,
	uint32_t id,
	int visible)
{
	int found;
	int error;

	/* The item must be there, in a transaction. */
	error = menu_change(menu, id);
	if (error != 0)
		return error;

	/* Keeps whether it is shown. */
	found = menu_index(menu, id);
	menu_set_state(menu, &menu->items[found].visible, visible);

	/* Succeeded: the item is shown or hidden. */
	return 0;
}

/*
 * Sets whether a checkbox or radio item is checked.
 */
int
kl_menu_set_checked(
	struct kl_menu *menu,
	uint32_t id,
	int checked)
{
	struct menu_item *item;
	int found;
	int error;

	/* The item must be there, in a transaction. */
	error = menu_change(menu, id);
	if (error != 0)
		return error;

	/* Only a checkbox or a radio item has a checked state. */
	found = menu_index(menu, id);
	item = &menu->items[found];
	if (item->type != KL_MENU_ITEM_CHECKBOX && item->type != KL_MENU_ITEM_RADIO)
		return EINVAL;

	/* Keeps the state. */
	menu_set_state(menu, &item->checked, checked);

	/* Succeeded: the item shows its state. */
	return 0;
}

/*
 * Sets an item's role.
 */
int
kl_menu_set_role(
	struct kl_menu *menu,
	uint32_t id,
	unsigned role)
{
	int error;

	/* The item must be there, in a transaction. */
	error = menu_change(menu, id);
	if (error != 0)
		return error;

	/* Only the roles the header names. */
	if (role > MENU_ROLE_LAST)
		return EINVAL;

	/* Succeeded: the role is not kept, for this layer's menu gives no item an icon or a place by it. */
	return 0;
}

/*
 * Sets an item's icon name.
 */
int
kl_menu_set_icon_name(
	struct kl_menu *menu,
	uint32_t id,
	const char *icon_name)
{
	size_t length;
	int error;

	/* The item must be there, in a transaction. */
	error = menu_change(menu, id);
	if (error != 0)
		return error;

	/* No name is an empty one. */
	if (icon_name == NULL)
		icon_name = "";

	/* A name has a bound. */
	length = strlen(icon_name);
	if (length > MENU_TEXT_MAX)
		return E2BIG;

	/* Succeeded: the name is not kept, for this layer's menu draws no icons. */
	return 0;
}

/*
 * Sets an item's shortcut.
 */
int
kl_menu_set_shortcut(
	struct kl_menu *menu,
	uint32_t id,
	unsigned modifiers,
	uint32_t keysym)
{
	struct menu_item *item;
	int found;
	int error;

	/* The item must be there, in a transaction. */
	error = menu_change(menu, id);
	if (error != 0)
		return error;

	/* Only the four modifiers the header names. */
	if ((modifiers & ~MENU_MODIFIERS_ALL) != 0U)
		return EINVAL;

	/* The same shortcut changes nothing. */
	found = menu_index(menu, id);
	item = &menu->items[found];
	if (item->modifiers == modifiers && item->keysym == keysym)
		return 0;

	/* The new shortcut. */
	item->modifiers = modifiers;
	item->keysym = keysym;
	menu->touched = 1;

	/* Succeeded: the item has its shortcut. */
	return 0;
}

/*
 * Finds an item of a menu by its ID: NULL when none has it (and for the root).
 * The pointer is good until the next change of the menu.
 */
const struct menu_item *
keiui_menu_find(
	const struct kl_menu *menu,
	uint32_t id)
{
	int found;

	/* Looks the ID up. */
	found = menu_index(menu, id);
	if (found < 0)
		return NULL;

	/* Succeeded: the item. */
	return &menu->items[found];
}

/* Finds the place of an item in the array by its ID; -1 when there is none (and for the root). */
static int
menu_index(
	const struct kl_menu *menu,
	uint32_t id)
{
	unsigned index;

	/* The root is not an item. */
	if (id == KL_MENU_ROOT)
		return -1;

	/* A search of at most MENU_ITEMS_MAX items. */
	for (index = 0; index < menu->count; index++) {
		/* The item with this ID. */
		if (menu->items[index].id == id)
			return (int)index;
	}

	/* None has it. */
	return -1;
}

/* Tells how deep an item is (the root 0, a top-level item 1). */
static unsigned
menu_depth(
	const struct kl_menu *menu,
	uint32_t id)
{
	unsigned depth;
	int found;

	/* Up the parents; the bound keeps a broken chain from looping. */
	depth = 0;
	while (id != KL_MENU_ROOT && depth <= MENU_DEPTH_MAX) {
		/* An ID the menu does not have ends the chain. */
		found = menu_index(menu, id);
		if (found < 0)
			break;

		/* One level more, and up to its parent. */
		depth++;
		id = menu->items[found].parent;
	}

	/* Succeeded: the depth. */
	return depth;
}

/* Checks a new item: 0, or why it is refused. */
static int
menu_check_add(
	const struct kl_menu *menu,
	uint32_t id,
	uint32_t parent,
	uint32_t before,
	unsigned type,
	const char *label)
{
	unsigned depth;
	size_t length;
	int found;

	/* Only inside a transaction, with an ID (0 is none) of a known type. */
	if (!menu->updating ||
	    id == 0U ||
	    type > KL_MENU_ITEM_SUBMENU)
		return EINVAL;

	/* The ID must be new. */
	found = menu_index(menu, id);
	if (found >= 0)
		return EEXIST;

	/* The parent is the top level or an item that is there... */
	if (parent != KL_MENU_ROOT) {
		found = menu_index(menu, parent);
		if (found < 0)
			return ENOENT;

		/* ...and a submenu. */
		if (menu->items[found].type != KL_MENU_ITEM_SUBMENU)
			return EINVAL;
	}

	/* The sibling it goes before is there... */
	if (before != 0U) {
		found = menu_index(menu, before);
		if (found < 0)
			return ENOENT;

		/* ...and the parent's child. */
		if (menu->items[found].parent != parent)
			return EINVAL;
	}

	/* The menu stays within its bounds. */
	depth = menu_depth(menu, parent) + 1U;
	length = strlen(label);
	if (menu->count >= MENU_ITEMS_MAX ||
	    depth > MENU_DEPTH_MAX ||
	    length > MENU_TEXT_MAX)
		return E2BIG;

	/* Succeeded: the item may be added. */
	return 0;
}

/* Makes room for one more item in the array. */
static int
menu_room(
	struct kl_menu *menu)
{
	struct menu_item *grown;
	unsigned capacity;

	/* There is room already. */
	if (menu->count < menu->capacity)
		return 0;

	/* The array doubles (from 16 items). */
	capacity = menu->capacity * 2U;
	if (capacity < 16U)
		capacity = 16U;

	/* The larger array, the items kept. */
	grown = realloc(menu->items, capacity * sizeof(*grown));
	if (grown == NULL)
		return ENOMEM;

	/* Succeeded: the array has room. */
	menu->items = grown;
	menu->capacity = capacity;
	return 0;
}

/* Checks a change of an existing item: in a transaction, of an item that is there. */
static int
menu_change(
	const struct kl_menu *menu,
	uint32_t id)
{
	int found;

	/* Only inside a transaction. */
	if (!menu->updating)
		return EINVAL;

	/* The item must be there. */
	found = menu_index(menu, id);
	if (found < 0)
		return ENOENT;

	/* Succeeded: the change may be made. */
	return 0;
}

/* Keeps an on-or-off state of an item; any nonzero value is on. */
static void
menu_set_state(
	struct kl_menu *menu,
	unsigned *state,
	int value)
{
	unsigned wanted;

	/* The value as 0 or 1. */
	wanted = 0;
	if (value)
		wanted = 1;

	/* The same state changes nothing. */
	if (*state == wanted)
		return;

	/* The new state. */
	*state = wanted;
	menu->touched = 1;
}
