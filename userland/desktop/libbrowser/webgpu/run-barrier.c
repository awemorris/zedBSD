/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The barriers of a run: the uses a scope moved a resource between (usage.c)
 * as Vulkan's stages and accesses.  Copies are named; every other use waits
 * on, or makes wait, every stage.
 */

#include "webgpu/run-internal.h"

#include <string.h>

static void run_use_masks(uint16_t uses, VkPipelineStageFlags *stages, VkAccessFlags *accesses);

/*
 * Records one memory barrier that covers every barrier of the list (struct
 * webgpu_barrier); an empty list records nothing.
 */
void
webgpu_run_barriers(
	VkCommandBuffer command,
	const struct wb_vector *barriers)
{
	const struct webgpu_barrier *barrier;
	VkPipelineStageFlags source;
	VkPipelineStageFlags destination;
	VkMemoryBarrier memory;
	size_t index;

	/* Nothing waits. */
	if (barriers->count == 0)
		return;

	/* The stages and accesses before and after, of all of them together. */
	source = 0;
	destination = 0;
	memset(&memory, 0, sizeof(memory));
	memory.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	for (index = 0; index < barriers->count; index++) {
		barrier = wb_vector_at(barriers, index);
		run_use_masks(barrier->before, &source, &memory.srcAccessMask);
		run_use_masks(barrier->after, &destination, &memory.dstAccessMask);
	}

	/* The barrier. */
	vkCmdPipelineBarrier(command, source, destination, 0U, 1U, &memory, 0U, NULL, 0U, NULL);
}

/* Adds the stages and accesses of a set of uses. */
static void
run_use_masks(
	uint16_t uses,
	VkPipelineStageFlags *stages,
	VkAccessFlags *accesses)
{
	uint16_t others;

	/* A copy reads, or writes, in the transfer stage. */
	if ((uses & WEBGPU_USE_COPY_SRC) != 0) {
		*stages |= VK_PIPELINE_STAGE_TRANSFER_BIT;
		*accesses |= VK_ACCESS_TRANSFER_READ_BIT;
	}
	if ((uses & WEBGPU_USE_COPY_DST) != 0) {
		*stages |= VK_PIPELINE_STAGE_TRANSFER_BIT;
		*accesses |= VK_ACCESS_TRANSFER_WRITE_BIT;
	}

	/* Any other use is taken as reading, or writing, anywhere. */
	others = (uint16_t)(uses & ~(WEBGPU_USE_COPY_SRC | WEBGPU_USE_COPY_DST));
	if ((others & WEBGPU_USE_READS) != 0) {
		*stages |= VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
		*accesses |= VK_ACCESS_MEMORY_READ_BIT;
	}
	if ((others & WEBGPU_USE_WRITES) != 0) {
		*stages |= VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
		*accesses |= VK_ACCESS_MEMORY_WRITE_BIT;
	}
}
