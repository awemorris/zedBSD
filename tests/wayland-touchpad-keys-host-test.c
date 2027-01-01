/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of keys drawn on the screen and typed by tapping a touch
 * pad: the real touch pad layer (touchpad.c) and the real carrying out of
 * its actions (input.c), with the seat faked.
 *
 * A tap on a key and a touch right after it that moves on to the next key
 * types the first key once, on a system dialog, the login and lock screens
 * and the on-screen keyboard; a quick second tap whose finger slips types
 * once more, and no press is left without its release.  Over a window the
 * same touch is still a tap drag, and a drag begun there ends even when a
 * dialog came meanwhile.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/wayland -Iapps/keiland/include -no-pie \
 *    -ffunction-sections -Wl,--gc-sections \
 *    -Wl,--unresolved-symbols=ignore-all \
 *    tests/wayland-touchpad-keys-host-test.c \
 *    userland/desktop/wayland/touchpad.c \
 *    userland/desktop/wayland/pointer-accel.c -lm -o <out> && <out>
 */

#include "userland/desktop/wayland/input.c"

#include <stdio.h>
#include <string.h>

/* The pad's units a millimetre, and the width of a key with its gap in the pointer's pixels. */
#define TEST_RESOLUTION		12
#define TEST_KEY		125

/* The compositor, the pad, the clock and the tracking identifiers. */
static struct kwl_server test_server;
static struct kwl_touchpad test_pad;
static uint64_t test_now = 1000U;
static int32_t test_tracking;

/* Whether a system dialog holds the input, and whether the on-screen keyboard is under the pointer. */
static int test_dialog;
static int test_keyboard;

/* The presses the seat heard, by the key under the pointer, and its releases. */
static unsigned test_pressed[4];
static unsigned test_presses;
static unsigned test_releases;

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

/* The fakes of the compositor's parts the actions reach. */
int kwl_system_dialog_holds(struct kwl_server *server) { (void)server; return test_dialog; }
int kwl_keyboard_at(int32_t x, int32_t y) { (void)x; (void)y; return test_keyboard; }
int kwl_menu_is_open(void) { return 0; }
unsigned kwl_bar_popups_open(void) { return 0U; }
void kwl_seat_frame(struct kwl_server *server) { (void)server; }
void kwl_glass_gesture(struct kwl_server *server, uint32_t gesture, uint32_t phase, int32_t travel_um, int32_t speed) { (void)server; (void)gesture; (void)phase; (void)travel_um; (void)speed; }
void kwl_seat_axis_rest(struct kwl_server *server, uint32_t time) { (void)server; (void)time; }
void kwl_seat_axis_stop(struct kwl_server *server, uint32_t time) { (void)server; (void)time; }

/* The seat's button: a press counts for the key under the pointer. */
void
kwl_seat_button(
	struct kwl_server *server,
	uint32_t time,
	uint32_t button,
	uint32_t state)
{
	(void)time;
	(void)button;
	if (state == 0U) {
		server->buttons_down &= ~1U;
		test_releases++;
		return;
	}
	server->buttons_down |= 1U;
	test_presses++;
	if (server->pointer_x >= 0 && server->pointer_x / TEST_KEY < 4)
		test_pressed[server->pointer_x / TEST_KEY]++;
}

/* Counts a check, and says which failed. */
static void
check(
	int passed,
	const char *where,
	const char *what)
{
	test_checks++;
	if (!passed) {
		test_failures++;
		fprintf(stderr, "FAIL %s: %s\n", where, what);
	}
}

/* Ends a report: its motions move the pointer here, the rest is carried out as the main thread does. */
static void
report(void)
{
	struct kwl_input_pad pad;
	struct kwl_touchpad_actions actions;
	unsigned index;

	kwl_touchpad_frame(&test_pad, test_now, &actions);
	for (index = 0U; index < actions.count; index++) {
		memset(&pad, 0, sizeof(pad));
		if (actions.actions[index].kind == KWL_TOUCHPAD_MOTION) {
			test_server.pointer_x += actions.actions[index].dx;
			continue;
		}
		pad.actions.count = 1U;
		pad.actions.actions[0] = actions.actions[index];
		apply_touchpad_actions(&test_server, &pad, 0U);
	}
	test_now += 8U;
}

/* Touches the pad, moves the finger this many units in this many reports, and lifts it. */
static void
touch(
	int32_t units,
	int32_t reports)
{
	int32_t index;

	kwl_touchpad_event(&test_pad, 3U, 0x2fU, 0);
	kwl_touchpad_event(&test_pad, 3U, 0x39U, ++test_tracking);
	kwl_touchpad_event(&test_pad, 3U, 0x35U, 600);
	kwl_touchpad_event(&test_pad, 3U, 0x36U, 300);
	report();
	for (index = 1; index <= reports; index++) {
		kwl_touchpad_event(&test_pad, 3U, 0x35U, 600 + units * index / reports);
		report();
	}
	kwl_touchpad_event(&test_pad, 3U, 0x39U, -1);
	report();
}

/* Starts a case with the pointer in the middle of the first key and nothing pressed. */
static void
begin(void)
{
	kwl_touchpad_init(&test_pad, TEST_RESOLUTION, TEST_RESOLUTION);
	test_server.pointer_x = 60;
	test_server.buttons_down = 0U;
	memset(test_pressed, 0, sizeof(test_pressed));
	test_presses = 0U;
	test_releases = 0U;
	test_now += 5000U;
}

/* The touches where a press types. */
static void
test_types(
	const char *where)
{
	uint64_t gap;

	/* A tap, on to the next key within the drag's time or after it, and a tap there. */
	for (gap = 40U; gap <= 400U; gap += 40U) {
		begin();
		touch(0, 8);
		test_now += gap;
		touch(160, 16);
		test_now += 120U;
		touch(0, 8);
		check(test_pressed[0] == 1U && test_pressed[1] == 1U && test_presses == 2U, where, "two keys typed once each");
		check(test_releases == 2U && test_server.buttons_down == 0U, where, "every press is let go");
	}

	/* The same key twice, the second tap slipping over a millimetre. */
	begin();
	touch(0, 8);
	test_now += 100U;
	touch(16, 6);
	check(test_pressed[0] == 2U && test_presses == 2U && test_releases == 2U, where, "a slipping second tap types once");

	/* The same key twice, the second tap still. */
	begin();
	touch(0, 8);
	test_now += 100U;
	touch(0, 8);
	check(test_pressed[0] == 2U && test_presses == 2U && test_releases == 2U, where, "a still second tap types once");
}

/* Touches the pad with one or two fingers that stay where they are for so many reports, and lifts them together. */
static void
hold(
	unsigned fingers,
	unsigned reports)
{
	unsigned index;

	/* The fingers land in one report. */
	for (index = 0U; index < fingers; index++) {
		kwl_touchpad_event(&test_pad, 3U, 0x2fU, (int32_t)index);
		kwl_touchpad_event(&test_pad, 3U, 0x39U, ++test_tracking);
		kwl_touchpad_event(&test_pad, 3U, 0x35U, 600 + 200 * (int32_t)index);
		kwl_touchpad_event(&test_pad, 3U, 0x36U, 300);
	}
	for (index = 0U; index < reports; index++)
		report();

	/* They lift in the last one. */
	for (index = 0U; index < fingers; index++) {
		kwl_touchpad_event(&test_pad, 3U, 0x2fU, (int32_t)index);
		kwl_touchpad_event(&test_pad, 3U, 0x39U, -1);
	}
	report();
}

/* How long a touch may last to be a tap: one finger a quarter of a second, two fingers 180 ms. */
static void
test_lengths(void)
{
	/* One finger, in reports of 8 ms: 80, 184, 200 and 248 ms click once, 256 and 400 ms do not. */
	static const unsigned taps[4] = { 10U, 23U, 25U, 31U };
	static const unsigned longer[2] = { 32U, 50U };
	unsigned index;

	for (index = 0U; index < 4U; index++) {
		begin();
		hold(1U, taps[index]);
		check(test_presses == 1U && test_releases == 1U, "one finger", "a touch of up to 250 ms clicks once");
	}
	for (index = 0U; index < 2U; index++) {
		begin();
		hold(1U, longer[index]);
		check(test_presses == 0U && test_releases == 0U, "one finger", "a longer touch does not click");
	}

	/* A slow second tap is the second click. */
	begin();
	hold(1U, 10U);
	test_now += 100U;
	hold(1U, 25U);
	check(test_presses == 2U && test_releases == 2U, "one finger", "a slow second tap clicks again");

	/* A slow touch that moves over three millimetres only moves the pointer. */
	begin();
	touch(48, 24);
	check(test_presses == 0U, "one finger", "a slow touch that moves does not click");

	/* Two fingers keep the shorter time: 176 ms clicks, 184 ms does not. */
	begin();
	hold(2U, 22U);
	check(test_presses == 1U && test_releases == 1U, "two fingers", "a touch of up to 180 ms clicks once");
	begin();
	hold(2U, 23U);
	check(test_presses == 0U && test_releases == 0U, "two fingers", "a longer touch does not click");
}

int
main(void)
{
	/* Where a press types. */
	test_dialog = 1;
	test_types("dialog");
	test_dialog = 0;
	test_server.greeter = 1;
	test_types("login");
	test_server.greeter = 0;
	test_server.locked = 1;
	test_types("lock");
	test_server.locked = 0;
	test_keyboard = 1;
	test_types("on-screen keyboard");
	test_keyboard = 0;

	/* How long a tap may take. */
	test_lengths();

	/* Over a window the touch after the tap drags, from where the tap was. */
	begin();
	touch(0, 8);
	test_now += 100U;
	touch(160, 16);
	check(test_pressed[0] == 2U && test_presses == 2U && test_releases == 2U, "window", "a tap drag presses where the tap was");

	/* A drag begun over a window ends under a dialog that came meanwhile. */
	begin();
	touch(0, 8);
	test_now += 100U;
	kwl_touchpad_event(&test_pad, 3U, 0x39U, ++test_tracking);
	kwl_touchpad_event(&test_pad, 3U, 0x35U, 600);
	report();
	kwl_touchpad_event(&test_pad, 3U, 0x35U, 700);
	report();
	check(test_server.buttons_down == 1U, "dialog comes", "the drag holds the button");
	test_dialog = 1;
	kwl_touchpad_event(&test_pad, 3U, 0x39U, -1);
	report();
	check(test_presses == 2U && test_releases == 2U && test_server.buttons_down == 0U, "dialog comes", "the drag lets go once");

	/* The result. */
	printf("wayland-touchpad-keys: %u checks, %u failures\n", test_checks, test_failures);
	return test_failures != 0U;
}
