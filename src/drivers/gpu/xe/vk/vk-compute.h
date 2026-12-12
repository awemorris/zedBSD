/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A compute dispatch on Xe2: the indirect data its threads read and the
 * commands that run it.
 *
 * A compute thread of the Xe2 compiler reads its push data from the start
 * of the dispatch's indirect data, whose address its header gives, and its
 * own local invocation IDs after that (compiler/compiler.h, struct
 * xe_shader_binary): drv_xe_compute_indirect_data() writes both.
 * drv_xe_compute_emit() appends the dispatch to a batch: the GPGPU
 * pipeline, the state bases, the thread limit, the group counts (from the
 * command or, for an indirect dispatch, from memory when the walker
 * runs), the walker, and the flush that makes its writes visible.  Both
 * are pure, so the host checks them.
 */

#ifndef DRIVERS_GPU_XE_VK_VK_COMPUTE_H
#define DRIVERS_GPU_XE_VK_VK_COMPUTE_H

#include "vk-batch.h"
#include "vk-genxml.h"

#include <stdint.h>

struct xe_shader_binary;

/*
 * One dispatch of a compiled compute kernel: the kernel's offset from the
 * instruction base, the state bases, the binding table and samplers
 * (offsets from the surface and dynamic state bases; no entries for a
 * kernel without sampled images), the indirect data's GPU address (below
 * 4 GiB, 64-byte aligned) and bytes, the group counts or, nonzero, the GPU
 * address of the three counts of an indirect dispatch, and the most
 * threads the device runs at once.
 */
struct xe_compute_job {
	const struct xe_shader_binary *binary;
	uint32_t kernel_offset;
	struct xe2_base_addresses bases;
	uint32_t binding_table;
	uint32_t binding_entries;
	uint32_t sampler_state;
	uint32_t indirect_data;
	uint32_t indirect_bytes;
	uint32_t groups[3];
	uint64_t indirect_counts;
	uint32_t threads;
};

/*
 * The groups of one recorded dispatch: the counts along x, y and z and the
 * first group (vkCmdDispatchBase), or, when indirect_va is not zero, the
 * GPU address of the three counts a vkCmdDispatchIndirect reads when it
 * runs (groups and base unused).
 */
struct xe_gfx_grid {
	uint32_t groups[3];
	uint32_t base[3];
	uint64_t indirect_va;
};

struct xe_vk_session;
struct xe_gfx_draw_state;

int drv_xe_compute_indirect_data(const struct xe_shader_binary *binary, const uint8_t *push, uint32_t push_bytes, uint8_t *data, uint32_t capacity, uint32_t *bytes);
int drv_xe_compute_emit(struct xe_gfx_batch *batch, const struct xe_compute_job *job);

/*
 * Records one dispatch of the bound compute pipeline into the submission's
 * batch, or runs it outside a submission (vk-compute-run.c).
 */
int drv_xe_gfx_dispatch(struct xe_vk_session *session, const struct xe_gfx_draw_state *state, const struct xe_gfx_grid *grid);

#endif
