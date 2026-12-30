/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * GL_EXT_memory_object and GL_EXT_memory_object_fd of zedBSD's OpenGL ES:
 * memory another device of the same driver exported as a file descriptor,
 * imported and given to a 2D texture, so that drawing into the texture
 * draws into the other device's image with no copy.
 *
 * Such an image is the other side's between frames.  Before a frame first
 * uses it, it is taken (its contents discarded: the writer writes the
 * whole image), and before the frame is submitted it is handed back to
 * the queue family outside, in the general layout.  A frame that handed
 * it back without being submitted (the context stopped being current) and
 * uses it again takes it back with its contents.
 *
 * Offered only on a display whose device imports such memory
 * (zegl_display's external); elsewhere every call records
 * GL_INVALID_OPERATION.
 */

#define GL_GLEXT_PROTOTYPES	1

#include "gles.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static struct gles_state *memory_offered(void);
static void memory_destroy(struct gles_state *state, struct gles_memory *memory);
static int memory_allocate(struct gles_state *state, struct gles_memory *memory, uint32_t bits);
static void memory_barrier(struct gles_state *state, VkCommandBuffer command, VkImage image, int taken, int outside);

/*
 * Returns the driver's identifier, by which the exporter of memory names
 * the driver it exported for.
 */
GL_APICALL void GL_APIENTRY
glGetUnsignedBytevEXT(
	GLenum pname,
	GLubyte *data)
{
	struct gles_state *state;

	/* A context whose device shares memory. */
	state = memory_offered();
	if (state == NULL)
		return;

	/* The driver's identifier (the device's is indexed). */
	if (pname != GL_DRIVER_UUID_EXT) {
		gles_error(state->context, GL_INVALID_ENUM);
		return;
	}

	/* Succeeded: its bytes. */
	memcpy(data, state->display->driver_uuid, GL_UUID_SIZE_EXT);
}

/*
 * Returns the identifier of one of the context's devices (there is one),
 * by which the exporter of memory names the device it exported from.
 */
GL_APICALL void GL_APIENTRY
glGetUnsignedBytei_vEXT(
	GLenum target,
	GLuint index,
	GLubyte *data)
{
	struct gles_state *state;

	/* A context whose device shares memory. */
	state = memory_offered();
	if (state == NULL)
		return;

	/* The device's identifier, of the one device. */
	if (target != GL_DEVICE_UUID_EXT) {
		gles_error(state->context, GL_INVALID_ENUM);
		return;
	}
	if (index != 0U) {
		gles_error(state->context, GL_INVALID_VALUE);
		return;
	}

	/* Succeeded: its bytes. */
	memcpy(data, state->display->device_uuid, GL_UUID_SIZE_EXT);
}

/*
 * Makes memory objects with no memory yet.
 */
GL_APICALL void GL_APIENTRY
glCreateMemoryObjectsEXT(
	GLsizei n,
	GLuint *memoryObjects)
{
	struct gles_state *state;
	struct gles_memory *memory;
	GLsizei index;
	GLuint name;
	int status;

	/* A context whose device shares memory. */
	state = memory_offered();
	if (state == NULL)
		return;
	if (n < 0) {
		gles_error(state->context, GL_INVALID_VALUE);
		return;
	}

	/* Each name gets an object with nothing imported. */
	for (index = 0; index < n; index++) {
		name = gles_names_free(&state->memories);
		memory = calloc(1U, sizeof(*memory));
		if (memory == NULL) {
			gles_error(state->context, GL_OUT_OF_MEMORY);
			return;
		}

		/* The name. */
		memory->name = name;
		memory->fd = -1;
		status = gles_names_add(&state->memories, name, memory);
		if (status != 0) {
			free(memory);
			gles_error(state->context, GL_OUT_OF_MEMORY);
			return;
		}

		/* The name goes back to the application. */
		memoryObjects[index] = name;
	}
}

/*
 * Deletes memory objects: their names go at once, their memory once no
 * texture's image is bound to it.
 */
GL_APICALL void GL_APIENTRY
glDeleteMemoryObjectsEXT(
	GLsizei n,
	const GLuint *memoryObjects)
{
	struct gles_state *state;
	struct gles_memory *memory;
	GLsizei index;

	/* A context whose device shares memory. */
	state = memory_offered();
	if (state == NULL)
		return;
	if (n < 0) {
		gles_error(state->context, GL_INVALID_VALUE);
		return;
	}

	/* Each name there is (others, and 0, are ignored). */
	for (index = 0; index < n; index++) {
		memory = gles_names_get(&state->memories, memoryObjects[index]);
		if (memory == NULL)
			continue;

		/* The name goes; the object stays for the textures of its image. */
		gles_names_remove(&state->memories, memoryObjects[index]);
		memory->deleted = 1;
		if (memory->textures == 0U)
			memory_destroy(state, memory);
	}
}

/*
 * Reports whether a name is a memory object's.
 */
GL_APICALL GLboolean GL_APIENTRY
glIsMemoryObjectEXT(
	GLuint memoryObject)
{
	struct gles_state *state;
	struct gles_memory *memory;

	/* A context whose device shares memory. */
	state = memory_offered();
	if (state == NULL)
		return GL_FALSE;

	/* An object under the name. */
	memory = gles_names_get(&state->memories, memoryObject);
	if (memory == NULL)
		return GL_FALSE;

	/* Succeeded: it is one. */
	return GL_TRUE;
}

/*
 * Imports the memory a file descriptor names into a memory object, which
 * takes the descriptor; the device takes it when a texture's image first
 * needs the memory.  An object is imported once.
 */
GL_APICALL void GL_APIENTRY
glImportMemoryFdEXT(
	GLuint memory,
	GLuint64 size,
	GLenum handleType,
	GLint fd)
{
	struct gles_state *state;
	struct gles_memory *object;

	/* A context whose device shares memory, and the one kind of handle it takes. */
	state = memory_offered();
	if (state == NULL)
		return;
	if (handleType != GL_HANDLE_TYPE_OPAQUE_FD_EXT) {
		gles_error(state->context, GL_INVALID_ENUM);
		return;
	}

	/* A memory object, with nothing imported yet. */
	object = gles_names_get(&state->memories, memory);
	if (object == NULL) {
		gles_error(state->context, GL_INVALID_VALUE);
		return;
	}
	if (object->fd >= 0 || object->memory != VK_NULL_HANDLE) {
		gles_error(state->context, GL_INVALID_OPERATION);
		return;
	}

	/* A descriptor, and memory of some size. */
	if (fd < 0 || size == 0U) {
		gles_error(state->context, GL_INVALID_VALUE);
		return;
	}

	/* Succeeded: the descriptor is the object's from now on. */
	object->fd = fd;
	object->bytes = size;
}

/*
 * Makes the bound 2D texture's one level an image in a memory object's
 * memory: RGBA8, one level, at the memory's start, as the device that
 * exported the memory made its own.  The texture becomes immutable.
 */
GL_APICALL void GL_APIENTRY
glTexStorageMem2DEXT(
	GLenum target,
	GLsizei levels,
	GLenum internalFormat,
	GLsizei width,
	GLsizei height,
	GLuint memory,
	GLuint64 offset)
{
	struct gles_state *state;
	struct gles_memory *object;
	struct gles_texture *texture;
	const struct gles_format *format;
	VkExternalMemoryImageCreateInfoKHR external;
	VkImageCreateInfo create;
	VkMemoryRequirements requirements;
	VkImage image;
	VkResult result;
	uint32_t largest;
	uint32_t allowed;
	int status;

	/* A context whose device shares memory. */
	state = memory_offered();
	if (state == NULL)
		return;

	/* The one shape taken: a 2D texture of one level of RGBA8 at the start of the memory. */
	if (target != GL_TEXTURE_2D) {
		gles_error(state->context, GL_INVALID_ENUM);
		return;
	}
	if (levels != 1) {
		gles_error(state->context, GL_INVALID_VALUE);
		return;
	}
	if (internalFormat != GL_RGBA8) {
		gles_error(state->context, GL_INVALID_ENUM);
		return;
	}
	if (offset != 0U) {
		gles_error(state->context, GL_INVALID_VALUE);
		return;
	}

	/* A size the device makes. */
	largest = state->limits.maxImageDimension2D;
	if (largest > 16384U)
		largest = 16384U;
	if (width < 1 || height < 1 || (uint32_t)width > largest || (uint32_t)height > largest) {
		gles_error(state->context, GL_INVALID_VALUE);
		return;
	}

	/* A memory object with memory imported. */
	if (memory == 0U) {
		gles_error(state->context, GL_INVALID_VALUE);
		return;
	}
	object = gles_names_get(&state->memories, memory);
	if (object == NULL || (object->fd < 0 && object->memory == VK_NULL_HANDLE)) {
		gles_error(state->context, GL_INVALID_OPERATION);
		return;
	}

	/* The bound texture, whose levels are not fixed yet. */
	texture = state->units[state->active_unit];
	if (texture == NULL || texture->immutable) {
		gles_error(state->context, GL_INVALID_OPERATION);
		return;
	}
	format = gles_format_find(state, GL_RGBA8, GL_NONE);
	if (format == NULL) {
		gles_error(state->context, GL_INVALID_OPERATION);
		return;
	}

	/* The image, made as the exporter made its own, for memory of the descriptor's kind. */
	memset(&external, 0, sizeof(external));
	external.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO_KHR;
	external.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT_KHR;
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	create.pNext = &external;
	create.imageType = VK_IMAGE_TYPE_2D;
	create.format = format->vk;
	create.extent.width = (uint32_t)width;
	create.extent.height = (uint32_t)height;
	create.extent.depth = 1U;
	create.mipLevels = 1U;
	create.arrayLayers = 1U;
	create.samples = VK_SAMPLE_COUNT_1_BIT;
	create.tiling = VK_IMAGE_TILING_OPTIMAL;
	create.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
		       VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	create.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	create.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	result = vkCreateImage(state->device, &create, NULL, &image);
	if (result != VK_SUCCESS) {
		gles_error(state->context, GL_OUT_OF_MEMORY);
		return;
	}

	/* Memory large enough for it. */
	vkGetImageMemoryRequirements(state->device, image, &requirements);
	if (requirements.size > object->bytes) {
		vkDestroyImage(state->device, image, NULL);
		gles_error(state->context, GL_INVALID_VALUE);
		return;
	}

	/* The memory, imported now that the image says which types it takes; another image of it takes the type chosen. */
	if (object->memory == VK_NULL_HANDLE) {
		status = memory_allocate(state, object, requirements.memoryTypeBits);
		if (status != 0) {
			vkDestroyImage(state->device, image, NULL);
			gles_error(state->context, GL_OUT_OF_MEMORY);
			return;
		}
	}
	allowed = requirements.memoryTypeBits & (1U << object->type);
	if (allowed == 0U) {
		vkDestroyImage(state->device, image, NULL);
		gles_error(state->context, GL_INVALID_OPERATION);
		return;
	}

	/* Bound at the memory's start. */
	result = vkBindImageMemory(state->device, image, object->memory, 0U);
	if (result != VK_SUCCESS) {
		vkDestroyImage(state->device, image, NULL);
		gles_error(state->context, GL_OUT_OF_MEMORY);
		return;
	}

	/* The texture's image from now on. */
	status = gles_texture_adopt(state, texture, image, format, width, height, create.usage);
	if (status != 0) {
		vkDestroyImage(state->device, image, NULL);
		gles_error(state->context, GL_OUT_OF_MEMORY);
		return;
	}

	/* Succeeded: the memory object lives at least as long as the texture. */
	texture->imported = object;
	texture->acquired = 0U;
	object->textures++;
}

/*
 * Takes a memory object's texture's image from outside before the frame
 * being recorded first uses it, its contents discarded (a frame that
 * handed it back and uses it again keeps them).  Ends the passes open in
 * the frame when it takes it.  Returns 0, or -1 with the error recorded.
 */
int
gles_memory_acquire(
	struct zegl_context *context,
	struct gles_texture *texture)
{
	struct gles_state *state;
	struct zegl_surface *surface;
	EGLint error;
	int taken;

	/* A context with its state. */
	state = gles_state(context);
	if (state == NULL)
		return -1;

	/* Nothing to take: an image of the context's own, or one this recording has. */
	if (texture->imported == NULL || texture->held)
		return 0;

	/* The draw surface's frame records the taking, and the use. */
	surface = context->draw;
	if (surface == NULL) {
		gles_error(context, GL_INVALID_FRAMEBUFFER_OPERATION);
		return -1;
	}
	error = zegl_frame_begin(surface);
	if (error != EGL_SUCCESS) {
		gles_error(context, GL_OUT_OF_MEMORY);
		return -1;
	}

	/* No barrier is recorded inside a pass. */
	gles_target_close(state);
	gles_queries_suspend(state);
	zegl_frame_leave_pass(surface);

	/* Taken: with its contents only when this frame handed it back itself. */
	taken = 0;
	if (texture->acquired == state->frame)
		taken = 1;
	memory_barrier(state, surface->command, texture->image, taken, 0);
	surface->recorded = 1;

	/* Held until the frame is submitted. */
	texture->held = 1;
	texture->acquired = state->frame;
	texture->next_acquired = state->acquired_textures;
	state->acquired_textures = texture;
	state->acquired_surface = surface;

	/* Succeeded: the frame has the image. */
	return 0;
}

/*
 * Hands every image the recording took back outside, before the frame is
 * submitted (or the context stops being current), ending the passes open
 * in the frame.
 */
void
gles_memory_release(
	struct gles_state *state)
{
	struct gles_texture *texture;
	struct zegl_surface *surface;

	/* Nothing held. */
	if (state->acquired_textures == NULL)
		return;

	/* No barrier is recorded inside a pass. */
	surface = state->acquired_surface;
	if (surface->frame_open) {
		gles_target_close(state);
		gles_queries_suspend(state);
		zegl_frame_leave_pass(surface);
	}

	/* Each image held, handed back to the queue family outside. */
	while (state->acquired_textures != NULL) {
		texture = state->acquired_textures;
		state->acquired_textures = texture->next_acquired;
		texture->next_acquired = NULL;
		texture->held = 0;
		if (surface->frame_open)
			memory_barrier(state, surface->command, texture->image, 0, 1);
	}

	/* Nothing written is left to submit. */
	state->external_written = 0;
}

/*
 * Parts a texture that is going from its memory object: its image handed
 * back when the recording holds it, the memory let go when the object was
 * deleted and no other texture has it.
 */
void
gles_memory_forget(
	struct gles_state *state,
	struct gles_texture *texture)
{
	struct gles_memory *memory;

	/* A texture of the context's own memory. */
	memory = texture->imported;
	if (memory == NULL)
		return;

	/* Handed back (the others held go back too, and are taken again if used). */
	if (texture->held)
		gles_memory_release(state);

	/* One texture fewer. */
	texture->imported = NULL;
	memory->textures--;
	if (memory->textures == 0U && memory->deleted)
		memory_destroy(state, memory);
}

/*
 * Lets the context's memory objects go, after its textures (at the
 * context's end).
 */
void
gles_memory_objects_release(
	struct gles_state *state)
{
	struct gles_memory *memory;
	GLuint name;

	/* Each object left (those deleted went with their textures). */
	for (name = 1U; name < state->memories.capacity; name++) {
		memory = state->memories.objects[name];
		if (memory == NULL)
			continue;
		state->memories.objects[name] = NULL;
		memory_destroy(state, memory);
	}

	/* The name table. */
	free(state->memories.objects);
	memset(&state->memories, 0, sizeof(state->memories));
}

/* Returns the current context's state on a device that shares memory; NULL with GL_INVALID_OPERATION recorded on another. */
static struct gles_state *
memory_offered(void)
{
	struct zegl_context *context;
	struct gles_state *state;

	/* A context with its state. */
	context = gles_context();
	state = gles_state(context);
	if (state == NULL)
		return NULL;

	/* The extensions are offered by the device. */
	if (!state->display->external) {
		gles_error(context, GL_INVALID_OPERATION);
		return NULL;
	}

	/* Succeeded: the state. */
	return state;
}

/* Lets a memory object go: a descriptor the device did not take is closed, the memory waits for the frames that use it. */
static void
memory_destroy(
	struct gles_state *state,
	struct gles_memory *memory)
{
	/* The descriptor still the object's. */
	if (memory->fd >= 0)
		close(memory->fd);

	/* The memory, after the frames that use it. */
	if (memory->memory != VK_NULL_HANDLE)
		gles_throw_away(state, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, memory->memory);
	free(memory);
}

/*
 * Imports a memory object's descriptor as device memory of one of the
 * types an image takes: the device-local ones first, then the others, in
 * the order of their numbers (the order the exporter chose by, for a
 * descriptor imports only as the type it was exported from).  Returns 0,
 * or -1 with the descriptor still the object's.
 */
static int
memory_allocate(
	struct gles_state *state,
	struct gles_memory *memory,
	uint32_t bits)
{
	VkImportMemoryFdInfoKHR import;
	VkMemoryAllocateInfo allocate;
	VkMemoryPropertyFlags flags;
	VkResult result;
	uint32_t index;
	unsigned pass;
	unsigned local;

	/* The import of the descriptor. */
	memset(&import, 0, sizeof(import));
	import.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR;
	import.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT_KHR;
	import.fd = memory->fd;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.pNext = &import;
	allocate.allocationSize = memory->bytes;

	/* The device-local types first, then the rest. */
	for (pass = 0U; pass < 2U; pass++) {
		for (index = 0U; index < state->memory.memoryTypeCount; index++) {
			if ((bits & (1U << index)) == 0U)
				continue;
			flags = state->memory.memoryTypes[index].propertyFlags;
			local = 0U;
			if ((flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0U)
				local = 1U;
			if (local != 1U - pass)
				continue;

			/* The device takes the descriptor only when it succeeds. */
			allocate.memoryTypeIndex = index;
			result = vkAllocateMemory(state->device, &allocate, NULL, &memory->memory);
			if (result == VK_SUCCESS) {
				memory->fd = -1;
				memory->type = index;
				return 0;
			}
			memory->memory = VK_NULL_HANDLE;
		}
	}

	/* No type took it. */
	return -1;
}

/*
 * Records the barrier of a memory object's image: handed out (outside), or
 * taken in, from undefined or, with taken, from the queue family outside
 * that this frame handed it to.
 */
static void
memory_barrier(
	struct gles_state *state,
	VkCommandBuffer command,
	VkImage image,
	int taken,
	int outside)
{
	VkImageMemoryBarrier barrier;
	VkPipelineStageFlags after;

	/* The whole image, taken in to be sampled or drawn into. */
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
				VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
	barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = image;
	barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	barrier.subresourceRange.levelCount = 1U;
	barrier.subresourceRange.layerCount = 1U;
	after = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;

	/* Taken back from outside, with its contents. */
	if (taken) {
		barrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
		barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
		barrier.dstQueueFamilyIndex = state->display->family;
	}

	/* Handed out: the writes done, in the general layout the other side reads. */
	if (outside) {
		barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
		barrier.dstAccessMask = 0U;
		barrier.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
		barrier.srcQueueFamilyIndex = state->display->family;
		barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
		after = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
	}

	/* Recorded after everything before it. */
	vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, after, 0U, 0U, NULL, 0U, NULL, 1U, &barrier);
}
