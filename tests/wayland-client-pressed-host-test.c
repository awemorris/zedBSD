/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of which input counts as the person's press in a client's
 * windows (struct kwl_client's pressed_ms, after which a refused admin
 * dialog may be asked for again): the real seat.c and key-ask.c, with the
 * rest of the compositor faked.  A press noted by kwl_key_ask_pressed
 * counts, for a window and for a surface that is none; lent input does not;
 * and a key that is only delivered to the client, as the virtual keyboard's
 * keys are, does not.
 *
 *   sh tests/wayland-client-pressed-host-test.sh
 */

#include "userland/desktop/wayland/kwl.h"

#include <stdio.h>
#include <string.h>

/* The server, the focused client, its window and a sub-surface deeper than any window's. */
static struct kwl_server test_server;
static struct kwl_client test_client;
static struct kwl_object test_window;
static struct kwl_object test_loop;

/* The faked clock. */
static uint64_t test_now = 1000U;

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

/* Gives the faked clock. */
uint64_t
kwl_milliseconds(
	void)
{
	/* The test's time. */
	return test_now;
}

/* No key is hidden from the log, which is off. */
int
kwl_input_key_hidden(
	struct kwl_server *server,
	uint32_t key)
{
	/* Not hidden. */
	(void)server;
	(void)key;
	return 0;
}

/* Counts a check, and says which failed. */
static void
check(
	int passed,
	const char *what)
{
	/* Counted; a failure is named. */
	test_checks++;
	if (!passed) {
		test_failures++;
		printf("FAIL %s\n", what);
	}
}

/* Runs the cases. */
int
main(
	void)
{
	/* A focused window of a client. */
	test_server.focus = &test_window;
	test_client.server = &test_server;
	test_window.client = &test_client;

	/* A key only delivered is a program's: nothing is noted. */
	kwl_seat_key_deliver(&test_server, 5U, 30U, 1U);
	kwl_seat_key_deliver(&test_server, 6U, 30U, 0U);
	check(test_client.pressed_ms == 0U, "a delivered key is not the person's press");
	check(test_window.key_pressed_ms == 0U, "nor one in the window");

	/* The person's press counts for the client and the window. */
	kwl_key_ask_pressed(&test_window);
	check(test_client.pressed_ms == 1000U, "the person's press counts for the client");
	check(test_window.key_pressed_ms == 1000U, "and for the window");

	/* Lent input moves neither. */
	test_now = 2000U;
	test_server.input_lent = 1U;
	kwl_key_ask_pressed(&test_window);
	check(test_client.pressed_ms == 1000U && test_window.key_pressed_ms == 1000U, "lent input does not count");
	test_server.input_lent = 0U;

	/* A surface without a window of its own still tells the client's time. */
	test_loop.client = &test_client;
	test_loop.sub_parent = &test_loop;
	kwl_key_ask_pressed(&test_loop);
	check(test_client.pressed_ms == 2000U, "a press on a surface of no window counts for the client");
	check(test_window.key_pressed_ms == 1000U, "and for no window");

	/* The result. */
	printf("wayland-client-pressed: %u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0U)
		return 1;

	/* Succeeded. */
	return 0;
}
