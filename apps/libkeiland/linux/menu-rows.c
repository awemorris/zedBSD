/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rows of one popup of a menu, for the layer for a plain Wayland
 * compositor: the popup's size, where each row is, and how the keys move the
 * selection and the scroll.  A popup shows the visible children of one
 * parent.  Nothing here draws or touches Wayland.  The sizes and the moves
 * follow the menus of the Keiland compositor
 * (userland/desktop/wayland/menu-shell.c).
 */

#include <keiland/keiland.h>

#include "apps/libkeiland/linux/menu-private.h"

/* What a row is as wide as, beside its gutter and its label: the right margin, the gap before a shortcut and a submenu's arrow. */
#define MENU_RIGHT		14
#define MENU_GAP		40
#define MENU_ARROW		16

/* Room for the longest shortcut text, "Ctrl+Alt+Shift+Super+Backspace". */
#define MENU_SHORTCUT		48

static int menu_row_width(const struct menu_item *item, menu_measure measure, void *context);
static int menu_starts_with(const struct menu_item *item, uint32_t letter);
static uint32_t menu_lower(uint32_t character);

/*
 * Walks to the next row of a popup: the next shown child of the parent after
 * an item (the first one when after is NULL), or NULL at the end.  after is
 * a pointer this function gave, with no change of the menu since.
 */
const struct menu_item *
keiui_menu_next(
	const struct kl_menu *menu,
	uint32_t parent,
	const struct menu_item *after)
{
	const struct menu_item *item;
	unsigned index;

	/* The walk goes on behind the last row given. */
	index = 0U;
	if (after != NULL)
		index = (unsigned)(after - menu->items) + 1U;

	/* The array keeps one parent's children in the order they are shown. */
	for (; index < menu->count; index++) {
		item = &menu->items[index];

		/* Another parent's child is in another popup. */
		if (item->parent != parent)
			continue;

		/* A hidden item is no row. */
		if (!item->visible)
			continue;

		/* Succeeded: the next row. */
		return item;
	}

	/* The popup has no further row. */
	return NULL;
}

/*
 * Tells the height of an item's row.
 */
int
keiui_menu_row_height(
	const struct menu_item *item)
{
	/* A separator is lower than an item. */
	if (item->type == KL_MENU_ITEM_SEPARATOR)
		return MENU_RULE;

	/* Succeeded: every other kind is one row high. */
	return MENU_ROW;
}

/*
 * Measures a popup: the width of its widest row, within the bounds, and the
 * height of all its rows with the spaces above and below.  A popup without a
 * row is MENU_LEAST wide and only the two spaces high.
 */
void
keiui_menu_size(
	const struct kl_menu *menu,
	uint32_t parent,
	menu_measure measure,
	void *context,
	int *width,
	int *height)
{
	const struct menu_item *item;
	int widest;
	int total;
	int row_height;
	int row_width;

	/* The narrowest popup with no row yet. */
	widest = MENU_LEAST;
	total = 2 * MENU_PAD;

	/* Each row adds its height, and the widest row sets the width. */
	for (item = keiui_menu_next(menu, parent, NULL);
	     item != NULL;
	     item = keiui_menu_next(menu, parent, item)) {
		row_height = keiui_menu_row_height(item);
		total += row_height;

		/* A separator is a line across whatever width the popup has. */
		if (item->type == KL_MENU_ITEM_SEPARATOR)
			continue;

		/* A wider row widens the popup. */
		row_width = menu_row_width(item, measure, context);
		if (row_width > widest)
			widest = row_width;
	}

	/* A very long label is cut off where it is drawn. */
	if (widest > MENU_MOST)
		widest = MENU_MOST;

	/* Publishes the size. */
	*width = widest;
	*height = total;
}

/*
 * Tells where an item's row starts in its popup; -1 when the popup has no row
 * of that ID (unknown, hidden, or under another parent).
 */
int
keiui_menu_row_top(
	const struct kl_menu *menu,
	uint32_t parent,
	uint32_t id)
{
	const struct menu_item *item;
	int row_height;
	int top;

	/* The first row starts under the space above. */
	top = MENU_PAD;

	/* Each row above the wanted one moves it down by its height. */
	for (item = keiui_menu_next(menu, parent, NULL);
	     item != NULL;
	     item = keiui_menu_next(menu, parent, item)) {
		/* The wanted row. */
		if (item->id == id)
			return top;

		/* The next row starts under this one. */
		row_height = keiui_menu_row_height(item);
		top += row_height;
	}

	/* The popup does not show the item. */
	return -1;
}

/*
 * Tells which row is at a height of a popup's content: its ID, disabled rows
 * and separators included, or 0 in the spaces above and below.  The caller
 * passes only a point that is inside the popup's surface, with the scroll
 * added.
 */
uint32_t
keiui_menu_row_at(
	const struct kl_menu *menu,
	uint32_t parent,
	int y)
{
	const struct menu_item *item;
	int row_height;
	int top;

	/* The space above the first row is no row. */
	if (y < MENU_PAD)
		return 0U;

	/* The first row that ends below the point holds it. */
	top = MENU_PAD;
	for (item = keiui_menu_next(menu, parent, NULL);
	     item != NULL;
	     item = keiui_menu_next(menu, parent, item)) {
		row_height = keiui_menu_row_height(item);
		top += row_height;

		/* The point is above this row's end. */
		if (y < top)
			return item->id;
	}

	/* Below the last row. */
	return 0U;
}

/*
 * Tells whether the keys can select an item's row and choose it: a shown,
 * enabled item that is not a separator (a submenu too).
 */
int
keiui_menu_selectable(
	const struct menu_item *item)
{
	/* A hidden item has no row. */
	if (!item->visible)
		return 0;

	/* A separator is never chosen. */
	if (item->type == KL_MENU_ITEM_SEPARATOR)
		return 0;

	/* A disabled item is shown pale and passed over. */
	if (!item->enabled)
		return 0;

	/* Succeeded: the row can be selected. */
	return 1;
}

/*
 * Moves the selection of a popup one row down (direction above 0) or up,
 * going round at the ends.  With nothing selected (0, or an ID that is no row
 * of the popup any more) down gives the first row and up the last.  Gives 0
 * when no row can be selected.
 */
uint32_t
keiui_menu_step(
	const struct kl_menu *menu,
	uint32_t parent,
	uint32_t selected,
	int direction)
{
	const struct menu_item *item;
	uint32_t first;
	uint32_t last;
	uint32_t previous;
	uint32_t next;
	int passed;
	int selectable;

	/* One walk finds the ends and the neighbours of the selection. */
	first = 0U;
	last = 0U;
	previous = 0U;
	next = 0U;
	passed = 0;
	for (item = keiui_menu_next(menu, parent, NULL);
	     item != NULL;
	     item = keiui_menu_next(menu, parent, item)) {
		/* The last selectable row so far is the one above the selection. */
		if (item->id == selected) {
			previous = last;
			passed = 1;
		}

		/* A row that cannot be selected is no place to move to. */
		selectable = keiui_menu_selectable(item);
		if (!selectable)
			continue;

		/* The ends the selection goes round to. */
		if (first == 0U)
			first = item->id;
		last = item->id;

		/* The first selectable row under the selection. */
		if (passed && next == 0U && item->id != selected)
			next = item->id;
	}

	/* Down: the row under the selection, or round to the first. */
	if (direction > 0) {
		if (next != 0U)
			return next;
		return first;
	}

	/* Up: the row above the selection, or round to the last. */
	if (previous != 0U)
		return previous;

	/* Succeeded: the last row. */
	return last;
}

/*
 * Moves the selection of a popup to the next row whose label starts with a
 * letter or digit, capitals and small letters alike, going round once and
 * coming to the selection itself last.  When no selectable row starts with
 * it the selection stays (0 for an ID that is no row of the popup).
 */
uint32_t
keiui_menu_letter(
	const struct kl_menu *menu,
	uint32_t parent,
	uint32_t selected,
	int letter)
{
	const struct menu_item *item;
	uint32_t wanted;
	uint32_t current;
	uint32_t first;
	uint32_t next;
	int passed;
	int selectable;
	int starts;

	/* The letter as it is compared. */
	wanted = menu_lower((uint32_t)letter);

	/* One walk finds the first such row, and the first one under the selection. */
	current = 0U;
	first = 0U;
	next = 0U;
	passed = 0;
	for (item = keiui_menu_next(menu, parent, NULL);
	     item != NULL;
	     item = keiui_menu_next(menu, parent, item)) {
		/* The selection is still a row of the popup. */
		if (item->id == selected) {
			current = selected;
			passed = 1;
		}

		/* A row that cannot be selected is passed. */
		selectable = keiui_menu_selectable(item);
		if (!selectable)
			continue;

		/* So is a row that starts with something else. */
		starts = menu_starts_with(item, wanted);
		if (!starts)
			continue;

		/* The row to go round to. */
		if (first == 0U)
			first = item->id;

		/* The first such row under the selection. */
		if (passed && next == 0U && item->id != selected)
			next = item->id;
	}

	/* The next one under the selection comes first. */
	if (next != 0U)
		return next;

	/* Then round from the top, to the selection itself at the latest. */
	if (first != 0U)
		return first;

	/* Succeeded: no row starts with the letter, and the selection stays. */
	return current;
}

/*
 * Tells the scroll that shows an item's row in a popup whose content is full
 * high and which shows height of it: the scroll given, moved as little as the
 * row needs and kept within the content's ends.  With no such row (ID 0 too)
 * the scroll is only kept within the ends.
 */
int
keiui_menu_scroll(
	const struct kl_menu *menu,
	uint32_t parent,
	uint32_t id,
	int scroll,
	int full,
	int height)
{
	const struct menu_item *item;
	int row_height;
	int top;
	int bottom;
	int most;

	/* Brings the row between the spaces above and below the shown part. */
	top = keiui_menu_row_top(menu, parent, id);
	if (top >= 0) {
		/* The row's lower edge, from its item's kind. */
		item = keiui_menu_find(menu, id);
		row_height = keiui_menu_row_height(item);
		bottom = top + row_height;

		/* A row above the shown part comes to its top, one below to its bottom. */
		if (top - scroll < MENU_PAD) {
			scroll = top - MENU_PAD;
		} else if (bottom - scroll > height - MENU_PAD) {
			scroll = bottom - (height - MENU_PAD);
		}
	}

	/* The furthest scroll shows the content's end; content that fits does not scroll. */
	most = full - height;
	if (most < 0)
		most = 0;

	/* The scroll stays between the two ends. */
	if (scroll > most)
		scroll = most;
	if (scroll < 0)
		scroll = 0;

	/* Succeeded: the scroll to draw with. */
	return scroll;
}

/* Measures the width an item's row needs: the gutter, the label, its shortcut and its arrow. */
static int
menu_row_width(
	const struct menu_item *item,
	menu_measure measure,
	void *context)
{
	char shortcut[MENU_SHORTCUT];
	int label;
	int hint;
	int width;

	/* The mark's gutter, the label and the right margin. */
	label = measure(context, item->label);
	width = MENU_GUTTER + label + MENU_RIGHT;

	/* A shortcut stands behind a gap. */
	keiui_menu_shortcut_text(item, shortcut, sizeof(shortcut));
	if (shortcut[0] != '\0') {
		hint = measure(context, shortcut);
		width += MENU_GAP + hint;
	}

	/* A submenu's row has its arrow too. */
	if (item->type == KL_MENU_ITEM_SUBMENU)
		width += MENU_ARROW;

	/* Succeeded: the row's width. */
	return width;
}

/* Tells whether an item's label starts with a small letter or a digit, in either case; a label starting outside ASCII does not. */
static int
menu_starts_with(
	const struct menu_item *item,
	uint32_t letter)
{
	uint32_t first;

	/* An empty label starts with nothing. */
	first = (unsigned char)item->label[0];
	if (first == 0U)
		return 0;

	/* A byte of a longer UTF-8 character is no letter a key types. */
	if (first >= 0x80U)
		return 0;

	/* The first letter, compared small. */
	first = menu_lower(first);
	if (first != letter)
		return 0;

	/* Succeeded: the label starts with it. */
	return 1;
}

/* Gives the small letter of a capital one of ASCII; any other value as it is. */
static uint32_t
menu_lower(
	uint32_t character)
{
	/* A capital. */
	if (character >= 'A' && character <= 'Z')
		return character - 'A' + 'a';

	/* Succeeded: not a capital. */
	return character;
}
