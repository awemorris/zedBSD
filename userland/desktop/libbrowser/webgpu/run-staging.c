/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The staging memory of a run: what the host writes and a batch copies from.
 * Places up to 1 MiB are cut one after another from buffers of 4 MiB, used
 * again once every batch that used them is over; a larger place has a buffer of
 * its own, destroyed then.  The buffers of the unfinished batches hold at most
 * WEBGPU_RUN_STAGING_MOST together (but for one larger place): past it the
 * batch is sent and the oldest one waited for.
 */

#include "webgpu/run-internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The bytes of a shared buffer, and the largest place cut from one. */
#define RUN_CHUNK_BYTES		((VkDeviceSize)4U * 1024U * 1024U)
#define RUN_PLACE_MOST		((VkDeviceSize)1024U * 1024U)

/*
 * One staging buffer and its memory.  The run keeps them in a list; it is held
 * while the batch that used it last is not over.
 */
struct webgpu_staging_chunk {
	struct webgpu_staging_chunk *next;
	VkBuffer buffer;
	struct webgpu_memory memory;
	VkDeviceSize size;
	VkDeviceSize used;		/* the bytes of the places handed out */
	VkDeviceSize flushed;		/* the bytes already flushed to the device */
	uint64_t serial;		/* the last batch that used it */
	int single;			/* one large place's own */
};

static uint64_t run_cost(const struct webgpu_run *run, VkDeviceSize size, VkDeviceSize alignment);
static int run_fits(const struct webgpu_staging_chunk *chunk, VkDeviceSize size, VkDeviceSize alignment, VkDeviceSize *offset);
static int run_chunk_pick(struct webgpu_run *run, VkDeviceSize size, VkDeviceSize alignment, struct webgpu_staging_chunk **picked);
static int run_chunk_make(struct webgpu_run *run, VkDeviceSize size, int single, struct webgpu_staging_chunk **made);
static void run_chunk_destroy(struct webgpu_run *run, struct webgpu_staging_chunk *chunk);

/*
 * Gives a place of size bytes at an alignment (a power of two; 0 asks for
 * none), which the batch being recorded holds until it is over.  A send may
 * happen first, so the command buffer is asked for after this.  Returns 0,
 * ENOMEM, ENOTSUP or EIO.
 */
int
webgpu_run_staging(
	struct webgpu_run *run,
	VkDeviceSize size,
	VkDeviceSize alignment,
	struct webgpu_staging *place)
{
	struct webgpu_staging_chunk *chunk;
	VkCommandBuffer command;
	VkDeviceSize offset;
	uint64_t oldest;
	uint64_t cost;
	uint64_t held;
	int error;

	/* A refusal hands out nothing. */
	memset(place, 0, sizeof(*place));
	if (run->lost)
		return EIO;

	/* No alignment asked is an alignment of one byte. */
	if (alignment == 0U)
		alignment = 1U;

	/* Sends and waits for the oldest batches while this place would take the held memory past the most. */
	for (;;) {
		held = webgpu_run_staging_held(run);
		cost = run_cost(run, size, alignment);
		if (held == 0U || held + cost <= WEBGPU_RUN_STAGING_MOST)
			break;
		error = webgpu_run_send(run);
		if (error != 0)
			return error;
		if (run->submitted == run->completed)
			break;
		oldest = run->completed + 1U;
		error = webgpu_run_batch_wait(run, oldest, WEBGPU_RUN_WAIT_MOST);
		if (error != 0) {
			webgpu_run_lose(run);
			return EIO;
		}
		webgpu_run_finished(run, oldest);
	}

	/* The batch that holds the place is open, so that it is sent and ends the hold. */
	error = webgpu_run_record(run, &command);
	if (error != 0)
		return error;

	/* The buffer it is cut from. */
	error = run_chunk_pick(run, size, alignment, &chunk);
	if (error != 0)
		return error;
	offset = (chunk->used + alignment - 1U) & ~(alignment - 1U);
	chunk->used = offset + size;
	chunk->serial = run->recording;

	/* Succeeded: the place. */
	place->buffer = chunk->buffer;
	place->offset = offset;
	place->mapped = chunk->memory.mapped + offset;
	return 0;
}

/*
 * Flushes what the host wrote into the places of the batch being recorded, where
 * the memory is not coherent.  Returns 0 or the errno value of the failure.
 */
int
webgpu_run_staging_flush(
	struct webgpu_run *run)
{
	struct webgpu_staging_chunk *chunk;
	VkMappedMemoryRange range;
	VkDeviceSize atom;
	VkDeviceSize from;
	VkDeviceSize end;
	VkResult result;

	/* The unit a flush covers. */
	atom = run->limits.nonCoherentAtomSize;
	if (atom == 0U)
		atom = 1U;

	/* Each buffer the batch used, from where it was flushed last to the end of its places. */
	for (chunk = run->chunks; chunk != NULL; chunk = chunk->next) {
		if (chunk->serial != run->recording || chunk->used <= chunk->flushed)
			continue;
		if ((chunk->memory.flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) == 0U) {
			from = chunk->flushed & ~(atom - 1U);
			end = (chunk->used + atom - 1U) & ~(atom - 1U);
			memset(&range, 0, sizeof(range));
			range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
			range.memory = chunk->memory.memory;
			range.offset = chunk->memory.offset + from;
			range.size = end - from;
			result = vkFlushMappedMemoryRanges(run->device, 1U, &range);
			if (result != VK_SUCCESS)
				return webgpu_run_result(run, result);
		}
		chunk->flushed = chunk->used;
	}

	/* Succeeded: the device sees what was written. */
	return 0;
}

/*
 * Takes back the buffers whose batches are over: a large place's buffer is
 * destroyed, a shared one is empty again.
 */
void
webgpu_run_staging_reclaim(
	struct webgpu_run *run)
{
	struct webgpu_staging_chunk **link;
	struct webgpu_staging_chunk *chunk;

	/* Each buffer in turn. */
	link = &run->chunks;
	while (*link != NULL) {
		chunk = *link;
		if (chunk->serial > run->completed) {
			link = &chunk->next;
			continue;
		}
		if (chunk->single) {
			*link = chunk->next;
			run_chunk_destroy(run, chunk);
			continue;
		}
		chunk->used = 0U;
		chunk->flushed = 0U;
		link = &chunk->next;
	}
}

/* The bytes of the buffers the unfinished batches hold. */
uint64_t
webgpu_run_staging_held(
	const struct webgpu_run *run)
{
	const struct webgpu_staging_chunk *chunk;
	uint64_t held;

	/* Adds up the buffers used by a batch that is not over. */
	held = 0U;
	for (chunk = run->chunks; chunk != NULL; chunk = chunk->next) {
		if (chunk->serial > run->completed)
			held += chunk->size;
	}

	/* The bytes held. */
	return held;
}

/* Tells whether an unfinished batch holds a large place's buffer, which is destroyed when the batch is over. */
int
webgpu_run_staging_holds_single(
	const struct webgpu_run *run)
{
	const struct webgpu_staging_chunk *chunk;

	/* Each buffer, until one of those. */
	for (chunk = run->chunks; chunk != NULL; chunk = chunk->next) {
		if (chunk->single && chunk->serial > run->completed)
			return 1;
	}

	/* None is held. */
	return 0;
}

/* Destroys every staging buffer; the batches are over or the device is lost. */
void
webgpu_run_staging_close(
	struct webgpu_run *run)
{
	struct webgpu_staging_chunk *chunk;

	/* Each buffer in turn. */
	while (run->chunks != NULL) {
		chunk = run->chunks;
		run->chunks = chunk->next;
		run_chunk_destroy(run, chunk);
	}
	run->chunk = NULL;
}

/* The bytes a place adds to the held memory: none when the shared buffer already held has room for it. */
static uint64_t
run_cost(
	const struct webgpu_run *run,
	VkDeviceSize size,
	VkDeviceSize alignment)
{
	const struct webgpu_staging_chunk *chunk;
	VkDeviceSize offset;
	int fits;

	/* A large place takes a buffer of its own size. */
	if (size > RUN_PLACE_MOST)
		return size;

	/* A small one in the held buffer costs nothing. */
	chunk = run->chunk;
	if (chunk != NULL && chunk->serial > run->completed) {
		fits = run_fits(chunk, size, alignment, &offset);
		if (fits)
			return 0U;
	}

	/* Else another shared buffer is taken. */
	return RUN_CHUNK_BYTES;
}

/* Tells whether a buffer has room for a place at its alignment, and where. */
static int
run_fits(
	const struct webgpu_staging_chunk *chunk,
	VkDeviceSize size,
	VkDeviceSize alignment,
	VkDeviceSize *offset)
{
	VkDeviceSize start;

	/* The first aligned byte past the places handed out. */
	start = (chunk->used + alignment - 1U) & ~(alignment - 1U);
	*offset = start;
	if (start > chunk->size || chunk->size - start < size)
		return 0;

	/* Succeeded: the place fits. */
	return 1;
}

/* The buffer a place is cut from: a new one of its own for a large place, else the shared one with room, a free one or a new one. */
static int
run_chunk_pick(
	struct webgpu_run *run,
	VkDeviceSize size,
	VkDeviceSize alignment,
	struct webgpu_staging_chunk **picked)
{
	struct webgpu_staging_chunk *chunk;
	VkDeviceSize offset;
	int fits;
	int error;

	/* A large place. */
	if (size > RUN_PLACE_MOST) {
		error = run_chunk_make(run, size, 1, picked);
		if (error != 0)
			return error;
		return 0;
	}

	/* The shared buffer being filled. */
	chunk = run->chunk;
	if (chunk != NULL) {
		fits = run_fits(chunk, size, alignment, &offset);
		if (fits) {
			*picked = chunk;
			return 0;
		}
	}

	/* Another shared one no unfinished batch uses; it is empty. */
	for (chunk = run->chunks; chunk != NULL; chunk = chunk->next) {
		if (!chunk->single && chunk->serial <= run->completed) {
			run->chunk = chunk;
			*picked = chunk;
			return 0;
		}
	}

	/* A new shared one. */
	error = run_chunk_make(run, RUN_CHUNK_BYTES, 0, &chunk);
	if (error != 0)
		return error;
	run->chunk = chunk;
	*picked = chunk;

	/* Succeeded: a buffer with room. */
	return 0;
}

/* Makes a staging buffer with mapped memory and puts it on the run's list. */
static int
run_chunk_make(
	struct webgpu_run *run,
	VkDeviceSize size,
	int single,
	struct webgpu_staging_chunk **made)
{
	struct webgpu_staging_chunk *chunk;
	VkBufferCreateInfo create;
	VkMemoryRequirements requirements;
	VkResult result;
	int error;

	/* The buffer's record. */
	chunk = calloc(1U, sizeof(*chunk));
	if (chunk == NULL)
		return ENOMEM;
	chunk->size = size;
	chunk->single = single;

	/* The buffer, read by copies and also written by the copies that go through it. */
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	create.size = size;
	create.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	create.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	result = vkCreateBuffer(run->device, &create, NULL, &chunk->buffer);
	if (result != VK_SUCCESS) {
		free(chunk);
		return webgpu_run_result(run, result);
	}

	/* Its memory, written by the host. */
	vkGetBufferMemoryRequirements(run->device, chunk->buffer, &requirements);
	error = webgpu_memory_take(run, &requirements, WEBGPU_MEMORY_UPLOAD, &chunk->memory);
	if (error != 0) {
		run_chunk_destroy(run, chunk);
		return error;
	}
	result = vkBindBufferMemory(run->device, chunk->buffer, chunk->memory.memory, chunk->memory.offset);
	if (result != VK_SUCCESS) {
		run_chunk_destroy(run, chunk);
		return webgpu_run_result(run, result);
	}

	/* Puts it on the run's list. */
	chunk->next = run->chunks;
	run->chunks = chunk;
	*made = chunk;

	/* Succeeded: the buffer is the run's. */
	return 0;
}

/* Destroys a buffer, gives its memory back and frees its record; it is off the list. */
static void
run_chunk_destroy(
	struct webgpu_run *run,
	struct webgpu_staging_chunk *chunk)
{
	/* The buffer before its memory. */
	vkDestroyBuffer(run->device, chunk->buffer, NULL);
	webgpu_memory_give(run, &chunk->memory);
	free(chunk);
}
