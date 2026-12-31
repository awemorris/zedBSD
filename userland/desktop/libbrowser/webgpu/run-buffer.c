/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The backend of the device layer on a run, for buffers: a WebGPU buffer is a
 * VkBuffer and its memory, mapped for MAP_READ (read back) and MAP_WRITE
 * (uploaded), else the GPU's own.  writeBuffer and mappedAtCreation copy from
 * staging memory in the batch being recorded.  The contents are zero before the
 * first use: mapped memory is cleared by the CPU when it is made, and the
 * GPU's own is filled before the first write that does not cover all of it.
 *
 * Nothing but buffers is run on the GPU yet: the other kinds are refused.
 */

#include "webgpu/run-internal.h"

#include "webgpu/buffer.h"

#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* One buffer of the GPU's, on the run's list while its object lives. */
struct webgpu_run_buffer {
	struct webgpu_run_buffer *next, *previous;
	struct webgpu_object *object;
	VkBuffer buffer;
	struct webgpu_memory memory;
	uint64_t size;			/* of the VkBuffer: a multiple of 4, never 0 */
	uint8_t cleared;		/* the contents are zero, or all of them are written */
};

/* What a use of WebGPU asks of a VkBuffer. */
struct run_usage {
	uint32_t webgpu;
	VkBufferUsageFlags vulkan;
};

/* The uses of a buffer; the table is constant. */
static const struct run_usage run_usages[] = {
	{WEBGPU_BUFFER_MAP_WRITE, VK_BUFFER_USAGE_TRANSFER_SRC_BIT},
	{WEBGPU_BUFFER_COPY_SRC, VK_BUFFER_USAGE_TRANSFER_SRC_BIT},
	{WEBGPU_BUFFER_INDEX, VK_BUFFER_USAGE_INDEX_BUFFER_BIT},
	{WEBGPU_BUFFER_VERTEX, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT},
	{WEBGPU_BUFFER_UNIFORM, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT},
	{WEBGPU_BUFFER_STORAGE, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT},
	{WEBGPU_BUFFER_INDIRECT, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT}
};

static int run_make(void *native, struct webgpu_object *object, const char **why);
static void run_release(void *native, struct webgpu_object *object);
static int run_write(void *native, struct webgpu_buffer *buffer, uint64_t offset, const void *bytes, uint64_t size);
static int run_write_texture(void *native, const struct webgpu_texture_write *write, const void *bytes);
static int run_submit(void *native, struct webgpu_commands *const *commands, uint32_t count);
static uint64_t run_serial(void *native);
static int run_read(void *native, struct webgpu_buffer *buffer, uint64_t offset, uint64_t size, void *bytes);
static int run_store(void *native, struct webgpu_buffer *buffer, uint64_t offset, uint64_t size, const void *bytes);
static int run_buffer_create(struct webgpu_run *run, struct webgpu_run_buffer *kept, uint32_t usage);
static void run_buffer_free(struct webgpu_run *run, struct webgpu_run_buffer *kept);
static int run_copy_barrier(struct webgpu_run *run, struct webgpu_buffer *buffer, VkCommandBuffer command);
static struct webgpu_track *run_track(void *resource);
static int run_coherent(struct webgpu_run *run, const struct webgpu_memory *memory, int flush);

/* The backend of a run; the table is constant. */
const struct webgpu_backend webgpu_run_backend = {
	run_make,
	run_release,
	run_write,
	run_write_texture,
	run_submit,
	run_serial,
	run_read,
	run_store
};

/*
 * Frees what the objects still alive have on the GPU, and the scope and
 * barriers the copies used.  The device is closed after it.
 */
void
webgpu_run_buffers_close(
	struct webgpu_run *run)
{
	/* Each buffer whose object was never released. */
	while (run->buffers != NULL)
		run_buffer_free(run, run->buffers);

	/* The scope of the copies and its barriers. */
	webgpu_scope_free(run->scope);
	run->scope = NULL;
	wb_vector_release(&run->barriers);
}

/* The VkBuffer of a buffer object made on the run. */
VkBuffer
webgpu_run_buffer_of(
	const struct webgpu_object *object)
{
	const struct webgpu_run_buffer *kept;

	kept = object->native;
	assert(kept != NULL);

	/* The buffer the descriptors and copies name. */
	return kept->buffer;
}

/* Makes the VkBuffer and the memory of a buffer object. */
static int
run_make(
	void *native,
	struct webgpu_object *object,
	const char **why)
{
	struct webgpu_run *run;
	struct webgpu_buffer *buffer;
	struct webgpu_run_buffer *kept;
	int error;

	/* Only buffers run on the GPU yet. */
	if (object->kind != WEBGPU_KIND_BUFFER) {
		*why = "this kind of object does not run on the GPU";
		return ENOTSUP;
	}

	/* A lost run makes nothing. */
	run = native;
	if (run->device == VK_NULL_HANDLE || run->lost)
		return EIO;

	/* The record of the buffer, with a size the GPU takes. */
	buffer = (struct webgpu_buffer *)object;
	kept = calloc(1U, sizeof(*kept));
	if (kept == NULL)
		return ENOMEM;
	kept->object = object;
	kept->size = (buffer->size + 3U) & ~(uint64_t)3U;
	if (kept->size == 0)
		kept->size = 4U;

	/* The VkBuffer and its memory. */
	error = run_buffer_create(run, kept, buffer->usage);
	if (error != 0) {
		*why = "the GPU cannot make the buffer";
		vkDestroyBuffer(run->device, kept->buffer, NULL);
		webgpu_memory_give(run, &kept->memory);
		free(kept);
		return error;
	}

	/* Puts it on the run's list and keeps it in the object. */
	kept->next = run->buffers;
	if (run->buffers != NULL)
		run->buffers->previous = kept;
	run->buffers = kept;
	object->native = kept;

	/* Succeeded: the buffer is the run's. */
	return 0;
}

/* Frees what a buffer object has on the GPU, once the batches that use it are over. */
static void
run_release(
	void *native,
	struct webgpu_object *object)
{
	/* A bind group's sets go with it. */
	if (object->kind == WEBGPU_KIND_GROUP) {
		webgpu_run_group_release(native, object);
		return;
	}

	/* Else only buffers have anything here, and only once. */
	if (object->kind != WEBGPU_KIND_BUFFER || object->native == NULL)
		return;

	run_buffer_free(native, object->native);
}

/* Records the copy of the bytes from staging memory into a buffer. */
static int
run_write(
	void *native,
	struct webgpu_buffer *buffer,
	uint64_t offset,
	const void *bytes,
	uint64_t size)
{
	struct webgpu_run *run;
	struct webgpu_run_buffer *kept;
	struct webgpu_staging place;
	VkCommandBuffer command;
	VkBufferCopy region;
	int covers;
	int error;

	/* A lost run records nothing. */
	run = native;
	if (run->lost)
		return EIO;

	kept = buffer->object.native;
	assert(kept != NULL);

	/* The bytes go into staging memory, which may send the batch being recorded. */
	error = webgpu_run_staging(run, size, 4U, &place);
	if (error != 0)
		return error;
	memcpy(place.mapped, bytes, (size_t)size);

	/* The batch that holds the place. */
	error = webgpu_run_record(run, &command);
	if (error != 0)
		return error;

	/* A write of a part of a buffer never written is preceded by its zeros. */
	covers = 0;
	if (offset == 0 && size >= buffer->size)
		covers = 1;
	if (!kept->cleared && !covers) {
		error = run_copy_barrier(run, buffer, command);
		if (error != 0)
			return error;
		vkCmdFillBuffer(command, kept->buffer, 0U, VK_WHOLE_SIZE, 0U);
	}
	kept->cleared = 1U;

	/* The copy, after what used the buffer before. */
	error = run_copy_barrier(run, buffer, command);
	if (error != 0)
		return error;
	region.srcOffset = place.offset;
	region.dstOffset = offset;
	region.size = size;
	vkCmdCopyBuffer(command, place.buffer, kept->buffer, 1U, &region);

	/* Succeeded: the write is in the batch. */
	return 0;
}

/* Textures are not written yet. */
static int
run_write_texture(
	void *native,
	const struct webgpu_texture_write *write,
	const void *bytes)
{
	UNUSED_PARAMETER(native);
	UNUSED_PARAMETER(write);
	UNUSED_PARAMETER(bytes);

	/* Not run on the GPU yet. */
	return ENOTSUP;
}

/* Command buffers are not run yet. */
static int
run_submit(
	void *native,
	struct webgpu_commands *const *commands,
	uint32_t count)
{
	UNUSED_PARAMETER(native);
	UNUSED_PARAMETER(commands);
	UNUSED_PARAMETER(count);

	/* Not run on the GPU yet. */
	return ENOTSUP;
}

/* The number the work recorded so far finishes with; the batch being recorded is sent. */
static uint64_t
run_serial(
	void *native)
{
	struct webgpu_run *run;
	int error;

	/* What cannot be sent never finishes: its waits end with the loss. */
	run = native;
	if (run->open) {
		error = webgpu_run_send(run);
		if (error != 0)
			return run->recording;
	}
	if (run->lost)
		return run->recording;

	/* The last batch sent holds all the work recorded. */
	return run->submitted;
}

/* Copies a mapped buffer's bytes out; its work is over. */
static int
run_read(
	void *native,
	struct webgpu_buffer *buffer,
	uint64_t offset,
	uint64_t size,
	void *bytes)
{
	struct webgpu_run *run;
	struct webgpu_run_buffer *kept;
	int error;

	/* A lost run has no contents to give. */
	run = native;
	if (run->lost)
		return EIO;

	kept = buffer->object.native;
	assert(kept != NULL && kept->memory.mapped != NULL);

	/* The host sees what the GPU wrote. */
	error = run_coherent(run, &kept->memory, 0);
	if (error != 0)
		return error;
	memcpy(bytes, kept->memory.mapped + offset, (size_t)size);

	/* Succeeded: the bytes are the caller's. */
	return 0;
}

/* Puts the bytes of a mapping for writing into a mapped buffer; its work is over. */
static int
run_store(
	void *native,
	struct webgpu_buffer *buffer,
	uint64_t offset,
	uint64_t size,
	const void *bytes)
{
	struct webgpu_run *run;
	struct webgpu_run_buffer *kept;
	int error;

	/* A lost run keeps nothing. */
	run = native;
	if (run->lost)
		return EIO;

	kept = buffer->object.native;
	assert(kept != NULL && kept->memory.mapped != NULL);

	/* The bytes, and the device sees them. */
	memcpy(kept->memory.mapped + offset, bytes, (size_t)size);
	error = run_coherent(run, &kept->memory, 1);
	if (error != 0)
		return error;

	/* Succeeded: the buffer holds them. */
	return 0;
}

/* Makes a buffer's VkBuffer with its memory, zeroing mapped memory; the caller frees what a failure leaves. */
static int
run_buffer_create(
	struct webgpu_run *run,
	struct webgpu_run_buffer *kept,
	uint32_t usage)
{
	VkBufferCreateInfo create;
	VkMemoryRequirements requirements;
	enum webgpu_memory_kind kind;
	VkResult result;
	size_t index;
	int error;

	/* The uses, and a copy into it for its zeros. */
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	create.size = kept->size;
	create.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	create.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	for (index = 0; index < sizeof(run_usages) / sizeof(run_usages[0]); index++) {
		if ((usage & run_usages[index].webgpu) != 0U)
			create.usage |= run_usages[index].vulkan;
	}
	result = vkCreateBuffer(run->device, &create, NULL, &kept->buffer);
	if (result != VK_SUCCESS) {
		kept->buffer = VK_NULL_HANDLE;
		return webgpu_run_result(run, result);
	}

	/* The memory the page's mapping needs. */
	kind = WEBGPU_MEMORY_GPU;
	if ((usage & WEBGPU_BUFFER_MAP_READ) != 0U)
		kind = WEBGPU_MEMORY_READBACK;
	if ((usage & WEBGPU_BUFFER_MAP_WRITE) != 0U)
		kind = WEBGPU_MEMORY_UPLOAD;
	vkGetBufferMemoryRequirements(run->device, kept->buffer, &requirements);
	error = webgpu_memory_take(run, &requirements, kind, &kept->memory);
	if (error != 0)
		return error;
	result = vkBindBufferMemory(run->device, kept->buffer, kept->memory.memory, kept->memory.offset);
	if (result != VK_SUCCESS)
		return webgpu_run_result(run, result);

	/* Mapped memory is zeroed now; the GPU's own is filled before its first use. */
	if (kind == WEBGPU_MEMORY_GPU)
		return 0;
	memset(kept->memory.mapped, 0, (size_t)kept->size);
	error = run_coherent(run, &kept->memory, 1);
	if (error != 0)
		return error;
	kept->cleared = 1U;

	/* Succeeded: the buffer and its memory. */
	return 0;
}

/* Takes a buffer off the run's list, and retires its VkBuffer and memory. */
static void
run_buffer_free(
	struct webgpu_run *run,
	struct webgpu_run_buffer *kept)
{
	/* Off the list. */
	if (kept->previous != NULL) {
		kept->previous->next = kept->next;
	} else {
		run->buffers = kept->next;
	}
	if (kept->next != NULL)
		kept->next->previous = kept->previous;

	/* The GPU may still use them. */
	webgpu_run_retire(run, WEBGPU_RETIRED_BUFFER, (uint64_t)kept->buffer, &kept->memory);
	kept->object->native = NULL;
	free(kept);
}

/* Records the barrier a copy into a buffer needs, and notes the use. */
static int
run_copy_barrier(
	struct webgpu_run *run,
	struct webgpu_buffer *buffer,
	VkCommandBuffer command)
{
	struct webgpu_shape shape;
	struct webgpu_range range;
	struct webgpu_conflict conflict;
	int error;

	/* The scope and its barriers are made at their first use. */
	if (run->scope == NULL) {
		error = webgpu_scope_create(&run->scope);
		if (error != 0)
			return error;
		wb_vector_init(&run->barriers, sizeof(struct webgpu_barrier));
	}

	/* A buffer is one level, one layer and one aspect. */
	shape.levels = 1U;
	shape.layers = 1U;
	shape.aspects = 1U;
	shape.texture = 0;
	range.base_level = 0U;
	range.levels = 1U;
	range.base_layer = 0U;
	range.layers = 1U;
	range.aspects = 1U;

	/* The one use of this scope. */
	webgpu_scope_clear(run->scope);
	error = webgpu_scope_add(run->scope, buffer, &shape, &range, WEBGPU_USE_COPY_DST, &conflict);
	if (error != 0)
		return error;

	/* What waits for the last use. */
	wb_vector_clear(&run->barriers);
	error = webgpu_scope_enter(run->scope, run_track, &run->barriers);
	if (error != 0)
		return error;
	webgpu_run_barriers(command, &run->barriers);

	/* Succeeded: the copy may be recorded. */
	return 0;
}

/* The record of how a buffer was last used. */
static struct webgpu_track *
run_track(
	void *resource)
{
	struct webgpu_buffer *buffer;

	/* The scope's resources are buffers here. */
	buffer = resource;
	return &buffer->track;
}

/* Flushes, or invalidates, a mapped piece that is not coherent. */
static int
run_coherent(
	struct webgpu_run *run,
	const struct webgpu_memory *memory,
	int flush)
{
	VkMappedMemoryRange range;
	VkResult result;

	/* Coherent memory needs neither. */
	if ((memory->flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0U)
		return 0;

	/* The whole piece; its bounds are multiples of the unit. */
	memset(&range, 0, sizeof(range));
	range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
	range.memory = memory->memory;
	range.offset = memory->offset;
	range.size = memory->size;
	if (flush) {
		result = vkFlushMappedMemoryRanges(run->device, 1U, &range);
	} else {
		result = vkInvalidateMappedMemoryRanges(run->device, 1U, &range);
	}
	if (result != VK_SUCCESS)
		return webgpu_run_result(run, result);

	/* Succeeded: the two sides agree. */
	return 0;
}
