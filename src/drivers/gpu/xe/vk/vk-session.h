/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The objects a session's GPU operations share, and the batch of a
 * submission.
 *
 * A session's draws, rectangles and dispatches write into three objects
 * of its own address space, made on its first operation and kept until it
 * closes: the state object of slots, the kernel object of instruction
 * windows and the batch object (vk-heap.h).  Inside a submission
 * (drv_xe_gfx_submit_begin() to drv_xe_gfx_submit_end()) every operation
 * takes a slot and appends its commands to the batch, which runs when the
 * submission ends or when a slot, the batch's room or the windows run
 * out; outside one an operation runs at once.  Every run is synchronous
 * (vk-run.c).
 */

#ifndef DRIVERS_GPU_XE_VK_VK_SESSION_H
#define DRIVERS_GPU_XE_VK_VK_SESSION_H

#include "vk-batch.h"
#include "vk-heap.h"

#include <stdint.h>

struct xe_user_object;
struct xe_vk_session;

/*
 * What a session's operations share: its three objects, the batch being
 * written and the places of the kernels.
 *
 * It is made on the session's first operation and freed when the session
 * closes; only the session's command stream, which runs one command at a
 * time, touches it.
 */
struct xe_gfx_session {
	/* The state object of the slots, the batch object and the kernel object of the windows. */
	struct xe_user_object *state;
	struct xe_user_object *batch;
	struct xe_user_object *kernels;

	/*
	 * Nonzero between the start and the end of a submission: an operation
	 * is then appended to the batch instead of running on its own.
	 */
	int open;

	/*
	 * Nonzero once a run failed and took the render context with it.  The
	 * GPU may still run that batch, as not every failure shows that it
	 * stopped, so none of the three objects is written again: every later
	 * operation fails with EIO, a lost device, until the session closes.
	 */
	int lost;

	/* The next free slot of the state object. */
	uint32_t slot_next;

	/* The batch being written; its dwords are the batch object's. */
	struct xe_gfx_batch cursor;

	/* Where the operation being written started in the batch, to take it back when it fails. */
	unsigned op_start;

	/* How many operations the batch holds that have not run yet. */
	uint32_t ops_pending;

	/*
	 * Nonzero when an operation that has not run yet may have written a
	 * buffer: an operation that copies uniform data on the CPU runs the
	 * batch first.
	 */
	int transfer_pending;

	/*
	 * How many occlusion queries the recorded operations have begun and
	 * not ended: a draw recorded while one is active counts its samples.
	 */
	uint32_t occlusion_queries;

	/* Where the next instruction window goes: the bytes of the kernel object taken. */
	uint32_t window_next;

	/*
	 * The generation of the windows, from 1.  Running out of room for a
	 * window runs the batch and starts a new generation, and a kernel
	 * placed in an older generation is placed again.
	 */
	uint32_t window_generation;

	/* The windows (offsets in the kernel object) of the rectangles' fill, copy, resolve and sample fetch kernels, and their generations. */
	uint32_t fill_window;
	uint32_t fill_generation;
	uint32_t copy_window;
	uint32_t copy_generation;
	uint32_t resolve_window;
	uint32_t resolve_generation;
	uint32_t fetch_window;
	uint32_t fetch_generation;

	/* The draws since the session opened: the first is logged with its layout. */
	uint32_t draws;

	/* The operations and the runs since the session opened, for the log of its close. */
	uint64_t ops_total;
	uint64_t runs_total;
};

/*
 * Where one operation writes: its slot of the state object and its kernels'
 * instruction window, each as the CPU and as the GPU sees it, and the batch
 * its commands go into.
 *
 * It lives on the stack of the operation being written.
 */
struct xe_gfx_op_space {
	/* The slot. */
	uint8_t *slot;
	uint64_t slot_va;

	/* The instruction window, and where its kernels start in it. */
	uint8_t *window;
	uint64_t window_va;
	struct xe_gfx_kernel_layout kernels;

	/* The kernel object's address: the instruction base every window's kernels are offsets from. */
	uint64_t instruction_va;

	/* The batch the commands are appended to. */
	struct xe_gfx_batch *batch;
};

struct xe_gfx_session *drv_xe_gfx_session_get(struct xe_vk_session *session);
void drv_xe_gfx_session_close(struct xe_vk_session *session);
int drv_xe_gfx_submit_begin(struct xe_vk_session *session);
int drv_xe_gfx_submit_end(struct xe_vk_session *session);
int drv_xe_gfx_window(struct xe_vk_session *session, struct xe_gfx_session *work, const void **owner, uint32_t *window, uint32_t *generation, const uint32_t *vs_code, uint32_t vs_bytes, const uint32_t *ps_code, uint32_t ps_bytes, const uint32_t *gs_code, uint32_t gs_bytes, struct xe_gfx_op_space *space);
int drv_xe_gfx_op_begin(struct xe_vk_session *session, struct xe_gfx_session *work, struct xe_gfx_op_space *space);
int drv_xe_gfx_op_end(struct xe_vk_session *session, struct xe_gfx_session *work, int error);
int drv_xe_gfx_flush(struct xe_vk_session *session, struct xe_gfx_session *work);
void drv_xe_gfx_pass_barrier(struct xe_gfx_session *work);
uint32_t drv_xe_gfx_kernel_offset(const struct xe_gfx_op_space *space, uint32_t offset);
int drv_xe_gfx_object_create(struct xe_vk_session *session, uint64_t bytes, struct xe_user_object **result);
void drv_xe_gfx_object_destroy(struct xe_vk_session *session, struct xe_user_object *object);

#endif
