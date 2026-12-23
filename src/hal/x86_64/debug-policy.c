/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Pure policy helpers for the amd64 debug exception.
 */

#include "debug-policy.h"

/*
 * Decides what to do with one debug exception taken in ring 0.
 */
void
amd64_debug_kernel_decide(
	uint64_t status,
	struct amd64_debug_kernel_action *action)
{
	/* Clears every event bit, so that the next exception is unambiguous. */
	action->status = status & ~AMD64_DEBUG_STATUS_EVENTS;

	/* A hit of a point turns every point off until control goes back to the user. */
	action->disarm = (status & AMD64_DEBUG_STATUS_POINTS) != 0ULL;

	/* A single step is stopped by dropping the trap flag. */
	action->rflags_keep = ~0ULL;
	if ((status & AMD64_DEBUG_STATUS_STEP) != 0ULL)
		action->rflags_keep = ~AMD64_DEBUG_RFLAGS_TF;

	/* Neither a point nor a step: the exception has no cause the kernel knows. */
	action->spurious = (status &
	    (AMD64_DEBUG_STATUS_POINTS | AMD64_DEBUG_STATUS_STEP)) == 0ULL;
}

/*
 * Gives the value the control register takes when control goes back to the user.
 */
uint64_t
amd64_debug_user_control(
	unsigned point_count,
	uint64_t control)
{
	/* A task with no points runs with every point off. */
	if (point_count == 0U)
		return 0ULL;

	/* A task with points gets back the control word they add up to. */
	return control;
}

/*
 * Tells whether a switch of tasks has to write the debug registers.
 */
int
amd64_debug_switch_loads(
	unsigned loaded,
	unsigned point_count)
{
	/* Points left in this CPU's registers have to be taken off. */
	if (loaded != 0U)
		return 1;

	/* The arriving task brings points of its own. */
	if (point_count != 0U)
		return 1;

	/* Neither: the registers already hold no point. */
	return 0;
}

/*
 * Gives the flags a copy of a user frame takes.
 */
uint64_t
amd64_debug_step_copy_flags(
	int single_step,
	uint64_t flags)
{
	/* A step asked for by a tracer stays with the live frame alone. */
	if (single_step != 0)
		return flags & ~AMD64_DEBUG_RFLAGS_TF;

	/* Otherwise the trap flag is the program's own. */
	return flags;
}

/*
 * Gives the flags the frame restored by a signal return takes.
 */
uint64_t
amd64_debug_step_return_flags(
	int single_step,
	uint64_t flags)
{
	/* A step asked for by a tracer goes on over the return. */
	if (single_step != 0)
		return flags | AMD64_DEBUG_RFLAGS_TF;

	/* Otherwise the restored flags are taken as they were saved. */
	return flags;
}

/*
 * Tells whether a debug exception interrupted the debug stack itself.
 */
int
amd64_debug_stack_nested(
	uint64_t rsp,
	uint64_t rip,
	uint64_t entry,
	uint64_t base,
	uint64_t top)
{
	/* The system-call entry runs on the user's stack pointer, which is no evidence. */
	if (rip == entry)
		return 0;

	/* A stack pointer outside the debug stack is an ordinary interruption. */
	if (rsp < base)
		return 0;
	if (rsp > top)
		return 0;

	/* The exception arrived while the debug stack was in use. */
	return 1;
}
