/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x driver's publication thread: waiting for the root file system
 * and claiming adapters to publish.
 *
 * An adapter's MAC address is known only to its firmware, and the firmware
 * is a file under /lib/firmware, so an adapter can be published only after
 * the root file system is mounted.  The attach and the call that asks for
 * publication both happen earlier in the boot, so a thread waits for the
 * root (up to a bound), then publishes each adapter once.  This module is
 * the thread's logic with every outside effect passed in, and the small
 * claim flags that keep a publication and a detach from meeting.  Pure:
 * the owner serializes calls that share a state with its own lock.
 */

#ifndef KERN_DRIVERS_MT792X_PUBLISH_H
#define KERN_DRIVERS_MT792X_PUBLISH_H

#include <stddef.h>
#include <stdint.h>

/* How long the thread waits for the root file system, at most, in ms. */
#define MT792X_PUBLISH_ROOT_WAIT_MS 60000U

/* The length of one step of that wait, in ms. */
#define MT792X_PUBLISH_ROOT_POLL_MS 100U

/*
 * One adapter's publication claim.
 *
 * publishing is 1 while the thread works on the adapter, which keeps a
 * detach away from it.  tried is 1 once the thread took the adapter, so an
 * adapter that failed to publish is not started again and again.
 */
struct mt792x_publish_state {
	uint8_t publishing;
	uint8_t tried;
	uint8_t reserved[2];
};

/*
 * What the thread needs from the driver.
 *
 * root_ready: 1 when the root file system is mounted.  sleep_ms: sleeps
 * about the given time.  claim: the next adapter to publish (marked as
 * taken by the driver), or NULL when none is left.  publish: publishes the
 * adapter claim returned.  release: gives the claim back.  gave_up: tells
 * the driver the root did not come in time.
 */
struct mt792x_publish_ops {
	int (*root_ready)(void *context);
	void (*sleep_ms)(void *context, unsigned milliseconds);
	void *(*claim)(void *context);
	void (*publish)(void *context, void *adapter);
	void (*release)(void *context, void *adapter);
	void (*gave_up)(void *context);
};

/*
 * Waits for the root file system, then publishes every adapter claim
 * returns, one at a time, each followed by its release.
 *
 * The wait is MT792X_PUBLISH_ROOT_WAIT_MS in steps of
 * MT792X_PUBLISH_ROOT_POLL_MS.  When the root does not come, gave_up is
 * called once and nothing is claimed.  A missing ops or a missing hook
 * does nothing.
 */
void drv_mt792x_publish_run(const struct mt792x_publish_ops *ops, void *context);

/*
 * Takes an adapter for publication.
 *
 * Returns 1 and marks the state publishing and tried when the adapter was
 * not taken before, is not publishing and is not being detached
 * (detaching is nonzero); otherwise 0 and the state is unchanged.
 */
int drv_mt792x_publish_claim(struct mt792x_publish_state *state, uint8_t detaching);

/* Gives a claim back: the state is no longer publishing (tried stays). */
void drv_mt792x_publish_release(struct mt792x_publish_state *state);

/* Tells whether a publication is under way (1), so a detach must refuse (EBUSY). */
int drv_mt792x_publish_busy(const struct mt792x_publish_state *state);

#endif
