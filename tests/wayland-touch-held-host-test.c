/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of where the fingers of a touch screen go: with the real
 * touch.c and the rest of the compositor faked, a second finger goes to the
 * window under it on the desktop, and nowhere while the lock screen or a
 * system dialog holds the input, or App Home or Wiseview covers the window.
 * Two or three fingers that come in from the bottom edge are the shell's
 * (the group's press) over a window that is no game, and stay the window's
 * over a game.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/wayland -Iapps/keiland/include -no-pie \
 *    -Wl,--unresolved-symbols=ignore-all \
 *    tests/wayland-touch-held-host-test.c \
 *    userland/desktop/wayland/edge.c \
 *    userland/desktop/wayland/client-units.c -o <out> -lm && <out>
 */

#include "userland/desktop/wayland/touch.c"

#include <stdio.h>
#include <string.h>

/* The server, a client with one window, and its wl_touch. */
static struct kwl_server test_server;
static struct kwl_client test_client;
static struct kwl_object test_window;
static struct kwl_object test_touch;
static struct kwl_input_device test_input;

/* Whether the faked system dialog holds the input, what covers the desktop, and the downs the client heard. */
static int test_dialog;
static unsigned test_covers;
static unsigned test_downs;

/* What the faked shell answers to a button, how many it heard, and whether a game has the screen. */
static int test_shell_takes;
static unsigned test_shell_presses;
static int test_edges_off;

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

/* The fakes of the compositor's other parts that a finger reaches. */
struct kwl_object *kwl_glass_body_at(struct kwl_server *server, int32_t x, int32_t y) { (void)server; (void)x; (void)y; return &test_window; }
struct kwl_object *kwl_glass_title_at(struct kwl_server *server, int32_t x, int32_t y) { (void)server; (void)x; (void)y; return NULL; }
struct kwl_object *kwl_subsurface_at(struct kwl_object *surface, int32_t x, int32_t y) { (void)surface; (void)x; (void)y; return NULL; }
int kwl_system_dialog_holds(struct kwl_server *server) { (void)server; return test_dialog; }
int kwl_record_panel_covers(void) { return 0; }
unsigned kwl_glass_covers(struct kwl_server *server) { (void)server; return test_covers; }
int kwl_keyboard_at(int32_t x, int32_t y) { (void)x; (void)y; return 0; }
void kwl_surface_size(const struct kwl_object *surface, uint32_t *width, uint32_t *height) { (void)surface; *width = 1920U; *height = 1200U; }
int kwl_seat_button_shell(struct kwl_server *server, uint32_t time, uint32_t button, uint32_t state) { (void)server; (void)time; (void)button; if (state != 0U) test_shell_presses++; return test_shell_takes; }
int kwl_game_mode_edges_off(struct kwl_server *server) { (void)server; return test_edges_off; }
struct kwl_object *kwl_surface_under(struct kwl_server *server) { (void)server; return &test_window; }
void kwl_seat_pointer_update(struct kwl_server *server) { server->pointer_surface = &test_window; }
void kwl_seat_cancel_pointer(struct kwl_server *server) { (void)server; }
uint32_t kwl_next_serial(struct kwl_server *server) { (void)server; return 7U; }
int kwl_emit(struct kwl_client *client, uint32_t object, uint32_t opcode, const void *payload, size_t size) { (void)client; (void)object; (void)payload; (void)size; if (opcode == TOUCH_DOWN) test_downs++; return 0; }
uint64_t kwl_milliseconds(void) { return 1000U; }
void kwl_key_ask_pressed(struct kwl_object *surface) { (void)surface; }
int kwl_input_secret(struct kwl_server *server) { (void)server; return 1; }
int kwl_input_unknown(struct kwl_server *server) { (void)server; return 1; }
void kwl_super_tap_cancel(struct kwl_super_tap *tap) { (void)tap; }
void kwl_damage_pointer(struct kwl_server *server, int32_t x, int32_t y) { (void)server; (void)x; (void)y; }
void kwl_pointer_absolute(struct kwl_server *server) { (void)server; }
void kwl_pointer_warp_to(struct kwl_server *server, int32_t x, int32_t y) { server->pointer_x = x; server->pointer_y = y; }
int kwl_seat_motion_shell(struct kwl_server *server, uint32_t time) { (void)server; (void)time; return 0; }
void kwl_timer_wake_at(struct kwl_server *server, struct kwl_timer *timer, const char *name, uint64_t at_ms) { (void)server; (void)timer; (void)name; (void)at_ms; }
int kwl_log_frames(struct kwl_server *server) { (void)server; return 0; }

/* Puts two fingers down and gives how many downs the client heard. */
static unsigned
two_fingers(void)
{
	struct touch_report report;
	struct touch_contact *contacts;

	/* Two fingers of one screen, over the window. */
	memset(&report, 0, sizeof(report));
	memset(screens, 0, sizeof(screens));
	screens[0].input = &test_input;
	contacts = screens[0].contacts;
	contacts[0].place_x = 100 * 256;
	contacts[0].place_y = 100 * 256;
	contacts[1].place_x = 900 * 256;
	contacts[1].place_y = 600 * 256;

	/* One after the other. */
	test_downs = 0U;
	contact_begin(&test_server, &screens[0], 0U, &report);
	contact_begin(&test_server, &screens[0], 1U, &report);
	return test_downs;
}

/*
 * Puts some fingers down near the bottom edge, which the shell leaves so that
 * the client hears them, moves them all in, and judges their group, whose
 * press the shell would take; gives the downs the client heard, and the
 * presses the shell heard for the group.
 */
static unsigned
edge_group(
	unsigned fingers,
	unsigned *presses)
{
	struct touch_report report;
	struct touch_contact *contacts;
	unsigned landed;
	unsigned index;

	/* One screen, nothing down. */
	memset(&report, 0, sizeof(report));
	memset(screens, 0, sizeof(screens));
	memset(&group, 0, sizeof(group));
	test_server.focus = &test_window;
	screens[0].input = &test_input;
	contacts = screens[0].contacts;
	test_downs = 0U;

	/* The fingers land 50 pixels above the bottom edge. */
	test_shell_takes = 0;
	for (index = 0U; index < fingers; index++) {
		contacts[index].place_x = (600 + 200 * (int32_t)index) * 256;
		contacts[index].place_y = 1150 * 256;
		contact_begin(&test_server, &screens[0], index, &report);
	}
	landed = test_shell_presses;

	/* All move 150 pixels in. */
	for (index = 0U; index < fingers; index++)
		contacts[index].place_y = 1000 * 256;
	test_shell_takes = 1;
	group_check(&test_server, 50U);

	/* Succeeded: what the shell heard for the group. */
	*presses = test_shell_presses - landed;
	return test_downs;
}

/* Counts a check, and says which failed. */
static void
check(
	int passed,
	const char *what)
{
	test_checks++;
	if (!passed) {
		test_failures++;
		fprintf(stderr, "FAIL %s\n", what);
	}
}

int
main(void)
{
	unsigned count;
	unsigned downs;
	unsigned presses;
	/* A screen with one window, whose client has wl_touch. */
	test_server.width = 1920U;
	test_server.height = 1200U;
	test_server.glass = 1U;
	test_server.windowed = 1U;
	test_server.clients = &test_client;
	test_server.focus = &test_window;
	test_client.server = &test_server;
	test_client.objects = &test_window;
	test_window.client = &test_client;
	test_window.next = &test_touch;
	test_touch.client = &test_client;
	test_touch.kind = KWL_TOUCH;
	test_touch.version = 5U;

	/* The first finger is the shell's here; the second goes to the window only on the desktop. */
	test_shell_takes = 1;
	check(two_fingers() == 1U, "desktop: the window hears the second finger");
	test_dialog = 1;
	check(two_fingers() == 0U, "dialog: no window hears a finger");
	test_dialog = 0;
	test_server.locked = 1U;
	check(two_fingers() == 0U, "lock screen: no window hears a finger");
	test_server.locked = 0U;
	test_covers = KWL_EDGE_COVER_HOME;
	check(two_fingers() == 0U, "App Home: no window hears a finger");
	test_covers = KWL_EDGE_COVER_WISEVIEW;
	check(two_fingers() == 0U, "Wiseview: no window hears a finger");
	test_covers = 0U;
	check(two_fingers() == 1U, "desktop again");

	/* Two or three fingers from the bottom edge, over a window that is no game. */
	test_server.height = 1200U;
	for (count = 2U; count <= 3U; count++) {
		test_edges_off = 0;
		downs = edge_group(count, &presses);
		check(downs == count, "no game: the window hears each finger");
		check(group.state == GROUP_SHELL, "no game: the group is the shell's");
		check(presses == 1U, "no game: the shell hears the group's press");

		/* Over a game the same fingers stay the window's. */
		test_edges_off = 1;
		downs = edge_group(count, &presses);
		check(downs == count, "game: the window hears each finger");
		check(group.state == GROUP_NONE, "game: no group gathers");
		check(presses == 0U, "game: the shell hears no press");
	}

	fprintf(stderr, "touch-held host test: %u checks, %u failures\n", test_checks, test_failures);
	return test_failures == 0U ? 0 : 1;
}
