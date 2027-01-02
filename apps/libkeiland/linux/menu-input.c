/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pointer over the popups of a context menu of the layer for a plain
 * Wayland compositor, and the press outside them.  The events come from the
 * title bar's pointer (chrome-pointer.c), which hears every surface of the
 * program.  A row under a pointer that moved is selected, a submenu's row
 * opens it; letting go over a row chooses it, unless it is the release of the
 * press that opened the menu; the wheel scrolls a popup taller than the
 * screen.  A press outside the popups closes the menu, and the program sees
 * neither that press nor its release.  The keys, and what the program's queue
 * keeps from it while a menu is open, are menu-keys.c's.
 */

#include "apps/libkeiland/linux/menu-popup.h"

/* How far (logical units, squared) the pointer goes for it to count as moved. */
#define INPUT_MOVED_SQUARED	4.0

/* How long after the opening a release without a move chooses nothing, in microseconds. */
#define INPUT_OPENING_US	400000U

/* How many pixels one unit of a wheel scrolls, and the most one event does. */
#define INPUT_WHEEL_SCALE	3.0
#define INPUT_WHEEL_MOST	90.0

static uint32_t input_row_at(const struct keiui_menus *menus, const struct menu_popup *popup);
static void input_hover(struct keiui_menus *menus);
static int input_apart(double x, double y, double other_x, double other_y);

/*
 * The pointer comes onto a surface: 1 when it is a popup of the menu, 2 when
 * it is one and the program was told that the menu closed.  A popup appearing
 * under a pointer that stayed where it was selects nothing.
 */
int
keiui_menus_enter(
	struct keiui_menus *menus,
	const struct wl_surface *surface,
	double x,
	double y)
{
	const struct menu_popup *popup;
	unsigned level;
	double across;
	double down;
	int apart;
	int told;

	/* The popup of the surface, if it is one. */
	menus->over = -1;
	for (level = 0U; level < menus->depth; level++) {
		if (menus->popups[level].surface == surface)
			break;
	}
	if (level >= menus->depth)
		return 0;

	/* Where the pointer is on it, and from the window's geometry. */
	menus->over = (int)level;
	menus->pointer_x = x;
	menus->pointer_y = y;
	popup = &menus->popups[level];
	across = (double)popup->x + x - (double)MENU_MARGIN;
	down = (double)popup->y + y - (double)MENU_MARGIN;

	/* The first place known is where the menu was opened from. */
	if (!menus->known) {
		menus->known = 1;
		menus->seen_x = across;
		menus->seen_y = down;
		menus->open_x = across;
		menus->open_y = down;
		return 1;
	}

	/* The pointer came in having moved: the row under it is selected. */
	apart = input_apart(across, down, menus->seen_x, menus->seen_y);
	if (!apart)
		return 1;
	menus->seen_x = across;
	menus->seen_y = down;
	apart = input_apart(across, down, menus->open_x, menus->open_y);
	if (apart)
		menus->moved = 1;
	input_hover(menus);
	told = keiui_menus_draw(menus);
	if (told)
		return 2;

	/* The menu's. */
	return 1;
}

/*
 * The pointer leaves a surface: 1 when it was the popup it was on.  The
 * selection stays.
 */
int
keiui_menus_leave(
	struct keiui_menus *menus,
	const struct wl_surface *surface)
{
	/* Only the popup the pointer is on matters. */
	if (menus->over < 0 || menus->popups[menus->over].surface != surface)
		return 0;

	menus->over = -1;

	/* The menu's. */
	return 1;
}

/*
 * The pointer moves over a popup: 1 when it is on one.
 */
int
keiui_menus_motion(
	struct keiui_menus *menus,
	double x,
	double y)
{
	const struct menu_popup *popup;
	double across;
	double down;
	int apart;

	/* Not on a popup: someone else's. */
	if (menus->over < 0)
		return 0;

	/* The same place changes nothing. */
	if (x == menus->pointer_x && y == menus->pointer_y)
		return 1;
	menus->pointer_x = x;
	menus->pointer_y = y;

	/* Gone from where the menu opened: a release may choose from now. */
	popup = &menus->popups[menus->over];
	across = (double)popup->x + x - (double)MENU_MARGIN;
	down = (double)popup->y + y - (double)MENU_MARGIN;
	apart = input_apart(across, down, menus->open_x, menus->open_y);
	if (apart)
		menus->moved = 1;

	/* Where the pointer is now, so that a popup that appears under it later selects nothing. */
	menus->seen_x = across;
	menus->seen_y = down;

	input_hover(menus);
	(void)keiui_menus_draw(menus);

	/* The menu's. */
	return 1;
}

/*
 * A button over the program's surfaces while a menu is open: 1 when it is the
 * menu's.  A press on a popup or a release on it chooses; a press anywhere
 * else closes the menu (on_page says that it is on the program's page, whose
 * own events the program would see).
 */
int
keiui_menus_button(
	struct keiui_menus *menus,
	uint32_t serial,
	uint32_t button,
	int pressed,
	int on_page)
{
	const struct menu_popup *popup;
	uint64_t now;
	uint32_t id;
	unsigned level;

	/* Without an open menu nothing is taken. */
	if (menus->depth == 0U)
		return 0;

	/* Outside the popups only a press closes. */
	if (menus->over < 0) {
		if (!pressed)
			return 0;

		/* The page's press and release are kept from the program. */
		if (on_page) {
			menus->swallow = 1U;
			menus->swallow_serial = serial;
			menus->swallow_button = button;
		}

		keiui_menus_finish(menus);
		return 1;
	}

	/* The window's last input. */
	menus->chrome->window->serial = serial;

	/* A press on the menu lets its release choose. */
	if (pressed) {
		menus->moved = 1;
		return 1;
	}

	/* The release of the press that opened the menu chooses nothing. */
	now = kl_clock_us();
	if (!menus->moved && now - menus->opened_us < INPUT_OPENING_US)
		return 1;

	/* The row let go on, if it is one. */
	level = (unsigned)menus->over;
	popup = &menus->popups[level];
	id = input_row_at(menus, popup);
	if (id != 0U)
		keiui_menus_choose(menus, level, id);

	/* The menu's; it may be gone now. */
	return 1;
}

/*
 * Chooses the row of an item: a submenu opens; another item closes the menu,
 * tells its action and then that the menu closed, after which nothing here is
 * touched.  A program that destroys the context menu while it hears the action
 * hears no end of it.
 */
void
keiui_menus_choose(
	struct keiui_menus *menus,
	unsigned level,
	uint32_t id)
{
	const struct menu_item *item;
	const struct kl_context_menu_listener *listener;
	struct kl_context_menu *context;
	void *data;
	uint32_t action;
	uint32_t serial;
	int selectable;
	int destroyed;

	/* Only an item that can be chosen. */
	item = keiui_menu_find(menus->menu, id);
	selectable = keiui_menu_selectable(item);
	if (!selectable)
		return;

	/* A submenu's row only opens it. */
	if (item->type == KL_MENU_ITEM_SUBMENU) {
		keiui_menus_open_child(menus, level, id);
		return;
	}

	/* What the program hears, taken before the menu goes. */
	action = item->action;
	serial = menus->chrome->window->serial;
	context = keiui_menus_detach(menus);
	if (context == NULL)
		return;
	listener = context->listener;
	data = context->data;

	/* The choice, watched for a program that destroys the menu as it hears it. */
	destroyed = 0;
	context->destroyed = &destroyed;
	if (listener->activated != NULL)
		listener->activated(data, context, id, action, serial);
	if (destroyed)
		return;
	context->destroyed = NULL;

	/* The end. */
	if (listener->done != NULL)
		listener->done(data, context);
}

/*
 * The wheel or a touch pad over a popup: it is scrolled, and the row now
 * under the pointer selected.  Only the vertical axis scrolls, and nothing
 * does with the pointer on no popup.
 */
void
keiui_menus_axis(
	struct keiui_menus *menus,
	uint32_t axis,
	double value)
{
	struct menu_popup *popup;
	double amount;
	double total;
	int step;
	int scroll;

	/* Only down or up over a popup. */
	if (menus->over < 0 || axis != WL_POINTER_AXIS_VERTICAL_SCROLL)
		return;

	/* A wheel's units are small; a touch pad sends pixels. */
	amount = value;
	if (menus->axis_pixels == 0U)
		amount *= INPUT_WHEEL_SCALE;

	/* A compositor that sends a great many units for a notch scrolls a few rows. */
	if (amount > INPUT_WHEEL_MOST)
		amount = INPUT_WHEEL_MOST;
	if (amount < -INPUT_WHEEL_MOST)
		amount = -INPUT_WHEEL_MOST;

	/* The whole pixels, the rest kept for a touch pad's small moves. */
	total = menus->wheel_rest + amount;
	step = (int)total;
	menus->wheel_rest = total - (double)step;

	/* Within the popup's content. */
	popup = &menus->popups[menus->over];
	scroll = keiui_menu_scroll(menus->menu, popup->parent, 0U, popup->scroll + step, popup->full, popup->height);
	if (scroll == popup->scroll)
		return;
	popup->scroll = scroll;
	popup->dirty = 1U;

	/* Another row may be under the pointer. */
	input_hover(menus);
	(void)keiui_menus_draw(menus);
}

/*
 * What the scrolling of the pointer's group of events comes from (a
 * wl_pointer axis source).
 */
void
keiui_menus_axis_source(
	struct keiui_menus *menus,
	uint32_t source)
{
	/* A finger or a continuous source sends pixels; a wheel does not. */
	menus->axis_pixels = 0U;
	if (source == WL_POINTER_AXIS_SOURCE_FINGER || source == WL_POINTER_AXIS_SOURCE_CONTINUOUS)
		menus->axis_pixels = 1U;
}

/*
 * The pointer's group of events ends: the next one's scrolling is a wheel's
 * until told otherwise.
 */
void
keiui_menus_frame(
	struct keiui_menus *menus)
{
	/* A wheel, until the source says. */
	menus->axis_pixels = 0U;
}

/* Reports the row of a popup under the pointer; 0 in its spaces and outside it. */
static uint32_t
input_row_at(
	const struct keiui_menus *menus,
	const struct menu_popup *popup)
{
	double across;
	double down;
	uint32_t id;

	/* The pointer from the content's top left. */
	across = menus->pointer_x - (double)MENU_MARGIN;
	down = menus->pointer_y - (double)MENU_MARGIN;
	if (across < 0.0 || across >= (double)popup->width)
		return 0U;

	/* The spaces above and below cut the rows that are scrolled under them. */
	if (down < (double)MENU_PAD || down >= (double)(popup->height - MENU_PAD))
		return 0U;

	/* The row there, the scroll added. */
	id = keiui_menu_row_at(menus->menu, popup->parent, (int)down + popup->scroll);

	/* Succeeded: the row. */
	return id;
}

/*
 * Selects the row under the pointer: a submenu's row opens it, another closes
 * the deeper popups.  A disabled row or a separator is not selected, and
 * leaves a submenu open.
 */
static void
input_hover(
	struct keiui_menus *menus)
{
	struct menu_popup *popup;
	const struct menu_item *item;
	uint32_t id;
	unsigned level;
	int selectable;

	/* The row under the pointer, if it can be chosen. */
	level = (unsigned)menus->over;
	popup = &menus->popups[level];
	item = NULL;
	id = input_row_at(menus, popup);
	if (id != 0U) {
		item = keiui_menu_find(menus->menu, id);
		selectable = keiui_menu_selectable(item);
		if (!selectable)
			id = 0U;
	}

	/* The same row, or no row while a submenu is open, changes nothing. */
	if (popup->selected == id)
		return;
	if (id == 0U && menus->depth > level + 1U)
		return;

	popup->selected = id;
	popup->dirty = 1U;
	if (id == 0U)
		return;

	/* The submenu of the row, or none. */
	if (item->type == KL_MENU_ITEM_SUBMENU) {
		keiui_menus_open_child(menus, level, id);
	} else {
		keiui_menus_close(menus, level + 1U);
	}
}

/* Reports whether two places are farther apart than a still hand moves. */
static int
input_apart(
	double x,
	double y,
	double other_x,
	double other_y)
{
	double across;
	double down;

	across = x - other_x;
	down = y - other_y;
	if (across * across + down * down <= INPUT_MOVED_SQUARED)
		return 0;

	/* Apart. */
	return 1;
}
