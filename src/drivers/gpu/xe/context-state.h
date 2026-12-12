/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The life of a context as the GuC sees it, and the GuC IDs contexts are
 * known by.
 *
 * A context is registered with the GuC under an ID of its GT, enabled for
 * scheduling, given work, disabled and deregistered; enabling, disabling
 * and deregistering are each answered by a message from the GuC, and the
 * ID is free again only once the deregistration is answered.  A reset the
 * GuC reports leaves the context where it is with the GuC (the driver
 * fails its work and takes it down the same way).  An answer that never
 * comes leaves the context lost: what the GuC holds of it is unknown until
 * the GuC is loaded again, which forgets every context.  The transitions
 * are a table here, so the driver and the host tests agree on every one.
 *
 * Nothing here touches hardware.
 */

#ifndef DRIVERS_GPU_XE_CONTEXT_STATE_H
#define DRIVERS_GPU_XE_CONTEXT_STATE_H

#include <stdint.h>

/* The IDs a GT gives its contexts, and the words of a bitmap of them. */
#define XE_CONTEXT_IDS			1024U
#define XE_CONTEXT_ID_WORDS		(XE_CONTEXT_IDS / 32U)

/*
 * Where a context stands with the GuC.
 *
 * UNREGISTERED: no ID or an ID the GuC does not know; REGISTERED: known to
 * the GuC, not scheduled; ENABLING: the enable is sent and its answer
 * awaited (work may already be given); ENABLED: scheduled; DISABLING: the
 * disable is sent and its answer awaited; DEREGISTERING: the
 * deregistration is sent and its answer awaited; LOST: an answer never
 * came, nothing more is sent for the context until the GuC is loaded
 * again.
 */
enum xe_context_state {
	XE_CONTEXT_UNREGISTERED = 0,
	XE_CONTEXT_REGISTERED,
	XE_CONTEXT_ENABLING,
	XE_CONTEXT_ENABLED,
	XE_CONTEXT_DISABLING,
	XE_CONTEXT_DEREGISTERING,
	XE_CONTEXT_LOST,
	XE_CONTEXT_STATE_COUNT
};

/*
 * What moves a context: the driver sending the registration, the enable,
 * the disable or the deregistration; the GuC answering that scheduling is
 * on or off, or that the deregistration is done; the GuC reporting it
 * reset the context; the driver giving up on an answer; the GuC being
 * loaded again, which forgets every context.
 */
enum xe_context_event {
	XE_CONTEXT_SEND_REGISTER = 0,
	XE_CONTEXT_SEND_ENABLE,
	XE_CONTEXT_SEND_DISABLE,
	XE_CONTEXT_SEND_DEREGISTER,
	XE_CONTEXT_DONE_ON,
	XE_CONTEXT_DONE_OFF,
	XE_CONTEXT_DONE_DEREGISTER,
	XE_CONTEXT_RESET,
	XE_CONTEXT_TIMEOUT,
	XE_CONTEXT_FORGOTTEN,
	XE_CONTEXT_EVENT_COUNT
};

/*
 * Moves a context from a state by an event.  Returns 0 with the next
 * state, or EPROTO for an event the state does not take (the GuC or the
 * driver acting out of order).
 */
int
drv_xe_context_transition(
	enum xe_context_state state,
	enum xe_context_event event,
	enum xe_context_state *next);

/*
 * Reports whether a context in a state takes work: it is registered and
 * scheduled, or being scheduled.
 */
int
drv_xe_context_runnable(
	enum xe_context_state state);

/*
 * Takes the lowest free ID of a bitmap of count IDs, starting the search
 * at hint (which moves past the ID taken).  Returns 0 with the ID, or
 * ENOSPC when every ID is taken.
 */
int
drv_xe_context_id_take(
	uint32_t *bitmap,
	unsigned count,
	unsigned *hint,
	unsigned *id);

/*
 * Gives an ID back.  Returns 0, or EINVAL for an ID outside the bitmap or
 * not taken.
 */
int
drv_xe_context_id_give(
	uint32_t *bitmap,
	unsigned count,
	unsigned id);

#endif
