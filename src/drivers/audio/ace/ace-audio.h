/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The audio framework side of the driver: the device node, the stream
 * operations, the choice of output and input, and the way streams are put
 * aside when the hardware is reset and brought back afterwards.
 *
 * The stream operations themselves are private to the implementation; the
 * functions here are the ones other modules call.  All of them work on the
 * controller structure of ace-internal.h.
 */

#ifndef ACE_AUDIO_H
#define ACE_AUDIO_H

#include "ace-io.h"

struct ace_controller;

/*
 * The states of one direction's stream.
 *
 * IDLE: nothing is prepared.  PREPARED: the hardware holds the stream's
 * set-up but no data flows.  RUNNING: data flows.  STALLED: the framework
 * still sees the stream as running but the hardware is stopped, because a
 * reset is under way; the worker restarts it later.  The state is protected
 * by ctl_mutex.
 */
enum ace_stream_state {
	ACE_STREAM_IDLE,
	ACE_STREAM_PREPARED,
	ACE_STREAM_RUNNING,
	ACE_STREAM_STALLED
};

/*
 * Why streams are being put aside.
 *
 * SUSPEND: the system is suspending.  LOST: the codec disappeared.
 * BUS_RESET: the bus is being reset to recover.  BROKEN: recovery failed.
 */
enum ace_park_reason {
	ACE_PARK_SUSPEND,
	ACE_PARK_LOST,
	ACE_PARK_BUS_RESET,
	ACE_PARK_BROKEN
};

/*
 * Registers the device node with the audio framework.
 *
 * Input: ctl is a controller.
 * Output: on success the node exists and published is 1.  When detach has
 * started the node is not created.
 * Precondition: the streams were taken and the caller holds ctl_mutex.
 * Errors: ECANCELED when detach has started, and the errors of the
 * framework's registration.
 * Spec: none.
 * Untrusted input: not applicable.
 * Locks: ctl_mutex held by the caller.
 */
int
ace_audio_publish(
	struct ace_controller *ctl);

/*
 * Removes the device node once.
 *
 * Input: ctl is a controller.
 * Output: on success published is 0 and the node's handle is never used
 * again.  When the node was not published nothing is done.  The removal is
 * attempted exactly once.
 * Precondition: the caller holds ctl_mutex.
 * Errors: EBUSY when the node is still open, in which case nothing is
 * changed.
 * Spec: none.
 * Untrusted input: not applicable.
 * Locks: ctl_mutex held by the caller.
 */
int
ace_audio_withdraw(
	struct ace_controller *ctl);

/*
 * Puts the streams aside before the hardware is reset.
 *
 * Input: ctl is a controller; why is the reason.
 * Output: a running stream becomes STALLED: the amplifier is paused, the
 * codec muted, the data ports disabled, the position frozen at the
 * fragment the framework expects next, the DMA stopped and the clock
 * reference returned, each as far as the hardware state allows.  A prepared
 * stream becomes IDLE as if prepare were undone.  Stalled and idle streams
 * are unchanged.
 * Precondition: the caller holds ctl_mutex.
 * Errors: none; failures are logged and the state changes anyway.
 * Spec: none.
 * Untrusted input: not applicable.
 * Locks: ctl_mutex held by the caller; takes amp_mutex, codec_mutex,
 * sdw_mutex and irq_lock inside.
 */
void
ace_audio_park(
	struct ace_controller *ctl,
	enum ace_park_reason why);

/*
 * Restarts the streams that were stalled.
 *
 * Input: ctl is a controller.
 * Output: on success every stalled stream is RUNNING again, restarted with
 * its remembered ring at the fragment the framework expects next, so the
 * position it reports matches the framework's count.  On error the stream
 * is STALLED again and the stream's clock reference is not held.
 * Precondition: the caller holds ctl_mutex and is the worker; it does not
 * wait for readiness.
 * Errors: EIO and ETIMEDOUT for a failed hardware step; the stream is put
 * back before returning.
 * Spec: none.
 * Untrusted input: not applicable.
 * Locks: ctl_mutex held by the caller; takes amp_mutex, codec_mutex,
 * sdw_mutex and irq_lock inside.
 */
int
ace_audio_unpark(
	struct ace_controller *ctl);

/*
 * Chooses the output and the input again from the jack, the amplifier
 * readiness and the requests, and applies the change.
 *
 * Input: ctl is a controller; cancel may be NULL.
 * Output: on success the route registers and the amplifier playback state
 * match the choice.  When the hardware cannot be used the choice is only
 * recorded.
 * Precondition: the caller holds no lock and is the worker.
 * Errors: EIO and ETIMEDOUT for a failed hardware step, ECANCELED on a stop
 * request.
 * Spec: none.
 * Untrusted input: not applicable.
 * Locks: takes ctl_mutex inside, then amp_mutex and codec_mutex; the caller
 * holds none of them.
 */
int
ace_audio_route_update(
	struct ace_controller *ctl,
	const struct ace_cancel *cancel);

#endif
