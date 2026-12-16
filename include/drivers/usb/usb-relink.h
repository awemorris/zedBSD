/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The limit on how often the USB core takes a device off a root port and
 * enumerates it again
 *
 * A device that the core put out of use (a recovery it could not finish)
 * stays so until its port reports a new connection.  The core makes the
 * port report one by relinking: the controller says the connection changed,
 * the core takes the device away and enumerates the port again.  A device
 * that fails again at once, over and over, must not be relinked forever, so
 * a port allows a few relinks in a window of time and then leaves the
 * device out of use until it is plugged in again.  These helpers hold no
 * lock and touch no hardware; the core calls them under its own lock.
 */

#ifndef KERN_DRIVERS_USB_RELINK_H
#define KERN_DRIVERS_USB_RELINK_H

#include <stdint.h>

/* How many relinks one port allows in one window. */
#define DRV_USB_RELINK_MAX 3U

/* The length of the window, in milliseconds. */
#define DRV_USB_RELINK_WINDOW_MS 60000U

/*
 * What the core remembers of one root port.  count is the relinks in the
 * window that began at window_start_ms; given_up is set once the limit was
 * passed; pending is set between a relink and the connection change it made
 * the controller report.
 */
struct drv_usb_relink_state {
	unsigned count;
	uint64_t window_start_ms;
	unsigned given_up;
	unsigned pending;
};

/* What a request for a relink comes to. */
enum drv_usb_relink_verdict {
	/* The relink is made. */
	DRV_USB_RELINK_GO = 0,

	/* The limit was passed by this request: no relink, and the core tells it. */
	DRV_USB_RELINK_GIVE_UP,

	/* The port was given up before: no relink, and nothing more to tell. */
	DRV_USB_RELINK_REFUSED
};

/*
 * Decides a request for a relink at the time now_ms.  A window that is a
 * full length old has ended, and the next request starts a new one.  The
 * request after the limit gives the port up, and the port stays given up
 * until drv_usb_relink_observe sees a real connection change.
 */
static inline enum drv_usb_relink_verdict
drv_usb_relink_request(
	struct drv_usb_relink_state *state,
	uint64_t now_ms)
{
	/* A port that was given up takes no relink. */
	if (state->given_up != 0U)
		return DRV_USB_RELINK_REFUSED;

	/* A window of full length has ended; a clock that went back reads as a huge age. */
	if (state->count != 0U &&
	    now_ms - state->window_start_ms >= DRV_USB_RELINK_WINDOW_MS)
		state->count = 0U;

	/* The first request of a window starts it. */
	if (state->count == 0U)
		state->window_start_ms = now_ms;

	/* One more than the limit gives the port up. */
	if (state->count >= DRV_USB_RELINK_MAX) {
		state->given_up = 1U;
		return DRV_USB_RELINK_GIVE_UP;
	}

	/* The relink is made, and the change it causes is expected. */
	state->count++;
	state->pending = 1U;
	return DRV_USB_RELINK_GO;
}

/*
 * Takes one look of the core at a root port: whether a device is connected
 * and whether the connection changed.  The change a relink caused is the
 * relink's own and counts for nothing; any other change, and a port with
 * nothing connected, is a real plug and begins the count again.
 */
static inline void
drv_usb_relink_observe(
	struct drv_usb_relink_state *state,
	unsigned connected,
	unsigned connection_changed)
{
	/* A port with no device has nothing to count. */
	if (connected == 0U) {
		state->count = 0U;
		state->window_start_ms = 0U;
		state->given_up = 0U;
		state->pending = 0U;
		return;
	}

	/* Without a change there is nothing new. */
	if (connection_changed == 0U)
		return;

	/* The change a relink asked for is taken once. */
	if (state->pending != 0U) {
		state->pending = 0U;
		return;
	}

	/* Any other change is a new device: the count begins again. */
	state->count = 0U;
	state->window_start_ms = 0U;
	state->given_up = 0U;
}

#endif
