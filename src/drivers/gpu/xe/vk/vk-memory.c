/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The executor's device memory and buffers (see vk-memory.h).
 *
 * Every command is decoded exactly as libvulkan encodes it: the records
 * through the generated codec, the framing around them as read from the
 * library's own senders (memory.c and resources.c of libvulkan).
 *
 * The device has two memory types, both host visible and coherent.  Type
 * 0 is cached on the CPU: the GPU snoops the CPU's caches (the cached
 * coherent page attribute).  Type 1 is uncached on the CPU and not
 * snooped by the GPU, for memory the CPU only writes in bulk; the
 * executor's own CPU accesses to it go around the caches
 * (drv_xe_gfx_memory_flush).
 */

#include "vk-memory.h"
#include "../../i915/vk/vk-codec.h"
#include "vk-gfx.h"
#include "vk-internal.h"
#include "vk-object.h"
#include "vk.h"
#include "vk-format.h"
#include "vk-reply.h"
#include "../session.h"
#include <kern/kcrt.h>

#include <kern/klog.h>
#include <kern/kmem.h>
#include <kern/lock.h>

#include <libc/vulkan/vulkan_core.h>

#include <uapi/errno.h>
#include <stddef.h>
#include <stdint.h>

#include "../../i915/vk/vk-codec.inc"

/*
 * The page an allocation is made of, and the alignment of a Tile64 tile,
 * where a multisampled image starts.
 */
#define XE_VK_MEMORY_PAGE_BYTES		4096U
#define XE_VK_MEMORY_TILE64_BYTES	65536U

static int xe_gfx_bind_image(struct xe_vk_session *session, struct xe_gfx_memory *memory, uint64_t resource, uint64_t offset);
static int xe_gfx_bind_buffer(struct xe_vk_session *session, struct xe_gfx_memory *memory, uint64_t resource, uint64_t offset);
static struct xe_user_object *memory_import_object(struct xe_vk_session *session, uint32_t resource);
static int xe_gfx_memory_attach(struct xe_gfx_memory *memory, struct xe_user_object *object);
static void xe_gfx_memory_publish(struct xe_vk_device *vk, struct xe_gfx_memory *memory);
static void memory_unbind_buffer(void *object, void *argument);
static void memory_unbind_image(void *object, void *argument);

/*
 * An allocation being freed and how many buffers and images still bound
 * to it were let go of, for the visits of the session's objects
 * that vkFreeMemory makes.  It lives on the stack of the free.
 */
struct memory_unbind {
	struct xe_gfx_memory *memory;
	unsigned buffers;
	unsigned images;
};

/*
 * The executor device keeps every live VkDeviceMemory of its sessions on a
 * list (vk->memories), newest first, under its lock (vk->memories_lock).  A
 * blob finds the allocation it is the storage of there, by the open of the
 * node and the allocation's identity (every process numbers its allocations
 * from the same start).  An allocation joins the list once it is published
 * and leaves it on vkFreeMemory.
 */

/*
 * Returns the CPU view of `bytes` bytes of a memory range.
 *
 * NULL when the memory has no storage yet or the range does not fit the
 * storage.
 */
uint8_t *
drv_xe_gfx_memory_cpu(
	struct xe_gfx_memory *memory,
	uint64_t offset,
	uint64_t bytes)
{
	uint8_t *address;

	/* An absent allocation has no view. */
	if (memory == NULL)
		return NULL;

	/* An allocation whose blob has not arrived has no storage yet. */
	if (memory->object == NULL)
		return NULL;

	/* Refuses a range that starts beyond the storage. */
	if (offset > memory->object->bytes)
		return NULL;

	/* Refuses a range that runs past the end of the storage. */
	if (bytes > memory->object->bytes - offset)
		return NULL;

	/* The storage's view in the kernel direct map. */
	address = memory->object->address;

	/* Succeeded: reports the view of the range. */
	return address + offset;
}

/*
 * Returns the GPU address of a memory range in the session's address space.
 *
 * 0 when the memory has no storage or the storage is not bound.
 */
uint64_t
drv_xe_gfx_memory_va(
	struct xe_gfx_memory *memory,
	uint64_t offset)
{
	/* An absent allocation has no address. */
	if (memory == NULL)
		return 0U;

	/* An allocation whose blob has not arrived has no storage yet. */
	if (memory->object == NULL)
		return 0U;

	/* Storage that is not mapped into the session's address space has no address. */
	if (memory->object->mapped == 0U)
		return 0U;

	/* Succeeded: reports the address of the range. */
	return memory->object->gpu_address + offset;
}

/*
 * Makes the executor's CPU accesses to a range of an allocation's view
 * meet the GPU's: for the uncached memory type, whose storage the GPU
 * reads and writes without looking in the CPU's caches, the cached lines
 * of the range are written back and dropped (before the GPU reads what
 * the CPU wrote, and before the CPU reads what the GPU wrote).  Nothing
 * is needed for the cached type.
 */
void
drv_xe_gfx_memory_flush(
	const struct xe_gfx_memory *memory,
	const void *address,
	uint64_t bytes)
{
	/* Only the uncached type's storage is out of step with the CPU's caches. */
	if (memory == NULL || memory->write_combine == 0U)
		return;

	drv_xe_cpu_flush(address, (size_t)bytes);
}

/*
 * Reports whether the allocation a blob is about to be made for is of
 * the uncached memory type, so the blob is mapped as the type says.
 */
void
drv_xe_vk_blob_write_combine(
	struct xe_vk_device *vk,
	struct xe_session *gpu,
	uint64_t blob_id,
	unsigned *write_combine)
{
	struct xe_gfx_memory *memory;

	/* A blob_id no allocation has is of the cached type. */
	*write_combine = 0U;

	mutex_lock(&vk->memories_lock);

	/* Looks for the allocation of this open that the blob names. */
	for (memory = vk->memories; memory != NULL; memory = memory->next) {
		/* Stops at an allocation of this open with the blob's identity. */
		if (memory->gpu == gpu && memory->identity == blob_id) {
			*write_combine = memory->write_combine;
			break;
		}
	}

	mutex_unlock(&vk->memories_lock);
}

/*
 * Attaches a blob as the storage of the allocation it names.
 *
 * The blob libvulkan creates for an allocation names it by `blob_id`: that
 * blob is the allocation's storage, which the application maps and the GPU
 * addresses.  Returns EINVAL when the allocation already has storage or the
 * blob is smaller than the allocation, and ENOENT when no allocation has that
 * identity in the open that made the blob.
 */
int
drv_xe_vk_blob_attach(
	struct xe_vk_device *vk,
	struct xe_session *gpu,
	uint64_t blob_id,
	struct xe_user_object *object)
{
	struct xe_gfx_memory *memory;
	int error;

	/* Looks for the allocation of this open that the blob names, and makes the blob its storage. */
	mutex_lock(&vk->memories_lock);

	for (memory = vk->memories; memory != NULL; memory = memory->next) {
		/* Stops at an allocation of this open with the blob's identity. */
		if (memory->gpu == gpu && memory->identity == blob_id)
			break;
	}

	/* Makes the blob the storage of the one found. */
	error = xe_gfx_memory_attach(memory, object);

	mutex_unlock(&vk->memories_lock);

	/* Reports whether the blob is the allocation's storage now. */
	return error;
}

/*
 * Makes a blob the storage of an allocation found on the list; the caller
 * holds the list's lock.  Returns ENOENT for no allocation, EINVAL for one
 * that has storage or is larger than the blob.
 */
static int
xe_gfx_memory_attach(
	struct xe_gfx_memory *memory,
	struct xe_user_object *object)
{
	/* No allocation has that identity. */
	if (memory == NULL)
		return ENOENT;

	/* Refuses a second storage for the same allocation. */
	if (memory->object != NULL)
		return EINVAL;

	/* Refuses a blob that cannot hold the whole allocation. */
	if (object->bytes < memory->size)
		return EINVAL;

	/* Refuses a blob not mapped as the allocation's memory type says. */
	if (object->write_combine != memory->write_combine)
		return EINVAL;

	/* Succeeded: the blob is the allocation's storage from here on. */
	memory->object = object;
	return 0;
}

/*
 * Detaches a blob that is going away from the allocations it was the
 * storage of.
 *
 * Whatever still names the blob has no storage from here on.
 */
void
drv_xe_vk_blob_detach(
	struct xe_vk_device *vk,
	struct xe_user_object *object)
{
	struct xe_gfx_memory *memory;

	/* Forgets the blob in every allocation of this device it backs. */
	mutex_lock(&vk->memories_lock);

	for (memory = vk->memories; memory != NULL; memory = memory->next) {
		/* An allocation whose storage is the blob loses it. */
		if (memory->object == object)
			memory->object = NULL;
	}

	mutex_unlock(&vk->memories_lock);
}

/*
 * Frees an allocation whose identity is already withdrawn.
 *
 * It leaves the list the blob attach searches first, so no blob becomes its
 * storage afterwards.  Nothing may name it any more: vkFreeMemory lets the
 * session's buffers and images go of it first, and a closing
 * session frees its buffers and images without reading their allocation.
 */
void
drv_xe_gfx_memory_release(
	struct xe_gfx_memory *memory)
{
	struct xe_gfx_memory **link;
	struct xe_vk_device *vk;

	/* Takes the allocation off its device's list where it is found. */
	vk = memory->vk;
	mutex_lock(&vk->memories_lock);

	for (link = &vk->memories;
	     *link != NULL;
	     link = &(*link)->next) {
		if (*link == memory) {
			*link = memory->next;
			break;
		}
	}

	mutex_unlock(&vk->memories_lock);

	/* Frees the record; the storage is the blob's, which its open releases. */
	kern_free(memory);
}

/*
 * The sType libvulkan chains for an import: VkImportMemoryResourceInfoMESA,
 * whose u32 is the id of a resource the session imported (GPU_RESOURCE_IMPORT).
 * The name and value (GPU_OP_RECORD_IMPORT_RESOURCE) are cited from the Venus
 * protocol: venus-protocol xmls/VK_MESA_venus_protocol.xml, commit
 * ca19b6358d7cc491bc3e4de76f04c6700876a8fa.
 */
#define XE_VK_IMPORT_MEMORY_RESOURCE	1000384002U

/*
 * Finds the object of a session with a resource id: the alias an import made
 * of another open's object (resource.c), bound into this session's address
 * space.  NULL when the session has no such resource.
 */
static struct xe_user_object *
memory_import_object(
	struct xe_vk_session *session,
	uint32_t resource)
{
	struct xe_user_object *object;
	struct xe_session *gpu;

	/* The session's objects change under its lock. */
	gpu = session->gpu;
	mutex_lock(&gpu->lock);

	/* The object with that slot. */
	for (object = gpu->objects; object != NULL; object = object->next) {
		if (object->slot == resource)
			break;
	}

	/* The list may change again. */
	mutex_unlock(&gpu->lock);

	/* The object, or NULL. */
	return object;
}

/*
 * Allocates a VkDeviceMemory: vkAllocateMemory.
 *
 * The command is [device][present][sType][chain present]{[sType]
 * [pNext = 0][u32]}[allocationSize][memoryTypeIndex][pAllocator][present]
 * [identity] and the reply [result][present][identity].  Only the two
 * memory types and a nonzero size are accepted.  An ordinary allocation has no storage
 * until its blob arrives.  An import (VkImportMemoryResourceInfoMESA) takes
 * as its storage the session's resource it names: an alias of another open's
 * object, such as a Wayland client's image the compositor samples.
 * An export declaration, as an import, marks the allocation as shared (its
 * commands take the device's external MOCS); sharing itself is by the
 * node's resources.
 */
int
drv_xe_gfx_allocate_memory(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	struct xe_gfx_memory *memory;
	struct xe_gfx_memory *published;
	struct xe_user_object *imported;
	uint64_t chain;
	uint64_t size;
	uint64_t identity;
	uint32_t kind;
	uint32_t value;
	uint32_t resource;
	uint32_t type;
	unsigned external;
	int error;

	/* Skips the device, the create info's presence marker and its sType. */
	(void)drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u32(reader);

	/* Reads the presence marker of the one extension record libvulkan may chain. */
	chain = drv_i915_wire_read_u64(reader);

	/* An import names its resource; an import and an export declaration both mark the allocation shared. */
	resource = 0U;
	external = 0U;
	if (chain != 0U) {
		kind = drv_i915_wire_read_u32(reader);
		(void)drv_i915_wire_read_u64(reader);
		value = drv_i915_wire_read_u32(reader);
		if (kind == XE_VK_IMPORT_MEMORY_RESOURCE)
			resource = value;
		if (kind == XE_VK_IMPORT_MEMORY_RESOURCE || kind == VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO)
			external = 1U;
	}

	/* Reads the size, the memory type and the identity. */
	size = drv_i915_wire_read_u64(reader);
	type = drv_i915_wire_read_u32(reader);
	identity = drv_xe_gfx_create_tail(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Refuses an empty allocation and any memory type the executor does not report. */
	error = 0;
	if (size == 0U || type >= XE_GFX_MEMORY_TYPES)
		error = EINVAL;

	/* An import takes the other open's storage as it is mapped: the cached type only. */
	if (error == 0 && resource != 0U && type != XE_GFX_MEMORY_CACHED)
		error = EINVAL;

	/* An import's storage is its resource, which must hold the whole allocation. */
	imported = NULL;
	if (error == 0 && resource != 0U) {
		imported = memory_import_object(session, resource);
		if (imported == NULL) {
			kern_logf("xe: vk: import of resource %u refused: no such resource\n", resource);
			error = EINVAL;
		} else if (imported->bytes < size) {
			kern_logf("xe: vk: import of resource %u refused: smaller than the allocation\n", resource);
			error = EINVAL;
		}
	}

	/* Allocates the allocation's record for an accepted request. */
	memory = NULL;
	if (error == 0)
		memory = kern_calloc(1U, sizeof(*memory));

	/* Initializes the record; an ordinary allocation's storage arrives later as a blob. */
	if (memory != NULL) {
		memory->vk = session->vk;
		memory->gpu = session->gpu;
		memory->identity = identity;
		memory->size = size;
		memory->write_combine = type == XE_GFX_MEMORY_WRITE_COMBINE ? 1U : 0U;
		memory->external = external;
		memory->external_mocs = session->vk->mocs_external;
		memory->object = imported;

		/* An import's storage is seen as its owner made it, which the executor's CPU accesses follow. */
		if (imported != NULL)
			memory->write_combine = imported->write_combine;
	}

	/* Publishes the allocation and answers; a record that is not published is freed. */
	drv_xe_gfx_create_reply(session, reply, XE_VK_OBJ_MEMORY, identity, memory, error);

	/*
	 * A published allocation joins the list the blob attach searches.  The
	 * table is asked rather than the error, because the reply helper owns
	 * the decision and frees what it does not publish.
	 */
	if (memory != NULL) {
		published = drv_xe_vk_object_lookup(session, XE_VK_OBJ_MEMORY, identity);
		if (published == memory)
			xe_gfx_memory_publish(session->vk, memory);
	}

	/* Succeeded: the reply carries the result of the allocation. */
	return 0;
}

/*
 * Frees a VkDeviceMemory: vkFreeMemory.
 *
 * The command is [device][identity][pAllocator] and has no reply body.  An
 * unknown identity is not an error.
 */
int
drv_xe_gfx_free_memory(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader)
{
	struct xe_gfx_memory *memory;
	struct memory_unbind unbind;
	uint64_t identity;

	/* Reads the identity between the device and the allocator. */
	(void)drv_i915_wire_read_u64(reader);
	identity = drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Resolves the allocation; freeing an unknown one does nothing. */
	memory = drv_xe_vk_object_lookup(session, XE_VK_OBJ_MEMORY, identity);
	if (memory == NULL)
		return 0;

	/* Unpublishes the allocation, so that no command resolves it again. */
	drv_xe_vk_object_remove(session, XE_VK_OBJ_MEMORY, identity);

	/*
	 * The buffers and images still bound to it let go of it: an
	 * application that frees an allocation before what is bound to it
	 * (against the Vulkan rules) leaves them without storage, whose
	 * address is 0, instead of naming freed kernel memory.
	 */
	unbind.memory = memory;
	unbind.buffers = 0U;
	unbind.images = 0U;
	drv_xe_vk_object_each(session, XE_VK_OBJ_BUFFER, memory_unbind_buffer, &unbind);
	drv_xe_vk_object_each(session, XE_VK_OBJ_IMAGE, memory_unbind_image, &unbind);
	if (unbind.buffers != 0U || unbind.images != 0U)
		kern_logf("xe: vk: vkFreeMemory of an allocation still bound to %u buffers and %u images; they have no storage now\n", unbind.buffers, unbind.images);

	/* Frees it. */
	drv_xe_gfx_memory_release(memory);

	/* Succeeded: the allocation is gone. */
	return 0;
}

/*
 * Binds a buffer or an image to a range of an allocation:
 * vkBindBufferMemory and vkBindImageMemory.
 *
 * The command is [device][resource][memory][offset] and the reply [result].
 * `image` selects the image form.  The resource must fit the allocation from
 * the offset on.
 */
int
drv_xe_gfx_bind(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply,
	int image)
{
	struct xe_gfx_memory *memory;
	uint64_t resource;
	uint64_t memory_id;
	uint64_t offset;
	uint32_t result;
	int error;

	/* Reads the resource, the allocation and the offset behind the device. */
	(void)drv_i915_wire_read_u64(reader);
	resource = drv_i915_wire_read_u64(reader);
	memory_id = drv_i915_wire_read_u64(reader);
	offset = drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Resolves the allocation; an unknown one fails the bind. */
	error = EINVAL;
	memory = drv_xe_vk_object_lookup(session, XE_VK_OBJ_MEMORY, memory_id);

	/* Binds the image or the buffer the command names. */
	if (memory != NULL) {
		if (image != 0) {
			error = xe_gfx_bind_image(session, memory, resource, offset);
		} else {
			error = xe_gfx_bind_buffer(session, memory, resource, offset);
		}
	}

	/* Writes the result of the bind. */
	result = drv_xe_gfx_result(error);
	drv_i915_wire_reply_u32(reply, result);

	/* Succeeded: the reply carries the result of the bind. */
	return 0;
}

/*
 * Reports the memory requirements of a buffer or an image:
 * vkGetBufferMemoryRequirements and vkGetImageMemoryRequirements.
 *
 * The command is [device][resource][present] and the reply
 * [present][VkMemoryRequirements].  `image` selects the image form.  An
 * unknown resource needs no memory of any type.
 */
int
drv_xe_gfx_requirements(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply,
	int image)
{
	VkMemoryRequirements requirements;
	struct xe_gfx_image *image_target;
	struct xe_gfx_buffer *buffer_target;
	uint64_t resource;
	uint64_t bytes;
	uint64_t alignment;

	/* Reads the resource between the device and the output's presence marker. */
	(void)drv_i915_wire_read_u64(reader);
	resource = drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Finds how many bytes the image or the buffer occupies, and the alignment it starts at. */
	bytes = 0U;
	alignment = XE_VK_MEMORY_PAGE_BYTES;
	if (image != 0) {
		image_target = drv_xe_vk_object_lookup(session, XE_VK_OBJ_IMAGE, resource);
		if (image_target != NULL)
			bytes = image_target->bytes;
		if (image_target != NULL && image_target->samples > 1U)
			alignment = XE_VK_MEMORY_TILE64_BYTES;
	} else {
		buffer_target = drv_xe_vk_object_lookup(session, XE_VK_OBJ_BUFFER, resource);
		if (buffer_target != NULL)
			bytes = buffer_target->size;
	}

	/*
	 * Asks for whole pages: the storage of an allocation is a blob, and a
	 * blob is pages, which start on a 64 KiB boundary of the GPU's
	 * addresses; a multisampled image (Tile64) starts on one too.
	 */
	kern_memset(&requirements, 0, sizeof(requirements));
	requirements.size = (bytes + XE_VK_MEMORY_PAGE_BYTES - 1U) & ~(uint64_t)(XE_VK_MEMORY_PAGE_BYTES - 1U);
	requirements.alignment = alignment;

	/* Either memory type serves every resource that needs memory at all. */
	requirements.memoryTypeBits = 0U;
	if (bytes != 0U)
		requirements.memoryTypeBits = (1U << XE_GFX_MEMORY_TYPES) - 1U;

	/* Writes the requirements behind their presence marker. */
	drv_i915_wire_reply_u64(reply, 1U);
	i915_vkc_enc_VkMemoryRequirements(reply, &requirements);

	/* Succeeded: the reply carries the requirements. */
	return 0;
}

/*
 * Creates a VkBuffer: vkCreateBuffer, a generic create.
 *
 * The buffer keeps its size and usage; it has no storage until it is bound.
 */
int
drv_xe_gfx_create_buffer(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	VkBufferCreateInfo info;
	struct xe_gfx_buffer *buffer;
	uint64_t identity;

	/* Decodes the create info behind the device and its presence marker. */
	kern_memset(&info, 0, sizeof(info));
	(void)drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u64(reader);
	i915_vkc_dec_VkBufferCreateInfo(reader, &session->arena, &info);
	identity = drv_xe_gfx_create_tail(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Allocates the buffer and keeps what the draws and copies read of it. */
	buffer = kern_calloc(1U, sizeof(*buffer));
	if (buffer != NULL) {
		buffer->size = info.size;
		buffer->usage = info.usage;
	}

	/* Publishes the buffer and answers; a failed allocation is reported there. */
	drv_xe_gfx_create_reply(session, reply, XE_VK_OBJ_BUFFER, identity, buffer, 0);

	/* Succeeded: the reply carries the result of the create. */
	return 0;
}

/*
 * Creates a VkBufferView: vkCreateBufferView, a generic create.
 *
 * The view keeps the buffer, the format and the range; a view of an
 * unknown buffer, or in a format the sampler cannot read from a buffer,
 * fails.  The range is resolved against the buffer's size at each draw
 * that reads it (the buffer may be bound later than the view is made).
 */
int
drv_xe_gfx_create_buffer_view(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	VkBufferViewCreateInfo info;
	struct xe_gfx_buffer_view *view;
	struct xe_gfx_buffer *buffer;
	uint64_t identity;
	uint32_t surface_format;
	uint32_t bytes;
	int error;

	/* Decodes the create info behind the device and its presence marker. */
	kern_memset(&info, 0, sizeof(info));
	(void)drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u64(reader);
	i915_vkc_dec_VkBufferViewCreateInfo(reader, &session->arena, &info);
	identity = drv_xe_gfx_create_tail(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Resolves the buffer the view reads; a view of an unknown buffer fails. */
	view = NULL;
	buffer = drv_xe_vk_object_lookup(session, XE_VK_OBJ_BUFFER, (uint64_t)(uintptr_t)info.buffer);
	error = 0;
	if (buffer == NULL)
		error = EINVAL;

	/* Refuses a format the sampler does not read from a buffer. */
	if (error == 0) {
		error = drv_xe_gfx_texel_buffer_format(info.format, &surface_format, &bytes);
		if (error != 0) {
			kern_logf("xe: vk: vkCreateBufferView refused: format %u is not a texel buffer format\n", (unsigned)info.format);
			error = EINVAL;
		}
	}

	/* Refuses a first byte past the buffer's end. */
	if (error == 0 && info.offset > buffer->size)
		error = EINVAL;

	/* Allocates an accepted view. */
	if (error == 0)
		view = kern_calloc(1U, sizeof(*view));

	/* Records the buffer, the format and the range the view was created with. */
	if (view != NULL) {
		view->buffer = buffer;
		view->format = info.format;
		view->offset = info.offset;
		view->range = info.range;
	}

	/* Publishes the view and answers; a failed view is reported there. */
	drv_xe_gfx_create_reply(session, reply, XE_VK_OBJ_BUFFER_VIEW, identity, view, error);

	/* Succeeded: the reply carries the result of the create. */
	return 0;
}

/* Binds an image to a range of an allocation it fits in. */
static int
xe_gfx_bind_image(
	struct xe_vk_session *session,
	struct xe_gfx_memory *memory,
	uint64_t resource,
	uint64_t offset)
{
	struct xe_gfx_image *image;

	/* Resolves the image; an unknown one fails the bind. */
	image = drv_xe_vk_object_lookup(session, XE_VK_OBJ_IMAGE, resource);
	if (image == NULL)
		return EINVAL;

	/* Refuses an offset beyond the allocation. */
	if (offset > memory->size)
		return EINVAL;

	/* Refuses an image that runs past the end of the allocation. */
	if (image->bytes > memory->size - offset)
		return EINVAL;

	/* Refuses a multisampled image off the 64 KiB its Tile64 surface starts on. */
	if (image->samples > 1U && (offset & (XE_VK_MEMORY_TILE64_BYTES - 1U)) != 0U)
		return EINVAL;

	/* An NV12 picture: an export of the allocation describes where it lies. */
	if (image->planar != 0U && image->format == VK_FORMAT_G8_B8R8_2PLANE_420_UNORM) {
		mutex_lock(&memory->vk->memories_lock);

		if (memory->nv12_count == 0U) {
			memory->nv12.linear = image->linear;
			memory->nv12.width = image->width;
			memory->nv12.height = image->height;
			memory->nv12.pitch = image->pitch;
			memory->nv12.offset = offset;
			memory->nv12.chroma_offset = image->chroma_offset;
		}
		memory->nv12_count++;

		mutex_unlock(&memory->vk->memories_lock);
	}

	/* Succeeded: the image lives in the allocation from the offset on. */
	image->memory = memory;
	image->offset = offset;
	return 0;
}

/* Binds a buffer to a range of an allocation it fits in. */
static int
xe_gfx_bind_buffer(
	struct xe_vk_session *session,
	struct xe_gfx_memory *memory,
	uint64_t resource,
	uint64_t offset)
{
	struct xe_gfx_buffer *buffer;

	/* Resolves the buffer; an unknown one fails the bind. */
	buffer = drv_xe_vk_object_lookup(session, XE_VK_OBJ_BUFFER, resource);
	if (buffer == NULL)
		return EINVAL;

	/* Refuses an offset beyond the allocation. */
	if (offset > memory->size)
		return EINVAL;

	/* Refuses a buffer that runs past the end of the allocation. */
	if (buffer->size > memory->size - offset)
		return EINVAL;

	/* Succeeded: the buffer lives in the allocation from the offset on. */
	buffer->memory = memory;
	buffer->offset = offset;
	return 0;
}

/* Lets a buffer bound to the allocation being freed go of it (a visit of drv_xe_vk_object_each). */
static void
memory_unbind_buffer(
	void *object,
	void *argument)
{
	struct xe_gfx_buffer *buffer;
	struct memory_unbind *unbind;

	/* Only a buffer bound to that allocation. */
	buffer = object;
	unbind = argument;
	if (buffer->memory != unbind->memory)
		return;

	/* No storage from here on. */
	buffer->memory = NULL;
	buffer->offset = 0U;
	unbind->buffers++;
}

/* Lets an image bound to the allocation being freed go of it (a visit of drv_xe_vk_object_each). */
static void
memory_unbind_image(
	void *object,
	void *argument)
{
	struct xe_gfx_image *image;
	struct memory_unbind *unbind;

	/* Only an image bound to that allocation. */
	image = object;
	unbind = argument;
	if (image->memory != unbind->memory)
		return;

	/* No storage from here on. */
	image->memory = NULL;
	image->offset = 0U;
	unbind->images++;
}

/* Puts a published allocation at the head of its device's list, where blob attach finds it. */
static void
xe_gfx_memory_publish(
	struct xe_vk_device *vk,
	struct xe_gfx_memory *memory)
{
	/* Links it in. */
	mutex_lock(&vk->memories_lock);

	memory->next = vk->memories;
	vk->memories = memory;

	mutex_unlock(&vk->memories_lock);
}

/*
 * Describes an exported NV12 picture by the picture bound to the
 * allocation whose storage the blob is (xe_nv12_describe(),
 * image-layout.h).
 *
 * ENOENT when no allocation of the device has the blob as its storage or
 * none has an NV12 picture bound, EINVAL when more than one picture is
 * bound (it cannot be told which the export means) or the one bound is not
 * the picture described.
 */
int
drv_xe_render_describe_nv12(
	struct xe_vk_device *vk,
	struct xe_user_object *object,
	struct gpu_image_descriptor *image)
{
	struct xe_gfx_memory *memory;
	struct xe_nv12_layout layout;
	uint32_t count;
	int error;

	/* The allocation the blob stores, and its pictures. */
	kern_memset(&layout, 0, sizeof(layout));
	mutex_lock(&vk->memories_lock);

	count = 0U;
	for (memory = vk->memories; memory != NULL; memory = memory->next) {
		/* Stops at the allocation whose storage the blob is. */
		if (memory->object == object) {
			count = memory->nv12_count;
			layout = memory->nv12;
			break;
		}
	}

	mutex_unlock(&vk->memories_lock);

	/* No picture to describe, or more than one. */
	if (count == 0U)
		return ENOENT;
	if (count != 1U)
		return EINVAL;

	/* The picture's layout and place. */
	error = xe_nv12_describe(&layout, image);
	if (error != 0)
		return error;

	/* Succeeded: the description names the bound picture. */
	return 0;
}
