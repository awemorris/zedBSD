/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The input of the context menus of the layer for a plain Wayland compositor
 * (apps/libkeiland/linux/menu-input.c and menu-popup.c), with stand-ins for
 * the popups' surfaces, their drawing and the window's queue: which inputs the
 * program gets while a menu is open and after it, and a program that takes
 * its window's menus away as it hears that the menu closed.  Built and run by
 * tests/keiland-linux-menu-host-test.sh.
 */

#include <keiland/keiland.h>

#include "apps/libkeiland/linux/menu-popup.h"

#include <linux/input-event-codes.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The items of the menu every test opens: three rows, the second a submenu of two. */
#define TEST_FIRST		1U
#define TEST_SUBMENU		2U
#define TEST_THIRD		3U
#define TEST_CHILD		4U
#define TEST_CHILD_LAST		5U

static void check(const char *what, int condition);
static void setup(void);
static void teardown(void);
static struct kl_context_menu *open_menu(void);
static void change_menu(void);
static void test_swallow_lost_release(void);
static void test_done_takes_menus_update(void);
static void test_done_takes_menus_motion(void);
static void test_done_takes_menus_enter(void);
static void activated(void *data, struct kl_context_menu *context, uint32_t id, uint32_t action, uint32_t serial);
static void done(void *data, struct kl_context_menu *context);

/* The failures counted. */
static int failures;

/* The window, its record of the title bar, the menu and its service. */
static struct kl_window window;
static struct keiui_chrome chrome;
static struct kl_menu_service *service;
static struct kl_menu *menu;

/* Addresses that stand for the compositor's objects. */
static int fake_display;
static int fake_role;
static int fake_shell;
static int fake_seat;
static int fake_surface;
static int fake_popups[MENU_LEVELS];

/* What the program heard of the menu. */
static unsigned chosen_count;
static uint32_t chosen_id;
static unsigned done_count;

/* Set when the program takes the window's menus away as it hears the end. */
static int destroy_in_done;

/* The clock the menu reads. */
static uint64_t clock_us;

/* The program's listener. */
static const struct kl_context_menu_listener listener = {
	activated,
	done
};

int
main(void)
{
	/* The press that closed a menu and a release that never came. */
	test_swallow_lost_release();

	/* A program that takes the menus away from the end's callback. */
	test_done_takes_menus_update();
	test_done_takes_menus_motion();
	test_done_takes_menus_enter();

	/* Any failure makes the run fail. */
	if (failures != 0) {
		printf("%d failures\nFAIL\n", failures);
		return 1;
	}

	printf("PASS\n");
	return 0;
}

/* Counts a condition that does not hold. */
static void
check(
	const char *what,
	int condition)
{
	/* Only a failure speaks. */
	if (condition)
		return;

	printf("FAIL: %s\n", what);
	failures++;
}

/* A window with a record of the title bar, and the menu the tests open. */
static void
setup(void)
{
	/* The window, as far as a menu reads it. */
	memset(&window, 0, sizeof(window));
	window.display = (void *)&fake_display;
	window.role = (void *)&fake_role;
	window.shell = (void *)&fake_shell;
	window.seat = (void *)&fake_seat;
	window.surface = (void *)&fake_surface;
	window.width = 800;
	window.height = 600;
	memset(&chrome, 0, sizeof(chrome));
	chrome.window = &window;
	window.chrome = &chrome;

	/* Nothing heard yet. */
	chosen_count = 0;
	chosen_id = 0;
	done_count = 0;
	destroy_in_done = 0;
	clock_us = 1000000U;

	/* The menu. */
	service = kl_menu_service_open((void *)&fake_display);
	menu = kl_menu_create(service);
	(void)kl_menu_begin(menu);
	(void)kl_menu_append(menu, TEST_FIRST, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Copy", 11U);
	(void)kl_menu_append(menu, TEST_SUBMENU, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "More", 0U);
	(void)kl_menu_append(menu, TEST_THIRD, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Paste", 13U);
	(void)kl_menu_append(menu, TEST_CHILD, TEST_SUBMENU, KL_MENU_ITEM_NORMAL, "Zoom", 14U);
	(void)kl_menu_append(menu, TEST_CHILD_LAST, TEST_SUBMENU, KL_MENU_ITEM_NORMAL, "About", 15U);
	(void)kl_menu_commit(menu);
}

/* Gives the window's menus and the menu back. */
static void
teardown(void)
{
	/* The state before the menu it shows. */
	if (chrome.menus != NULL)
		keiui_menus_destroy(chrome.menus);
	chrome.menus = NULL;
	kl_menu_destroy(menu);
	kl_menu_service_close(service);
}

/* Opens the menu at a point, as a right press does. */
static struct kl_context_menu *
open_menu(void)
{
	struct kl_context_menu *context;

	/* The press's serial is 100. */
	window.serial = 100U;
	context = kl_menu_popup(service, menu, window.surface, 10, 10, window.seat, 100U, &listener, NULL);
	check("the menu opens", context != NULL);
	return context;
}

/* Changes the menu so that the first level asks for another size. */
static void
change_menu(void)
{
	/* One more row. */
	(void)kl_menu_begin(menu);
	(void)kl_menu_append(menu, 9U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Another", 19U);
	(void)kl_menu_commit(menu);
}

/*
 * A press outside the menu closed it; the release that was to follow never
 * came, and the next press is the program's, with its release.
 */
static void
test_swallow_lost_release(void)
{
	struct kl_context_menu *context;
	struct kl_window_event event;
	int taken;

	setup();
	context = open_menu();

	/* A press on the page closes the menu. */
	chrome.menus->over = -1;
	taken = keiui_menus_button(chrome.menus, 100U, BTN_RIGHT, 1, 1);
	check("the press outside closes the menu", taken == 1 && chrome.menus->depth == 0U && done_count == 1U);

	/* That press is not the program's. */
	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_BUTTON;
	event.code = BTN_RIGHT;
	event.pressed = 1;
	event.serial = 100U;
	taken = keiui_menus_take(chrome.menus, &event);
	check("the closing press is taken", taken == 1);

	/* The same button pressed again: its release was lost, so this press is the program's. */
	event.serial = 101U;
	taken = keiui_menus_take(chrome.menus, &event);
	check("a later press of the button is the program's", taken == 0);

	/* And so is its release. */
	event.pressed = 0;
	taken = keiui_menus_take(chrome.menus, &event);
	check("and so is its release", taken == 0);

	kl_context_menu_destroy(context);
	teardown();
}

/* The menu changed while open: it closes, and the program takes the window's menus away as it hears that. */
static void
test_done_takes_menus_update(void)
{
	struct kl_context_menu *context;

	setup();
	context = open_menu();
	destroy_in_done = 1;
	change_menu();

	/* Nothing of the menus is touched after the program's callback (the sanitizer reports a use of them). */
	keiui_menus_update(chrome.menus);
	check("the menu was told closed", done_count == 1U);
	check("the menus are gone", chrome.menus == NULL);

	kl_context_menu_destroy(context);
	teardown();
}

/* The same from the pointer's motion, whose hover draws the popups again. */
static void
test_done_takes_menus_motion(void)
{
	struct kl_context_menu *context;
	int taken;

	setup();
	context = open_menu();
	chrome.menus->over = 0;
	destroy_in_done = 1;
	change_menu();

	/* The pointer over the third row. */
	taken = keiui_menus_motion(chrome.menus, (double)MENU_MARGIN + 20.0, (double)MENU_MARGIN + 80.0);
	check("the motion is the menu's", taken != 0);
	check("the menu was told closed by the motion", done_count == 1U && chrome.menus == NULL);

	kl_context_menu_destroy(context);
	teardown();
}

/* The same from the pointer coming onto the popup. */
static void
test_done_takes_menus_enter(void)
{
	struct kl_context_menu *context;
	int taken;

	setup();
	context = open_menu();
	destroy_in_done = 1;
	change_menu();

	/* The first place known is far, so the enter counts as a motion. */
	chrome.menus->known = 1;
	chrome.menus->seen_x = -500.0;
	chrome.menus->seen_y = -500.0;
	taken = keiui_menus_enter(chrome.menus, chrome.menus->popups[0].surface, (double)MENU_MARGIN + 20.0, (double)MENU_MARGIN + 80.0);
	check("the enter is the menu's and the program was told the end", taken == 2);
	check("the menu was told closed by the enter", done_count == 1U && chrome.menus == NULL);

	kl_context_menu_destroy(context);
	teardown();
}

/* A choice the program heard. */
static void
activated(
	void *data,
	struct kl_context_menu *context,
	uint32_t id,
	uint32_t action,
	uint32_t serial)
{
	(void)data;
	(void)context;
	(void)action;
	(void)serial;
	chosen_count++;
	chosen_id = id;
}

/* The end the program heard; some tests take the window's menus away here. */
static void
done(
	void *data,
	struct kl_context_menu *context)
{
	(void)data;
	(void)context;
	done_count++;
	if (!destroy_in_done)
		return;

	/* As closing the window does. */
	keiui_menus_destroy(chrome.menus);
	chrome.menus = NULL;
}

/* Stand-ins for what the files under test call: the title bar's record, the clock, the display and the fonts. */
struct keiui_chrome *
keiui_chrome_find_surface(
	const struct wl_surface *surface)
{
	if (surface == window.surface)
		return &chrome;
	return NULL;
}

uint32_t
keiui_chrome_top(
	const struct kl_window *given)
{
	(void)given;
	return 0U;
}

uint64_t
kl_clock_us(void)
{
	return clock_us;
}

int
wl_display_flush(
	struct wl_display *display)
{
	(void)display;
	return 0;
}

int
kl_text_width(
	struct kl_text *text,
	const char *string,
	size_t length,
	unsigned pixels,
	int bold)
{
	(void)text;
	(void)string;
	(void)pixels;
	(void)bold;
	return (int)length * 8;
}

/* Stand-ins for the popups' surfaces (menu-surface.c) and their drawing (menu-paint.c): a popup opened or closed at once. */
int
keiui_menu_surface_open(
	struct keiui_menus *menus,
	uint32_t parent,
	struct xdg_surface *parent_role,
	const struct kl_rect *anchor,
	uint32_t serial)
{
	struct menu_popup *popup;

	(void)parent_role;
	(void)anchor;
	(void)serial;
	popup = &menus->popups[menus->depth];
	memset(popup, 0, sizeof(*popup));
	popup->menus = menus;
	popup->parent = parent;
	keiui_menus_size(menus, parent, &popup->wanted, &popup->full);
	popup->width = popup->wanted;
	popup->height = popup->full;
	popup->surface = (void *)&fake_popups[menus->depth];
	menus->depth++;
	return 0;
}

void
keiui_menu_surface_close(
	struct keiui_menus *menus,
	struct menu_popup *popup)
{
	(void)menus;
	(void)popup;
}

void
keiui_menu_surface_forget(
	struct keiui_menus *menus)
{
	(void)menus;
}

void
keiui_menu_paint(
	struct menu_popup *popup)
{
	popup->dirty = 0U;
}

void
keiui_window_menus_forget(
	const struct kl_menu *given)
{
	(void)given;
}
