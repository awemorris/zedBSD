/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Recorded dispatches on the GPU: a compute pipeline's kernel
 * over a grid of workgroups, through the GPGPU pipeline.
 *
 * A dispatch is an operation of the submission's batch like a draw: it
 * writes its slot (the interface descriptor, the group counts and the
 * CURBE) and appends its commands, which switch the pipeline to GPGPU and
 * back to 3D.  drv_i915_gfx_dispatch() does both for the executor;
 * drv_i915_gfx_dispatch_write() and drv_i915_gfx_dispatch_build() are the
 * two halves, which the host tests drive on their own.  Their _group forms
 * take the workgroup's shape instead of the pipeline's.  An indirect
 * dispatch reads its group counts from a buffer when it runs.
 */

#ifndef DRIVERS_GPU_I915_VK_VK_COMPUTE_H
#define DRIVERS_GPU_I915_VK_VK_COMPUTE_H

#include <stdint.h>

/* The smallest shared local memory allocation a workgroup takes, in bytes (1 KiB). */
#define I915_COMPUTE_SLM_MIN_BYTES	1024U

struct i915_gfx_batch;
struct i915_gfx_draw_state;
struct i915_gfx_kernels;
struct i915_gfx_op_space;
struct i915_gfx_pipeline;
struct i915_render_session;

/*
 * The grid of one dispatch: its three group counts (vkCmdDispatch) and
 * the first group of a vkCmdDispatchBase (zero otherwise), or, when
 * indirect_va is not zero, the GPU address of the three counts a
 * vkCmdDispatchIndirect reads when it runs (groups and base unused).
 */
struct i915_gfx_grid {
	uint32_t groups[3];
	uint32_t base[3];
	uint64_t indirect_va;
};

/*
 * The shape of one workgroup, as a dispatch's slot and commands need it: its
 * SIMD8 threads, the right execution mask of the last one, its shared local
 * memory, whether its kernel uses the barrier, and the threads' ID table the
 * slot copies, or NULL when the caller writes the IDs into the slot itself.
 */
struct i915_gfx_group {
	uint32_t threads;
	uint32_t right_mask;
	uint32_t shared_bytes;
	uint32_t uses_barrier;
	const uint32_t *thread_ids;
};

int drv_i915_gfx_dispatch(struct i915_render_session *session, const struct i915_gfx_draw_state *state, const struct i915_gfx_grid *grid);
int drv_i915_gfx_dispatch_write(uint8_t *slot, uint64_t slot_va, const struct i915_gfx_draw_state *state, const struct i915_gfx_grid *grid);
int drv_i915_gfx_dispatch_write_gen(uint8_t *slot, uint64_t slot_va, const struct i915_gfx_draw_state *state, const struct i915_gfx_grid *grid, unsigned graphics_ver);
void drv_i915_gfx_dispatch_build(struct i915_gfx_batch *batch, const struct i915_gfx_op_space *space, const struct i915_gfx_pipeline *pipeline, const struct i915_gfx_kernels *kernels, const struct i915_gfx_grid *grid, uint32_t dss_count, uint32_t mocs);
int drv_i915_gfx_dispatch_write_group(uint8_t *slot, uint64_t slot_va, const struct i915_gfx_draw_state *state, const struct i915_gfx_group *group, const struct i915_gfx_grid *grid, unsigned graphics_ver);
void drv_i915_gfx_dispatch_build_group(struct i915_gfx_batch *batch, const struct i915_gfx_op_space *space, const struct i915_gfx_pipeline *pipeline, const struct i915_gfx_group *group, const struct i915_gfx_kernels *kernels, const struct i915_gfx_grid *grid, uint32_t dss_count, uint32_t mocs);
uint32_t drv_i915_gfx_dss_count(const struct i915_render_session *session);

#endif
