/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Bounded writing of a batch buffer.
 *
 * The executor writes its commands into a batch object one dword at a
 * time.  The writer never writes past the capacity it was given; a batch
 * that does not fit is remembered as overflowed and the builder refuses it
 * once it is complete, so a command list is never cut off in the middle.
 */

#ifndef DRIVERS_GPU_XE_VK_VK_BATCH_H
#define DRIVERS_GPU_XE_VK_VK_BATCH_H

#include <stdint.h>

/*
 * One batch under construction.
 *
 * It lives on the builder's stack and points into the CPU view of the batch
 * object.  count keeps counting past the capacity, so an overflowed batch
 * still reports how many dwords it needed.
 */
struct xe_gfx_batch {
	/* Where the dwords are written. */
	uint32_t *cmds;

	/* How many dwords were emitted, and how many fit. */
	unsigned count;
	unsigned capacity;

	/* Nonzero once a dword did not fit. */
	int overflow;
};

void drv_xe_batch_emit(struct xe_gfx_batch *batch, uint32_t dword);
void drv_xe_batch_words(struct xe_gfx_batch *batch, const uint32_t *words, unsigned count);
void drv_xe_batch_zero(struct xe_gfx_batch *batch, uint32_t opcode, uint32_t dwords);
void drv_xe_batch_pointer(struct xe_gfx_batch *batch, uint32_t opcode, uint32_t value);
void drv_xe_batch_pipe_control(struct xe_gfx_batch *batch, uint32_t header_flags, uint32_t flags);
void drv_xe_batch_end(struct xe_gfx_batch *batch);

/*
 * Runs a finished batch at a GPU address of the session's address space on
 * the session's render context and waits for it to end (vk-run.c).
 * Returns 0 once the GPU finished it, or the error that kept it from
 * running or from ending in time.  Sleeps.
 */
struct xe_vk_session;
int drv_xe_gfx_batch_run(struct xe_vk_session *session, uint64_t batch_address);

/*
 * Runs a finished batch the same way on one of the session's contexts
 * (XE_SESSION_RENDER, XE_SESSION_COPY or XE_SESSION_VIDEO, session.h),
 * made at its first job (vk-run.c).
 */
int drv_xe_gfx_batch_run_on(struct xe_vk_session *session, unsigned which, uint64_t batch_address);

#endif
