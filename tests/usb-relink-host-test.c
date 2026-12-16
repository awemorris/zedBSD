/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the relink limit of a USB root port on the host.
 *
 * A port allows three relinks in a window of sixty seconds.  The fourth
 * request in the window gives the port up (told once); after that every
 * request is refused until the port shows a real connection change, or
 * nothing connected.  The connection change a relink itself causes does not
 * count as real.  A window that is a full sixty seconds old has ended.  The
 * expected values are written from those rules, not taken from the output of
 * the functions.
 *
 * Build and run from the top of the tree:
 *   cc -std=c99 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *      -Iinclude tests/usb-relink-host-test.c -o build/tmp/usb-relink-host-test
 *   build/tmp/usb-relink-host-test
 *
 * The last line is "usb-relink-host-test: PASS".
 */

#include <drivers/usb/usb-relink.h>

#include <stdio.h>
#include <string.h>

#define GO DRV_USB_RELINK_GO
#define PENDING DRV_USB_RELINK_PENDING
#define GIVE_UP DRV_USB_RELINK_GIVE_UP
#define REFUSED DRV_USB_RELINK_REFUSED

static unsigned checks;
static unsigned failures;

/* Records one check. */
static void
check(
	const char *name,
	unsigned long got,
	unsigned long want)
{
	checks++;
	if (got == want)
		return;

	failures++;
	printf("FAIL %s: got %lu want %lu\n", name, got, want);
}

/* The core's scan takes the change the relink caused, for the device with the generation 7. */
static int
scan_own(
	struct drv_usb_relink_state *state)
{
	return drv_usb_relink_observe(state, 1, 1, 7);
}

/*
 * Asks for a relink of the device with the generation 7.  The scan of the
 * core took the change of an earlier relink before this one is asked.
 */
static enum drv_usb_relink_verdict
ask(
	struct drv_usb_relink_state *state,
	uint64_t now_ms)
{
	if (state->pending != 0U)
		(void)scan_own(state);
	return drv_usb_relink_request(state, now_ms, 7);
}

/* T1: three requests in a window are made, the fourth gives the port up, the rest are refused. */
static void
test_limit(void)
{
	struct drv_usb_relink_state state;

	memset(&state, 0, sizeof(state));
	check("limit 1", ask(&state, 1000), GO);
	check("limit 2", ask(&state, 2000), GO);
	check("limit 3", ask(&state, 3000), GO);
	check("limit 4", ask(&state, 4000), GIVE_UP);
	check("limit 5", ask(&state, 5000), REFUSED);
	check("limit 6", ask(&state, 6000), REFUSED);
	check("limit given up", state.given_up, 1);
}

/* T2: the window is sixty seconds from its first request; the request at exactly the end starts a new one. */
static void
test_window(void)
{
	struct drv_usb_relink_state state;

	memset(&state, 0, sizeof(state));
	check("window 1", ask(&state, 10000), GO);
	check("window 2", ask(&state, 20000), GO);
	check("window 3", ask(&state, 30000), GO);

	/* One millisecond before the end of the window is still inside it. */
	check("window inside", ask(&state, 69999), GIVE_UP);

	memset(&state, 0, sizeof(state));
	check("window b1", ask(&state, 10000), GO);
	check("window b2", ask(&state, 20000), GO);
	check("window b3", ask(&state, 30000), GO);

	/* At sixty seconds from the first request the window has ended. */
	check("window edge", ask(&state, 70000), GO);
	check("window edge start", (unsigned long)state.window_start_ms, 70000);
	check("window edge count", state.count, 1);

	/* The new window has its own three. */
	check("window n2", ask(&state, 71000), GO);
	check("window n3", ask(&state, 72000), GO);
	check("window n4", ask(&state, 73000), GIVE_UP);
}

/* T3: a clock that went back starts a new window instead of counting a negative age. */
static void
test_clock_back(void)
{
	struct drv_usb_relink_state state;

	memset(&state, 0, sizeof(state));
	check("back 1", ask(&state, 500000), GO);
	check("back 2", ask(&state, 500001), GO);
	check("back 3", ask(&state, 500002), GO);
	check("back 4", ask(&state, 100), GO);
	check("back count", state.count, 1);
}

/* T4: the change a relink caused is taken once and does not begin the count again. */
static void
test_own_change(void)
{
	struct drv_usb_relink_state state;

	memset(&state, 0, sizeof(state));
	check("own 1", ask(&state, 1000), GO);
	check("own pending", state.pending, 1);

	/* Looks without a change: nothing happens, the relink is still expected. */
	check("own idle stale", drv_usb_relink_observe(&state, 1, 0, 7), 0);
	check("own idle pending", state.pending, 1);
	check("own idle count", state.count, 1);

	/* The relink's own change is taken, the count stays. */
	check("own taken stale", scan_own(&state), 0);
	check("own taken pending", state.pending, 0);
	check("own taken count", state.count, 1);
	check("own taken start", (unsigned long)state.window_start_ms, 1000);

	check("own 2", ask(&state, 2000), GO);
	check("own 3", ask(&state, 3000), GO);

	/* Three relinks through their own changes still end in the give up. */
	check("own 4", ask(&state, 4000), GIVE_UP);
}

/* T5: a real change begins the count again and takes the give up away. */
static void
test_real_change(void)
{
	struct drv_usb_relink_state state;

	memset(&state, 0, sizeof(state));
	(void)ask(&state, 1000);
	(void)ask(&state, 2000);
	(void)ask(&state, 3000);
	(void)scan_own(&state);
	check("real giveup", ask(&state, 4000), GIVE_UP);
	check("real still given up", ask(&state, 5000), REFUSED);

	/* A change with no relink pending is a new device. */
	check("real stale", drv_usb_relink_observe(&state, 1, 1, 9), 0);
	check("real count", state.count, 0);
	check("real given_up", state.given_up, 0);
	check("real 1", ask(&state, 6000), GO);
	check("real 2", ask(&state, 7000), GO);
	check("real 3", ask(&state, 8000), GO);
	check("real 4", ask(&state, 9000), GIVE_UP);
}

/* T6: a port with nothing connected begins the count again, and forgets a pending relink. */
static void
test_unplug(void)
{
	struct drv_usb_relink_state state;

	memset(&state, 0, sizeof(state));
	(void)ask(&state, 1000);
	(void)ask(&state, 2000);
	(void)ask(&state, 3000);
	(void)scan_own(&state);
	check("unplug giveup", ask(&state, 4000), GIVE_UP);

	(void)drv_usb_relink_observe(&state, 0, 0, 0);
	check("unplug count", state.count, 0);
	check("unplug given_up", state.given_up, 0);
	check("unplug pending", state.pending, 0);
	check("unplug again", ask(&state, 5000), GO);

	/* An unplug while a relink was pending: the next change is a real one. */
	(void)drv_usb_relink_observe(&state, 0, 1, 0);
	check("unplug pending cleared", state.pending, 0);
	(void)drv_usb_relink_observe(&state, 1, 1, 7);
	check("unplug real count", state.count, 0);
}

/* T7: a port that was given up stays so without any look at a connected port. */
static void
test_sticky(void)
{
	struct drv_usb_relink_state state;
	unsigned index;

	memset(&state, 0, sizeof(state));
	(void)ask(&state, 1000);
	(void)ask(&state, 2000);
	(void)ask(&state, 3000);
	(void)scan_own(&state);
	check("sticky giveup", ask(&state, 4000), GIVE_UP);
	for (index = 0; index < 5; index++)
		(void)drv_usb_relink_observe(&state, 1, 0, 7);

	/* Well after the window the port is still out of use. */
	check("sticky late", ask(&state, 900000), REFUSED);
}

/* T8: a request that is made while another still waits for its change is the same event: it is not counted, and not made again. */
static void
test_double_request(void)
{
	struct drv_usb_relink_state state;
	unsigned index;

	memset(&state, 0, sizeof(state));
	check("double 1", drv_usb_relink_request(&state, 1000, 7), GO);
	check("double 2", drv_usb_relink_request(&state, 1001, 7), PENDING);
	check("double 3", drv_usb_relink_request(&state, 1002, 7), PENDING);
	check("double 4", drv_usb_relink_request(&state, 1003, 7), PENDING);
	check("double count", state.count, 1);
	check("double pending", state.pending, 1);

	/* One change of the scan takes all of them. */
	check("double stale", scan_own(&state), 0);
	check("double taken", state.pending, 0);

	/* The window still holds the first request only: three more are made, the next gives up. */
	check("double next 1", ask(&state, 2000), GO);
	check("double next 2", ask(&state, 3000), GO);
	check("double next 3", ask(&state, 4000), GIVE_UP);

	/* A port that was given up is refused even while a relink waits. */
	memset(&state, 0, sizeof(state));
	state.given_up = 1;
	state.pending = 1;
	check("double given up", drv_usb_relink_request(&state, 1000, 7), REFUSED);

	/* A port that was given up before a request is not asked about the pending one: refused, not pending. */
	memset(&state, 0, sizeof(state));
	check("double first", drv_usb_relink_request(&state, 1000, 7), GO);
	state.given_up = 1;
	check("double given up later", drv_usb_relink_request(&state, 1001, 7), REFUSED);

	/* Many requests while one waits never reach the limit. */
	memset(&state, 0, sizeof(state));
	check("double many first", drv_usb_relink_request(&state, 1000, 7), GO);
	for (index = 0; index < 20; index++)
		check("double many", drv_usb_relink_request(&state, 1001 + index, 7), PENDING);
	check("double many count", state.count, 1);
	check("double many given up", state.given_up, 0);

	/* The generation follows the latest request. */
	memset(&state, 0, sizeof(state));
	(void)drv_usb_relink_request(&state, 1000, 7);
	(void)drv_usb_relink_request(&state, 1001, 8);
	check("double generation", (unsigned long)state.device_generation, 8);
}

/* T9: a change a relink asked for a device that was replaced since is only acknowledged. */
static void
test_stale_generation(void)
{
	struct drv_usb_relink_state state;

	/* The relink was asked for device 7 and the port now holds device 8. */
	memset(&state, 0, sizeof(state));
	(void)drv_usb_relink_request(&state, 1000, 7);
	check("stale replaced", drv_usb_relink_observe(&state, 1, 1, 8), 1);
	check("stale taken", state.pending, 0);
	check("stale count kept", state.count, 1);

	/* The relink was asked for the device the port holds: the core takes it away. */
	memset(&state, 0, sizeof(state));
	(void)drv_usb_relink_request(&state, 1000, 7);
	check("stale same device", drv_usb_relink_observe(&state, 1, 1, 7), 0);

	/* The device is not held by the core any more (zero): the change is the relink's own. */
	memset(&state, 0, sizeof(state));
	(void)drv_usb_relink_request(&state, 1000, 7);
	check("stale no device", drv_usb_relink_observe(&state, 1, 1, 0), 0);
	check("stale no device taken", state.pending, 0);

	/* Without a change the generation is not looked at. */
	memset(&state, 0, sizeof(state));
	(void)drv_usb_relink_request(&state, 1000, 7);
	check("stale no change", drv_usb_relink_observe(&state, 1, 0, 8), 0);
	check("stale no change pending", state.pending, 1);

	/* A change that no relink asked for is never stale, whatever the generation. */
	memset(&state, 0, sizeof(state));
	state.device_generation = 7;
	check("stale real change", drv_usb_relink_observe(&state, 1, 1, 8), 0);
}

int
main(void)
{
	test_limit();
	test_window();
	test_clock_back();
	test_own_change();
	test_real_change();
	test_unplug();
	test_sticky();
	test_double_request();
	test_stale_generation();

	printf("usb-relink-host-test: %u checks, %u failures\n", checks, failures);
	if (failures != 0) {
		printf("usb-relink-host-test: FAIL\n");
		return 1;
	}
	printf("usb-relink-host-test: PASS\n");
	return 0;
}
