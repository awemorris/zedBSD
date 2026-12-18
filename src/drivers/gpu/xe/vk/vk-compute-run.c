/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Recorded dispatches on the GPU (see vk-compute.h).
 *
 * A dispatch takes a slot: the group counts (and the first group) its
 * kernel reads as the system buffer lie in the slot's dynamic heap, the
 * kernel's push data is filled from the compute bind point's sets, and
 * the indirect data -- that push data, then each thread's local IDs -- in
 * the slot's room for it.  The kernel's instruction window is placed once
 * per generation of windows.  The state bases are the slot's; the
 * instruction base is the kernel object's.
 *
 * An indirect dispatch reads its counts from the application's buffer
 * when it runs, and its kernel reads that buffer's three words as the
 * group counts.
 */

#include "vk-compute.h"
#include "vk-batch.h"
#include "vk-genxml.h"
#include "vk-gfx.h"
#include "vk-heap.h"
#include "vk-internal.h"
#include "vk-push.h"
#include "vk-session.h"
#include "vk-texture.h"
#include "../compiler/compiler.h"
#include "../xe.h"

#include <kern/kcrt.h>
#include <kern/klog.h>

#include <uapi/errno.h>
#include <stddef.h>
#include <stdint.h>

#include "../../compiler/spirv.h"

/* The bytes of the three group counts, and of the counts and the first group together. */
#define XE_VK_COMPUTE_COUNT_BYTES	12U
#define XE_VK_COMPUTE_SYSTEM_BYTES	24U

static int xe_compute_write_slot(const struct xe_gfx_op_space *space, const struct xe_gfx_draw_state *state, const struct xe_gfx_grid *grid, uint32_t mocs, uint32_t *data_bytes);
static int xe_compute_reads_uniforms(const struct xe_shader_binary *binary);
static int xe_compute_names_storage(const struct xe_shader_binary *binary);
static uint32_t xe_compute_threads(const struct xe_vk_session *session);

/*
 * Records one dispatch of the bound compute pipeline over the grid's
 * workgroups into the submission's batch, or runs it to its end outside a
 * submission.
 *
 * The caller has checked that a prepared compute pipeline is bound, and
 * that direct counts are nonzero and within the device's limit or that the
 * indirect counts lie in a bound buffer.  Returns ENOSPC when the session's
 * objects cannot be made or the dispatch does not fit a batch, EINVAL when
 * the bound sets do not give the kernel its buffers or its textures, or the
 * error of a GPU run.
 */
int
drv_xe_gfx_dispatch(
	struct xe_vk_session *session,
	const struct xe_gfx_draw_state *state,
	const struct xe_gfx_grid *grid)
{
	struct xe_gfx_pipeline *pipeline;
	const struct xe_shader_binary *binary;
	struct xe_gfx_session *work;
	struct xe_gfx_op_space space;
	struct xe_compute_job job;
	uint32_t data_bytes;
	int uniforms;
	int storage;
	int error;

	/* The kernel the dispatch runs. */
	pipeline = state->compute_pipeline;
	binary = pipeline->cs_binary;

	/* Takes the session's objects, making them on the first operation. */
	work = drv_xe_gfx_session_get(session);
	if (work == NULL)
		return ENOSPC;

	/*
	 * Uniform data is copied into the push data by the CPU now, so an
	 * operation recorded before the dispatch, which may have written the
	 * buffer, runs first.
	 */
	uniforms = xe_compute_reads_uniforms(binary);
	if (work->transfer_pending != 0 && uniforms != 0) {
		error = drv_xe_gfx_flush(session, work);
		if (error != 0)
			return error;
	}

	/* Finds the pipeline's instruction window, placing its kernel the first time. */
	error = drv_xe_gfx_window(session,
				  work,
				  &pipeline->kernel_owner,
				  &pipeline->kernel_window,
				  &pipeline->kernel_generation,
				  binary->code,
				  binary->code_bytes,
				  NULL,
				  0U,
				  NULL,
				  0U,
				  &space);
	if (error != 0)
		return error;

	/* Takes the dispatch's slot and its room in the batch. */
	error = drv_xe_gfx_op_begin(session, work, &space);
	if (error != 0)
		return error;

	/* Writes the group counts, the push data and the indirect data into the slot. */
	error = xe_compute_write_slot(&space, state, grid, session->vk->mocs_internal, &data_bytes);

	/* Appends the dispatch's commands: the slot's state bases and the kernel's window. */
	if (error == 0) {
		kern_memset(&job, 0, sizeof(job));
		job.binary = binary;
		job.kernel_offset = drv_xe_gfx_kernel_offset(&space, space.kernels.vs_offset);
		job.bases.general = 0U;
		job.bases.surface = space.slot_va + XE_GFX_SURFACE_HEAP;
		job.bases.dynamic = space.slot_va + XE_GFX_DYNAMIC_HEAP;
		job.bases.instruction = space.instruction_va;
		job.bases.dynamic_bytes = XE_GFX_DYNAMIC_BYTES;
		job.bases.instruction_bytes = XE_GFX_KERNEL_BYTES;
		job.bases.mocs = session->vk->mocs_internal;
		job.bases.binding_table_pool = space.slot_va + XE_GFX_SURFACE_HEAP;
		job.bases.binding_table_pool_bytes = XE_GFX_SLOT_BYTES;
		job.binding_table = XE_GFX_BINDING_TABLE;
		job.binding_entries = 0U;
		job.sampler_state = XE_GFX_DYN_SAMPLER;
		if (binary->sampler_count != 0U)
			job.binding_entries = 1U + binary->sampler_count;
		job.indirect_data = (uint32_t)(space.slot_va + XE_GFX_COMPUTE_DATA);
		job.indirect_bytes = data_bytes;
		job.groups[0] = grid->groups[0];
		job.groups[1] = grid->groups[1];
		job.groups[2] = grid->groups[2];
		job.indirect_counts = grid->indirect_va;
		job.threads = xe_compute_threads(session);
		error = drv_xe_compute_emit(space.batch, &job);
	}

	/* Keeps the dispatch in the batch, or takes it back; outside a submission it runs now. */
	error = drv_xe_gfx_op_end(session, work, error);
	if (error != 0) {
		kern_logf("xe: vk: dispatch of %u x %u x %u groups (indirect at 0x%llx) failed: error %d\n",
			  grid->groups[0],
			  grid->groups[1],
			  grid->groups[2],
			  (unsigned long long)grid->indirect_va,
			  error);
		return error;
	}

	/*
	 * The kernel may write its storage buffers: a later operation that
	 * copies uniform data on the CPU must wait for the dispatch to run.
	 */
	storage = xe_compute_names_storage(binary);
	if (storage != 0)
		work->transfer_pending = 1;

	/* Succeeded: the dispatch is recorded, or has run outside a submission. */
	return 0;
}

/*
 * Writes a dispatch's slot: the three group counts and the first group,
 * the kernel's textures and push data from the compute bind point's sets,
 * and the indirect data the walker names (the push data, then each
 * thread's local IDs).
 *
 * The system storage buffer (DRV_GPU_IR_SYSTEM_SET) points at the group
 * counts: the slot's, or an indirect dispatch's in its buffer.  mocs is
 * the MOCS field of the textures' surface states.  Returns
 * EINVAL when the sets do not give the kernel its buffers, or the error of
 * laying out the indirect data.
 */
static int
xe_compute_write_slot(
	const struct xe_gfx_op_space *space,
	const struct xe_gfx_draw_state *state,
	const struct xe_gfx_grid *grid,
	uint32_t mocs,
	uint32_t *data_bytes)
{
	const struct xe_gfx_pipeline *pipeline;
	const struct xe_shader_binary *binary;
	const struct xe_shader_block *block;
	struct xe_gfx_draw_state view;
	struct xe_gfx_push_layout layout;
	struct xe_gfx_textures textures;
	uint32_t address[3];
	uint8_t *counts;
	uint8_t *push;
	uint64_t counts_va;
	uint32_t push_bytes;
	uint32_t index;
	int error;

	/* The kernel the dispatch runs. */
	pipeline = state->compute_pipeline;
	binary = pipeline->cs_binary;

	/*
	 * The group counts gl_NumWorkGroups reads: in the slot, or an indirect
	 * dispatch's where the walker reads them.  A pipeline made for
	 * vkCmdDispatchBase reads the dispatch's first group after them.
	 */
	counts = space->slot + XE_GFX_DYNAMIC_HEAP + XE_GFX_DYN_GROUP_COUNTS;
	counts_va = space->slot_va + XE_GFX_DYNAMIC_HEAP + XE_GFX_DYN_GROUP_COUNTS;
	if (grid->indirect_va != 0U) {
		counts_va = grid->indirect_va;
	} else {
		kern_memcpy(counts, grid->groups, XE_VK_COMPUTE_COUNT_BYTES);
		kern_memcpy(counts + XE_VK_COMPUTE_COUNT_BYTES, grid->base, XE_VK_COMPUTE_COUNT_BYTES);
	}

	/* Sees the compute bind point's sets where the push data looks for the graphics ones. */
	view = *state;
	kern_memcpy(view.dset, state->compute_dset, sizeof(view.dset));
	kern_memcpy(view.dynamic_count, state->compute_dynamic_count, sizeof(view.dynamic_count));
	kern_memcpy(view.dynamic_bindings, state->compute_dynamic_bindings, sizeof(view.dynamic_bindings));
	kern_memcpy(view.dynamic_offsets, state->compute_dynamic_offsets, sizeof(view.dynamic_offsets));

	/* Writes the textures the kernel samples: binding table entry 1 + n and sampler n. */
	textures.count = binary->sampler_count;
	textures.sets = binary->sampler_set;
	textures.bindings = binary->sampler_binding;
	textures.elements = binary->sampler_element;
	textures.binding_table = XE_GFX_BINDING_TABLE;
	textures.rss = XE_GFX_RSS_TEXTURE;
	textures.sampler = XE_GFX_DYN_SAMPLER;
	textures.border = XE_GFX_DYN_BORDER;
	textures.stage = "compute";
	error = drv_xe_gfx_write_textures(space->slot, state->compute_dset, &textures, mocs);
	if (error != 0)
		return error;

	/* Fills the cross-thread push data in the slot's push buffer. */
	push = space->slot + XE_GFX_PS_PUSH_BUFFER;
	layout.regs = binary->cross_thread_regs;
	layout.grf_bytes = binary->grf_bytes;
	layout.constant_bytes = binary->push_constant_bytes;
	layout.block_count = binary->block_count;
	layout.blocks = binary->blocks;
	error = drv_xe_gfx_write_push(push, &view, &layout);
	if (error != 0)
		return error;

	/* Points the system storage buffer at the group counts: their address and their bytes. */
	address[0] = (uint32_t)counts_va;
	address[1] = (uint32_t)(counts_va >> 32);
	address[2] = XE_VK_COMPUTE_COUNT_BYTES;
	if (pipeline->dispatch_base != 0U)
		address[2] = XE_VK_COMPUTE_SYSTEM_BYTES;
	for (index = 0U; index < binary->block_count; index++) {
		block = &binary->blocks[index];
		if (block->set == DRV_GPU_IR_SYSTEM_SET && block->address != 0U)
			kern_memcpy(push + block->push_offset, address, sizeof(address));
	}

	/* Lays the push data and each thread's IDs out as the indirect data. */
	push_bytes = binary->cross_thread_regs * binary->grf_bytes;
	error = drv_xe_compute_indirect_data(binary,
					     push,
					     push_bytes,
					     space->slot + XE_GFX_COMPUTE_DATA,
					     XE_GFX_COMPUTE_DATA_BYTES,
					     data_bytes);
	if (error != 0)
		return error;

	/* Succeeded: the slot holds everything the dispatch reads. */
	return 0;
}

/* Reports whether a kernel reads a uniform block, which the CPU copies into the push data. */
static int
xe_compute_reads_uniforms(
	const struct xe_shader_binary *binary)
{
	uint32_t index;

	/* A block that is not an address is a uniform block's range. */
	for (index = 0U; index < binary->block_count; index++) {
		if (binary->blocks[index].address == 0U)
			return 1;
	}

	/* Succeeded: no uniform block. */
	return 0;
}

/* Reports whether a kernel names a storage buffer of the application, which it may write. */
static int
xe_compute_names_storage(
	const struct xe_shader_binary *binary)
{
	uint32_t index;

	/*
	 * An address block other than the system buffer (the group counts) and
	 * a pulled uniform block, which the kernel only reads, is an
	 * application's storage buffer.
	 */
	for (index = 0U; index < binary->block_count; index++) {
		if (binary->blocks[index].address == 0U || binary->blocks[index].pulled != 0U)
			continue;
		if (binary->blocks[index].set != DRV_GPU_IR_SYSTEM_SET)
			return 1;
	}

	/* Succeeded: no storage buffer. */
	return 0;
}

/*
 * Reports the most compute threads the device runs at once: the threads
 * of one dual-subslice times the dual-subslices the fuses left (geometry
 * or compute), at least one's.
 */
static uint32_t
xe_compute_threads(
	const struct xe_vk_session *session)
{
	const struct xe_gt *gt;
	uint32_t mask;
	uint32_t count;
	uint32_t word;

	/* Counts the set bits of both fuse masks together. */
	gt = &session->vk->xe->gts[XE_GT_PRIMARY];
	count = 0U;
	for (word = 0U; word < 3U; word++) {
		for (mask = gt->geometry_dss[word] | gt->compute_dss[word];
		     mask != 0U;
		     mask &= mask - 1U)
			count++;
	}

	/* A device that reported none still runs one. */
	if (count == 0U)
		count = 1U;

	/* Succeeded: the threads of every dual-subslice. */
	return count * XE2_CS_THREADS_PER_CORE;
}
