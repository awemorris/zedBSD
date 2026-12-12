/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The routing of the graphics path's object commands.
 *
 * Each object command is owned by the file of its object: memory, buffers
 * and buffer views by vk-memory.c, and semaphores by vk-sync.c.  The
 * destroy of an object that owns nothing but itself is shared and lives
 * here.
 */

#include "vk-gfx.h"
#include "../../i915/vk/vk-codec.h"
#include "vk-fence.h"
#include "vk-forget.h"
#include "vk-internal.h"
#include "vk-memory.h"
#include "vk-object.h"
#include "vk-sync.h"

#include <kern/kmem.h>

#include <uapi/errno.h>
#include <stddef.h>
#include <stdint.h>

/* The wire opcodes of the object commands, as libvulkan numbers them. */
#define XE_VK_COMMAND_ALLOCATE_MEMORY			21U
#define XE_VK_COMMAND_FREE_MEMORY			22U
#define XE_VK_COMMAND_BIND_BUFFER_MEMORY		28U
#define XE_VK_COMMAND_GET_BUFFER_MEMORY_REQUIREMENTS	30U
#define XE_VK_COMMAND_CREATE_SEMAPHORE		40U
#define XE_VK_COMMAND_DESTROY_SEMAPHORE		41U
#define XE_VK_COMMAND_CREATE_BUFFER			50U
#define XE_VK_COMMAND_DESTROY_BUFFER			51U
#define XE_VK_COMMAND_CREATE_BUFFER_VIEW		52U
#define XE_VK_COMMAND_DESTROY_BUFFER_VIEW		53U

static int xe_gfx_destroy_plain(struct xe_vk_session *session, struct i915_wire_reader *reader, enum xe_vk_object_kind kind);

/*
 * Routes one object command to the file that owns its object.
 *
 * `handled` is set for an opcode this path owns and cleared for any other,
 * which is left to the next module without reading anything.  The return
 * value is the command's errno; a command whose VkResult is not success
 * still returns 0, because the result travels in the reply.
 */
int
drv_xe_gfx_obj_dispatch(
	struct xe_vk_session *session,
	uint32_t opcode,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply,
	int *handled)
{
	int error;

	/* Claims the opcode; the default arm gives it back. */
	*handled = 1;

	/* Runs the command the opcode names. */
	switch (opcode) {
	case XE_VK_COMMAND_ALLOCATE_MEMORY:
		error = drv_xe_gfx_allocate_memory(session, reader, reply);
		break;
	case XE_VK_COMMAND_FREE_MEMORY:
		error = drv_xe_gfx_free_memory(session, reader);
		break;
	case XE_VK_COMMAND_BIND_BUFFER_MEMORY:
		error = drv_xe_gfx_bind(session, reader, reply, 0);
		break;
	case XE_VK_COMMAND_GET_BUFFER_MEMORY_REQUIREMENTS:
		error = drv_xe_gfx_requirements(session, reader, reply, 0);
		break;
	case XE_VK_COMMAND_CREATE_SEMAPHORE:
		error = drv_xe_gfx_create_semaphore(session, reader, reply);
		break;
	case XE_VK_COMMAND_DESTROY_SEMAPHORE:
		error = xe_gfx_destroy_plain(session, reader, XE_VK_OBJ_SEMAPHORE);
		break;
	case XE_VK_COMMAND_CREATE_BUFFER:
		error = drv_xe_gfx_create_buffer(session, reader, reply);
		break;
	case XE_VK_COMMAND_DESTROY_BUFFER:
		error = xe_gfx_destroy_plain(session, reader, XE_VK_OBJ_BUFFER);
		break;
	case XE_VK_COMMAND_CREATE_BUFFER_VIEW:
		error = drv_xe_gfx_create_buffer_view(session, reader, reply);
		break;
	case XE_VK_COMMAND_DESTROY_BUFFER_VIEW:
		error = xe_gfx_destroy_plain(session, reader, XE_VK_OBJ_BUFFER_VIEW);
		break;
	default:
		/* Not an object command: another module owns the opcode. */
		*handled = 0;
		return 0;
	}

	/* Reports why the command could not be decoded. */
	if (error != 0)
		return error;

	/* Succeeded: the command ran and wrote its reply. */
	return 0;
}

/*
 * Destroys an object that owns nothing but itself: a generic destroy.
 *
 * The command is [device][identity][pAllocator] and has no reply body.  An
 * unknown identity is not an error.
 */
static int
xe_gfx_destroy_plain(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	enum xe_vk_object_kind kind)
{
	void *object;
	uint64_t identity;

	/* Reads the identity between the device and the allocator. */
	(void)drv_i915_wire_read_u64(reader);
	identity = drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Unpublishes a known object; what names it lets go of it, then it is freed. */
	object = drv_xe_vk_object_lookup(session, kind, identity);
	if (object != NULL) {
		drv_xe_vk_object_remove(session, kind, identity);
		drv_xe_gfx_forget(session, kind, object);
		kern_free(object);
	}

	/* Succeeded: the object is gone. */
	return 0;
}

/*
 * The kinds whose objects are one allocation of their own, freed by a
 * generic destroy.
 */
static const enum xe_vk_object_kind xe_gfx_plain_kinds[] = {
	XE_VK_OBJ_BUFFER,
	XE_VK_OBJ_BUFFER_VIEW,
	XE_VK_OBJ_IMAGE_VIEW,
	XE_VK_OBJ_IMAGE,
	XE_VK_OBJ_SAMPLER,
	XE_VK_OBJ_SHADER_MODULE,
	XE_VK_OBJ_PIPELINE_LAYOUT,
	XE_VK_OBJ_DESCRIPTOR_SET,
	XE_VK_OBJ_DESCRIPTOR_SET_LAYOUT,
	XE_VK_OBJ_FRAMEBUFFER,
	XE_VK_OBJ_RENDER_PASS,
	XE_VK_OBJ_SEMAPHORE,
};

/*
 * Frees every object a closing session did not destroy.
 *
 * An application that exits without destroying its objects leaves them in
 * the table.  The fences and the allocations are freed their own way, and
 * the rest are plain allocations.  Instances, devices and queues are tokens that own
 * nothing; drv_xe_vk_object_forget drops them after.  Every submission has
 * finished by its reply, so the GPU uses none of them any more.
 */
void
drv_xe_gfx_objects_release(
	struct xe_vk_session *session)
{
	struct xe_vk_fence *fence;
	struct xe_gfx_memory *memory;
	void *object;
	size_t index;

	/* The fences. */
	for (;;) {
		fence = drv_xe_vk_object_take(session, XE_VK_OBJ_FENCE, NULL, NULL);
		if (fence == NULL)
			break;

		/* Frees the one taken. */
		drv_xe_fence_free(fence);
	}

	/* The allocations, which leave the list the blob attach searches. */
	for (;;) {
		memory = drv_xe_vk_object_take(session, XE_VK_OBJ_MEMORY, NULL, NULL);
		if (memory == NULL)
			break;

		/* Frees the one taken. */
		drv_xe_gfx_memory_release(memory);
	}

	/* Every other object is a plain allocation. */
	for (index = 0U; index < sizeof(xe_gfx_plain_kinds) / sizeof(xe_gfx_plain_kinds[0]); index++) {
		for (;;) {
			object = drv_xe_vk_object_take(session, xe_gfx_plain_kinds[index], NULL, NULL);
			if (object == NULL)
				break;

			/* Frees the one taken. */
			kern_free(object);
		}
	}
}
