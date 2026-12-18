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

struct xe_vk_gen;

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

	/*
	 * The generation the commands are written for (vk-gen.h): the
	 * device's table, set by whoever points the batch at its object and
	 * kept when the batch is emptied.  Not NULL while commands are
	 * written.
	 */
	const struct xe_vk_gen *gen;

	/*
	 * Nonzero once the batch's last PIPELINE_SELECT chose the GPGPU
	 * pipeline (drv_xe_batch_pipeline_select()); zero after one chose the
	 * 3D pipeline, and when the batch starts or an operation is taken
	 * back out of it, the pipeline being unknown then and taken as 3D.
	 * PIPE_CONTROL leaves out the generation's 3D-only bits while it is
	 * nonzero.
	 */
	int gpgpu;
};

void drv_xe_batch_emit(struct xe_gfx_batch *batch, uint32_t dword);
void drv_xe_batch_words(struct xe_gfx_batch *batch, const uint32_t *words, unsigned count);
void drv_xe_batch_zero(struct xe_gfx_batch *batch, uint32_t opcode, uint32_t dwords);
void drv_xe_batch_pointer(struct xe_gfx_batch *batch, uint32_t opcode, uint32_t value);
/*
 * Appends a PIPELINE_SELECT of the 3D (XE2_PIPELINE_3D) or the GPGPU
 * (XE2_PIPELINE_GPGPU) pipeline, with the generation's own bits
 * (struct xe_vk_gen's pipeline_select_bits), and remembers which pipeline
 * the batch is in (gpgpu).
 *
 * batch: not NULL, its gen set.  pipeline: XE2_PIPELINE_3D or
 * XE2_PIPELINE_GPGPU; any other value is taken as 3D.  Writes one dword
 * (or counts it past the capacity, as drv_xe_batch_emit()); cannot fail.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen125.xml and
 * gen200.xml (PIPELINE_SELECT: Pipeline Selection in bits 1:0, the media
 * sampler DOP clock gate enable in bit 4 of Gen12.5, the mask in bits
 * 15:8).
 */
void drv_xe_batch_pipeline_select(struct xe_gfx_batch *batch, uint32_t pipeline);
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
