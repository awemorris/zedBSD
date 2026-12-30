/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of a menu shortcut's repeat (userland/desktop/wayland/
 * menu-shell.c): an arrow held without a modifier chooses its item again
 * after the keyboards' delay, at their rate, and stops on its release, on
 * another shortcut, a modifier, a change of focus, the lock screen, the
 * login screen, App Home, an open menu, or the item going; no other
 * shortcut repeats.  The real menu-shell.c, with the clock, the timer, the
 * model and the event faked.  Built and run by
 * tests/wayland-menu-repeat-host-test.sh.
 */

#include "userland/desktop/wayland/menu-shell.c"

#include <stdio.h>
#include <string.h>

/* The evdev codes of the modifier key the checks press. */
#define TEST_KEY_SHIFT		42U

/* The items' IDs: Right, Alt+Left, Space and Down. */
#define TEST_ITEM_RIGHT		1U
#define TEST_ITEM_ALT_LEFT	2U
#define TEST_ITEM_SPACE		3U
#define TEST_ITEM_DOWN		4U
#define TEST_ITEMS		4U

/* The server, the window with the menu, another window with it, and one without. */
static struct kwl_server test_server;
static struct kwl_object test_window;
static struct kwl_object test_other;
static struct kwl_object test_bare;
static struct kwl_object test_place;

/* The menu's items and model, and whether the window still has it. */
static struct kwl_menu_item test_items[TEST_ITEMS];
static struct kwl_menu_model test_model;
static unsigned test_model_present;

/* The clock, and the armed timer with its deadline (UINT64_MAX: none). */
static uint64_t test_now;
static struct kwl_timer *test_timer;
static uint64_t test_timer_due;

/* How often each item was chosen, and how often by a repeat. */
static unsigned test_chosen[TEST_ITEMS + 1U];
static unsigned test_repeated;

/* The checks and the failures. */
static unsigned test_checks;
static unsigned test_failed;

static void test_setup(void);
static void test_item(unsigned index, uint32_t id, uint32_t keysym, uint32_t modifiers);
static void test_advance(uint64_t milliseconds);
static int test_press(uint32_t key);
static void test_check(int condition, const char *name);
static void test_short_and_long(void);
static void test_second_key(void);
static void test_stops(void);
static void test_others(void);

/* The clock the test moves by hand. */
uint64_t
kwl_milliseconds(void)
{
	return test_now;
}

/* A timer is named and given its function. */
void
kwl_timer_init(
	struct kwl_timer *timer,
	const char *name,
	kwl_timer_fire_fn *fire)
{
	memset(timer, 0, sizeof(*timer));
	timer->name = name;
	timer->fire = fire;
}

/* The one timer armed, or disarmed with UINT64_MAX. */
void
kwl_timer_set(
	struct kwl_server *server,
	struct kwl_timer *timer,
	uint64_t at_ms)
{
	(void)server;
	test_timer = timer;
	test_timer_due = at_ms;
}

/* The window's menu: the two windows with it share the model. */
struct kwl_menu_model *
kwl_menu_of_surface(
	struct kwl_object *surface,
	struct kwl_object **place)
{
	if (!test_model_present || (surface != &test_window && surface != &test_other))
		return NULL;
	*place = &test_place;
	return &test_model;
}

/* An item by its ID. */
const struct kwl_menu_item *
kwl_menu_item(
	const struct kwl_menu_model *model,
	uint32_t id)
{
	unsigned index;

	for (index = 0; index < model->count; index++) {
		if (model->items[index].id == id)
			return &model->items[index];
	}
	return NULL;
}

/* The choice the client hears, counted by item. */
void
kwl_menu_send_activated(
	struct kwl_object *place,
	const struct kwl_menu_item *item,
	const char *via)
{
	(void)place;
	if (item->id <= TEST_ITEMS)
		test_chosen[item->id]++;
	if (strcmp(via, "repeat") == 0)
		test_repeated++;
}

/* A window focused, the keyboards' delay of 400 ms and 25 a second, and no menu open. */
static void
test_setup(void)
{
	memset(&shell_menu, 0, sizeof(shell_menu));
	memset(&test_server, 0, sizeof(test_server));
	test_server.focus = &test_window;
	test_server.repeat_rate = 25;
	test_server.repeat_delay_ms = 400;
	test_item(0U, TEST_ITEM_RIGHT, 0xff53U, 0U);
	test_item(1U, TEST_ITEM_ALT_LEFT, 0xff51U, KWL_MENU_ALT);
	test_item(2U, TEST_ITEM_SPACE, 0x20U, 0U);
	test_item(3U, TEST_ITEM_DOWN, 0xff54U, 0U);
	test_model.items = test_items;
	test_model.count = TEST_ITEMS;
	test_model_present = 1U;
	memset(test_chosen, 0, sizeof(test_chosen));
	test_repeated = 0U;
	test_now = 1000U;
	test_timer_due = UINT64_MAX;
}

/* One item of the model, visible and enabled at the top. */
static void
test_item(
	unsigned index,
	uint32_t id,
	uint32_t keysym,
	uint32_t modifiers)
{
	struct kwl_menu_item *item;

	item = &test_items[index];
	memset(item, 0, sizeof(*item));
	item->id = id;
	item->parent = KWL_MENU_ROOT;
	item->type = KWL_MENU_NORMAL;
	item->enabled = 1U;
	item->visible = 1U;
	item->keysym = keysym;
	item->modifiers = modifiers;
}

/* Moves the clock a millisecond at a time, firing the timer when it is due. */
static void
test_advance(
	uint64_t milliseconds)
{
	uint64_t end;

	end = test_now + milliseconds;
	while (test_now < end) {
		test_now++;
		if (test_timer_due != UINT64_MAX && test_timer_due <= test_now) {
			test_timer_due = UINT64_MAX;
			test_timer->fire(&test_server, test_timer);
		}
	}
}

/* A press of a key; 1 when the menus took it. */
static int
test_press(
	uint32_t key)
{
	return kwl_menu_key(&test_server, key, 1U);
}

/* Counts a check, and tells of a failed one. */
static void
test_check(
	int condition,
	const char *name)
{
	test_checks++;
	if (condition)
		return;
	test_failed++;
	fprintf(stderr, "FAIL %s\n", name);
}

/* A short press chooses once; a hold past the delay chooses at the rate until its release. */
static void
test_short_and_long(void)
{
	unsigned chosen;

	test_setup();
	(void)test_press(KEY_RIGHT);
	test_advance(100U);
	kwl_menu_key_released(KEY_RIGHT);
	test_advance(1000U);
	test_check(test_chosen[TEST_ITEM_RIGHT] == 1U, "short press: chosen once");

	test_setup();
	(void)test_press(KEY_RIGHT);
	test_advance(399U);
	test_check(test_chosen[TEST_ITEM_RIGHT] == 1U, "hold: nothing before the delay");
	test_advance(1U);
	test_check(test_chosen[TEST_ITEM_RIGHT] == 2U, "hold: the first repeat at the delay");
	test_advance(600U);
	test_check(test_chosen[TEST_ITEM_RIGHT] == 17U, "hold: 25 a second after the delay");
	test_check(test_repeated == 16U, "hold: the repeats say so");

	/* The release, which seat.c tells before anything takes it. */
	kwl_menu_key_released(KEY_RIGHT);
	chosen = test_chosen[TEST_ITEM_RIGHT];
	test_advance(1000U);
	test_check(test_chosen[TEST_ITEM_RIGHT] == chosen, "release: no more");
}

/* A second arrow shortcut held takes the repeat; the first key's release does not end it. */
static void
test_second_key(void)
{
	unsigned right;
	unsigned down;

	test_setup();
	(void)test_press(KEY_RIGHT);
	test_advance(500U);
	(void)test_press(KEY_DOWN);
	right = test_chosen[TEST_ITEM_RIGHT];
	test_advance(600U);
	test_check(test_chosen[TEST_ITEM_RIGHT] == right, "second key: the first stops");
	test_check(test_chosen[TEST_ITEM_DOWN] > 2U, "second key: the new one repeats");

	kwl_menu_key_released(KEY_RIGHT);
	down = test_chosen[TEST_ITEM_DOWN];
	test_advance(200U);
	test_check(test_chosen[TEST_ITEM_DOWN] > down, "second key: the old key's release does not end it");

	kwl_menu_key_released(KEY_DOWN);
	down = test_chosen[TEST_ITEM_DOWN];
	test_advance(200U);
	test_check(test_chosen[TEST_ITEM_DOWN] == down, "second key: its own release does");
}

/* What ends a hold's repeat, one at a time, and that it does not start again. */
static void
test_stops(void)
{
	static const char *const names[] = {
		"modifier", "focus moved", "window gone", "menu gone",
		"App Home", "lock screen", "login screen", "menu open",
		"item disabled", "item hidden", "shortcut changed", "rate turned off"
	};
	unsigned chosen;
	unsigned which;

	for (which = 0U; which < sizeof(names) / sizeof(names[0]); which++) {
		/* A hold that repeats. */
		test_setup();
		(void)test_press(KEY_RIGHT);
		test_advance(500U);
		test_check(test_chosen[TEST_ITEM_RIGHT] > 2U, names[which]);
		chosen = test_chosen[TEST_ITEM_RIGHT];

		/* One thing changes. */
		switch (which) {
		case 0:
			test_server.modifiers = SEAT_SHIFT;
			break;
		case 1:
			test_server.focus = &test_other;
			break;
		case 2:
			kwl_menu_forget(&test_server, &test_window);
			break;
		case 3:
			test_model_present = 0U;
			break;
		case 4:
			test_server.home = 0.5f;
			break;
		case 5:
			test_server.locked = 1U;
			break;
		case 6:
			test_server.greeter = 1U;
			break;
		case 7:
			shell_menu.surface = &test_window;
			break;
		case 8:
			test_items[0].enabled = 0U;
			break;
		case 9:
			test_items[0].visible = 0U;
			break;
		case 10:
			test_items[0].keysym = 0U;
			break;
		default:
			test_server.repeat_rate = 0;
			break;
		}
		test_advance(300U);
		test_check(test_chosen[TEST_ITEM_RIGHT] == chosen, names[which]);

		/* Put back, it does not start again. */
		test_server.modifiers = 0U;
		test_server.focus = &test_window;
		test_server.home = 0.0f;
		test_server.locked = 0U;
		test_server.greeter = 0U;
		test_server.repeat_rate = 25;
		shell_menu.surface = NULL;
		test_model_present = 1U;
		test_item(0U, TEST_ITEM_RIGHT, 0xff53U, 0U);
		test_advance(300U);
		test_check(test_chosen[TEST_ITEM_RIGHT] == chosen, names[which]);
	}
}

/* A rate of 0, other shortcuts, and a window without a menu repeat nothing. */
static void
test_others(void)
{
	int taken;

	test_setup();
	test_server.repeat_rate = 0;
	(void)test_press(KEY_RIGHT);
	test_advance(1000U);
	test_check(test_chosen[TEST_ITEM_RIGHT] == 1U, "rate 0: once");

	test_setup();
	(void)test_press(KEY_SPACE);
	test_advance(1000U);
	test_check(test_chosen[TEST_ITEM_SPACE] == 1U, "Space: once");

	test_setup();
	test_server.modifiers = SEAT_ALT;
	(void)test_press(KEY_LEFT);
	test_advance(1000U);
	test_check(test_chosen[TEST_ITEM_ALT_LEFT] == 1U, "Alt+Left: once");

	test_setup();
	test_server.focus = &test_bare;
	taken = test_press(KEY_RIGHT);
	test_advance(1000U);
	test_check(taken == 0 && test_chosen[TEST_ITEM_RIGHT] == 0U, "no menu: the key goes to the window");
}

int
main(void)
{
	test_short_and_long();
	test_second_key();
	test_stops();
	test_others();

	printf("wayland-menu-repeat: %u checks, %u failures\n", test_checks, test_failed);
	if (test_failed != 0U) {
		printf("wayland-menu-repeat: FAIL\n");
		return 1;
	}
	printf("wayland-menu-repeat: PASS\n");
	return 0;
}
