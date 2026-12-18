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

	/*
	 * The flushes of the 3D pipeline that PIPE_CONTROLs written in the
	 * GPGPU pipeline left out (the render target, depth and tile cache
	 * flushes among the generation's pipe_control_gpgpu_drop); the next
	 * PIPELINE_SELECT of the 3D pipeline writes them in a PIPE_CONTROL
	 * of their own and clears this.  Zero when the batch starts, and
	 * always on Xe2.
	 */
	uint32_t deferred_flush;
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
 * Choosing the 3D pipeline writes, right after it, a PIPE_CONTROL with a
 * command streamer stall and the flushes deferred in the GPGPU pipeline,
 * when there are any.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen125.xml and
 * gen200.xml (PIPELINE_SELECT: Pipeline Selection in bits 1:0, the media
 * sampler DOP clock gate enable in bit 4 of Gen12.5, the mask in bits
 * 15:8).
 */
void drv_xe_batch_pipeline_select(struct xe_gfx_batch *batch, uint32_t pipeline);

/*
 * Appends a PIPE_CONTROL with header flags (the bits of its first dword
 * past the header: the HDC pipeline and untyped data port flushes) and
 * flags (its second dword), and no post-sync write.
 *
 * The flags are first fitted to the batch's generation and pipeline: in
 * the GPGPU pipeline (gpgpu nonzero) the generation's 3D-only bits
 * (struct xe_vk_gen's pipe_control_gpgpu_drop) are taken out, and those of
 * them that flush are kept in deferred_flush until the batch returns to
 * the 3D pipeline; otherwise a render target or depth cache flush also
 * flushes the tile cache (pipe_control_tile_flush).  Both are zero on
 * Xe2, whose commands are written as given.
 *
 * batch: not NULL, its gen set.  Writes six dwords (or counts them past
 * the capacity, as drv_xe_batch_emit()); cannot fail.
 */
void drv_xe_batch_pipe_control(struct xe_gfx_batch *batch, uint32_t header_flags, uint32_t flags);

/*
 * Appends a PIPE_CONTROL as drv_xe_batch_pipe_control() does, with the
 * post-sync write its flags ask for (an immediate, the depth count or the
 * timestamp) to address, of data for an immediate.
 *
 * batch: not NULL, its gen set.  address: a GPU address, eight-byte
 * aligned, or 0 when the flags ask for no write.  Writes six dwords (or
 * counts them past the capacity); cannot fail.
 */
void drv_xe_batch_pipe_control_write(struct xe_gfx_batch *batch, uint32_t header_flags, uint32_t flags, uint64_t address, uint64_t data);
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
