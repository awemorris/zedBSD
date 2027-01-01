/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pacing of the Terminal's frames (frame-wayland.c) while the compositor
 * says its window is out of sight, with a stand-in window system: nothing is
 * drawn then (the wait is the watchdog's, so the loop still wakes), and the
 * first input after the window is seen again is drawn at once.  Where the
 * window is not out of sight the waits are those of the pace alone.
 *
 * sh tests/terminal-suspended-host-test.sh
 */

#include "terminal.h"

#include <wayland-client.h>

#include <stdio.h>
#include <string.h>

static int checks;
static int failures;

#define CHECK(cond) do { \
	checks++; \
	if (!(cond)) { \
		failures++; \
		fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #cond); \
	} \
} while (0)

/* Whether the stand-in window is out of sight. */
static int mock_suspended;

/* How often the stand-in window was asked whether it is out of sight. */
static unsigned mock_asked;

/* The stand-in objects, used only by their addresses. */
static char mock_window_object;
static char mock_surface_object;
static char mock_callback_object;

/* The frame callback's listener and its data, as the pacing added them. */
static const struct wl_callback_listener *mock_listener;
static void *mock_listener_data;

int
kl_window_suspended(
	const struct kl_window *window)
{
	(void)window;
	mock_asked++;
	return mock_suspended;
}

struct wl_surface *
kl_window_surface(
	const struct kl_window *window)
{
	(void)window;
	return (struct wl_surface *)&mock_surface_object;
}

struct wl_callback *
wl_surface_frame(
	struct wl_surface *surface)
{
	(void)surface;
	return (struct wl_callback *)&mock_callback_object;
}

int
wl_callback_add_listener(
	struct wl_callback *callback,
	const struct wl_callback_listener *listener,
	void *data)
{
	(void)callback;
	mock_listener = listener;
	mock_listener_data = data;
	return 0;
}

void
wl_callback_destroy(
	struct wl_callback *callback)
{
	(void)callback;
}

/* The compositor's answer to the frame callback awaited. */
static void
answer_frame(void)
{
	mock_listener->done(mock_listener_data, (struct wl_callback *)&mock_callback_object, 0U);
}

int
main(void)
{
	static struct terminal_window window;
	int asked;
	int wait;

	/* A window before it is made is not asked about. */
	memset(&window, 0, sizeof(window));
	wait = terminal_window_frame_wait(&window, 1000U);
	CHECK(wait == 0);
	CHECK(mock_asked == 0U);

	/* In sight, the pace alone decides: nothing awaited, then a callback awaited, then answered. */
	window.kui = (struct kl_window *)&mock_window_object;
	wait = terminal_window_frame_wait(&window, 1000U);
	CHECK(wait == 0);
	asked = terminal_window_frame_ask(&window, 1000U);
	CHECK(asked == 1);
	terminal_window_frame_shown(&window, asked, 0);
	wait = terminal_window_frame_wait(&window, 1500U);
	CHECK(wait == 500);
	answer_frame();
	wait = terminal_window_frame_wait(&window, 1600U);
	CHECK(wait == 0);

	/* Out of sight, nothing is drawn, though the last frame's callback was answered. */
	mock_suspended = 1;
	wait = terminal_window_frame_wait(&window, 1700U);
	CHECK(wait == (int)TERMINAL_PACE_WATCHDOG_MS);

	/* Nor after a key, which in sight has its frame drawn at once. */
	terminal_pace_input(&window.pace, KL_WINDOW_KEY);
	wait = terminal_window_frame_wait(&window, 1800U);
	CHECK(wait == (int)TERMINAL_PACE_WATCHDOG_MS);

	/* Nor with a callback awaited past the watchdog. */
	mock_suspended = 0;
	asked = terminal_window_frame_ask(&window, 2000U);
	CHECK(asked == 1);
	terminal_window_frame_shown(&window, asked, 0);
	mock_suspended = 1;
	wait = terminal_window_frame_wait(&window, 2100U);
	CHECK(wait == (int)TERMINAL_PACE_WATCHDOG_MS);
	wait = terminal_window_frame_wait(&window, 9000U);
	CHECK(wait == (int)TERMINAL_PACE_WATCHDOG_MS);

	/* Seen again: the end of the state is an input that does not wait, so the frame is drawn at once. */
	mock_suspended = 0;
	terminal_pace_input(&window.pace, KL_WINDOW_SUSPENDED);
	wait = terminal_window_frame_wait(&window, 2200U);
	CHECK(wait == 0);

	/* The verdict. */
	if (failures != 0) {
		printf("terminal-suspended-host-test: FAIL (%d of %d checks)\n", failures, checks);
		return 1;
	}
	printf("terminal-suspended-host-test: PASS (%d checks)\n", checks);
	return 0;
}
