/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of which moves of the pointer draw a frame.
 *
 * A move over a window's own area, or over the empty desktop, draws none
 * while the cursor plane shows the cursor, with opaque and with see-through
 * windows alike: a frame of the move would show the same picture and take
 * the refresh of the window's next one (a video lost one for each move).  A
 * title bar lights under the pointer, so a move there draws; so does every
 * move whose cursor is in the frames, all of the output with see-through
 * windows, the cursor's two places with opaque ones.
 *
 * The real shell (shell.c) and damage (damage.c), with the rest of the
 * compositor faked.
 *
 *   sh tests/wayland-pointer-calm-host-test.sh
 */

#include "userland/desktop/wayland/kwl.h"
#include "userland/desktop/wayland/glass.h"
#include "userland/desktop/wayland/plane.h"

#include <stdio.h>
#include <string.h>

/* No window is out of sight here (suspended.c). */
int kwl_suspended_surface(struct kwl_object *surface) { (void)surface; return 0; }

/* The output's size. */
#define TEST_WIDTH	1920
#define TEST_HEIGHT	1080

/* What a move draws. */
enum test_drawn {
	TEST_NOTHING,
	TEST_PLACES,
	TEST_OUTPUT
};

/* The server, a window of a client on its desktop, and the window's toplevel. */
static struct kwl_server test_server;
static struct kwl_client test_client;
static struct kwl_object test_window;
static struct kwl_object test_toplevel;

/* Whether the cursor plane shows the cursor, and whether a menu is open. */
static int test_plane;
static int test_menu;

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

static void test_start(float opacity);
static void test_move(int32_t x, int32_t y, enum test_drawn drawn, const char *what);

int
main(
	void)
{
	float opacity;
	unsigned index;

	/* Opaque windows, then see-through ones. */
	for (index = 0; index < 2U; index++) {
		opacity = 1.0f;
		if (index == 1U)
			opacity = 0.92f;
		test_start(opacity);

		/* The cursor on its plane: only what lights under the pointer draws. */
		test_plane = 1;
		test_move(900, 600, TEST_NOTHING, "plane, over the window's area");
		test_move(100, 600, TEST_NOTHING, "plane, over the desktop");
		test_move(900, 290, TEST_OUTPUT, "plane, over the title bar");
		test_menu = 1;
		test_move(900, 600, TEST_OUTPUT, "plane, a menu open");
		test_menu = 0;

		/* The cursor in the frames: the move draws it. */
		test_plane = 0;
		if (index == 0U)
			test_move(900, 600, TEST_PLACES, "no plane, over the window's area");
		if (index == 1U)
			test_move(900, 600, TEST_OUTPUT, "no plane, over the window's area");
	}

	/* The result. */
	if (test_failures != 0U) {
		printf("wayland-pointer-calm-host-test: FAIL (%u of %u checks)\n", test_failures, test_checks);
		return 1;
	}
	printf("wayland-pointer-calm-host-test: PASS (%u checks)\n", test_checks);
	return 0;
}

/* The glass look at rest with one floating window, its bodies as opaque as asked. */
static void
test_start(
	float opacity)
{
	/* Nothing moves or is open. */
	memset(&test_server, 0, sizeof(test_server));
	memset(&test_client, 0, sizeof(test_client));
	memset(&test_window, 0, sizeof(test_window));
	memset(&test_toplevel, 0, sizeof(test_toplevel));
	test_server.glass = 1;
	test_server.windowed = 1;
	test_server.width = TEST_WIDTH;
	test_server.height = TEST_HEIGHT;
	test_server.window_opacity = opacity;
	test_server.clients = &test_client;

	/* The window, 1000 x 600 at 400, 320. */
	test_client.server = &test_server;
	test_client.objects = &test_window;
	test_window.client = &test_client;
	test_window.id = 7U;
	test_window.kind = KWL_SURFACE;
	test_window.mapped = 1;
	test_window.role = &test_toplevel;
	test_window.current = &test_toplevel;
	test_window.output = KWL_PLANE_ANCHOR;
	test_window.x = 400;
	test_window.y = 320;
	test_window.window_width = 1000U;
	test_window.window_height = 600U;
	test_toplevel.top = &test_toplevel;
}

/* Moves the pointer a little to a place, and checks what the move draws. */
static void
test_move(
	int32_t x,
	int32_t y,
	enum test_drawn drawn,
	const char *what)
{
	enum test_drawn got;

	/* The move, as the input's motion tells it. */
	test_server.dirty = 0;
	test_server.damaged = 0;
	test_server.pointer_x = x;
	test_server.pointer_y = y;
	kwl_damage_pointer(&test_server, x - 10, y);

	/* What the next pass draws for it. */
	got = TEST_NOTHING;
	if (test_server.damaged)
		got = TEST_PLACES;
	if (test_server.dirty)
		got = TEST_OUTPUT;

	/* One more check. */
	test_checks++;
	if (got == drawn)
		return;
	test_failures++;
	printf("FAIL opacity %.2f: %s: drew %d, want %d\n", (double)test_server.window_opacity, what, (int)got, (int)drawn);
}

/* Whether the cursor plane shows the cursor. */
int kwl_cursor_plane_takes(struct kwl_server *server) { (void)server; return test_plane; }

/* Whether a menu is open. */
int kwl_menu_is_open(void) { return test_menu; }

/* Nothing else is open, shown or moving. */
float kwl_home_progress(struct kwl_server *server) { (void)server; return 0.0f; }
int kwl_arrange_showing(struct kwl_server *server) { (void)server; return 0; }
int kwl_bluetooth_ask_showing(void) { return 0; }
int kwl_bluetooth_is_open(void) { return 0; }
int kwl_cloud_is_open(void) { return 0; }
int kwl_corner_showing(void) { return 0; }
int kwl_keyboard_showing(void) { return 0; }
int kwl_network_is_open(void) { return 0; }
int kwl_notify_log_showing(void) { return 0; }
int kwl_notify_popup_showing(void) { return 0; }
int kwl_power_dialog_showing(struct kwl_server *server) { (void)server; return 0; }
int kwl_power_menu_is_open(void) { return 0; }
int kwl_record_panel_showing(void) { return 0; }
int kwl_status_panel_is_open(void) { return 0; }
int kwl_system_dialog_showing(void) { return 0; }
int kwl_volume_is_open(void) { return 0; }
unsigned kwl_popup_collect(struct kwl_server *server, struct kwl_object **popups, unsigned capacity) { (void)server; (void)popups; (void)capacity; return 0U; }

/* One output, and a window drawn with the compositor's title bar. */
int kwl_arrange_glide(struct kwl_server *server, const struct kwl_object *surface, int32_t rect[4]) { (void)server; (void)surface; (void)rect; return 0; }
int kwl_decoration_server(const struct kwl_object *surface) { (void)surface; return 1; }
int kwl_desktop_is(const struct kwl_object *surface) { (void)surface; return 0; }
struct kwl_object *kwl_output_top_window(struct kwl_server *server, unsigned slot) { (void)server; (void)slot; return &test_window; }
struct kwl_object *kwl_sheet_of(const struct kwl_object *parent) { (void)parent; return NULL; }
struct kwl_object *kwl_sheet_parent(const struct kwl_object *surface) { (void)surface; return NULL; }
struct kwl_object *kwl_top_window(struct kwl_server *server) { (void)server; return &test_window; }
unsigned kwl_output_at(struct kwl_server *server, int32_t x, int32_t y) { (void)server; (void)x; (void)y; return KWL_PLANE_ANCHOR; }
void kwl_surface_size(const struct kwl_object *surface, uint32_t *width, uint32_t *height) { *width = surface->window_width; *height = surface->window_height; }
