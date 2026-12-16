/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Recovery of a USB network adapter whose transfers stopped
 *
 * A USB network adapter can stop moving frames while the interface is still
 * up: an endpoint halts, or the host controller ends a transfer in a way
 * that leaves the endpoint halted.  The adapter's worker thread then stops
 * the adapter, clears the halt of every endpoint and starts it again, and
 * tries again after a pause when that fails.  This file keeps only the
 * decisions of that loop: which refusal of a transfer needs a restart, when
 * the next attempt is due, and which attempts are written to the log.  It
 * holds no lock, allocates nothing and touches no hardware; the caller owns
 * the state and holds its own lock around every call.
 *
 * Times are in the scheduler ticks that clock_ticks() counts, and the
 * interval a caller passes is in the same ticks.  They are compared as plain
 * 64-bit numbers, which do not wrap in the life of a machine.
 */

#ifndef KERN_DRIVERS_USB_USB_NET_RECOVERY_H
#define KERN_DRIVERS_USB_USB_NET_RECOVERY_H

#include <limits.h>
#include <stdint.h>

#include <uapi/errno.h>

/* How long the worker waits between two attempts to start the adapter again. */
#define DRV_USB_NET_RECOVERY_MS 5000U

/* Every how many attempts the worker writes a line to the log, after the first. */
#define DRV_USB_NET_RECOVERY_TELL_EVERY 10U

/* What a refused transfer submission says about the adapter. */
enum drv_usb_net_refusal {
	/* The submission was accepted. */
	DRV_USB_NET_REFUSAL_NONE,

	/* A resource was short; the caller tries the same transfer again soon. */
	DRV_USB_NET_REFUSAL_WAIT,

	/* The interface is going down; nothing is wrong with the adapter. */
	DRV_USB_NET_REFUSAL_DOWN,

	/* The transfers are stopped; the worker must start the adapter again. */
	DRV_USB_NET_REFUSAL_RECOVER
};

/*
 * The recovery of one adapter.
 *
 * One instance lives in the adapter and is zeroed while the interface is
 * down.  It says whether the worker owes the adapter a restart and when the
 * next attempt may begin.  The adapter's lock protects it.
 */
struct drv_usb_net_recovery {
	/* Non-zero while the transfers are stopped and the worker must restore them. */
	unsigned wanted;

	/* Non-zero when a restart was asked for after the running attempt began. */
	unsigned asked;

	/* The attempts begun since wanted was set; it stops counting at UINT_MAX. */
	unsigned tries;

	/* The first tick at which the next attempt may begin. */
	uint64_t due;
};

/* What the worker should do about the recovery at a given tick. */
enum drv_usb_net_recovery_state {
	/* No recovery is wanted. */
	DRV_USB_NET_RECOVERY_IDLE,

	/* A recovery is wanted and its attempt may begin now. */
	DRV_USB_NET_RECOVERY_DUE,

	/* A recovery is wanted but its next attempt is still in the future. */
	DRV_USB_NET_RECOVERY_LATER
};

/*
 * Classifies the error of a refused transfer submission.
 *
 * Returns NONE for 0.  A short resource (EBUSY, ENOMEM, EAGAIN, ENOBUFS) is
 * WAIT, because the same transfer is submitted again without stopping the
 * adapter.  ENETDOWN is DOWN, because the interface is being taken down.
 * Anything else (EPIPE, EIO, ENODEV, ETIMEDOUT, EINVAL and the like) is
 * RECOVER, because the endpoint does not take transfers any more.
 */
static inline enum drv_usb_net_refusal
drv_usb_net_refusal(
	int error)
{
	/* The submission was accepted. */
	if (error == 0)
		return DRV_USB_NET_REFUSAL_NONE;

	/* The core or the controller was busy for the moment. */
	if (error == EBUSY)
		return DRV_USB_NET_REFUSAL_WAIT;

	/* A buffer could not be had for the moment. */
	if (error == ENOMEM)
		return DRV_USB_NET_REFUSAL_WAIT;

	/* The submission may be tried again for the moment. */
	if (error == EAGAIN)
		return DRV_USB_NET_REFUSAL_WAIT;

	/* The controller had no room for the transfer for the moment. */
	if (error == ENOBUFS)
		return DRV_USB_NET_REFUSAL_WAIT;

	/* The interface was taken down on purpose. */
	if (error == ENETDOWN)
		return DRV_USB_NET_REFUSAL_DOWN;

	/* The endpoint is halted or the device does not answer. */
	return DRV_USB_NET_REFUSAL_RECOVER;
}

/*
 * Forgets any recovery, for an interface that has just been brought up or
 * a recovery that is no longer wanted.
 */
static inline void
drv_usb_net_recovery_reset(
	struct drv_usb_net_recovery *recovery)
{
	/* Nothing is wanted, nothing was asked, and no attempt has been made. */
	recovery->wanted = 0;
	recovery->asked = 0;
	recovery->tries = 0;
	recovery->due = 0;
}

/*
 * Asks for the transfers to be restored.
 *
 * Any context may ask, as often as it likes.  The first ask makes the
 * recovery wanted and due at once, and returns 1 so the caller can log it.
 * Another ask while one is wanted leaves the due time alone and returns 0.
 * Either way the ask is recorded, so an attempt that is running when it
 * comes does not end the recovery when it succeeds.
 */
static inline int
drv_usb_net_recovery_ask(
	struct drv_usb_net_recovery *recovery,
	uint64_t now)
{
	int newly;

	/* A recovery that was not wanted becomes wanted and due now. */
	newly = 0;
	if (recovery->wanted == 0) {
		recovery->wanted = 1;
		recovery->tries = 0;
		recovery->due = now;
		newly = 1;
	}

	/* The ask is on record, so the attempt now running cannot swallow it. */
	recovery->asked = 1;

	/* Reports whether this ask started the recovery. */
	return newly;
}

/*
 * Reports what the worker should do about the recovery at a tick.
 *
 * IDLE when none is wanted, DUE when the next attempt may begin at now, and
 * LATER when it is still in the future, in which case the worker sleeps
 * until the due time.
 */
static inline enum drv_usb_net_recovery_state
drv_usb_net_recovery_state(
	const struct drv_usb_net_recovery *recovery,
	uint64_t now)
{
	/* No recovery is wanted. */
	if (recovery->wanted == 0)
		return DRV_USB_NET_RECOVERY_IDLE;

	/* The pause since the last attempt is over. */
	if (now >= recovery->due)
		return DRV_USB_NET_RECOVERY_DUE;

	/* The pause since the last attempt is still running. */
	return DRV_USB_NET_RECOVERY_LATER;
}

/*
 * Begins an attempt if one is wanted and due.
 *
 * open_wanted says whether the interface is still up.  When it is not, the
 * recovery is forgotten and no attempt is made.  Returns 1 and stores the
 * number of this attempt in *tries when the caller should now restart the
 * adapter; the ask flag is cleared, so only an ask made from here on
 * outlives this attempt.  Returns 0 otherwise.
 */
static inline int
drv_usb_net_recovery_take(
	struct drv_usb_net_recovery *recovery,
	unsigned open_wanted,
	uint64_t now,
	unsigned *tries)
{
	/* No recovery is wanted. */
	if (recovery->wanted == 0)
		return 0;

	/* The interface went down, so there is nothing left to restore. */
	if (open_wanted == 0) {
		drv_usb_net_recovery_reset(recovery);
		return 0;
	}

	/* The pause since the last attempt is still running. */
	if (now < recovery->due)
		return 0;

	/* Asks made from here on belong to the world after this attempt. */
	recovery->asked = 0;

	/* Counts this attempt, and stays at the top rather than wrapping to 0. */
	if (recovery->tries < UINT_MAX)
		recovery->tries++;
	*tries = recovery->tries;

	/* The caller restarts the adapter. */
	return 1;
}

/*
 * Ends an attempt with its result.
 *
 * error is what the restart returned and interval the pause before another
 * attempt, in ticks.  Returns 1 when the recovery is over: the restart
 * worked and nobody asked again while it ran.  Returns 0 when it goes on,
 * with the next attempt due an interval from now; that is also the answer
 * when the restart worked but a new ask came in during it, because the
 * transfers that ask is about may be the ones the restart just started.
 */
static inline int
drv_usb_net_recovery_settle(
	struct drv_usb_net_recovery *recovery,
	int error,
	uint64_t now,
	uint64_t interval)
{
	/* A restart that worked, and was not asked for again, ends the recovery. */
	if (error == 0 && recovery->asked == 0) {
		drv_usb_net_recovery_reset(recovery);
		return 1;
	}

	/* The next attempt is an interval away; a sum that overflows waits for ever. */
	if (interval > UINT64_MAX - now)
		recovery->due = UINT64_MAX;
	else
		recovery->due = now + interval;

	/* The recovery is still wanted. */
	return 0;
}

/*
 * Decides whether an attempt is written to the log.
 *
 * The first attempt and every DRV_USB_NET_RECOVERY_TELL_EVERY-th one after
 * it are, so a device that never comes back does not fill the log.
 */
static inline int
drv_usb_net_recovery_tell(
	unsigned tries)
{
	/* The first attempt is always told. */
	if (tries == 1)
		return 1;

	/* An adapter that has not been tried has nothing to tell. */
	if (tries == 0)
		return 0;

	/* Every tenth attempt is told again. */
	if (tries % DRV_USB_NET_RECOVERY_TELL_EVERY == 0)
		return 1;

	/* The others are not. */
	return 0;
}

#endif
