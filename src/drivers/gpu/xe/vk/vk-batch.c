/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Bounded writing of a batch buffer (see vk-batch.h).
 */

#include "vk-batch.h"
#include "vk-gen.h"
#include "vk-genxml.h"
#include "vk-genxml-3d.h"

#include <stdint.h>

static uint32_t xe_batch_pipe_control_flags(struct xe_gfx_batch *batch, uint32_t flags);

/*
 * Appends one dword to a batch.
 *
 * A dword that does not fit is not written; the batch is marked overflowed
 * and still counted.
 */
void
drv_xe_batch_emit(
	struct xe_gfx_batch *batch,
	uint32_t dword)
{
	/* Writes the dword while there is room, and remembers the overflow otherwise. */
	if (batch->count < batch->capacity) {
		batch->cmds[batch->count] = dword;
	} else {
		batch->overflow = 1;
	}

	/* Counts the dword either way, so the needed length stays known. */
	batch->count++;
}

/*
 * Appends a run of prepared dwords.
 */
void
drv_xe_batch_words(
	struct xe_gfx_batch *batch,
	const uint32_t *words,
	unsigned count)
{
	unsigned index;

	/* Copies the words in order. */
	for (index = 0U; index < count; index++)
		drv_xe_batch_emit(batch, words[index]);
}

/*
 * Appends a 3D command whose body is all zeros: its header, from the
 * command's high sixteen bits and its total dwords, then zeros.
 */
void
drv_xe_batch_zero(
	struct xe_gfx_batch *batch,
	uint32_t opcode,
	uint32_t dwords)
{
	uint32_t index;

	/* Writes the header. */
	drv_xe_batch_emit(batch, XE2_3D_HEADER(opcode, dwords));

	/* Zeroes every dword of the body. */
	for (index = 1U; index < dwords; index++)
		drv_xe_batch_emit(batch, 0U);
}

/*
 * Appends a two-dword 3D command that points the pipeline at state: an
 * offset from the base the state is relative to, with the flag bits the
 * command defines.
 */
void
drv_xe_batch_pointer(
	struct xe_gfx_batch *batch,
	uint32_t opcode,
	uint32_t value)
{
	/* Writes the header and the pointer. */
	drv_xe_batch_emit(batch, XE2_3D_HEADER(opcode, XE2_POINTERS_DWORDS));
	drv_xe_batch_emit(batch, value);
}

/*
 * Appends a PIPELINE_SELECT of the 3D or the GPGPU pipeline, with the
 * generation's own bits, and remembers which pipeline the batch is in.
 * Choosing the 3D pipeline writes, right after it, a PIPE_CONTROL with a
 * command streamer stall and the flushes deferred in the GPGPU pipeline,
 * when there are any.
 */
void
drv_xe_batch_pipeline_select(
	struct xe_gfx_batch *batch,
	uint32_t pipeline)
{
	uint32_t words[XE2_PIPE_CONTROL_DWORDS];
	uint32_t selected;

	/* Takes any value but the GPGPU pipeline as the 3D pipeline. */
	selected = XE2_PIPELINE_3D;
	if (pipeline == XE2_PIPELINE_GPGPU)
		selected = XE2_PIPELINE_GPGPU;

	/* Writes the command with the generation's bits ORed in. */
	drv_xe_batch_emit(batch, XE2_PIPELINE_SELECT(selected) | batch->gen->pipeline_select_bits);

	/* Remembers the pipeline, which decides which PIPE_CONTROL bits the batch may use. */
	batch->gpgpu = 0;
	if (selected == XE2_PIPELINE_GPGPU)
		batch->gpgpu = 1;

	/*
	 * Writes the flushes the GPGPU pipeline left out, now the 3D pipeline
	 * takes them; deferred_flush already holds the tile cache flush that
	 * goes with them, so it is packed as it is.
	 *
	 * Procedure referenced: Mesa 25.0.7 src/intel/vulkan/genX_cmd_buffer.c
	 * lines 1611 to 1660 (the 3D bits held back in the GPGPU pipeline and
	 * written on the return to 3D).
	 */
	if (batch->gpgpu == 0 && batch->deferred_flush != 0U) {
		xe2_pack_pipe_control(words, 0U, XE2_PIPE_CONTROL_CS_STALL | batch->deferred_flush, 0U, 0U);
		drv_xe_batch_words(batch, words, XE2_PIPE_CONTROL_DWORDS);
		batch->deferred_flush = 0U;
	}
}

/*
 * Appends a PIPE_CONTROL with header flags and flags and no post-sync
 * write.
 */
void
drv_xe_batch_pipe_control(
	struct xe_gfx_batch *batch,
	uint32_t header_flags,
	uint32_t flags)
{
	/* The same command as one with no write. */
	drv_xe_batch_pipe_control_write(batch, header_flags, flags, 0U, 0U);
}

/*
 * Appends a PIPE_CONTROL with the post-sync write its flags ask for.
 */
void
drv_xe_batch_pipe_control_write(
	struct xe_gfx_batch *batch,
	uint32_t header_flags,
	uint32_t flags,
	uint64_t address,
	uint64_t data)
{
	uint32_t words[XE2_PIPE_CONTROL_DWORDS];

	/* Packs the command with the flags fitted to the generation and the pipeline, and appends it. */
	xe2_pack_pipe_control(words, header_flags, xe_batch_pipe_control_flags(batch, flags), address, data);
	drv_xe_batch_words(batch, words, XE2_PIPE_CONTROL_DWORDS);
}

/*
 * Ends a batch: MI_BATCH_BUFFER_END, padded to an even count of dwords.
 */
void
drv_xe_batch_end(
	struct xe_gfx_batch *batch)
{
	/* The end of the batch. */
	drv_xe_batch_emit(batch, XE2_MI_BATCH_BUFFER_END);

	/* A zero (a no-op) keeps the batch a whole number of quadwords. */
	if ((batch->count & 1U) != 0U)
		drv_xe_batch_emit(batch, 0U);
}

/*
 * Fits the flags of a PIPE_CONTROL to the generation and the pipeline the
 * batch is in.
 *
 * In the GPGPU pipeline the generation's 3D-only bits are taken out, and
 * the flushes among them are kept for the return to the 3D pipeline, the
 * render target and depth flushes with the tile cache flush that goes with
 * them.  In the 3D pipeline a render target or depth cache flush also
 * flushes the tile cache.  Xe2 has no such bits, so its flags are as given.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/vulkan/genX_cmd_buffer.c
 * lines 1611 to 1660 (the 3D bits held back in the GPGPU pipeline) and
 * src/intel/vulkan/anv_private.h lines 3579 to 3620 (the flush bits that
 * carry the tile cache flush).
 */
static uint32_t
xe_batch_pipe_control_flags(
	struct xe_gfx_batch *batch,
	uint32_t flags)
{
	uint32_t dropped;

	/* In the GPGPU pipeline: leaves out the 3D bits and keeps the flushes among them. */
	if (batch->gpgpu != 0) {
		dropped = flags & batch->gen->pipe_control_gpgpu_drop &
		    (XE2_PIPE_CONTROL_RENDER_TARGET_FLUSH |
		     XE2_PIPE_CONTROL_DEPTH_CACHE_FLUSH |
		     batch->gen->pipe_control_tile_flush);
		if (dropped != 0U)
			batch->deferred_flush |= dropped | batch->gen->pipe_control_tile_flush;
		return flags & ~batch->gen->pipe_control_gpgpu_drop;
	}

	/* In the 3D pipeline: a flush of the render target or the depth cache flushes the tile cache too. */
	if ((flags & (XE2_PIPE_CONTROL_RENDER_TARGET_FLUSH | XE2_PIPE_CONTROL_DEPTH_CACHE_FLUSH)) != 0U)
		return flags | batch->gen->pipe_control_tile_flush;

	/* Any other flags are as given. */
	return flags;
}
