/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the rectangle a video's plane is placed by in the glass
 * look (kwl_glass_body_rect, userland/desktop/wayland/shell.c): a docked
 * window whose image is not the docked space's size is drawn unstretched
 * from the space's corner, and the rectangle is the image's own; one that
 * fills the space, is in an animation, or was sent a size a moment ago has
 * the whole space; a floating window has its own place and size.
 *
 *   sh tests/wayland-docked-image-host-test.sh
 */

#include "userland/desktop/wayland/kwl.h"
#include "userland/desktop/wayland/glass.h"

#include <stdio.h>
#include <string.h>

/* The output's size. */
#define TEST_WIDTH	1280U
#define TEST_HEIGHT	800U

/* The server, a window of a client, and the image it shows. */
static struct kwl_server test_server;
static struct kwl_client test_client;
static struct kwl_object test_window;
static struct kwl_object test_image;

/* The window's size as it is drawn, what the on-screen keyboard takes at the bottom, and the time. */
static uint32_t test_width;
static uint32_t test_height;
static int32_t test_keyboard;
static uint64_t test_now = 100000U;

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

static void test_rect(int32_t x, int32_t y, uint32_t width, uint32_t height, const char *what);

/*
 * Runs the cases and reports the count.
 */
int
main(
	void)
{
	int32_t x;
	int32_t y;
	uint32_t space_width;
	uint32_t space_height;

	/* A docked window in the glass look. */
	test_client.server = &test_server;
	test_server.width = TEST_WIDTH;
	test_server.height = TEST_HEIGHT;
	test_server.glass = 1U;
	test_window.client = &test_client;
	test_window.current = &test_image;
	test_window.maximized = 1U;

	/* The docked space: the body of a window whose image has no size. */
	kwl_glass_body_rect(&test_server, &test_window, &x, &y, &space_width, &space_height);

	/* An image that fills it. */
	test_width = space_width;
	test_height = space_height;
	test_rect(x, y, space_width, space_height, "an image of the docked space's size");

	/* The keyboard's panel came, and the client has not drawn the smaller size: drawn at its own, not squeezed. */
	test_keyboard = 300;
	test_rect(x, y, space_width, space_height, "a taller image over the keyboard");

	/* The panel went, and the client still draws the small size: not stretched. */
	test_keyboard = 0;
	test_height = space_height - 300U;
	test_rect(x, y, space_width, space_height - 300U, "a lower image after the keyboard went");

	/* Sent the docked size a moment ago, it is stretched until its client has drawn it, for a while. */
	test_window.resized_ms = test_now;
	test_rect(x, y, space_width, space_height, "an image that waits for its size");
	test_now += 60000U;
	test_rect(x, y, space_width, space_height - 300U, "an image whose size never came");
	test_window.resized_ms = 0U;

	/* Not docked: its place and its image's size. */
	test_window.maximized = 0U;
	test_window.x = 40;
	test_window.y = 90;
	test_rect(40, 90, space_width, space_height - 300U, "a floating window");

	/* Reports the tally. */
	printf("wayland-docked-image-host-test: %u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0U)
		return 1;

	/* Succeeded: every check held. */
	return 0;
}

/* The size a surface is drawn at. */
void
kwl_surface_size(
	const struct kwl_object *surface,
	uint32_t *width,
	uint32_t *height)
{
	(void)surface;
	*width = test_width;
	*height = test_height;
}

/* What the on-screen keyboard's panel takes now. */
void
kwl_keyboard_reserved_now(
	int32_t *right,
	int32_t *bottom)
{
	*right = 0;
	*bottom = test_keyboard;
}

/* The test's clock. */
uint64_t
kwl_milliseconds(
	void)
{
	return test_now;
}

/* No window here glides into a slot. */
int
kwl_arrange_glide(
	struct kwl_server *server,
	const struct kwl_object *surface,
	int32_t body[4])
{
	(void)server;
	(void)surface;
	(void)body;
	return 0;
}

/* Asks for the rectangle and holds it against the one wanted. */
static void
test_rect(
	int32_t x,
	int32_t y,
	uint32_t width,
	uint32_t height,
	const char *what)
{
	int32_t got_x;
	int32_t got_y;
	uint32_t got_width;
	uint32_t got_height;

	/* The rectangle now. */
	kwl_glass_body_rect(&test_server, &test_window, &got_x, &got_y, &got_width, &got_height);
	test_checks++;
	if (got_x == x && got_y == y && got_width == width && got_height == height)
		return;

	/* Another one. */
	test_failures++;
	printf("FAIL %s: %d,%d %ux%u, wanted %d,%d %ux%u\n", what, (int)got_x, (int)got_y, got_width, got_height, (int)x, (int)y, width, height);
}
