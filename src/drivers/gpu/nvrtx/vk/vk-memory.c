/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The executor's memory: VkDeviceMemory, the binding of buffers and images to
 * it, and what they require of it.
 *
 * An allocation is only a record until its storage arrives: libvulkan
 * creates a blob for every allocation of the one (host visible) memory
 * type right after the allocation, naming the allocation's identity, and
 * the node attaches the blob's VRAM to the record (nvrtx_vk_memory_attach).
 * An import takes as its storage a blob of the session's that already
 * exists (another open's image the compositor samples).  The storage goes
 * back to the node when nothing holds the allocation any more: not the
 * client, and no buffer or image bound to it.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/kmem.h>
#include <uapi/errno.h>
#include <uapi/gpu-op.h>

#include "drivers/gpu/nvrtx/nvrtx-gsp.h"
#include "drivers/gpu/nvrtx/vk/nvrtx-vk-objects.h"

#include "drivers/gpu/i915/vk/vk-codec.inc"

static int memory_allocate(struct nvrtx_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static int memory_commitment(struct nvrtx_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply);
static int memory_bind(struct nvrtx_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply, bool image);
static int memory_bind_to(struct nvrtx_vk_session *session, struct nvrtx_vk_object *memory, uint64_t resource, uint64_t offset, bool image);
static int memory_requirements(struct nvrtx_vk_session *session, struct i915_wire_reader *reader, struct i915_wire_writer *reply, bool image);
static int memory_destroy(struct nvrtx_vk_session *session, void *payload);
static int memory_cpu(struct nvrtx_vk_session *session, struct nvrtx_vk_object *object, uint64_t offset, uint8_t **cpu);

/*
 * Runs an allocation, binding or requirements command; *handled stays
 * clear for an opcode of another handler's.
 */
int
nvrtx_vk_memory_route(
	struct nvrtx_vk_session *session,
	uint32_t opcode,
	uint32_t requested,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply,
	int *handled)
{
	int error;

	UNUSED_PARAMETER(requested);

	/* Picks the command, or leaves it to another handler. */
	*handled = 1;
	switch (opcode) {
	case GPU_OP_ALLOCATE_MEMORY:
		error = memory_allocate(session, reader, reply);
		break;
	case GPU_OP_FREE_MEMORY:
		error = nvrtx_vk_destroy_plain(session, reader, I915_VK_OBJ_MEMORY);
		break;
	case GPU_OP_GET_DEVICE_MEMORY_COMMITMENT:
		error = memory_commitment(session, reader, reply);
		break;
	case GPU_OP_BIND_BUFFER_MEMORY:
		error = memory_bind(session, reader, reply, false);
		break;
	case GPU_OP_BIND_IMAGE_MEMORY:
		error = memory_bind(session, reader, reply, true);
		break;
	case GPU_OP_GET_BUFFER_MEMORY_REQUIREMENTS:
		error = memory_requirements(session, reader, reply, false);
		break;
	case GPU_OP_GET_IMAGE_MEMORY_REQUIREMENTS:
		error = memory_requirements(session, reader, reply, true);
		break;
	default:
		*handled = 0;
		return 0;
	}

	/* Reports a command that could not be decoded. */
	if (error != 0)
		return error;

	/* Succeeded: the command ran and wrote its reply. */
	return 0;
}

/*
 * Attaches a blob's storage to the allocation it was created for (its
 * blob_id names the allocation): the CPU's view, the GPU's address and
 * the node's backing, whose reference the allocation now holds.  The
 * caller holds the node's lock.
 *
 * Returns EINVAL for an allocation that does not exist, already has its
 * storage, or is not the blob's size; the node then keeps its reference.
 */
int
nvrtx_vk_memory_attach(
	struct nvrtx_vk_session *session,
	uint64_t identity,
	uint64_t bytes,
	uint8_t *cpu,
	uint64_t va,
	void *backing)
{
	struct nvrtx_vk_memory *memory;

	/* The allocation the blob names, without storage yet, of the blob's size. */
	memory = nvrtx_vk_payload(session, I915_VK_OBJ_MEMORY, identity);
	if (memory == NULL)
		return EINVAL;
	if (memory->attached)
		return EINVAL;
	if (memory->bytes != bytes)
		return EINVAL;

	/* The allocation's storage from now on; its destruction gives the backing back. */
	memory->cpu = cpu;
	memory->va = va;
	memory->backing = backing;
	memory->attached = true;

	/* Succeeded: buffers and images bound to the allocation reach its storage. */
	return 0;
}

/*
 * Tells whether an allocation not yet given its storage is of the cached
 * type, whose storage the node makes of RAM; false for any other.
 */
bool
nvrtx_vk_memory_system(
	struct nvrtx_vk_session *session,
	uint64_t identity)
{
	const struct nvrtx_vk_memory *memory;

	/* The allocation the blob names, without storage yet. */
	memory = nvrtx_vk_payload(session, I915_VK_OBJ_MEMORY, identity);
	if (memory == NULL || memory->attached)
		return false;

	/* Its type. */
	return memory->system;
}

/*
 * Reports the GPU and CPU addresses of a bound buffer's first byte; EIO
 * when it is not bound or its memory has no storage.
 */
int
nvrtx_vk_buffer_address(
	const struct nvrtx_vk_buffer *buffer,
	uint64_t *va,
	uint8_t **cpu)
{
	const struct nvrtx_vk_memory *memory;

	/* A buffer bound to memory with storage. */
	if (buffer->memory == NULL)
		return EIO;
	memory = buffer->memory->payload;
	if (!memory->attached)
		return EIO;

	/* The memory's addresses moved by the buffer's offset (no CPU view while the storage is out of the window). */
	*va = memory->va + buffer->offset;
	*cpu = NULL;
	if (memory->cpu != NULL)
		*cpu = memory->cpu + buffer->offset;

	/* Succeeded: the buffer's addresses. */
	return 0;
}

/*
 * Reports the GPU and CPU addresses of a bound image's first byte; EIO
 * when it is not bound or its memory has no storage.
 */
int
nvrtx_vk_image_address(
	const struct nvrtx_vk_image *image,
	uint64_t *va,
	uint8_t **cpu)
{
	const struct nvrtx_vk_memory *memory;

	/* An image bound to memory with storage. */
	if (image->memory == NULL)
		return EIO;
	memory = image->memory->payload;
	if (!memory->attached)
		return EIO;

	/* The memory's addresses moved by the image's offset (no CPU view while the storage is out of the window). */
	*va = memory->va + image->offset;
	*cpu = NULL;
	if (memory->cpu != NULL)
		*cpu = memory->cpu + image->offset;

	/* Succeeded: the image's addresses. */
	return 0;
}

/*
 * Gives the CPU's view of a bound buffer's first byte, putting its memory's
 * storage into the CPU's window when it has no place there yet.  EIO when
 * the buffer is not bound or its memory has no storage, ENOSPC when the
 * window is full.
 */
int
nvrtx_vk_buffer_cpu(
	struct nvrtx_vk_session *session,
	const struct nvrtx_vk_buffer *buffer,
	uint8_t **cpu)
{
	/* The buffer's memory and its offset there. */
	return memory_cpu(session, buffer->memory, buffer->offset, cpu);
}

/*
 * Gives the CPU's view of a bound image's first byte, as
 * nvrtx_vk_buffer_cpu() does for a buffer.
 */
int
nvrtx_vk_image_cpu(
	struct nvrtx_vk_session *session,
	const struct nvrtx_vk_image *image,
	uint8_t **cpu)
{
	/* The image's memory and its offset there. */
	return memory_cpu(session, image->memory, image->offset, cpu);
}

/*
 * vkAllocateMemory: [device][present][sType][chain] with, when chain is 1,
 * [extension sType][next][value], then [size][type][allocator][present]
 * [identity] -> [result][present][identity].
 *
 * The extension is an export declaration (only read) or an import of a
 * blob of the session's (GPU_OP_RECORD_IMPORT_RESOURCE with its resource
 * id), whose storage the allocation takes at once.
 */
static int
memory_allocate(
	struct nvrtx_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	struct nvrtx_vk_memory *memory;
	uint64_t chain;
	uint64_t bytes;
	uint64_t identity;
	uint32_t extension;
	uint32_t value;
	uint32_t imported;
	uint32_t type;
	int error;

	/* Skips the device, the create info's presence word and its sType; reads whether an extension follows. */
	(void)drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u32(reader);
	chain = drv_i915_wire_read_u64(reader);

	/* The one extension: an import names its resource, an export is only read. */
	imported = 0U;
	if (chain != 0U) {
		extension = drv_i915_wire_read_u32(reader);
		(void)drv_i915_wire_read_u64(reader);
		value = drv_i915_wire_read_u32(reader);
		if (extension == GPU_OP_RECORD_IMPORT_RESOURCE)
			imported = value;
	}

	/* The size, the memory type and the identity. */
	bytes = drv_i915_wire_read_u64(reader);
	type = drv_i915_wire_read_u32(reader);
	identity = nvrtx_vk_create_tail(reader);
	if (reader->error != 0)
		return EINVAL;

	/* A nonempty allocation of a memory type the executor reports; an import is of the VRAM's. */
	error = 0;
	if (bytes == 0U) {
		error = EINVAL;
	} else if (type != NVRTX_VK_MEMORY_TYPE && type != NVRTX_VK_MEMORY_SYSTEM) {
		error = EINVAL;
	} else if (type == NVRTX_VK_MEMORY_SYSTEM && imported != 0U) {
		error = EINVAL;
	}

	/* The record. */
	memory = NULL;
	if (error == 0) {
		memory = kern_calloc(1U, sizeof(*memory));
		if (memory != NULL) {
			memory->bytes = bytes;
			memory->system = (type == NVRTX_VK_MEMORY_SYSTEM);
		}
	}

	/* An import takes its resource's storage now (the node maps it and holds its backing for the record). */
	if (memory != NULL && imported != 0U) {
		error = nvrtx_vk_memory_import(session->owner, imported, bytes, &memory->cpu, &memory->va, &memory->backing);
		if (error == 0)
			memory->attached = true;
	}

	/* Publishes the record and answers; a refused record is destroyed there. */
	nvrtx_vk_create_reply(session, reply, I915_VK_OBJ_MEMORY, identity, memory, memory_destroy, error);

	/* Succeeded: the reply carries the allocation's result. */
	return 0;
}

/* vkGetDeviceMemoryCommitment: [device][memory][present] -> [present][bytes]; all of it once its storage is there. */
static int
memory_commitment(
	struct nvrtx_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	struct nvrtx_vk_memory *memory;
	uint64_t identity;
	uint64_t committed;

	/* The allocation between the device and the output's presence word. */
	(void)drv_i915_wire_read_u64(reader);
	identity = drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;

	/* The whole allocation is committed once it has storage, none of it before. */
	committed = 0U;
	memory = nvrtx_vk_payload(session, I915_VK_OBJ_MEMORY, identity);
	if (memory != NULL && memory->attached)
		committed = memory->bytes;

	/* The bytes behind their presence word. */
	drv_i915_wire_reply_u64(reply, 1U);
	drv_i915_wire_reply_u64(reply, committed);

	/* Succeeded: the reply carries the commitment. */
	return 0;
}

/*
 * vkBindBufferMemory and vkBindImageMemory: [device][resource][memory]
 * [offset] -> [result].  The resource is bound once, on the resource
 * boundary, inside the allocation.
 */
static int
memory_bind(
	struct nvrtx_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply,
	bool image)
{
	struct nvrtx_vk_object *memory;
	uint64_t resource;
	uint64_t memory_id;
	uint64_t offset;
	uint32_t result;
	int error;

	/* The resource, the allocation and the offset behind the device. */
	(void)drv_i915_wire_read_u64(reader);
	resource = drv_i915_wire_read_u64(reader);
	memory_id = drv_i915_wire_read_u64(reader);
	offset = drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Binds to an allocation that exists. */
	error = EINVAL;
	memory = nvrtx_vk_object_find(session, I915_VK_OBJ_MEMORY, memory_id);
	if (memory != NULL)
		error = memory_bind_to(session, memory, resource, offset, image);

	/* The bind's result. */
	result = nvrtx_vk_result(error);
	drv_i915_wire_reply_u32(reply, result);

	/* Succeeded: the reply carries the result. */
	return 0;
}

/*
 * Binds a buffer or an image to an allocation at an offset: the resource
 * takes a reference to the allocation's object.
 */
/* Ensures `memory` has its lazy per-page kind and refcount tables allocated. */
static int
memory_ensure_kind_table(
	struct nvrtx_vk_memory *memory)
{
	uint64_t count;

	if (memory->page_kind != NULL && memory->page_refs != NULL)
		return 0;

	count = memory->bytes / NVRTX_VK_KIND_ALIGN;
	if (count == 0U || (memory->bytes % NVRTX_VK_KIND_ALIGN) != 0U)
		return EINVAL;

	if (memory->page_kind == NULL) {
		memory->page_kind = kern_calloc((size_t)count, sizeof(*memory->page_kind));
		if (memory->page_kind == NULL)
			return ENOMEM;
	}
	if (memory->page_refs == NULL) {
		memory->page_refs = kern_calloc((size_t)count, sizeof(*memory->page_refs));
		if (memory->page_refs == NULL)
			return ENOMEM;
	}
	memory->page_count = count;
	return 0;
}

/* Validates a page-aligned kind range and converts byte offsets to page indices. */
static int
memory_kind_range(
	const struct nvrtx_vk_memory *memory,
	uint64_t offset,
	uint64_t bytes,
	uint64_t *first_out,
	uint64_t *end_out)
{
	if ((offset % NVRTX_VK_KIND_ALIGN) != 0U || (bytes % NVRTX_VK_KIND_ALIGN) != 0U)
		return EINVAL;
	if (offset > memory->bytes || bytes > memory->bytes - offset)
		return EINVAL;
	*first_out = offset / NVRTX_VK_KIND_ALIGN;
	*end_out = *first_out + bytes / NVRTX_VK_KIND_ALIGN;
	return 0;
}

/* Remaps any pages in `[first, end)` whose current PTE kind differs from `kind`. */
static int
memory_apply_kind(
	struct nvrtx_vk_session *session,
	struct nvrtx_vk_memory *memory,
	uint64_t first,
	uint64_t end,
	uint32_t kind,
	bool only_unreferenced)
{
	bool idled;
	uint64_t p;
	int error;

	idled = false;
	p = first;
	while (p < end) {
		uint64_t run_start;
		uint64_t run_end;
		uint64_t i;

		if (memory->page_kind[p] == (uint8_t)kind ||
		    (only_unreferenced && memory->page_refs[p] != 0U)) {
			p++;
			continue;
		}
		run_start = p;
		while (p < end &&
		       memory->page_kind[p] != (uint8_t)kind &&
		       (!only_unreferenced || memory->page_refs[p] == 0U)) {
			p++;
		}
		run_end = p;

		if (!idled) {
			error = nvrtx_vk_gpu_idle(session->owner);
			if (error != 0)
				return error;
			idled = true;
		}

		error = nvrtx_vk_memory_kind(
			session->owner,
			memory->backing,
			run_start * NVRTX_VK_KIND_ALIGN,
			memory->va + run_start * NVRTX_VK_KIND_ALIGN,
			(run_end - run_start) * NVRTX_VK_KIND_ALIGN,
			kind);
		if (error != 0)
			return error;

		for (i = run_start; i < run_end; i++)
			memory->page_kind[i] = (uint8_t)kind;
	}
	return 0;
}

/* Acquires a depth-kind reference on `[offset, offset + bytes)` and sets PTE kinds as needed. */
int
nvrtx_vk_memory_acquire_kind(
	struct nvrtx_vk_session *session,
	struct nvrtx_vk_memory *memory,
	uint64_t offset,
	uint64_t bytes,
	uint32_t kind)
{
	uint64_t first;
	uint64_t end;
	uint64_t p;
	int error;

	if (kind == 0U || bytes == 0U)
		return 0;
	if (!memory->attached || memory->system)
		return EINVAL;

	error = memory_kind_range(memory, offset, bytes, &first, &end);
	if (error != 0)
		return error;

	error = memory_ensure_kind_table(memory);
	if (error != 0)
		return error;

	for (p = first; p < end; p++) {
		if (memory->page_refs[p] == UINT16_MAX)
			return EOVERFLOW;
	}

	error = memory_apply_kind(session, memory, first, end, kind, false);
	if (error != 0)
		return error;

	for (p = first; p < end; p++)
		memory->page_refs[p]++;
	return 0;
}

/* Ensures `[offset, offset + bytes)` has PTE `kind` without incrementing refcounts. */
int
nvrtx_vk_memory_ensure_kind(
	struct nvrtx_vk_session *session,
	struct nvrtx_vk_memory *memory,
	uint64_t offset,
	uint64_t bytes,
	uint32_t kind)
{
	uint64_t first;
	uint64_t end;
	int error;

	if (kind == 0U || bytes == 0U)
		return 0;
	if (!memory->attached || memory->system)
		return EINVAL;

	error = memory_kind_range(memory, offset, bytes, &first, &end);
	if (error != 0)
		return error;

	error = memory_ensure_kind_table(memory);
	if (error != 0)
		return error;

	return memory_apply_kind(session, memory, first, end, kind, false);
}

/* Releases a depth-kind reference on `[offset, offset + bytes)`, resetting unreferenced pages to pitch. */
int
nvrtx_vk_memory_release_kind(
	struct nvrtx_vk_session *session,
	struct nvrtx_vk_memory *memory,
	uint64_t offset,
	uint64_t bytes,
	uint32_t kind)
{
	uint64_t first;
	uint64_t end;
	uint64_t p;
	int error;

	if (kind == 0U || bytes == 0U)
		return 0;
	if (memory->page_kind == NULL || memory->page_refs == NULL)
		return 0;

	error = memory_kind_range(memory, offset, bytes, &first, &end);
	if (error != 0)
		return error;

	for (p = first; p < end; p++) {
		if (memory->page_refs[p] > 0U)
			memory->page_refs[p]--;
	}

	if (!memory->attached || memory->system)
		return 0;

	return memory_apply_kind(session, memory, first, end, NVRTX_MMU_KIND_PITCH, true);
}

static int
memory_bind_to(
	struct nvrtx_vk_session *session,
	struct nvrtx_vk_object *memory,
	uint64_t resource,
	uint64_t offset,
	bool image)
{
	struct nvrtx_vk_memory *storage;
	struct nvrtx_vk_buffer *buffer;
	struct nvrtx_vk_image *picture;
	struct nvrtx_vk_object **holder;
	uint64_t *place;
	uint64_t bytes;
	uint64_t align;
	bool shared;
	int error;

	/* The resource's size, its boundary (a GOB for a block-linear image) and where it keeps its binding. */
	align = NVRTX_VK_RESOURCE_ALIGN;
	if (image) {
		picture = nvrtx_vk_payload(session, I915_VK_OBJ_IMAGE, resource);
		if (picture == NULL)
			return EINVAL;
		bytes = picture->bytes;
		holder = &picture->memory;
		place = &picture->offset;
		if (picture->depth || picture->tiled)
			align = NVRTX_VK_GOB_BYTES;

		/* A depth image of a depth kind on pages of its own. */
		if (picture->kind != 0U)
			align = NVRTX_VK_KIND_ALIGN;

		/* A video image is placed on the decoder's boundary. */
		if (picture->video)
			align = NVRTX_VK_VIDEO_ALIGN;
	} else {
		buffer = nvrtx_vk_payload(session, I915_VK_OBJ_BUFFER, resource);
		if (buffer == NULL)
			return EINVAL;
		bytes = buffer->size;
		holder = &buffer->memory;
		place = &buffer->offset;
	}

	/* A resource is bound once. */
	if (*holder != NULL)
		return EINVAL;

	/* On the boundary, wholly inside the allocation; an image only in the VRAM. */
	storage = memory->payload;
	if (image && storage->system)
		return EINVAL;
	if ((offset % align) != 0U)
		return EINVAL;
	if (offset > storage->bytes)
		return EINVAL;
	if (bytes > storage->bytes - offset)
		return EINVAL;

	/*
	 * A colour image of one 2D level and layer is what a shared image is:
	 * its shape goes with the storage, and an exported one's shape is
	 * checked.
	 */
	shared = false;
	if (image && storage->attached && picture->levels == 1U && !picture->depth && !picture->video)
		shared = true;
	if (shared && (picture->layers != 1U || picture->type != VK_IMAGE_TYPE_2D))
		shared = false;
	if (shared) {
		error = nvrtx_vk_memory_bind_image(storage->backing, picture->tiled, picture->pitch, picture->width, picture->height, offset);
		if (error != 0)
			return error;
	}

	/*
	 * A depth image's pages of its format's kind from the start: its
	 * texels are read as a texture (or copied in) before it is ever a
	 * depth target, and the texture unit faults on a depth format in
	 * pages of the pitch kind.
	 *
	 * Procedure referenced: Mesa 26.2.6 src/nouveau/nil/image.rs (the
	 * image's pte_kind, chosen at its creation) and
	 * src/nouveau/vulkan/nvk_image.c (nvk_image_plane_bind: the kind given
	 * at the bind).
	 */
	if (image && picture->kind != 0U) {
		error = nvrtx_vk_memory_acquire_kind(session, storage, offset, bytes, picture->kind);
		if (error != 0)
			return error;
	}

	/* The resource holds the allocation while it lives. */
	error = nvrtx_vk_object_retain(memory);
	if (error != 0) {
		if (image && picture->kind != 0U)
			(void)nvrtx_vk_memory_release_kind(session, storage, offset, bytes, picture->kind);
		return error;
	}

	*holder = memory;
	*place = offset;

	/* Succeeded: the resource reaches the allocation's storage from the offset. */
	return 0;
}

/*
 * vkGetBufferMemoryRequirements and vkGetImageMemoryRequirements:
 * [device][resource][present] -> [present][VkMemoryRequirements].  An
 * unknown resource needs no memory of any type.
 */
static int
memory_requirements(
	struct nvrtx_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply,
	bool image)
{
	VkMemoryRequirements requirements;
	const struct nvrtx_vk_buffer *buffer;
	const struct nvrtx_vk_image *picture;
	uint64_t resource;
	uint64_t align;
	uint64_t bytes;

	/* The resource between the device and the output's presence word. */
	(void)drv_i915_wire_read_u64(reader);
	resource = drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;

	/* How many bytes the resource occupies, and its boundary (a GOB for a block-linear image). */
	bytes = 0U;
	align = NVRTX_VK_RESOURCE_ALIGN;
	if (image) {
		picture = nvrtx_vk_payload(session, I915_VK_OBJ_IMAGE, resource);
		if (picture != NULL)
			bytes = picture->bytes;
		if (picture != NULL && (picture->depth || picture->tiled))
			align = NVRTX_VK_GOB_BYTES;

		/* A depth image of a depth kind on pages of its own. */
		if (picture != NULL && picture->kind != 0U)
			align = NVRTX_VK_KIND_ALIGN;

		/* A video image is placed on the decoder's boundary. */
		if (picture != NULL && picture->video)
			align = NVRTX_VK_VIDEO_ALIGN;
	} else {
		buffer = nvrtx_vk_payload(session, I915_VK_OBJ_BUFFER, resource);
		if (buffer != NULL)
			bytes = buffer->size;
	}

	/* Whole runs of the boundary, on that boundary; an image in the VRAM, a buffer also in RAM. */
	kern_memset(&requirements, 0, sizeof(requirements));
	requirements.size = (bytes + align - 1U) & ~(align - 1U);
	requirements.alignment = align;
	requirements.memoryTypeBits = 0U;
	if (bytes != 0U)
		requirements.memoryTypeBits = 1U << NVRTX_VK_MEMORY_TYPE;
	if (bytes != 0U && !image)
		requirements.memoryTypeBits |= 1U << NVRTX_VK_MEMORY_SYSTEM;

	/* The requirements behind their presence word. */
	drv_i915_wire_reply_u64(reply, 1U);
	i915_vkc_enc_VkMemoryRequirements(reply, &requirements);

	/* Succeeded: the reply carries the requirements. */
	return 0;
}

/* Destroys an allocation nothing holds any more: its storage goes back to the node. */
static int
memory_destroy(
	struct nvrtx_vk_session *session,
	void *payload)
{
	struct nvrtx_vk_memory *memory;

	memory = payload;

	/* The node unmaps the run and lets its backing go. */
	if (memory->attached)
		nvrtx_vk_memory_detach(session->owner, memory->backing, memory->va, memory->bytes);

	/* The record and its per-page kind state. */
	kern_free(memory->page_kind);
	kern_free(memory->page_refs);
	kern_free(memory);

	/* Succeeded: the allocation is gone. */
	return 0;
}

/*
 * Gives the CPU's view of the byte at offset in a memory object's storage,
 * mapping the storage into the window the first time (vk-node.c).
 */
static int
memory_cpu(
	struct nvrtx_vk_session *session,
	struct nvrtx_vk_object *object,
	uint64_t offset,
	uint8_t **cpu)
{
	struct nvrtx_vk_memory *memory;
	int error;

	/* A memory with storage. */
	if (object == NULL)
		return EIO;
	memory = object->payload;
	if (!memory->attached)
		return EIO;

	/* The storage's place in the window, kept for the next time. */
	if (memory->cpu == NULL) {
		error = nvrtx_vk_memory_cpu(session->owner, memory->backing, &memory->cpu);
		if (error != 0)
			return error;
	}

	/* Succeeded: the byte's place. */
	*cpu = memory->cpu + offset;
	return 0;
}
