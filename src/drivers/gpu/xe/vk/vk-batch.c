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
#include "vk-genxml.h"

#include <stdint.h>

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
 * Appends a PIPE_CONTROL with header flags and flags and no post-sync
 * write.
 */
void
drv_xe_batch_pipe_control(
	struct xe_gfx_batch *batch,
	uint32_t header_flags,
	uint32_t flags)
{
	uint32_t words[XE2_PIPE_CONTROL_DWORDS];

	/* Packs the command and appends it. */
	xe2_pack_pipe_control(words, header_flags, flags, 0U, 0U);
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
