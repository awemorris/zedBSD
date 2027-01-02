/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The input of the context menus of the layer for a plain Wayland compositor
 * (apps/libkeiland/linux/menu-popup.c, menu-input.c and menu-keys.c), with
 * stand-ins for the popups' surfaces, their drawing, the window's queue and
 * the title bar's text input: which inputs the program gets while a menu is
 * open and after it, what each key does, how a popup scrolls, the window's
 * focus and text input, and a program that takes its window's menus away as
 * it hears that the menu closed.  Built and run by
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
static int key(uint32_t code, const char *text, unsigned modifiers, int pressed, int repeated);
static int press(uint32_t code);
static int release(uint32_t code);
static int focus(int pressed);
static uint32_t selected(unsigned level);
static void answer(void);
static void test_keys_move(void);
static void test_keys_open(void);
static void test_keys_choose(void);
static void test_keys_dropped(void);
static void test_keys_repeat(void);
static void test_releases(void);
static void test_focus_kept(void);
static void test_focus_lost(void);
static void test_other_inputs(void);
static void test_text_input(void);
static void test_scroll(void);
static void test_seen(void);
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

/* The text input's lends and returns, whether a box was left before a lend, and the inputs queued for the program. */
static unsigned lent_count;
static unsigned returned_count;
static unsigned edit_ended_count;
static unsigned lent_at_edit_end;
static struct kl_window_event queued;
static unsigned queued_count;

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

	/* The keys. */
	test_keys_move();
	test_keys_open();
	test_keys_choose();
	test_keys_dropped();
	test_keys_repeat();

	/* What the program gets. */
	test_releases();
	test_focus_kept();
	test_focus_lost();
	test_other_inputs();

	/* The text input, the scrolling and the pointer's remembered place. */
	test_text_input();
	test_scroll();
	test_seen();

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
	lent_count = 0;
	returned_count = 0;
	edit_ended_count = 0;
	lent_at_edit_end = 0;
	queued_count = 0;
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

/* A key event taken out of the window's queue. */
static int
key(
	uint32_t code,
	const char *text,
	unsigned modifiers,
	int pressed,
	int repeated)
{
	struct kl_window_event event;
	int taken;

	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_KEY;
	event.code = code;
	event.pressed = pressed;
	event.repeated = repeated;
	event.modifiers = modifiers;
	(void)snprintf(event.text, sizeof(event.text), "%s", text);
	taken = keiui_menus_take(chrome.menus, &event);
	return taken;
}

/* A first press of a key that types nothing. */
static int
press(
	uint32_t code)
{
	return key(code, "", 0U, 1, 0);
}

/* A key let go. */
static int
release(
	uint32_t code)
{
	return key(code, "", 0U, 0, 0);
}

/* The window's focus taken out of the queue. */
static int
focus(
	int pressed)
{
	struct kl_window_event event;

	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_FOCUS;
	event.pressed = pressed;
	return keiui_menus_take(chrome.menus, &event);
}

/* The row selected on a level; 0 for none or a level not open. */
static uint32_t
selected(
	unsigned level)
{
	if (level >= chrome.menus->depth)
		return 0U;
	return chrome.menus->popups[level].selected;
}

/* The compositor answers for every popup closed so far, as menu-surface.c counts it. */
static void
answer(void)
{
	chrome.menus->settled = chrome.menus->settling;
}

/* Down and Up go round, Home and End go to the ends, and a letter to its row. */
static void
test_keys_move(void)
{
	struct kl_context_menu *context;

	setup();
	context = open_menu();
	check("the menu takes a press", press(KL_KEY_DOWN) == 1);
	check("down with nothing selected: the first row", selected(0) == TEST_FIRST);
	(void)press(KL_KEY_DOWN);
	(void)press(KL_KEY_DOWN);
	check("down to the last row", selected(0) == TEST_THIRD);
	(void)press(KL_KEY_DOWN);
	check("down at the end goes round", selected(0) == TEST_FIRST);
	(void)press(KL_KEY_UP);
	check("up at the top goes round", selected(0) == TEST_THIRD);
	(void)press(KL_KEY_HOME);
	check("Home: the first row", selected(0) == TEST_FIRST);
	(void)press(KL_KEY_END);
	check("End: the last row", selected(0) == TEST_THIRD);

	/* Up with nothing selected. */
	chrome.menus->popups[0].selected = 0U;
	(void)press(KL_KEY_UP);
	check("up with nothing selected: the last row", selected(0) == TEST_THIRD);

	/* Letters: a capital too, and one that starts no row. */
	(void)key(0U, "m", 0U, 1, 0);
	check("m selects More", selected(0) == TEST_SUBMENU);
	(void)key(0U, "C", KL_MOD_SHIFT, 1, 0);
	check("Shift+C selects Copy", selected(0) == TEST_FIRST);
	(void)key(0U, "x", 0U, 1, 0);
	check("a letter of no row leaves the selection", selected(0) == TEST_FIRST);
	check("a letter chooses nothing", chosen_count == 0U && done_count == 0U);

	kl_context_menu_destroy(context);
	teardown();
}

/* Right opens a submenu on its first row, Left and Esc close one level. */
static void
test_keys_open(void)
{
	struct kl_context_menu *context;

	setup();
	context = open_menu();

	/* Right on a row that is no submenu does nothing, and Left on the first level neither. */
	(void)press(KL_KEY_DOWN);
	(void)press(KL_KEY_RIGHT);
	(void)press(KL_KEY_LEFT);
	check("Right on a plain row and Left on the first level do nothing", chrome.menus->depth == 1U && selected(0) == TEST_FIRST);

	(void)press(KL_KEY_DOWN);
	(void)press(KL_KEY_RIGHT);
	check("Right opens the submenu", chrome.menus->depth == 2U);
	check("on its first row", selected(1) == TEST_CHILD);
	(void)press(KL_KEY_DOWN);
	check("the keys move in the submenu", selected(1) == TEST_CHILD_LAST && selected(0) == TEST_SUBMENU);
	(void)press(KL_KEY_LEFT);
	check("Left closes it, the parent's selection kept", chrome.menus->depth == 1U && selected(0) == TEST_SUBMENU);

	/* Enter and Space on a submenu do as Right. */
	(void)press(KL_KEY_ENTER);
	check("Enter opens the submenu", chrome.menus->depth == 2U && selected(1) == TEST_CHILD);
	(void)press(KL_KEY_ESC);
	check("Esc closes one level", chrome.menus->depth == 1U && done_count == 0U);
	(void)key(KL_KEY_SPACE, " ", 0U, 1, 0);
	check("Space opens the submenu", chrome.menus->depth == 2U);
	(void)press(68U);
	check("F10 closes all and tells the end once", chrome.menus->depth == 0U && done_count == 1U && chosen_count == 0U);

	kl_context_menu_destroy(context);
	teardown();

	/* Esc on the first level. */
	setup();
	context = open_menu();
	(void)press(KL_KEY_ESC);
	check("Esc on the first level closes the menu", chrome.menus->depth == 0U && done_count == 1U);
	kl_context_menu_destroy(context);
	teardown();
}

/* Enter, the keypad's Enter and Space choose the selected row, once, and nothing without one. */
static void
test_keys_choose(void)
{
	const uint32_t keys[3] = { KL_KEY_ENTER, KL_KEY_KPENTER, KL_KEY_SPACE };
	struct kl_context_menu *context;
	unsigned index;

	for (index = 0; index < 3U; index++) {
		setup();
		context = open_menu();
		(void)press(keys[index]);
		check("no selection chooses nothing", chrome.menus->depth == 1U && chosen_count == 0U);
		(void)press(KL_KEY_DOWN);
		(void)press(KL_KEY_DOWN);
		(void)press(KL_KEY_DOWN);
		(void)press(keys[index]);
		check("the key chooses the selected row", chosen_count == 1U && chosen_id == TEST_THIRD);
		check("the menu closes and tells the end once", chrome.menus->depth == 0U && done_count == 1U);
		kl_context_menu_destroy(context);
		teardown();
	}

	/* A disabled row is passed, and the example of two Downs and Enter chooses the second selectable row. */
	setup();
	(void)kl_menu_begin(menu);
	(void)kl_menu_set_enabled(menu, TEST_SUBMENU, 0);
	(void)kl_menu_commit(menu);
	context = open_menu();
	(void)press(KL_KEY_DOWN);
	(void)press(KL_KEY_DOWN);
	(void)press(KL_KEY_ENTER);
	check("down, down, Enter: the second selectable row", chosen_id == TEST_THIRD);
	kl_context_menu_destroy(context);
	teardown();
}

/* Other keys, and keys with Control, Alt or Super, do nothing and are not the program's. */
static void
test_keys_dropped(void)
{
	struct kl_context_menu *context;

	setup();
	context = open_menu();
	check("Ctrl+C is the menu's", key(46U, "\003", KL_MOD_CTRL, 1, 0) == 1);
	check("Alt+Down is the menu's", key(KL_KEY_DOWN, "", KL_MOD_ALT, 1, 0) == 1);
	check("Super+c is the menu's", key(46U, "c", KL_MOD_SUPER, 1, 0) == 1);
	check("Ctrl+Esc is the menu's", key(KL_KEY_ESC, "", KL_MOD_CTRL, 1, 0) == 1);
	check("Tab is the menu's", key(KL_KEY_TAB, "\t", 0U, 1, 0) == 1);
	check("F5 is the menu's", press(63U) == 1);
	check("and none does anything", chrome.menus->depth == 1U && selected(0) == 0U && done_count == 0U);
	kl_context_menu_destroy(context);
	teardown();
}

/* A held key repeats the moves and the letters, not choosing, closing or F10. */
static void
test_keys_repeat(void)
{
	struct kl_context_menu *context;

	setup();
	context = open_menu();
	(void)press(KL_KEY_DOWN);
	(void)key(KL_KEY_DOWN, "", 0U, 1, 1);
	check("Down repeats", selected(0) == TEST_SUBMENU);
	(void)key(KL_KEY_RIGHT, "", 0U, 1, 1);
	check("Right repeats", chrome.menus->depth == 2U);
	(void)key(KL_KEY_LEFT, "", 0U, 1, 1);
	check("Left repeats", chrome.menus->depth == 1U);
	(void)key(0U, "p", 0U, 1, 1);
	check("a letter repeats", selected(0) == TEST_THIRD);
	(void)key(KL_KEY_ENTER, "", 0U, 1, 1);
	(void)key(KL_KEY_KPENTER, "", 0U, 1, 1);
	(void)key(KL_KEY_SPACE, " ", 0U, 1, 1);
	(void)key(KL_KEY_ESC, "", 0U, 1, 1);
	(void)key(68U, "", 0U, 1, 1);
	check("Enter, Space, Esc and F10 do not repeat", chrome.menus->depth == 1U && chosen_count == 0U && done_count == 0U);
	kl_context_menu_destroy(context);
	teardown();
}

/* The releases of the keys taken are taken, after the menu closed too; those of other keys are the program's. */
static void
test_releases(void)
{
	struct kl_context_menu *context;

	setup();
	context = open_menu();

	/* A key pressed before the menu opened. */
	check("the release of a key pressed before is the program's", release(30U) == 0);

	/* A key the menu took. */
	(void)press(KL_KEY_DOWN);
	check("the release of a key taken is taken", release(KL_KEY_DOWN) == 1);
	check("once", release(KL_KEY_DOWN) == 0);

	/* Esc closes the menu, and its release comes after. */
	(void)press(KL_KEY_ESC);
	check("the menu is closed", chrome.menus->depth == 0U);
	check("a held Esc stays taken", key(KL_KEY_ESC, "", 0U, 1, 1) == 1);
	check("the release after the close is taken", release(KL_KEY_ESC) == 1);
	check("the next press is the program's", press(KL_KEY_ESC) == 0);
	kl_context_menu_destroy(context);
	teardown();

	/* A release that never came: a new press and its release are the program's. */
	setup();
	context = open_menu();
	(void)press(KL_KEY_ESC);
	check("a new press is the program's", press(KL_KEY_ESC) == 0);
	check("and so is its release", release(KL_KEY_ESC) == 0);
	kl_context_menu_destroy(context);
	teardown();

	/* A code past the ones remembered: the press is taken, the release is not. */
	setup();
	context = open_menu();
	check("a high code is taken", press(300U) == 1);
	check("its release is not remembered", release(300U) == 0);
	kl_context_menu_destroy(context);
	teardown();
}

/* The keyboard going to the popups and back is not told, through the settling too. */
static void
test_focus_kept(void)
{
	struct kl_context_menu *context;

	setup();
	context = open_menu();
	check("the loss at the opening is taken", focus(0) == 1);
	check("and the focus back on the popup", focus(1) == 1);
	keiui_menus_update(chrome.menus);
	check("nothing told while open", queued_count == 0U);

	/* Closed: the keyboard goes back to the window, queued before the answer is taken at an update. */
	(void)press(KL_KEY_ESC);
	check("a loss while settling is taken", focus(0) == 1);
	answer();
	check("and one queued in the dispatch of the answer", focus(1) == 1);
	keiui_menus_update(chrome.menus);
	check("settled", chrome.menus->settling == 0U);
	check("nothing told: the keyboard came back", queued_count == 0U);
	check("the window's focus is the program's again", focus(0) == 0);
	kl_context_menu_destroy(context);
	teardown();
}

/* A window whose keyboard goes to another program while a menu is open hears of it once, after the menu closed. */
static void
test_focus_lost(void)
{
	struct kl_context_menu *context;

	setup();
	context = open_menu();
	(void)focus(0);
	(void)focus(1);

	/* The keyboard leaves the popup and the compositor dismisses the menu. */
	check("the loss is taken", focus(0) == 1);
	keiui_menus_finish(chrome.menus);
	keiui_menus_update(chrome.menus);
	check("not told while the popups settle", queued_count == 0U);
	answer();
	keiui_menus_update(chrome.menus);
	check("told once settled", queued_count == 1U && queued.kind == KL_WINDOW_FOCUS && queued.pressed == 0);
	check("the told loss is the program's", keiui_menus_take(chrome.menus, &queued) == 0);
	keiui_menus_update(chrome.menus);
	check("told once only", queued_count == 1U);
	check("the focus coming back is the program's", focus(1) == 0);
	kl_context_menu_destroy(context);
	teardown();
}

/* While open, the pointer's and the text's inputs are the menu's; a size and a close are the program's. */
static void
test_other_inputs(void)
{
	const unsigned taken_kinds[7] = { KL_WINDOW_MOTION, KL_WINDOW_AXIS, KL_WINDOW_AXIS_STOP, KL_WINDOW_BUTTON, KL_WINDOW_TEXT_COMMIT, KL_WINDOW_TEXT_PREEDIT, KL_WINDOW_TEXT_DELETE };
	struct kl_context_menu *context;
	struct kl_window_event event;
	unsigned index;

	setup();
	context = open_menu();
	for (index = 0; index < 7U; index++) {
		memset(&event, 0, sizeof(event));
		event.kind = taken_kinds[index];
		check("the pointer's and the text's inputs are the menu's", keiui_menus_take(chrome.menus, &event) == 1);
	}
	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_RESIZE;
	check("a new size is the program's", keiui_menus_take(chrome.menus, &event) == 0);
	event.kind = KL_WINDOW_CLOSE;
	check("a close is the program's", keiui_menus_take(chrome.menus, &event) == 0);

	/* Closed: everything is the program's again. */
	keiui_menus_finish(chrome.menus);
	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_MOTION;
	check("a motion after the close is the program's", keiui_menus_take(chrome.menus, &event) == 0);
	kl_context_menu_destroy(context);
	teardown();
}

/* The text input is lent from the first popup to the last, and a box of the bar being edited is left first. */
static void
test_text_input(void)
{
	struct kl_context_menu *context;
	struct kl_context_menu *second;

	setup();
	context = open_menu();
	check("lent at the opening", lent_count == 1U && returned_count == 0U && chrome.menu_text == 1);
	(void)press(KL_KEY_DOWN);
	(void)press(KL_KEY_DOWN);
	(void)press(KL_KEY_RIGHT);
	(void)press(KL_KEY_LEFT);
	check("a submenu neither lends nor returns", lent_count == 1U && returned_count == 0U && chrome.menu_text == 1);
	(void)press(KL_KEY_ESC);
	check("returned at the close", returned_count == 1U && chrome.menu_text == 0);

	/* A menu opened over one still open: each lend has its return. */
	kl_context_menu_destroy(context);
	context = open_menu();
	second = open_menu();
	check("one lend open", lent_count == 3U && returned_count == 2U && chrome.menu_text == 1);
	kl_context_menu_destroy(second);
	check("returned by destroying the menu", returned_count == 3U && chrome.menu_text == 0);
	kl_context_menu_destroy(context);
	teardown();

	/* A box being edited ends before the menu borrows. */
	setup();
	chrome.editing = 1;
	context = open_menu();
	check("the editing ended first", edit_ended_count == 1U && lent_at_edit_end == 0U && lent_count == 1U);
	kl_context_menu_destroy(context);
	teardown();

	/* The window going with a menu open returns it. */
	setup();
	context = open_menu();
	teardown();
	check("returned when the menus go", returned_count == 1U);
	kl_context_menu_destroy(context);
}

/* The keys keep the selection in sight, and the wheel and a touch pad scroll the popup under the pointer. */
static void
test_scroll(void)
{
	struct kl_context_menu *context;
	struct menu_popup *popup;
	unsigned index;
	char label[16];

	/* Twenty more rows: 23 rows of 30 and 12 of spaces, shown 132 high (4 rows). */
	setup();
	(void)kl_menu_begin(menu);
	for (index = 0; index < 20U; index++) {
		(void)snprintf(label, sizeof(label), "Row %u", index);
		(void)kl_menu_append(menu, 100U + index, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, label, 100U + index);
	}
	(void)kl_menu_commit(menu);
	context = open_menu();
	popup = &chrome.menus->popups[0];
	popup->height = 132;
	check("the content's height", popup->full == 702);

	/* End shows the last row, Home the first. */
	(void)press(KL_KEY_END);
	check("End scrolls to the end", popup->scroll == 570);
	(void)press(KL_KEY_HOME);
	check("Home scrolls back", popup->scroll == 0);

	/* With the pointer on no popup nothing scrolls. */
	keiui_menus_axis(chrome.menus, WL_POINTER_AXIS_VERTICAL_SCROLL, 10.0);
	check("no popup under the pointer", popup->scroll == 0);

	/* A wheel's 10 units scroll 30 pixels; 1200 units are held to 90. */
	chrome.menus->over = 0;
	chrome.menus->pointer_x = (double)MENU_MARGIN + 20.0;
	chrome.menus->pointer_y = (double)MENU_MARGIN + 20.0;
	keiui_menus_axis(chrome.menus, WL_POINTER_AXIS_VERTICAL_SCROLL, 10.0);
	check("a wheel's units are tripled", popup->scroll == 30);
	check("the row now under the pointer is selected", popup->selected == TEST_SUBMENU);
	keiui_menus_axis(chrome.menus, WL_POINTER_AXIS_VERTICAL_SCROLL, 1200.0);
	check("one event scrolls 90 at the most", popup->scroll == 120);
	keiui_menus_axis(chrome.menus, WL_POINTER_AXIS_VERTICAL_SCROLL, -1200.0);
	check("and back", popup->scroll == 30);
	keiui_menus_axis(chrome.menus, WL_POINTER_AXIS_HORIZONTAL_SCROLL, 10.0);
	check("the horizontal axis does nothing", popup->scroll == 30);

	/* A touch pad sends pixels, small parts of them too; the frame's end makes the next a wheel's. */
	keiui_menus_axis_source(chrome.menus, WL_POINTER_AXIS_SOURCE_FINGER);
	keiui_menus_axis(chrome.menus, WL_POINTER_AXIS_VERTICAL_SCROLL, 5.0);
	check("fingers scroll their pixels", popup->scroll == 35);
	keiui_menus_axis(chrome.menus, WL_POINTER_AXIS_VERTICAL_SCROLL, 0.5);
	keiui_menus_axis(chrome.menus, WL_POINTER_AXIS_VERTICAL_SCROLL, 0.5);
	check("halves add up", popup->scroll == 36);
	keiui_menus_frame(chrome.menus);
	keiui_menus_axis(chrome.menus, WL_POINTER_AXIS_VERTICAL_SCROLL, 1.0);
	check("after the frame a wheel again", popup->scroll == 39);

	/* The ends hold. */
	keiui_menus_axis(chrome.menus, WL_POINTER_AXIS_VERTICAL_SCROLL, -1200.0);
	check("not above the top", popup->scroll == 0);
	for (index = 0; index < 10U; index++)
		keiui_menus_axis(chrome.menus, WL_POINTER_AXIS_VERTICAL_SCROLL, 1200.0);
	check("not past the end", popup->scroll == 570);

	kl_context_menu_destroy(context);
	teardown();
}

/* A popup appearing under a pointer that has not moved selects nothing, also after the pointer moved before the keys opened it. */
static void
test_seen(void)
{
	struct kl_context_menu *context;

	setup();
	context = open_menu();

	/* The pointer moves onto the first row, then the keys open the submenu of the second, which appears under it. */
	chrome.menus->over = 0;
	(void)keiui_menus_motion(chrome.menus, (double)MENU_MARGIN + 50.0, (double)MENU_MARGIN + 15.0);
	check("the row under the pointer", selected(0) == TEST_FIRST);
	(void)press(KL_KEY_DOWN);
	(void)press(KL_KEY_RIGHT);

	/* The submenu's place has the pointer on its first row. */
	chrome.menus->popups[1].x = 10;
	chrome.menus->popups[1].y = 5;
	(void)press(KL_KEY_DOWN);
	check("the keys moved on", selected(1) == TEST_CHILD_LAST);
	(void)keiui_menus_enter(chrome.menus, chrome.menus->popups[1].surface, (double)MENU_MARGIN + 40.0, (double)MENU_MARGIN + 10.0);
	check("an enter without a move keeps the key's selection", selected(1) == TEST_CHILD_LAST);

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
	(void)popup;
	menus->settling++;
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

struct kl_window_event *
keiui_window_push(
	struct kl_window *given,
	unsigned kind)
{
	(void)given;
	memset(&queued, 0, sizeof(queued));
	queued.kind = kind;
	queued_count++;
	return &queued;
}

void
keiui_chrome_text_lend(
	struct keiui_chrome *given)
{
	(void)given;
	lent_count++;
}

void
keiui_chrome_text_return(
	struct keiui_chrome *given)
{
	(void)given;
	returned_count++;
}

void
keiui_chrome_edit_end(
	struct keiui_chrome *given,
	unsigned how)
{
	(void)how;
	edit_ended_count++;
	lent_at_edit_end = lent_count;
	given->editing = 0;
}
