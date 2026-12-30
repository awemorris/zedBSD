/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Recorded draws on the GPU.
 *
 * A draw takes a slot of the session's state object (vk-heap.h): its
 * render targets, textures, samplers, dynamic state and push data are
 * written there (drv_xe_gfx_write_state()), and its commands are appended
 * to the session's batch in the order vk-state.h gives.  Every draw
 * programs the whole 3D pipeline for its own slot; nothing is carried from
 * the operation before it.  The pipeline's kernels are placed in an
 * instruction window once per generation of windows.  Inside a submission
 * the draw is appended to the batch, outside one it runs before it
 * returns.
 */

#include "vk-batch.h"
#include "vk-genxml.h"
#include "vk-genxml-3d.h"
#include "vk-gfx.h"
#include "vk-heap.h"
#include "vk-internal.h"
#include "vk-push.h"
#include "vk-session.h"
#include "vk-state.h"
#include "../compiler/compiler.h"
#include "../session.h"
#include "../xe.h"

#include <kern/kcrt.h>
#include <kern/klog.h>

#include <uapi/errno.h>
#include <stddef.h>
#include <stdint.h>

static int xe_draw_check(const struct xe_gfx_draw_state *state);
static int xe_draw_writes_storage(const struct xe_gfx_kernels *kernels);
static int xe_draw_build_batch(const struct xe_vk_session *session, const struct xe_gfx_op_space *space, const struct xe_gfx_draw_state *state, const struct xe_gfx_kernels *kernels, const struct xe_gfx_image *target, const struct xe_gfx_image *depth, const struct xe_gfx_draw_args *args);
static void xe_draw_extent(const struct xe_gfx_draw_state *state, const struct xe_gfx_image *target, uint32_t *width, uint32_t *height);
static void xe_draw_log_first(const struct xe_gfx_session *work, const struct xe_gfx_op_space *space, const struct xe_gfx_image *target, const struct xe_gfx_image *depth, const struct xe_gfx_draw_args *args, unsigned dwords);

/*
 * Records one draw, indexed draw or indirect draw of the bound graphics
 * pipeline into the submission's batch, or runs it to its end outside a
 * submission.
 *
 * The draw needs a prepared pipeline, a render pass and a framebuffer; its
 * attachments are optional (a pass without any draws over the
 * framebuffer's extent into null targets, for its shaders' stores and its
 * occlusion queries), and an indexed draw needs an index buffer.  Returns
 * EINVAL or ENOTSUP for a draw the path refuses, ENOSPC when the session's
 * objects cannot be made or the draw does not fit a batch, or the error of
 * a GPU run.
 */
int
drv_xe_gfx_draw(
	struct xe_vk_session *session,
	const struct xe_gfx_draw_state *state,
	const struct xe_gfx_draw_args *args)
{
	struct xe_gfx_session *work;
	struct xe_gfx_op_space space;
	struct xe_gfx_kernels kernels;
	const struct xe_gfx_view *extent;
	const struct xe_gfx_image *target;
	const struct xe_gfx_image *depth;
	unsigned dwords;
	uint32_t attachment;
	int writes;
	int error;

	/* Refuses a draw with nothing to draw with or into. */
	error = xe_draw_check(state);
	if (error != 0)
		return error;

	/*
	 * Takes the image whose extent the draw covers (the first colour
	 * attachment, or the depth attachment of a pass without colour; none
	 * for a pass without attachments, which covers the framebuffer's
	 * extent), and the depth target when the pass has one.
	 */
	target = NULL;
	extent = drv_xe_gfx_draw_extent_view(state);
	if (extent != NULL)
		target = extent->image;
	depth = NULL;
	attachment = state->pass->depth_attachment;
	if (attachment < state->framebuffer->view_count && state->framebuffer->views[attachment] != NULL)
		depth = state->framebuffer->views[attachment]->image;

	/* Takes the session's objects, making them on the first operation. */
	work = drv_xe_gfx_session_get(session);
	if (work == NULL)
		return ENOSPC;

	/* Takes the pipeline's kernels and their push data layouts. */
	drv_xe_gfx_pipeline_kernels(state->pipeline, &kernels);

	/* A draw while an occlusion query is active has its pixel stage declare a UAV, so each pixel counts once. */
	if (work->occlusion_queries != 0U)
		kernels.ps_has_uav = 1U;

	/*
	 * Uniform data is copied into the push data by the CPU now, so an
	 * operation recorded before the draw, which may have written the
	 * buffer, runs first.
	 */
	if (work->transfer_pending != 0 &&
	    (kernels.vs_push.block_count != 0U ||
	     kernels.gs_push.block_count != 0U ||
	     kernels.ps_push.block_count != 0U)) {
		error = drv_xe_gfx_flush(session, work);
		if (error != 0)
			return error;
	}

	/* Finds the pipeline's instruction window, placing its kernels the first time. */
	error = drv_xe_gfx_window(session,
				  work,
				  &state->pipeline->kernel_owner,
				  &state->pipeline->kernel_window,
				  &state->pipeline->kernel_generation,
				  kernels.vs_code,
				  kernels.vs_bytes,
				  kernels.ps_code,
				  kernels.ps_bytes,
				  kernels.gs_code,
				  kernels.gs_bytes,
				  &space);
	if (error != 0)
		return error;

	/* Points the stages at where the window has the kernels, from the instruction base. */
	kernels.vs_offset = drv_xe_gfx_kernel_offset(&space, space.kernels.vs_offset);
	kernels.ps_offset = drv_xe_gfx_kernel_offset(&space, space.kernels.ps_offset);
	kernels.gs_offset = drv_xe_gfx_kernel_offset(&space, space.kernels.gs_offset);

	/* Takes the draw's slot and its room in the batch. */
	error = drv_xe_gfx_op_begin(session, work, &space);
	if (error != 0)
		return error;

	/* Writes the slot, then appends the draw's commands. */
	error = drv_xe_gfx_write_state(space.slot, state, &kernels, target, session->vk->mocs_internal);
	if (error == 0)
		error = xe_draw_build_batch(session, &space, state, &kernels, target, depth, args);

	/* The draw's size in the batch, for the log of the first draw. */
	dwords = work->cursor.count - work->op_start;

	/* Keeps the draw in the batch, or takes it back; outside a submission it runs now. */
	error = drv_xe_gfx_op_end(session, work, error);
	if (error != 0) {
		kern_logf("xe: vk: draw %u failed: error %d\n", work->draws + 1U, error);
		return error;
	}

	/*
	 * A draw whose kernels have storage buffers may write them, and a later
	 * operation that copies uniform data on the CPU must wait for it to run.
	 */
	writes = xe_draw_writes_storage(&kernels);
	if (writes != 0)
		work->transfer_pending = 1;

	/* Counts the draw; the first one of the session is logged with its layout. */
	work->draws++;
	if (work->draws == 1U)
		xe_draw_log_first(work, &space, target, depth, args, dwords);

	/* Succeeded: the draw is recorded, or has run outside a submission. */
	return 0;
}

/*
 * Finds the view whose level a draw covers: the first colour slot that has
 * a view, or the depth attachment's view for a pass that draws no colour;
 * NULL when the framebuffer has neither.
 */
const struct xe_gfx_view *
drv_xe_gfx_draw_extent_view(
	const struct xe_gfx_draw_state *state)
{
	uint32_t attachment;
	uint32_t slot;

	/* The first colour slot with a view. */
	for (slot = 0U; slot < XE_GFX_MAX_COLOR_ATTACHMENTS; slot++) {
		attachment = drv_xe_gfx_pass_color(state->pass, slot);
		if (attachment < state->framebuffer->view_count && state->framebuffer->views[attachment] != NULL)
			return state->framebuffer->views[attachment];
	}

	/* Else the depth attachment's. */
	attachment = state->pass->depth_attachment;
	if (attachment < state->framebuffer->view_count)
		return state->framebuffer->views[attachment];

	/* The pass has no attachment to draw. */
	return NULL;
}

/*
 * Checks that a draw has a prepared pipeline, a render pass and a
 * framebuffer, and something of an extent to draw into.  Returns 0, or
 * EINVAL with the reason logged.
 */
static int
xe_draw_check(
	const struct xe_gfx_draw_state *state)
{
	const struct xe_gfx_view *extent;
	const char *missing;

	/* Names the first thing the draw lacks. */
	missing = NULL;
	if (state->pipeline == NULL) {
		missing = "no graphics pipeline is bound";
	} else if (state->pipeline->kernels_ready == 0) {
		missing = "the pipeline's kernels are not prepared";
	} else if (state->pass == NULL) {
		missing = "no render pass is in progress";
	} else if (state->framebuffer == NULL) {
		missing = "the render pass has no framebuffer";
	}

	/* Says why the draw is refused. */
	if (missing != NULL) {
		kern_logf("xe: vk: draw refused: %s\n", missing);
		return EINVAL;
	}

	/* A pass without attachments draws over the framebuffer's extent, which must not be empty. */
	extent = drv_xe_gfx_draw_extent_view(state);
	if (extent == NULL &&
	    (state->framebuffer->width == 0U ||
	     state->framebuffer->height == 0U)) {
		kern_logf("xe: vk: draw refused: the framebuffer has no attachment and no extent\n");
		return EINVAL;
	}

	/* Succeeded: the draw has what it needs. */
	return 0;
}

/*
 * Reports whether a draw's kernels name a storage buffer, which they may
 * write: 1 when a stage's push data carries a storage buffer's address (a
 * pulled uniform block's address is only read).
 */
static int
xe_draw_writes_storage(
	const struct xe_gfx_kernels *kernels)
{
	uint32_t index;

	/* The vertex stage's blocks. */
	for (index = 0U; index < kernels->vs_push.block_count; index++) {
		if (kernels->vs_push.blocks[index].address != 0U && kernels->vs_push.blocks[index].pulled == 0U)
			return 1;
	}

	/* The geometry stage's blocks. */
	for (index = 0U; index < kernels->gs_push.block_count; index++) {
		if (kernels->gs_push.blocks[index].address != 0U && kernels->gs_push.blocks[index].pulled == 0U)
			return 1;
	}

	/* The pixel stage's blocks. */
	for (index = 0U; index < kernels->ps_push.block_count; index++) {
		if (kernels->ps_push.blocks[index].address != 0U && kernels->ps_push.blocks[index].pulled == 0U)
			return 1;
	}

	/* No stage names a storage buffer. */
	return 0;
}

/*
 * Appends the commands of one draw to the batch.
 *
 * The order is vk-state.h's: the 3D pipeline with the slot's state bases,
 * the vertex fetch (and the index buffer of an indexed draw), the push
 * constants and the URB, the push data of the vertex, the geometry and the
 * pixel stage, the fixed functions (with the geometry kernel), the vertex
 * kernel, the rasterizer, the pixel kernel and its blend, depth and
 * stencil, and the primitive with its closing flush.  Returns the error of a part the draw cannot program.
 */
static int
xe_draw_build_batch(
	const struct xe_vk_session *session,
	const struct xe_gfx_op_space *space,
	const struct xe_gfx_draw_state *state,
	const struct xe_gfx_kernels *kernels,
	const struct xe_gfx_image *target,
	const struct xe_gfx_image *depth,
	const struct xe_gfx_draw_args *args)
{
	struct xe2_base_addresses bases;
	struct xe_gfx_primitive primitive;
	struct xe_gfx_fixed fixed;
	struct xe_gfx_batch *batch;
	uint32_t entry_size;
	uint32_t width;
	uint32_t height;
	int error;

	batch = space->batch;

	/*
	 * Switches to 3D at the slot's bases: the surface heap starts the slot
	 * and is the binding table pool, the dynamic heap follows it, and the
	 * kernels are offsets from the kernel object.
	 */
	kern_memset(&bases, 0, sizeof(bases));
	bases.surface = space->slot_va + XE_GFX_SURFACE_HEAP;
	bases.dynamic = space->slot_va + XE_GFX_DYNAMIC_HEAP;
	bases.instruction = space->instruction_va;
	bases.dynamic_bytes = XE_GFX_DYNAMIC_BYTES;
	bases.instruction_bytes = XE_GFX_KERNEL_BYTES;
	bases.mocs = session->vk->mocs_internal;
	bases.binding_table_pool = space->slot_va + XE_GFX_SURFACE_HEAP;
	bases.binding_table_pool_bytes = XE_GFX_SLOT_BYTES;
	drv_xe_gfx_emit_setup(batch, &bases);

	/* Programs the vertex buffers and elements. */
	error = drv_xe_gfx_emit_vertex_input(batch, state, kernels, session->vk->mocs_internal);
	if (error != 0)
		return error;

	/* Programs the index buffer an indexed draw reads its vertices through. */
	if (args->indexed != 0) {
		error = drv_xe_gfx_emit_index_buffer(batch, state, session->vk->mocs_internal);
		if (error != 0)
			return error;
	}

	/* Splits the push constants and gives the vertex stage, and the geometry stage when there is one, the URB, sized by the GuC. */
	entry_size = drv_xe_gfx_vue_entry_size(kernels);
	error = drv_xe_gfx_emit_urb(batch, entry_size, kernels->gs_urb_entry_size, session->vk->urb_kb, session->vk->mocs_internal);
	if (error != 0) {
		kern_logf("xe: vk: draw refused: no URB entries of %u x 64 bytes (%u for the geometry stage) fit\n", entry_size, kernels->gs_urb_entry_size);
		return error;
	}

	/* Points the vertex, the geometry and the pixel stage at their push data in the slot. */
	drv_xe_gfx_emit_constants(batch,
				  space->slot_va + XE_GFX_PUSH_BUFFER,
				  kernels->vs_push.regs,
				  space->slot_va + XE_GFX_GS_PUSH_BUFFER,
				  kernels->gs_push.regs,
				  space->slot_va + XE_GFX_PS_PUSH_BUFFER,
				  kernels->ps_push.regs,
				  session->vk->mocs_internal);

	/* Programs the fixed functions with the pipeline's samples and rasterizer discard. */
	kern_memset(&fixed, 0, sizeof(fixed));
	fixed.samples = state->pipeline->samples;
	fixed.sample_mask = state->pipeline->sample_mask;
	fixed.rasterizer_discard = state->pipeline->rasterizer_discard;
	fixed.kernels = kernels;
	drv_xe_gfx_emit_fixed(batch, &fixed);

	/* Programs the vertex kernel, the rasterizer, the pixel kernel and its blend. */
	drv_xe_gfx_emit_vertex_shader(batch, kernels);
	drv_xe_gfx_emit_raster(batch, state, kernels);
	drv_xe_gfx_emit_pixel_shader(batch, kernels);
	drv_xe_gfx_emit_ps_blend(batch, state->pipeline);

	/* Programs depth and stencil; the post-sync write after them goes to the slot's scratch quadword. */
	error = drv_xe_gfx_emit_depth(batch,
				      state,
				      depth,
				      space->slot_va + XE_GFX_DYNAMIC_HEAP + XE_GFX_DYN_SCRATCH,
				      session->vk->mocs_internal);
	if (error != 0)
		return error;

	/*
	 * Describes the primitives of the pipeline's topology (the vertex input
	 * refused any other): an indexed draw reads its vertices at random from
	 * the first index on, each index moved by the vertex offset.
	 */
	kern_memset(&primitive, 0, sizeof(primitive));
	primitive.topology = drv_xe_gfx_topology(state->pipeline);
	primitive.random_access = args->indexed;
	primitive.vertex_count = args->count;
	primitive.start_vertex = args->first;
	primitive.instance_count = args->instance_count;
	primitive.start_instance = args->first_instance;
	primitive.base_vertex = args->vertex_offset;
	primitive.indirect_va = args->indirect_va;

	/* Draws over the level the target's view writes, and flushes what the draw wrote. */
	xe_draw_extent(state, target, &width, &height);
	drv_xe_gfx_emit_draw(batch, width, height, &primitive);

	/* Succeeded: the draw's commands are in the batch. */
	return 0;
}

/*
 * Reports the extent a draw covers: the level of the target its view
 * writes, or the framebuffer's extent for a pass without attachments; at
 * least one pixel each way.
 */
static void
xe_draw_extent(
	const struct xe_gfx_draw_state *state,
	const struct xe_gfx_image *target,
	uint32_t *width,
	uint32_t *height)
{
	const struct xe_gfx_view *view;
	uint32_t level;

	/* The target's level, or the framebuffer. */
	if (target != NULL) {
		view = drv_xe_gfx_draw_extent_view(state);
		level = view->base_level;
		*width = target->width >> level;
		*height = target->height >> level;
	} else {
		*width = state->framebuffer->width;
		*height = state->framebuffer->height;
	}

	/* A level smaller than a pixel is still one pixel. */
	if (*width == 0U)
		*width = 1U;
	if (*height == 0U)
		*height = 1U;
}

/*
 * Logs the first draw of a session with where its batch, its slot and its
 * target are, which is what a hang of the first frame is read against.
 */
static void
xe_draw_log_first(
	const struct xe_gfx_session *work,
	const struct xe_gfx_op_space *space,
	const struct xe_gfx_image *target,
	const struct xe_gfx_image *depth,
	const struct xe_gfx_draw_args *args,
	unsigned dwords)
{
	const char *counted;
	const char *has_depth;
	uint64_t target_va;
	uint32_t width;
	uint32_t height;

	/* An indexed draw counts indices, a draw vertices. */
	counted = "vertices";
	if (args->indexed != 0)
		counted = "indices";

	/* Says whether the pass tests depth. */
	has_depth = "no";
	if (depth != NULL)
		has_depth = "yes";

	/* The target, or none for a pass without colour or depth. */
	target_va = 0U;
	width = 0U;
	height = 0U;
	if (target != NULL) {
		target_va = drv_xe_gfx_memory_va(target->memory, target->offset);
		width = target->width;
		height = target->height;
	}

	/* Logs the layout. */
	kern_logf_debug(KERN_LOG_CLASS_XE,
			"xe: vk: first draw: %u dwords in the batch at 0x%llx, slot at 0x%llx, target %ux%u at 0x%llx, "
			"depth %s, %u %s\n",
			dwords,
			(unsigned long long)work->batch->gpu_address,
			(unsigned long long)space->slot_va,
			width,
			height,
			(unsigned long long)target_va,
			has_depth,
			args->count,
			counted);
}
