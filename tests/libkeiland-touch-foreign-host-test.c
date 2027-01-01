/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of which fingers are a window's own (userland/desktop/
 * libkeiland/ui/window.c): a finger on another surface of the program (a
 * popup's) gives the window nothing until it lifts, and when its surface
 * goes while it is down, and so its lift is never heard, the next finger of
 * that number on the window gives its touch, its moves and its lift.
 *
 *   sh tests/libkeiland-touch-foreign-host-test.sh
 */

#include "userland/desktop/libkeiland/ui/window.c"

/* The window, its surface's and a popup's addresses. */
static struct kl_window window;
static char window_token;
static char popup_token;

/* The checks done and failed. */
static unsigned checks;
static unsigned failures;

static void touch_down(int popup, int32_t id);
static void expect(const unsigned *kinds, unsigned count, const char *what);

/*
 * Runs the cases and reports the count.
 */
int
main(
	void)
{
	static const unsigned whole[] = { KL_WINDOW_TOUCH_DOWN, KL_WINDOW_TOUCH_MOTION, KL_WINDOW_TOUCH_UP };

	/* A finger on the popup, lifted: the window hears nothing of it. */
	window.surface = (struct wl_surface *)(void *)&window_token;
	touch_down(1, 0);
	window_touch_motion(&window, NULL, 0U, 0, 0, 0);
	window_touch_up(&window, NULL, 0U, 0U, 0);
	expect(NULL, 0U, "a finger on the popup");

	/* Then one of that number on the window: all of it. */
	touch_down(0, 0);
	window_touch_motion(&window, NULL, 0U, 0, 0, 0);
	window_touch_up(&window, NULL, 0U, 0U, 0);
	expect(whole, 3U, "a finger on the window");

	/* The popup went under two fingers in turn, whose lifts never came; the next on the window is the window's. */
	touch_down(1, 0);
	touch_down(1, 0);
	touch_down(0, 0);
	window_touch_motion(&window, NULL, 0U, 0, 0, 0);
	window_touch_up(&window, NULL, 0U, 0U, 0);
	expect(whole, 3U, "a finger on the window after the popup went");

	/* One finger on the popup, another on the window: each stays its own. */
	touch_down(1, 0);
	touch_down(0, 1);
	window_touch_motion(&window, NULL, 0U, 0, 0, 0);
	window_touch_motion(&window, NULL, 0U, 1, 0, 0);
	window_touch_up(&window, NULL, 0U, 0U, 0);
	window_touch_up(&window, NULL, 0U, 0U, 1);
	expect(whole, 3U, "a finger on each");

	/* Reports the tally. */
	printf("libkeiland-touch-foreign-host-test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;

	/* Succeeded: every check held. */
	return 0;
}

/* Converts a coordinate of the protocol. */
double
wl_fixed_to_double(
	wl_fixed_t fixed)
{
	return (double)fixed / 256.0;
}

/* Puts a finger down on the window or on the popup. */
static void
touch_down(
	int popup,
	int32_t id)
{
	struct wl_surface *surface;

	/* Which of the two it is on. */
	surface = window.surface;
	if (popup)
		surface = (struct wl_surface *)(void *)&popup_token;
	window_touch_down(&window, NULL, 1U, 0U, surface, id, 0, 0);
}

/* Takes the window's inputs and holds their kinds against those wanted. */
static void
expect(
	const unsigned *kinds,
	unsigned count,
	const char *what)
{
	struct kl_window_event event;
	unsigned got;
	int same;
	int taken;

	/* Each input in its order. */
	got = 0U;
	same = 1;
	for (;;) {
		taken = kl_window_take(&window, &event);
		if (!taken)
			break;
		if (got >= count || event.kind != kinds[got])
			same = 0;
		got++;
	}

	/* The kinds wanted, and no more. */
	checks++;
	if (same && got == count)
		return;
	failures++;
	printf("FAIL %s: %u inputs, wanted %u\n", what, got, count);
}
