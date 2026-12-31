/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The memory of a run.  Pieces up to 1 MiB are cut first-fit from blocks of
 * 4 MiB; a larger one has a VkDeviceMemory of its own.  A block holds one kind
 * of piece of one memory type, so buffers and optimally tiled images never
 * share one.  Every VkDeviceMemory is charged to the process's GPU memory
 * (gpu/session.h) by its size, and at most one empty block of a kind is kept.
 *
 * What was destroyed stays charged until the batches that may use it are over.
 * A take that finds no room while such memory waits sends the batch being
 * recorded, waits for the GPU and tries once more.
 */

#include "webgpu/run-internal.h"

#include "base/base.h"
#include "gpu/session.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The bytes of a block, and the largest piece cut from one. */
#define RUN_BLOCK_BYTES		((VkDeviceSize)4U * 1024U * 1024U)
#define RUN_PIECE_MOST		((VkDeviceSize)1024U * 1024U)

/* A free part of a block. */
struct run_range {
	VkDeviceSize offset, size;
};

/*
 * One VkDeviceMemory.  The run keeps them in a list; a shared block holds its
 * free ranges in the order of their offsets, and lives while a piece is taken
 * from it or as the one empty block kept of its kind and type.
 */
struct webgpu_memory_block {
	struct webgpu_memory_block *next;
	VkDeviceMemory memory;
	VkDeviceSize size;
	uint8_t *mapped;		/* NULL where the CPU does not reach it */
	enum webgpu_memory_kind kind;
	uint32_t type;
	int dedicated;			/* one piece's own */
	uint32_t taken;			/* the pieces handed out and not given back */
	struct wb_vector free;		/* struct run_range */
};

static int run_piece_take(struct webgpu_run *run, const VkMemoryRequirements *requirements, enum webgpu_memory_kind kind, struct webgpu_memory *memory);
static int run_waiting_return(struct webgpu_run *run);
static int run_type(const struct webgpu_run *run, uint32_t types, enum webgpu_memory_kind kind, uint32_t *type);
static int run_block_make(struct webgpu_run *run, enum webgpu_memory_kind kind, uint32_t type, VkDeviceSize bytes, int dedicated, struct webgpu_memory_block **made);
static void run_block_free(struct webgpu_run *run, struct webgpu_memory_block *block);
static int run_block_take(struct webgpu_memory_block *block, VkDeviceSize size, VkDeviceSize alignment, VkDeviceSize *offset);
static void run_block_give(struct webgpu_memory_block *block, VkDeviceSize offset, VkDeviceSize size);
static void run_range_remove(struct wb_vector *free_ranges, size_t index);
static void run_range_insert(struct wb_vector *free_ranges, size_t index, VkDeviceSize offset, VkDeviceSize size);
static void run_fill(const struct webgpu_run *run, struct webgpu_memory_block *block, VkDeviceSize offset, VkDeviceSize size, struct webgpu_memory *memory);
static VkDeviceSize run_round(VkDeviceSize value, VkDeviceSize alignment);

/*
 * Takes a piece of memory for what requirements describe, of a kind.  ENOMEM
 * when the GPU, its count of allocations or the process's limit has no room
 * even with what was destroyed returned; ENOTSUP when no memory type serves;
 * EIO when the run is lost.  memory is zeroed on a failure.  A send may happen,
 * so the command buffer is asked for again after this.
 */
int
webgpu_memory_take(
	struct webgpu_run *run,
	const VkMemoryRequirements *requirements,
	enum webgpu_memory_kind kind,
	struct webgpu_memory *memory)
{
	int error;

	/* Takes it from what is free now. */
	error = run_piece_take(run, requirements, kind, memory);
	if (error != ENOMEM)
		return error;

	/* Without room, what was destroyed but waits for the GPU is waited for. */
	error = run_waiting_return(run);
	if (error != 0)
		return error;

	/* Tries once more with what came back. */
	error = run_piece_take(run, requirements, kind, memory);
	if (error != 0)
		return error;

	/* Succeeded: the piece is taken. */
	return 0;
}

/*
 * Gives a piece back and zeroes it; a zeroed one does nothing.  A block that
 * becomes empty is freed when another empty one of its kind is kept already.
 */
void
webgpu_memory_give(
	struct webgpu_run *run,
	struct webgpu_memory *memory)
{
	struct webgpu_memory_block *block;
	struct webgpu_memory_block *other;

	/* Nothing was taken. */
	block = memory->block;
	if (block == NULL)
		return;

	/* The piece returns: its own allocation goes, a shared block's range is free again. */
	run->memory_used -= memory->size;
	if (block->dedicated) {
		run_block_free(run, block);
		memset(memory, 0, sizeof(*memory));
		return;
	}

	run_block_give(block, memory->offset, memory->size);
	memset(memory, 0, sizeof(*memory));
	if (block->taken != 0U)
		return;

	/* One empty block of a kind and type is kept for the next pieces. */
	for (other = run->blocks; other != NULL; other = other->next) {
		if (other != block && other->kind == block->kind && other->type == block->type && !other->dedicated && other->taken == 0U) {
			run_block_free(run, block);
			return;
		}
	}
}

/*
 * Frees every allocation of the run, whether its pieces were given back or not.
 */
void
webgpu_memory_close(
	struct webgpu_run *run)
{
	/* Each block in turn. */
	while (run->blocks != NULL)
		run_block_free(run, run->blocks);
	run->memory_used = 0U;
}

/* Takes a piece from the free ranges or a new block; memory is zeroed on a failure. */
static int
run_piece_take(
	struct webgpu_run *run,
	const VkMemoryRequirements *requirements,
	enum webgpu_memory_kind kind,
	struct webgpu_memory *memory)
{
	struct webgpu_memory_block *block;
	VkDeviceSize alignment;
	VkDeviceSize size;
	VkDeviceSize offset;
	VkDeviceSize atom;
	uint32_t type;
	int error;

	/* A refusal leaves the caller nothing to give back. */
	memset(memory, 0, sizeof(*memory));

	/* The memory type. */
	error = run_type(run, requirements->memoryTypeBits, kind, &type);
	if (error != 0)
		return error;

	/* A flush covers whole atoms, so that no two pieces share one. */
	atom = run->limits.nonCoherentAtomSize;
	if (atom == 0U)
		atom = 1U;
	alignment = requirements->alignment;
	if (alignment < atom)
		alignment = atom;
	size = run_round(requirements->size, atom);

	/* A large piece is its own allocation. */
	if (size > RUN_PIECE_MOST) {
		error = run_block_make(run, kind, type, size, 1, &block);
		if (error != 0)
			return error;
		block->taken = 1U;
		run_fill(run, block, 0U, size, memory);
		run->memory_used += size;
		return 0;
	}

	/* A small one comes from the first block of its kind and type with room. */
	for (block = run->blocks; block != NULL; block = block->next) {
		if (block->kind != kind || block->type != type || block->dedicated)
			continue;
		error = run_block_take(block, size, alignment, &offset);
		if (error == ENOSPC)
			continue;
		if (error != 0)
			return error;
		run_fill(run, block, offset, size, memory);
		run->memory_used += size;
		return 0;
	}

	/* A new block, which has room for any small piece. */
	error = run_block_make(run, kind, type, RUN_BLOCK_BYTES, 0, &block);
	if (error != 0)
		return error;
	error = run_block_take(block, size, alignment, &offset);
	if (error != 0) {
		run_block_free(run, block);
		return error;
	}
	run_fill(run, block, offset, size, memory);
	run->memory_used += size;

	/* Succeeded: the piece is taken. */
	return 0;
}

/*
 * Sends the batch being recorded and waits for the GPU when memory that was
 * destroyed, or a large place of staging memory, comes back with it; a batch
 * that was being recorded records again after.  Returns 0 when it came back,
 * ENOMEM when nothing waits, or EIO.
 */
static int
run_waiting_return(
	struct webgpu_run *run)
{
	VkCommandBuffer command;
	uint8_t open;
	int retired;
	int staged;
	int error;

	/* A send gains nothing when no memory waits. */
	retired = webgpu_run_retire_holds_memory(run);
	staged = webgpu_run_staging_holds_single(run);
	if (!retired && !staged)
		return ENOMEM;

	/* What was retired since the last send waits for the batch being recorded, which may be empty. */
	open = run->open;
	error = webgpu_run_record(run, &command);
	if (error != 0)
		return error;

	/* Sends it and waits for it, and so for every batch before it. */
	error = webgpu_run_batch_wait(run, run->recording, WEBGPU_RUN_WAIT_MOST);
	if (error != 0) {
		webgpu_run_lose(run);
		return EIO;
	}
	webgpu_run_finished(run, run->submitted);

	/* The caller that had a batch recording still has one. */
	if (open != 0U) {
		error = webgpu_run_record(run, &command);
		if (error != 0)
			return error;
	}

	/* Succeeded: what waited is free. */
	return 0;
}

/* Chooses the memory type of a piece: the preferred kind of one that serves, else any that serves. */
static int
run_type(
	const struct webgpu_run *run,
	uint32_t types,
	enum webgpu_memory_kind kind,
	uint32_t *type)
{
	VkMemoryPropertyFlags needed;
	VkMemoryPropertyFlags preferred;
	VkMemoryPropertyFlags flags;
	uint32_t index;
	int found;

	/* What the kind needs and what it would rather have. */
	needed = 0U;
	preferred = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
	if (kind == WEBGPU_MEMORY_UPLOAD) {
		needed = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
		preferred = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	}
	if (kind == WEBGPU_MEMORY_READBACK) {
		needed = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
		preferred = VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
	}

	/* The first preferred type, else the first that serves. */
	found = 0;
	for (index = 0U; index < run->memory.memoryTypeCount; index++) {
		flags = run->memory.memoryTypes[index].propertyFlags;
		if ((types & (1U << index)) == 0U || (flags & needed) != needed)
			continue;
		if ((flags & VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT) != 0U)
			continue;
		if ((flags & preferred) == preferred) {
			*type = index;
			return 0;
		}
		if (!found) {
			*type = index;
			found = 1;
		}
	}

	/* None serves. */
	if (!found)
		return ENOTSUP;

	/* Succeeded: a type that serves. */
	return 0;
}

/* Allocates, charges and (for the CPU's kinds) maps a block, and puts it on the run's list. */
static int
run_block_make(
	struct webgpu_run *run,
	enum webgpu_memory_kind kind,
	uint32_t type,
	VkDeviceSize bytes,
	int dedicated,
	struct webgpu_memory_block **made)
{
	struct webgpu_memory_block *block;
	struct run_range whole;
	VkMemoryAllocateInfo allocate;
	VkResult result;
	void *mapped;
	int error;

	/* The device's count of allocations. */
	if (run->allocations >= run->limits.maxMemoryAllocationCount)
		return ENOMEM;

	/* The process's memory limit counts it first. */
	error = gpu_memory_charge(bytes);
	if (error != 0)
		return error;

	/* The block's record. */
	block = calloc(1U, sizeof(*block));
	if (block == NULL) {
		gpu_memory_credit(bytes);
		return ENOMEM;
	}
	block->size = bytes;
	block->kind = kind;
	block->type = type;
	block->dedicated = dedicated;
	wb_vector_init(&block->free, sizeof(struct run_range));

	/* A shared block is one free range. */
	if (!dedicated) {
		whole.offset = 0U;
		whole.size = bytes;
		error = wb_vector_push(&block->free, &whole);
		if (error != 0) {
			free(block);
			gpu_memory_credit(bytes);
			return error;
		}
	}

	/* The memory itself. */
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = bytes;
	allocate.memoryTypeIndex = type;
	result = vkAllocateMemory(run->device, &allocate, NULL, &block->memory);
	if (result != VK_SUCCESS) {
		wb_vector_release(&block->free);
		free(block);
		gpu_memory_credit(bytes);
		return webgpu_run_error(result);
	}

	/* The CPU's kinds stay mapped while the block lives. */
	if (kind == WEBGPU_MEMORY_UPLOAD || kind == WEBGPU_MEMORY_READBACK) {
		result = vkMapMemory(run->device, block->memory, 0U, VK_WHOLE_SIZE, 0U, &mapped);
		if (result != VK_SUCCESS) {
			vkFreeMemory(run->device, block->memory, NULL);
			wb_vector_release(&block->free);
			free(block);
			gpu_memory_credit(bytes);
			return webgpu_run_error(result);
		}
		block->mapped = mapped;
	}

	/* Puts it on the run's list. */
	block->next = run->blocks;
	run->blocks = block;
	run->allocations++;
	*made = block;

	/* Succeeded: the block is the run's. */
	return 0;
}

/* Takes a block off the run's list and frees its memory, its charge and itself. */
static void
run_block_free(
	struct webgpu_run *run,
	struct webgpu_memory_block *block)
{
	struct webgpu_memory_block **link;

	/* Off the list. */
	for (link = &run->blocks; *link != NULL; link = &(*link)->next) {
		if (*link == block) {
			*link = block->next;
			break;
		}
	}

	/* Freeing the memory also unmaps it. */
	vkFreeMemory(run->device, block->memory, NULL);
	gpu_memory_credit(block->size);
	wb_vector_release(&block->free);
	free(block);
	run->allocations--;
}

/*
 * Cuts a piece from the first free range that holds it at its alignment; ENOSPC
 * when none does.  The list always has room for one range more than the pieces
 * taken, so that giving a piece back needs no memory.
 */
static int
run_block_take(
	struct webgpu_memory_block *block,
	VkDeviceSize size,
	VkDeviceSize alignment,
	VkDeviceSize *offset)
{
	struct run_range *range;
	VkDeviceSize start;
	VkDeviceSize before;
	VkDeviceSize after;
	size_t wanted;
	size_t index;
	int error;

	/* Room for the ranges after this piece and after its return. */
	wanted = (size_t)block->taken + 2U;
	if (wanted > block->free.count) {
		error = wb_vector_reserve(&block->free, wanted - block->free.count);
		if (error != 0)
			return error;
	}

	/* The first range with room at the alignment. */
	for (index = 0U; index < block->free.count; index++) {
		range = wb_vector_at(&block->free, index);
		start = run_round(range->offset, alignment);
		before = start - range->offset;
		if (before > range->size || range->size - before < size)
			continue;
		after = range->size - before - size;

		/* What stays free: before the piece, after it, both or neither. */
		if (before == 0U && after == 0U) {
			run_range_remove(&block->free, index);
		} else if (before == 0U) {
			range->offset += size;
			range->size = after;
		} else if (after == 0U) {
			range->size = before;
		} else {
			range->size = before;
			run_range_insert(&block->free, index + 1U, start + size, after);
		}

		block->taken++;
		*offset = start;
		return 0;
	}

	/* No range holds it. */
	return ENOSPC;
}

/* Returns a piece's range to its place among the free ones, joined with its neighbors. */
static void
run_block_give(
	struct webgpu_memory_block *block,
	VkDeviceSize offset,
	VkDeviceSize size)
{
	struct run_range *previous;
	struct run_range *next;
	size_t index;
	int joins_previous;
	int joins_next;

	/* One piece less is out. */
	block->taken--;

	/* The first free range past the piece. */
	for (index = 0U; index < block->free.count; index++) {
		next = wb_vector_at(&block->free, index);
		if (next->offset > offset)
			break;
	}

	/* Whether the free range before ends where the piece begins, and the one after begins where it ends. */
	previous = NULL;
	next = NULL;
	joins_previous = 0;
	joins_next = 0;
	if (index > 0U) {
		previous = wb_vector_at(&block->free, index - 1U);
		if (previous->offset + previous->size == offset)
			joins_previous = 1;
	}
	if (index < block->free.count) {
		next = wb_vector_at(&block->free, index);
		if (offset + size == next->offset)
			joins_next = 1;
	}

	/* Joins them, or adds a range of its own. */
	if (joins_previous && joins_next) {
		previous->size += size + next->size;
		run_range_remove(&block->free, index);
	} else if (joins_previous) {
		previous->size += size;
	} else if (joins_next) {
		next->offset = offset;
		next->size += size;
	} else {
		run_range_insert(&block->free, index, offset, size);
	}
}

/* Removes the range of an index. */
static void
run_range_remove(
	struct wb_vector *free_ranges,
	size_t index)
{
	struct run_range *ranges;

	/* The ranges past it move down. */
	ranges = free_ranges->items;
	memmove(&ranges[index], &ranges[index + 1U], (free_ranges->count - index - 1U) * sizeof(ranges[0]));
	free_ranges->count--;
}

/* Puts a range at an index; the list has room for it. */
static void
run_range_insert(
	struct wb_vector *free_ranges,
	size_t index,
	VkDeviceSize offset,
	VkDeviceSize size)
{
	struct run_range *ranges;

	/* The ranges from there move up. */
	ranges = free_ranges->items;
	memmove(&ranges[index + 1U], &ranges[index], (free_ranges->count - index) * sizeof(ranges[0]));
	ranges[index].offset = offset;
	ranges[index].size = size;
	free_ranges->count++;
}

/* Describes a piece of a block to the caller. */
static void
run_fill(
	const struct webgpu_run *run,
	struct webgpu_memory_block *block,
	VkDeviceSize offset,
	VkDeviceSize size,
	struct webgpu_memory *memory)
{
	/* The piece's place in the block's memory, and its mapping where there is one. */
	memory->memory = block->memory;
	memory->offset = offset;
	memory->size = size;
	memory->block = block;
	memory->flags = run->memory.memoryTypes[block->type].propertyFlags;
	if (block->mapped != NULL)
		memory->mapped = block->mapped + offset;
}

/* The least multiple of a power of two that is not below a value. */
static VkDeviceSize
run_round(
	VkDeviceSize value,
	VkDeviceSize alignment)
{
	VkDeviceSize rounded;

	/* Adds what is short of a multiple and drops the low bits. */
	rounded = (value + alignment - 1U) & ~(alignment - 1U);

	/* The multiple. */
	return rounded;
}
