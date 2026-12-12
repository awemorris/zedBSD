/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A context's states with the GuC and its GuC IDs (see context-state.h).
 */

#include "context-state.h"

#include <uapi/errno.h>

/* Marks an event a state does not take in the transition table. */
#define XE_CONTEXT_REFUSED		0xffU

/*
 * The transitions: the next state for each state (row) and event
 * (column), or XE_CONTEXT_REFUSED.  A registered context is enabled or
 * deregistered; an enable or a disable is answered by the matching
 * scheduling answer; a deregistration by its own answer.  A reported reset
 * changes nothing the GuC holds; a timeout loses the context wherever an
 * answer was awaited; a new load forgets every context.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_submit.c
 * (register_exec_queue(), submit_exec_queue(), enable_scheduling(),
 * disable_scheduling(), __deregister_exec_queue(), handle_sched_done(),
 * handle_deregister_done(), xe_guc_exec_queue_reset_handler()).
 */
static const uint8_t xe_context_transitions[XE_CONTEXT_STATE_COUNT][XE_CONTEXT_EVENT_COUNT] = {
	/* UNREGISTERED */
	{
		XE_CONTEXT_REGISTERED, XE_CONTEXT_REFUSED, XE_CONTEXT_REFUSED, XE_CONTEXT_REFUSED,
		XE_CONTEXT_REFUSED, XE_CONTEXT_REFUSED, XE_CONTEXT_REFUSED,
		XE_CONTEXT_REFUSED, XE_CONTEXT_REFUSED, XE_CONTEXT_UNREGISTERED
	},
	/* REGISTERED */
	{
		XE_CONTEXT_REFUSED, XE_CONTEXT_ENABLING, XE_CONTEXT_REFUSED, XE_CONTEXT_DEREGISTERING,
		XE_CONTEXT_REFUSED, XE_CONTEXT_REFUSED, XE_CONTEXT_REFUSED,
		XE_CONTEXT_REFUSED, XE_CONTEXT_REFUSED, XE_CONTEXT_UNREGISTERED
	},
	/* ENABLING */
	{
		XE_CONTEXT_REFUSED, XE_CONTEXT_REFUSED, XE_CONTEXT_REFUSED, XE_CONTEXT_REFUSED,
		XE_CONTEXT_ENABLED, XE_CONTEXT_REFUSED, XE_CONTEXT_REFUSED,
		XE_CONTEXT_ENABLING, XE_CONTEXT_LOST, XE_CONTEXT_UNREGISTERED
	},
	/* ENABLED */
	{
		XE_CONTEXT_REFUSED, XE_CONTEXT_REFUSED, XE_CONTEXT_DISABLING, XE_CONTEXT_REFUSED,
		XE_CONTEXT_REFUSED, XE_CONTEXT_REFUSED, XE_CONTEXT_REFUSED,
		XE_CONTEXT_ENABLED, XE_CONTEXT_REFUSED, XE_CONTEXT_UNREGISTERED
	},
	/* DISABLING */
	{
		XE_CONTEXT_REFUSED, XE_CONTEXT_REFUSED, XE_CONTEXT_REFUSED, XE_CONTEXT_REFUSED,
		XE_CONTEXT_REFUSED, XE_CONTEXT_REGISTERED, XE_CONTEXT_REFUSED,
		XE_CONTEXT_DISABLING, XE_CONTEXT_LOST, XE_CONTEXT_UNREGISTERED
	},
	/* DEREGISTERING */
	{
		XE_CONTEXT_REFUSED, XE_CONTEXT_REFUSED, XE_CONTEXT_REFUSED, XE_CONTEXT_REFUSED,
		XE_CONTEXT_REFUSED, XE_CONTEXT_REFUSED, XE_CONTEXT_UNREGISTERED,
		XE_CONTEXT_REFUSED, XE_CONTEXT_LOST, XE_CONTEXT_UNREGISTERED
	},
	/* LOST */
	{
		XE_CONTEXT_REFUSED, XE_CONTEXT_REFUSED, XE_CONTEXT_REFUSED, XE_CONTEXT_REFUSED,
		XE_CONTEXT_REFUSED, XE_CONTEXT_REFUSED, XE_CONTEXT_REFUSED,
		XE_CONTEXT_REFUSED, XE_CONTEXT_REFUSED, XE_CONTEXT_UNREGISTERED
	}
};

/*
 * Moves a context from a state by an event.
 */
int
drv_xe_context_transition(
	enum xe_context_state state,
	enum xe_context_event event,
	enum xe_context_state *next)
{
	uint8_t target;

	/* A state or event outside the table is a caller's mistake. */
	if ((unsigned)state >= XE_CONTEXT_STATE_COUNT || (unsigned)event >= XE_CONTEXT_EVENT_COUNT)
		return EPROTO;

	/* Looks the transition up; a refused one leaves the state as it is. */
	target = xe_context_transitions[state][event];
	if (target == XE_CONTEXT_REFUSED)
		return EPROTO;

	*next = (enum xe_context_state)target;

	/* Succeeded: the next state. */
	return 0;
}

/*
 * Reports whether a context in a state takes work.
 */
int
drv_xe_context_runnable(
	enum xe_context_state state)
{
	/* Work is given while the context is scheduled or being scheduled. */
	if (state == XE_CONTEXT_ENABLING || state == XE_CONTEXT_ENABLED)
		return 1;

	/* Any other state takes none. */
	return 0;
}

/*
 * Takes the lowest free ID at or after the hint, wrapping once.
 */
int
drv_xe_context_id_take(
	uint32_t *bitmap,
	unsigned count,
	unsigned *hint,
	unsigned *id)
{
	unsigned searched;
	unsigned candidate;

	/* Looks at each ID once, from the hint on. */
	candidate = *hint;
	for (searched = 0U; searched < count; searched++) {
		/* Wraps at the end of the bitmap. */
		if (candidate >= count)
			candidate = 0U;

		if ((bitmap[candidate / 32U] & (1U << (candidate % 32U))) == 0U)
			break;

		candidate++;
	}

	/* Every ID is taken. */
	if (searched == count)
		return ENOSPC;

	/* Marks the ID taken; the next search starts after it. */
	bitmap[candidate / 32U] |= 1U << (candidate % 32U);
	*id = candidate;
	*hint = candidate + 1U;

	/* Succeeded: the ID. */
	return 0;
}

/*
 * Gives an ID back.
 */
int
drv_xe_context_id_give(
	uint32_t *bitmap,
	unsigned count,
	unsigned id)
{
	/* Only a taken ID of the bitmap can be given back. */
	if (id >= count)
		return EINVAL;
	if ((bitmap[id / 32U] & (1U << (id % 32U))) == 0U)
		return EINVAL;

	/* Marks the ID free. */
	bitmap[id / 32U] &= ~(1U << (id % 32U));

	/* Succeeded: the ID can be taken again. */
	return 0;
}
