/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A compute dispatch (see vk-compute.h).
 *
 * The indirect data is the kernel's cross-thread registers (the push data
 * the caller laid out: the push constants, then the uniform blocks' ranges
 * and the storage buffers' addresses), then for each thread of a group its
 * per-thread registers: the x, y and z of each of its channels'
 * invocation in the group and the invocation's linear index.  Channel c of
 * thread t is invocation simd t + c, in x-major order; a channel past the
 * group's last invocation is masked off and its IDs are zero.
 *
 * The general state base is 0, so the walker names the indirect data by
 * its own address, which the thread finds in its header.
 */

#include "vk-compute.h"
#include "vk-gen.h"
#include "../compiler/compiler.h"

#include <uapi/errno.h>
#include <stdint.h>

/* The largest indirect data a walker names: its length field has 17 bits. */
#define XE_COMPUTE_INDIRECT_MAX		0x1ffc0U

static uint32_t xe_compute_group_invocations(const struct xe_shader_binary *binary);
static void xe_compute_put_word(uint8_t *data, uint32_t offset, uint32_t value);

/*
 * Writes a dispatch's indirect data: the push data, then each thread's
 * local IDs.  The registers and the channels are the binary's (grf_bytes
 * and simd).  Returns 0 with the bytes written, EINVAL for a kernel that
 * is not a compute kernel or push data larger than the kernel reads, and
 * ENOSPC when the data does not fit the capacity or a walker.
 */
int
drv_xe_compute_indirect_data(
	const struct xe_shader_binary *binary,
	const uint8_t *push,
	uint32_t push_bytes,
	uint8_t *data,
	uint32_t capacity,
	uint32_t *bytes)
{
	uint32_t grf_bytes;
	uint32_t simd;
	uint32_t cross_bytes;
	uint32_t total;
	uint32_t invocations;
	uint32_t thread;
	uint32_t channel;
	uint32_t invocation;
	uint32_t base;
	uint32_t offset;
	uint32_t index;

	*bytes = 0U;

	/* Only a compute kernel has a group. */
	if (binary->stage != DRV_GPU_STAGE_COMPUTE || binary->group_threads == 0U ||
	    binary->grf_bytes == 0U || binary->simd == 0U)
		return EINVAL;
	grf_bytes = binary->grf_bytes;
	simd = binary->simd;

	/* The cross-thread registers hold the push data; more than they hold is refused. */
	cross_bytes = binary->cross_thread_regs * grf_bytes;
	if (push_bytes > cross_bytes)
		return EINVAL;

	/* The whole data: the cross-thread registers and every thread's own. */
	total = cross_bytes + binary->group_threads * binary->per_thread_regs * grf_bytes;
	if (total > capacity || total > XE_COMPUTE_INDIRECT_MAX)
		return ENOSPC;

	/* The push data, the rest of its registers zero. */
	for (index = 0U; index < cross_bytes; index++)
		data[index] = index < push_bytes ? push[index] : 0U;

	/* Each thread's IDs, a register of each: x, y, z, then the linear index. */
	invocations = xe_compute_group_invocations(binary);
	for (thread = 0U; thread < binary->group_threads && binary->per_thread_regs != 0U; thread++) {
		base = cross_bytes + thread * binary->per_thread_regs * grf_bytes;

		/* Every register of the thread, zero where no channel writes. */
		for (index = 0U; index < binary->per_thread_regs * grf_bytes; index++)
			data[base + index] = 0U;

		/* Each channel's invocation, where it is one of the group's. */
		for (channel = 0U; channel < simd; channel++) {
			invocation = thread * simd + channel;
			if (invocation >= invocations)
				break;

			offset = base + channel * 4U;
			xe_compute_put_word(data, offset, invocation % binary->local_size[0]);
			xe_compute_put_word(data, offset + grf_bytes,
			    (invocation / binary->local_size[0]) % binary->local_size[1]);
			xe_compute_put_word(data, offset + 2U * grf_bytes,
			    invocation / (binary->local_size[0] * binary->local_size[1]));
			xe_compute_put_word(data, offset + 3U * grf_bytes, invocation);
		}
	}

	/* Succeeded: the data the walker names. */
	*bytes = total;
	return 0;
}

/*
 * Appends a compute dispatch to a batch.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/vulkan/genX_cmd_buffer.c
 * (genX(flush_pipeline_select): the flush and the invalidation around
 * PIPELINE_SELECT; the state cache invalidation after STATE_BASE_ADDRESS
 * and the binding table pool after it)
 * and src/intel/vulkan/genX_cmd_compute.c (CFE_STATE before the walker;
 * the dispatch dimension registers of an indirect dispatch loaded from
 * the counts' buffer; the end-of-dispatch flush of the data port).
 */
int
drv_xe_compute_emit(
	struct xe_gfx_batch *batch,
	const struct xe_compute_job *job)
{
	const struct xe_shader_binary *binary;
	struct xe2_compute_dispatch dispatch;
	uint32_t words[XE_VK_GEN_MAX_COMPUTE_WALKER_DWORDS];
	uint32_t remainder;
	uint32_t reg;
	uint32_t index;
	int error;

	binary = job->binary;

	/* Only a compute kernel, whose data the walker can name. */
	if (binary->stage != DRV_GPU_STAGE_COMPUTE || binary->group_threads == 0U)
		return EINVAL;
	if ((job->indirect_data & 63U) != 0U || job->indirect_bytes > XE_COMPUTE_INDIRECT_MAX)
		return EINVAL;

	/* Refuses a kernel compiled for another generation than the batch's: its walker would dispatch it at the wrong width. */
	error = drv_xe_vk_gen_check_binary(batch->gen, binary);
	if (error != 0)
		return error;

	/* The earlier work's writes flushed, the caches it read invalidated, then the GPGPU pipeline. */
	drv_xe_batch_pipe_control(batch,
	    XE2_PIPE_CONTROL_HDC_PIPELINE_FLUSH | XE2_PIPE_CONTROL_UNTYPED_DATAPORT_FLUSH,
	    XE2_PIPE_CONTROL_CS_STALL | XE2_PIPE_CONTROL_RENDER_TARGET_FLUSH | XE2_PIPE_CONTROL_DEPTH_CACHE_FLUSH);
	drv_xe_batch_pipe_control(batch, 0U,
	    XE2_PIPE_CONTROL_CS_STALL | XE2_PIPE_CONTROL_STATE_CACHE_INVALIDATE |
	    XE2_PIPE_CONTROL_CONSTANT_CACHE_INVALIDATE | XE2_PIPE_CONTROL_TEXTURE_CACHE_INVALIDATE |
	    XE2_PIPE_CONTROL_INSTRUCTION_CACHE_INVALIDATE);
	drv_xe_batch_pipeline_select(batch, XE2_PIPELINE_GPGPU);

	/* The state bases, then the state cache invalidated so no state of the old bases is used. */
	xe2_pack_state_base_address(words, &job->bases);
	drv_xe_batch_words(batch, words, XE2_STATE_BASE_ADDRESS_DWORDS);

	/* The binding table pool, when the binding tables are named from one. */
	if (job->bases.binding_table_pool != 0U) {
		xe2_pack_binding_table_pool(words, &job->bases);
		drv_xe_batch_words(batch, words, XE2_BINDING_TABLE_POOL_DWORDS);
	}
	drv_xe_batch_pipe_control(batch, 0U, XE2_PIPE_CONTROL_CS_STALL | XE2_PIPE_CONTROL_STATE_CACHE_INVALIDATE);

	/* The most threads at once, and no scratch space: the compiler spills nothing. */
	xe2_pack_cfe_state(words, job->threads);
	drv_xe_batch_words(batch, words, XE2_CFE_STATE_DWORDS);

	/* An indirect dispatch's group counts, read from memory into the dispatch dimension registers. */
	reg = XE2_REG_DISPATCH_DIM_X;
	for (index = 0U; index < 3U && job->indirect_counts != 0U; index++) {
		words[0] = XE2_MI_LOAD_REGISTER_MEM;
		words[1] = reg + 4U * index;
		words[2] = 0U;
		xe2_pack_address(&words[2], job->indirect_counts + 4U * index, 3U);
		drv_xe_batch_words(batch, words, XE2_MI_LOAD_REGISTER_MEM_DWORDS);
	}

	/* The walker: the kernel, its group and its data, and the channels of the group's last thread. */
	dispatch.kernel_offset = job->kernel_offset;
	dispatch.binding_table = job->binding_table;
	dispatch.binding_entries = job->binding_entries;
	dispatch.sampler_state = job->sampler_state;
	dispatch.samplers = binary->sampler_count;
	dispatch.group_threads = binary->group_threads;
	remainder = xe_compute_group_invocations(binary) % binary->simd;
	dispatch.last_thread_mask = remainder == 0U ? (1U << binary->simd) - 1U : (1U << remainder) - 1U;
	dispatch.shared_bytes = binary->shared_bytes;
	dispatch.barrier = binary->uses_barrier;
	dispatch.indirect_data = job->indirect_data;
	dispatch.indirect_bytes = job->indirect_bytes;
	dispatch.groups[0] = job->groups[0];
	dispatch.groups[1] = job->groups[1];
	dispatch.groups[2] = job->groups[2];
	dispatch.indirect = job->indirect_counts != 0U ? 1U : 0U;
	dispatch.post_sync_address = 0U;
	dispatch.mocs = job->bases.mocs;
	batch->gen->pack_compute_walker(words, &dispatch);
	drv_xe_batch_words(batch, words, batch->gen->compute_walker_dwords);

	/* The dispatch's writes flushed out of the data port before what follows reads them. */
	drv_xe_batch_pipe_control(batch,
	    XE2_PIPE_CONTROL_HDC_PIPELINE_FLUSH | XE2_PIPE_CONTROL_UNTYPED_DATAPORT_FLUSH,
	    XE2_PIPE_CONTROL_CS_STALL | XE2_PIPE_CONTROL_DC_FLUSH);

	/* A batch too small for the dispatch is refused by its builder. */
	if (batch->overflow != 0)
		return ENOSPC;

	/* Succeeded: the dispatch is in the batch. */
	return 0;
}

/* Reports the invocations of one workgroup. */
static uint32_t
xe_compute_group_invocations(
	const struct xe_shader_binary *binary)
{
	return binary->local_size[0] * binary->local_size[1] * binary->local_size[2];
}

/* Stores a 32-bit value little endian at a byte offset. */
static void
xe_compute_put_word(
	uint8_t *data,
	uint32_t offset,
	uint32_t value)
{
	data[offset] = (uint8_t)value;
	data[offset + 1U] = (uint8_t)(value >> 8);
	data[offset + 2U] = (uint8_t)(value >> 16);
	data[offset + 3U] = (uint8_t)(value >> 24);
}
