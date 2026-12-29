/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Records arbitrary Vulkan 1.0 command streams with ordinary pool ownership.
 */

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include "internal.h"

/*
 * The bytes of a long recording's batch: the renderer decodes one while the
 * application records the next, and End waits for the last one sent, so a
 * short batch keeps that wait short and lets a recording of a few hundred
 * KiB overlap too (each batch is one transaction).
 */
#define VULKAN_RECORDING_BATCH_BYTES (256U * 1024U)

/* The room a submission's transaction keeps after the recordings written ahead of it (its own command, waits and signals). */
#define COMMAND_PENDING_SLACK 512U

/* Recording failures remain local until the standard result-bearing end/reset calls. */
enum vulkan_command_state {
	VULKAN_COMMAND_INITIAL,
	VULKAN_COMMAND_RECORDING,
	VULKAN_COMMAND_EXECUTABLE,
	VULKAN_COMMAND_INVALID
};


static VkBool32 command_record_begin(struct VkCommandBuffer_T *command, struct vulkan_writer *writer, uint32_t opcode);
static void command_record_finish(struct VkCommandBuffer_T *command, struct vulkan_writer *writer);
static void command_head_add(struct VkCommandBuffer_T *command, uint32_t opcode);
static VkResult command_send(struct VkCommandBuffer_T *command, size_t bytes, uint32_t last);
static size_t command_batch_limit(struct VkCommandBuffer_T *command);
static VkResult command_pending_send(struct VkCommandBuffer_T *command);
static VkResult command_replies(struct vulkan_context *context, struct vulkan_reader *reader, VkResult status, const uint32_t *expected, uint32_t count);
static VkResult command_send_later(struct VkCommandBuffer_T *command, size_t start, size_t length);
static void command_sent_wait(struct VkCommandBuffer_T *command);
static void command_pool_sent_wait(struct vulkan_command_pool *pool);
static VkResult command_batch_send(struct vulkan_sender_item *item);
static void command_batch_sent(struct vulkan_sender_item *item, VkResult status);
static void command_encode_color(struct vulkan_writer *writer, const VkClearColorValue *color);
static void command_encode_depth_ranges(struct vulkan_writer *writer, const VkClearDepthStencilValue *clear, uint32_t count, const VkImageSubresourceRange *ranges);
static void command_encode_clear_attachment(struct vulkan_writer *writer, const VkClearAttachment *attachment);
static void command_encode_render_begin(struct VkCommandBuffer_T *command, struct vulkan_writer *writer, const VkRenderPassBeginInfo *info);
static void command_framebuffers_release(struct VkCommandBuffer_T *command);
static void command_draw_indirect_count(VkCommandBuffer commandBuffer, uint32_t opcode, VkBuffer buffer, VkDeviceSize offset, VkBuffer countBuffer, VkDeviceSize countBufferOffset, uint32_t maxDrawCount, uint32_t stride);
static void command_encode_render_clear(struct vulkan_writer *writer, const VkAttachmentDescription *attachment, const VkClearValue *clear);
static void command_buffers_local_free(uint32_t count, VkCommandBuffer *buffers);
static void command_buffer_initial(struct VkCommandBuffer_T *command);
static void command_buffer_release(struct vulkan_object *object);
static VkResult command_allocate_native(struct VkDevice_T *device, struct vulkan_command_pool *pool, const VkCommandBufferAllocateInfo *info, VkCommandBuffer *buffers);
static VkResult command_record_start(struct VkCommandBuffer_T *command, size_t start);
static void command_event_add(struct VkCommandBuffer_T *command, uint64_t event, enum vulkan_event_action action);
static VkBool32 command_event_local(VkCommandBuffer commandBuffer, enum vulkan_event_action action, VkEvent event);
static VkBool32 command_wait_local(VkCommandBuffer commandBuffer, uint32_t eventCount, const VkEvent *pEvents, VkPipelineStageFlags srcStageMask, VkPipelineStageFlags dstStageMask, uint32_t memoryBarrierCount, const VkMemoryBarrier *pMemoryBarriers, uint32_t bufferMemoryBarrierCount, const VkBufferMemoryBarrier *pBufferMemoryBarriers, uint32_t imageMemoryBarrierCount, const VkImageMemoryBarrier *pImageMemoryBarriers);
static VkBool32 command_execute_local(VkCommandBuffer commandBuffer, uint32_t commandBufferCount, const VkCommandBuffer *pCommandBuffers);
static VkSubpassContents command_contents(struct VkCommandBuffer_T *command, VkSubpassContents contents);
static void command_pass_keep(struct VkCommandBuffer_T *command, const VkRenderPassBeginInfo *info, VkFramebuffer framebuffer);
static VkBool32 command_next_subpass_local(VkCommandBuffer commandBuffer);

/*
 * Creates a normal command pool with the requested queue family and allocation flags.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateCommandPool(
	VkDevice device,
	const VkCommandPoolCreateInfo *pCreateInfo,
	const VkAllocationCallbacks *pAllocator,
	VkCommandPool *pCommandPool)
{
	struct VkDevice_T *owner;
	struct vulkan_command_pool *pool;
	struct vulkan_object *object;
	struct vulkan_writer writer;
	VkResult status;
	uint64_t handle;

	/* Preallocates pool ownership using the application's effective allocation policy. */
	owner = vulkan_device(device);
	status = vulkan_object_alloc(sizeof(*pool), __alignof__(struct vulkan_command_pool), VULKAN_OBJECT_COMMAND_POOL, &owner->object, owner->object.context, pAllocator, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT, &object);
	if (status != VK_SUCCESS)
		return status;

	/* Keeps pool metadata and its protocol identity ready before requesting native creation. */
	pool = (struct vulkan_command_pool *)object;
	pool->device = owner;
	pool->flags = pCreateInfo->flags;
	pool->family = pCreateInfo->queueFamilyIndex;
	status = vulkan_object_reserve_id(object);
	if (status != VK_SUCCESS) {
		vulkan_object_free(object);
		return status;
	}

	/* Encodes the complete standard pool creation record with no scene-specific defaults. */
	vulkan_writer_init_for_object(&writer, object);
	vulkan_command_begin(&writer, GPU_OP_CREATE_COMMAND_POOL);
	vulkan_write_u64(&writer, owner->object.wire_id);
	vulkan_write_u64(&writer, 1);
	vulkan_encode_VkCommandPoolCreateInfo(&writer, pCreateInfo);
	status = vulkan_object_create_complete(owner, object, &writer, GPU_OP_DESTROY_COMMAND_POOL);
	vulkan_writer_finish(&writer);
	if (status != VK_SUCCESS) {
		vulkan_object_free(object);
		return status;
	}

	/* Publishes the standard opaque handle only after native creation and local ownership succeeded. */
	handle = vulkan_nondispatchable_handle(object);
	*pCommandPool = (VkCommandPool)(uintptr_t)handle;

	/* Succeeded: subsequent allocations use this ordinary command pool. */
	return VK_SUCCESS;
}

/*
 * Destroys a pool and implicitly frees every command buffer allocated from it.
 */
VKAPI_ATTR void VKAPI_CALL
vkDestroyCommandPool(
	VkDevice device,
	VkCommandPool commandPool,
	const VkAllocationCallbacks *pAllocator)
{
	struct VkDevice_T *owner;
	struct vulkan_command_pool *pool;
	struct vulkan_object *child;
	VkResult status;

	/* Null pool destruction has no implicit child ownership to consume. */
	owner = vulkan_device(device);
	pool = (struct vulkan_command_pool *)vulkan_nondispatchable_object((uint64_t)commandPool);
	if (pool == NULL)
		return;

	/* All pool and pooled-object allocations use this command's compatible policy. */
	if (pAllocator != NULL) {
		pool->object.allocator.callbacks = *pAllocator;
		pool->object.allocator.has_callbacks = VK_TRUE;
	}

	/* The batches its command buffers still send go before the pool. */
	command_pool_sent_wait(pool);

	/* Native pool destruction consumes its native command buffers in the same operation. */
	status = vulkan_object_destroy_remote(owner, &pool->object, GPU_OP_DESTROY_COMMAND_POOL);
	if (status != VK_SUCCESS)
		vulkan_context_error(pool->object.context, VK_ERROR_DEVICE_LOST);

	/* The application's external pool synchronization makes this child traversal exclusive. */
	while (pool->object.first_child != NULL) {
		child = pool->object.first_child;
		child->allocator = pool->object.allocator;
		vulkan_object_free(child);
	}

	/* Returns the pool itself only after all implicitly owned local identities are gone. */
	vulkan_object_free(&pool->object);

	/* Succeeded: the pool and its command buffers no longer own local or native resources. */
	return;
}

/*
 * Resets the native pool and every local command buffer only after native success.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkResetCommandPool(
	VkDevice device,
	VkCommandPool commandPool,
	VkCommandPoolResetFlags flags)
{
	struct VkDevice_T *owner;
	struct vulkan_command_pool *pool;
	struct vulkan_object *child;
	struct vulkan_writer writer;
	struct vulkan_reader reader;
	VkResult status;

	/* Preserves the caller's release-resources flag while addressing the ordinary native pool. */
	owner = vulkan_device(device);
	pool = (struct vulkan_command_pool *)vulkan_nondispatchable_object((uint64_t)commandPool);
	command_pool_sent_wait(pool);
	vulkan_writer_init_for_object(&writer, &pool->object);
	vulkan_command_begin(&writer, GPU_OP_RESET_COMMAND_POOL);
	vulkan_write_u64(&writer, owner->object.wire_id);
	vulkan_write_u64(&writer, pool->object.wire_id);
	vulkan_write_u32(&writer, flags);
	status = vulkan_command_execute(owner->object.context, &writer, 8, &reader, VK_TRUE);
	vulkan_writer_finish(&writer);
	status = vulkan_reply_finish(owner->object.context, &reader, status);
	if (status != VK_SUCCESS)
		return status;

	/* Resets local recording errors only when the native pool reset actually completed. */
	child = pool->object.first_child;
	while (child != NULL) {
		/* Release-resources drops retained recording capacity only after native reset. */
		if (flags & VK_COMMAND_POOL_RESET_RELEASE_RESOURCES_BIT)
			command_buffer_release(child);

		command_buffer_initial((struct VkCommandBuffer_T *)child);
		child = child->next_sibling;
	}

	/* Succeeded: every command buffer from this pool is back in its initial state. */
	return VK_SUCCESS;
}

/*
 * Allocates a dynamically sized batch of primary or secondary command buffers.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkAllocateCommandBuffers(
	VkDevice device,
	const VkCommandBufferAllocateInfo *pAllocateInfo,
	VkCommandBuffer *pCommandBuffers)
{
	struct VkDevice_T *owner;
	struct vulkan_command_pool *pool;
	struct VkCommandBuffer_T *command;
	struct vulkan_object *object;
	VkCommandBuffer *buffers;
	VkBool32 local;
	uint32_t count;
	uint32_t index;
	size_t bytes;
	VkResult status;

	/* Failed allocation returns null for every requested output command buffer. */
	owner = vulkan_device(device);
	pool = (struct vulkan_command_pool *)vulkan_nondispatchable_object((uint64_t)pAllocateInfo->commandPool);
	count = pAllocateInfo->commandBufferCount;
	for (index = 0; index < count; index++) {
		pCommandBuffers[index] = VK_NULL_HANDLE;
	}

	/* Checks pointer-array and reply sizes before any native command buffers can exist. */
	bytes = (size_t)count * sizeof(*buffers);
	if (bytes / sizeof(*buffers) != count || (uint64_t)count * 8 + 16 > SIZE_MAX)
		return VK_ERROR_OUT_OF_HOST_MEMORY;

	/* Temporary handle bookkeeping lasts only for this allocation command. */
	buffers = vulkan_allocate(&pool->object.allocator, bytes, __alignof__(void *), VK_SYSTEM_ALLOCATION_SCOPE_COMMAND);
	if (buffers == NULL)
		return VK_ERROR_OUT_OF_HOST_MEMORY;

	/* Zeroed private slots permit complete rollback after any local allocation failure. */
	memset(buffers, 0, bytes);
	status = VK_SUCCESS;
	for (index = 0; index < count; index++) {
		status = vulkan_object_alloc(sizeof(*command), __alignof__(struct VkCommandBuffer_T), VULKAN_OBJECT_COMMAND_BUFFER, &pool->object, pool->object.context, NULL, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT, &object);
		if (status != VK_SUCCESS)
			break;

		/* Records the pool and level before assigning a never-reused native identity. */
		command = (struct VkCommandBuffer_T *)object;
		command->pool = pool;
		command->level = pAllocateInfo->level;
		command->object.release_storage = command_buffer_release;
		command->recording.allocator = command->object.allocator;
		command->recording.scope = VK_SYSTEM_ALLOCATION_SCOPE_OBJECT;
		buffers[index] = (VkCommandBuffer)command;
		status = vulkan_object_reserve_id(object);
		if (status != VK_SUCCESS)
			break;
	}

	/* Pre-native failure consumes only private host allocations. */
	if (status != VK_SUCCESS) {
		command_buffers_local_free(count, buffers);
		vulkan_free(&pool->object.allocator, buffers);
		return status;
	}

	/*
	 * A native driver's secondary command buffers are the library's alone
	 * (vkCmdExecuteCommands copies their records); others are the
	 * renderer's too.
	 */
	local = VK_FALSE;
	if (owner->object.context->native && pAllocateInfo->level == VK_COMMAND_BUFFER_LEVEL_SECONDARY)
		local = VK_TRUE;
	for (index = 0; index < count; index++)
		((struct VkCommandBuffer_T *)buffers[index])->local = local;
	if (!local)
		status = command_allocate_native(owner, pool, pAllocateInfo, buffers);

	/* No unsuccessful batch leaves a reachable local command buffer. */
	if (status != VK_SUCCESS) {
		command_buffers_local_free(count, buffers);
		vulkan_free(&pool->object.allocator, buffers);
		return status;
	}

	/* Publishes all locally complete objects after native allocation has succeeded. */
	for (index = 0; index < count; index++) {
		command = (struct VkCommandBuffer_T *)buffers[index];
		status = vulkan_object_publish(&command->object);
		if (status != VK_SUCCESS) {
			vkFreeCommandBuffers(device, pAllocateInfo->commandPool, count, buffers);
			vulkan_free(&pool->object.allocator, buffers);
			return status;
		}
	}

	/* Transfers the complete batch to caller output before releasing temporary bookkeeping. */
	memcpy(pCommandBuffers, buffers, bytes);
	vulkan_free(&pool->object.allocator, buffers);

	/* Succeeded: every returned buffer belongs to this pool at the requested level. */
	return VK_SUCCESS;
}

/*
 * Frees selected command buffers without disturbing other allocations from the pool.
 */
VKAPI_ATTR void VKAPI_CALL
vkFreeCommandBuffers(
	VkDevice device,
	VkCommandPool commandPool,
	uint32_t commandBufferCount,
	const VkCommandBuffer *pCommandBuffers)
{
	struct VkDevice_T *owner;
	struct vulkan_command_pool *pool;
	struct VkCommandBuffer_T *command;
	struct vulkan_writer writer;
	struct vulkan_reader reader;
	uint32_t index;
	uint32_t native;
	VkResult status;

	/* Native free consumes exactly the selected command-buffer array, including allowed nulls. */
	owner = vulkan_device(device);
	pool = (struct vulkan_command_pool *)vulkan_nondispatchable_object((uint64_t)commandPool);

	/* The batches the command buffers still send go before the free; the library's own are not the renderer's. */
	native = 0U;
	for (index = 0; index < commandBufferCount; index++) {
		command = (struct VkCommandBuffer_T *)pCommandBuffers[index];
		if (command != NULL)
			command_sent_wait(command);
		if (command == NULL || !command->local)
			native++;
	}

	/* The renderer's command buffers, the nulls among them. */
	if (native != 0U) {
		vulkan_writer_init_for_object(&writer, &pool->object);
		vulkan_command_begin(&writer, GPU_OP_FREE_COMMAND_BUFFERS);
		vulkan_write_u64(&writer, owner->object.wire_id);
		vulkan_write_u64(&writer, pool->object.wire_id);
		vulkan_write_u32(&writer, native);
		vulkan_write_u64(&writer, native);
		for (index = 0; index < commandBufferCount; index++) {
			command = (struct VkCommandBuffer_T *)pCommandBuffers[index];
			if (command == NULL || !command->local)
				vulkan_encode_handle(&writer, (uint64_t)(uintptr_t)pCommandBuffers[index]);
		}

		/* A failed native free must not let surviving local commands reuse uncertain native ownership. */
		status = vulkan_command_execute(owner->object.context, &writer, 4, &reader, VK_FALSE);
		vulkan_writer_finish(&writer);
		status = vulkan_reply_finish(owner->object.context, &reader, status);
		if (status != VK_SUCCESS)
			vulkan_context_error(owner->object.context, VK_ERROR_DEVICE_LOST);
	}

	/* Releases only the requested local objects after native consumption or terminal session loss. */
	for (index = 0; index < commandBufferCount; index++) {
		command = (struct VkCommandBuffer_T *)pCommandBuffers[index];
		if (command != NULL) {
			command->object.allocator = pool->object.allocator;
			vulkan_object_free(&command->object);
		}
	}

	/* Succeeded: every non-null selected handle has been consumed exactly once. */
	return;
}

/*
 * Begins native command recording with inheritance fields active for the selected level.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkBeginCommandBuffer(
	VkCommandBuffer commandBuffer,
	const VkCommandBufferBeginInfo *pBeginInfo)
{
	struct VkCommandBuffer_T *command;
	VkCommandBufferBeginInfo begin;
	VkCommandBufferInheritanceInfo inheritance;
	VkResult status;

	/*
	 * An End still waiting for a submission travels first, so the native
	 * command buffer has left its recording before Begin.  Its result is
	 * not reported: Begin discards that recording, and a lost device is
	 * latched on the context.
	 */
	command = (struct VkCommandBuffer_T *)commandBuffer;
	command_sent_wait(command);
	if (command->end_pending != VK_FALSE)
		(void)command_pending_send(command);

	/* Begin discards the earlier recording's bytes, records, event actions and failure. */
	command->recording.bytes = 0;
	command->recording.error = VK_SUCCESS;
	command->record_count = 0U;
	command->event_count = 0U;

	/* No pipeline is bound to a recording that has not begun. */
	command->native_bound.native = VK_FALSE;

	/* The discarded recording's swapchain-image writes are never submitted. */
	vulkan_content_clear(command);

	/* The framebuffers the discarded recording made. */
	command_framebuffers_release(command);

	/* The library's own secondary command buffer records with no renderer's Begin. */
	if (command->local) {
		command->head_bytes = 0;
		command->head_replies = 0;
		command->reset_pending = VK_FALSE;
		command->error = VK_SUCCESS;
		command->state = VULKAN_COMMAND_RECORDING;

		/* Succeeded: following recording calls keep their records. */
		return VK_SUCCESS;
	}

	/* Primary buffers never dereference their ignored inheritance pointer. */
	begin = *pBeginInfo;
	begin.pNext = NULL;
	begin.pInheritanceInfo = NULL;
	if (command->level == VK_COMMAND_BUFFER_LEVEL_SECONDARY) {
		/* Secondary buffers retain query inheritance even outside a render-pass continuation. */
		inheritance = *pBeginInfo->pInheritanceInfo;
		inheritance.pNext = NULL;
		begin.pInheritanceInfo = &inheritance;

		/* Non-continuation secondary buffers must not dereference ignored render-pass handles. */
		if (!(begin.flags & VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT)) {
			inheritance.renderPass = VK_NULL_HANDLE;
			inheritance.framebuffer = VK_NULL_HANDLE;
			inheritance.subpass = 0;
		}

		/* Query control flags have no meaning without inherited occlusion queries. */
		if (!inheritance.occlusionQueryEnable)
			inheritance.queryFlags = 0;
	}

	/*
	 * Native Begin applies the standard initial/re-recording transition
	 * and pool flags.  It goes, after a Reset left for it, at the
	 * recording's start and travels with the recording's first bytes (a
	 * batch or End), which read its reply: a failure only the renderer
	 * sees is reported there.
	 */
	command->head_replies = 0;
	if (command->reset_pending != VK_FALSE) {
		command_head_add(command, GPU_OP_RESET_COMMAND_BUFFER);
		vulkan_write_u64(&command->recording, command->object.wire_id);
		vulkan_write_u32(&command->recording, command->reset_flags);
	}
	command_head_add(command, GPU_OP_BEGIN_COMMAND_BUFFER);
	vulkan_write_u64(&command->recording, command->object.wire_id);
	vulkan_write_u64(&command->recording, 1);
	vulkan_encode_VkCommandBufferBeginInfo(&command->recording, &begin);
	status = command->recording.error;
	if (status != VK_SUCCESS) {
		command->recording.bytes = 0;
		command->recording.error = VK_SUCCESS;
		command->head_replies = 0;
		command->head_bytes = 0;
		command->error = status;
		command->state = VULKAN_COMMAND_INVALID;
		return status;
	}
	command->head_bytes = command->recording.bytes;
	command->reset_pending = VK_FALSE;

	/* Clears the previous recording failure only after native Begin succeeds. */
	command->error = VK_SUCCESS;
	command->state = VULKAN_COMMAND_RECORDING;

	/* Succeeded: following standard recording calls target this active native command buffer. */
	return VK_SUCCESS;
}

/*
 * Ends native recording and reports the first failure retained by any void recording call.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkEndCommandBuffer(
	VkCommandBuffer commandBuffer)
{
	struct VkCommandBuffer_T *command;
	struct vulkan_writer writer;
	struct vulkan_reader reader;
	VkResult prior;
	VkResult status;
	size_t limit;

	/* The library's own secondary command buffer ends with its records kept, or its failure. */
	command = (struct VkCommandBuffer_T *)commandBuffer;
	if (command->local) {
		if (command->error != VK_SUCCESS) {
			command->state = VULKAN_COMMAND_INVALID;
			return command->error;
		}
		command->state = VULKAN_COMMAND_EXECUTABLE;

		/* Succeeded: vkCmdExecuteCommands may copy its records. */
		return VK_SUCCESS;
	}

	/* Prepares the sole result-bearing record after every deferred void command. */
	command_sent_wait(command);
	prior = command->error;
	vulkan_writer_init_for_object(&writer, &command->object);
	vulkan_command_begin(&writer, GPU_OP_END_COMMAND_BUFFER);
	vulkan_write_u64(&writer, command->object.wire_id);

	/* Appends only a complete End record to an otherwise valid recording. */
	if (prior == VK_SUCCESS) {
		prior = writer.error;
		if (prior == VK_SUCCESS) {
			vulkan_write_bytes(&command->recording, writer.data, writer.bytes);
			prior = command->recording.error;
		}
	}

	/*
	 * A primary command buffer's recording, End included, waits for the
	 * submission that names it when it is small enough to travel with
	 * that submission: it is executable now, and a failure only the
	 * renderer sees is reported by vkQueueSubmit.
	 */
	if (prior == VK_SUCCESS && command->level == VK_COMMAND_BUFFER_LEVEL_PRIMARY) {
		limit = command_batch_limit(command) / 4U;
		if (command->recording.bytes <= limit) {
			vulkan_writer_finish(&writer);
			command->end_pending = VK_TRUE;
			command->state = VULKAN_COMMAND_EXECUTABLE;

			/* Succeeded: the submission carries the End. */
			return VK_SUCCESS;
		}
	}

	/*
	 * A failed local record still ends the already-started native
	 * recording: End alone, after the head when it has not travelled yet.
	 * Else the recording with End, whose reply comes after the head's.
	 */
	if (prior != VK_SUCCESS) {
		command->recording.bytes = command->head_bytes;
		command->recording.error = VK_SUCCESS;
		if (command->head_bytes == 0) {
			status = vulkan_command_execute(command->object.context, &writer, 8, &reader, VK_TRUE);
			status = vulkan_reply_finish(command->object.context, &reader, status);
		} else {
			vulkan_write_bytes(&command->recording, writer.data, writer.bytes);
			status = command->recording.error;
			if (status == VK_SUCCESS)
				status = command_send(command, command->recording.bytes, GPU_OP_END_COMMAND_BUFFER);
		}
	} else {
		status = command_send(command, command->recording.bytes, GPU_OP_END_COMMAND_BUFFER);
	}

	/* Retains capacity for re-recording, never bytes that may already be native. */
	command->recording.bytes = 0;
	command->head_bytes = 0;
	command->head_replies = 0;
	vulkan_writer_finish(&writer);

	/* Preserves the first recording failure rather than claiming a partial buffer is executable. */
	if (prior != VK_SUCCESS)
		status = prior;

	/* Prevents a partially recorded native buffer from becoming locally executable. */
	if (status != VK_SUCCESS) {
		command->error = status;
		command->state = VULKAN_COMMAND_INVALID;
		return status;
	}

	/* A fully recorded native buffer becomes executable only on successful End. */
	command->state = VULKAN_COMMAND_EXECUTABLE;

	/* Succeeded: the caller may submit this complete standard command buffer. */
	return VK_SUCCESS;
}

/*
 * Resets one native command buffer and clears its retained local recording error.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkResetCommandBuffer(
	VkCommandBuffer commandBuffer,
	VkCommandBufferResetFlags flags)
{
	struct VkCommandBuffer_T *command;
	VkCommandBufferResetFlags pending;

	/*
	 * The native reset, with the requested resource-release behaviour,
	 * waits for the next Begin and travels at its head (only Begin may
	 * follow a reset command buffer); a failure only the renderer sees is
	 * reported where Begin's is.  Two resets in a row release resources
	 * when either asked to.
	 */
	command = (struct VkCommandBuffer_T *)commandBuffer;
	command_sent_wait(command);
	pending = 0U;
	if (command->reset_pending != VK_FALSE)
		pending = command->reset_flags;

	/* Release-resources returns the local callback storage now. */
	if (flags & VK_COMMAND_BUFFER_RESET_RELEASE_RESOURCES_BIT)
		command_buffer_release(&command->object);

	/* The local initial state, and the native reset left for Begin. */
	command_buffer_initial(command);
	command->reset_pending = VK_TRUE;
	command->reset_flags = pending | flags;

	/* Succeeded: this command buffer may be recorded again under its pool's normal rules. */
	return VK_SUCCESS;
}

/*
 * Starts one record of a command kept outside this file (video coding and
 * native kernels) with the ordinary recording framing.
 */
VkBool32
vulkan_command_record_begin(
	struct VkCommandBuffer_T *command,
	struct vulkan_writer *writer,
	uint32_t opcode)
{
	VkBool32 active;

	/* Applies the same state and earlier-failure checks as every vkCmd* call. */
	active = command_record_begin(command, writer, opcode);
	if (!active)
		return VK_FALSE;

	/* Succeeded: the caller appends the command's arguments. */
	return VK_TRUE;
}

/*
 * Retains one complete record, started by vulkan_command_record_begin, in its
 * command buffer.
 */
void
vulkan_command_record_finish(
	struct VkCommandBuffer_T *command,
	struct vulkan_writer *writer)
{
	/* Appends or flushes the record exactly as an ordinary command is. */
	command_record_finish(command, writer);

	/* Succeeded: the record is kept or its failure is latched on the command buffer. */
	return;
}

/*
 * Writes a command buffer's recording whose End waits for its submission
 * ahead of the submission attempt serial, once, and counts the replies it
 * asks for.  A recording that would grow the transaction past one batch
 * is sent alone first (its failure is the command buffer's, which the
 * submission then reports).
 */
VkResult
vulkan_command_pending_write(
	struct VkCommandBuffer_T *command,
	struct vulkan_writer *writer,
	uint64_t serial,
	uint32_t *replies)
{
	size_t limit;
	VkResult status;

	/* Only an End still waiting, and only once in this attempt. */
	if (command->end_pending == VK_FALSE)
		return VK_SUCCESS;
	if (command->end_serial == serial)
		return VK_SUCCESS;

	/* A transaction past one batch: this recording travels alone, now. */
	limit = command_batch_limit(command);
	if (writer->bytes + command->recording.bytes > limit) {
		status = command_pending_send(command);
		if (status != VK_SUCCESS) {
			command->error = status;
			command->state = VULKAN_COMMAND_INVALID;
		}

		/* Succeeded: the recording travelled, or its failure waits on the command buffer. */
		return VK_SUCCESS;
	}

	/*
	 * The recording, End included, and the replies of its head and End;
	 * the writer grown once, with room for the submission after it.
	 */
	vulkan_writer_reserve(writer, command->recording.bytes + COMMAND_PENDING_SLACK);
	vulkan_write_bytes(writer, command->recording.data, command->recording.bytes);
	command->end_serial = serial;
	*replies += command->head_replies + 1U;

	/* Succeeded: the recording goes with the submission's transaction. */
	return writer->error;
}

/*
 * Reads the replies of a recording written ahead of the submission
 * attempt serial, which ran: the head's, then End's.  The recording has
 * travelled whatever they say; a failure makes the command buffer
 * invalid and is returned.
 */
VkResult
vulkan_command_pending_read(
	struct VkCommandBuffer_T *command,
	struct vulkan_reader *reader,
	uint64_t serial)
{
	uint32_t expected;
	uint32_t opcode;
	uint32_t index;
	VkResult status;
	VkResult result;

	/* Only a recording this attempt wrote, read once. */
	if (command->end_pending == VK_FALSE)
		return VK_SUCCESS;
	if (command->end_serial != serial)
		return VK_SUCCESS;

	/* Each reply in the order its command lay: its opcode, then its result; the first failure is kept. */
	result = VK_SUCCESS;
	for (index = 0U; index <= command->head_replies; index++) {
		expected = GPU_OP_END_COMMAND_BUFFER;
		if (index < command->head_replies)
			expected = command->head_opcodes[index];
		opcode = vulkan_read_u32(reader);
		if (reader->error != VK_SUCCESS || opcode != expected) {
			reader->error = VK_ERROR_DEVICE_LOST;
			break;
		}
		status = vulkan_read_result(reader);
		if (result == VK_SUCCESS)
			result = status;
		if (reader->error != VK_SUCCESS)
			break;
	}

	/* The recording has travelled. */
	command->end_pending = VK_FALSE;
	command->recording.bytes = 0;
	command->head_bytes = 0;
	command->head_replies = 0;
	if (reader->error != VK_SUCCESS)
		result = reader->error;

	/* A failure the renderer saw makes the command buffer invalid. */
	if (result != VK_SUCCESS) {
		command->error = result;
		command->state = VULKAN_COMMAND_INVALID;
		return result;
	}

	/* Succeeded: the native command buffer ended executable. */
	return VK_SUCCESS;
}

/*
 * Gives the recording thread the replies of a recording written ahead of
 * the submission attempt serial: their opcodes go to expected, the head's
 * then End's, and the recording has travelled.  A failure the renderer
 * sees loses the context there, so the command buffer keeps no mark of it.
 */
uint32_t
vulkan_command_pending_handoff(
	struct VkCommandBuffer_T *command,
	uint64_t serial,
	uint32_t *expected)
{
	uint32_t count;
	uint32_t index;

	/* Only a recording this attempt wrote, once. */
	if (command->end_pending == VK_FALSE)
		return 0U;
	if (command->end_serial != serial)
		return 0U;

	/* The replies in the order their commands lie. */
	count = 0U;
	for (index = 0U; index < command->head_replies; index++)
		expected[count++] = command->head_opcodes[index];
	expected[count++] = GPU_OP_END_COMMAND_BUFFER;

	/* The recording has travelled. */
	command->end_pending = VK_FALSE;
	command->recording.bytes = 0;
	command->head_bytes = 0;
	command->head_replies = 0;

	/* Succeeded: the thread reads these replies. */
	return count;
}

/*
 * Marks a recording written ahead of the submission attempt serial whose
 * transaction the executor turned down: the recording has travelled (its
 * head and End ran before the refused submission), and the command buffer
 * is invalid with result, which the submission returns.  Which of the
 * submission's recordings failed is not said, so each is marked; only
 * Begin (or a reset) follows an invalid command buffer.
 */
void
vulkan_command_pending_refused(
	struct VkCommandBuffer_T *command,
	uint64_t serial,
	VkResult result)
{
	/* Only a recording this attempt wrote, once. */
	if (command->end_pending == VK_FALSE)
		return;
	if (command->end_serial != serial)
		return;

	/* The recording has travelled. */
	command->end_pending = VK_FALSE;
	command->recording.bytes = 0;
	command->head_bytes = 0;
	command->head_replies = 0;

	/* The refusal makes the command buffer invalid. */
	command->error = result;
	command->state = VULKAN_COMMAND_INVALID;

	/* Succeeded: the command buffer holds the refusal. */
	return;
}

#include "commands-generated.inc"

/*
 * Records vkCmdDispatchBase.  A dispatch from the base 0 is an ordinary
 * dispatch, which every renderer runs; another base goes to the renderer as
 * its own command (only a device that names Vulkan 1.1 offers it).
 */
VKAPI_ATTR void VKAPI_CALL
vkCmdDispatchBase(
	VkCommandBuffer commandBuffer,
	uint32_t baseGroupX,
	uint32_t baseGroupY,
	uint32_t baseGroupZ,
	uint32_t groupCountX,
	uint32_t groupCountY,
	uint32_t groupCountZ)
{
	struct VkCommandBuffer_T *command;
	struct vulkan_writer writer;
	VkBool32 active;

	/* The base 0: the dispatch every renderer knows. */
	if (baseGroupX == 0 && baseGroupY == 0 && baseGroupZ == 0) {
		vkCmdDispatch(commandBuffer, groupCountX, groupCountY, groupCountZ);
		return;
	}

	/* Preserves the first recording failure for vkEndCommandBuffer to report. */
	command = (struct VkCommandBuffer_T *)commandBuffer;
	active = command_record_begin(command, &writer, GPU_OP_CMD_DISPATCH_BASE);
	if (!active)
		return;

	/* A native kernel takes vkCmdDispatchNativeZEDBSD alone, as for vkCmdDispatch. */
	if (command->native_bound.native != VK_FALSE) {
		writer.error = VK_ERROR_INITIALIZATION_FAILED;
		command_record_finish(command, &writer);
		return;
	}

	/* The base, then the counts. */
	vulkan_record_u32(&writer, baseGroupX);
	vulkan_record_u32(&writer, baseGroupY);
	vulkan_record_u32(&writer, baseGroupZ);
	vulkan_record_u32(&writer, groupCountX);
	vulkan_record_u32(&writer, groupCountY);
	vulkan_record_u32(&writer, groupCountZ);

	/* Retain this complete command independently of caller pointer lifetimes. */
	command_record_finish(command, &writer);

	/* Succeeded: the command is recorded or its first error is retained by the command buffer. */
	return;
}

/*
 * Records vkCmdDrawIndirectCount, which the renderer runs (only a device
 * whose renderer reports drawIndirectCount offers it).
 */
VKAPI_ATTR void VKAPI_CALL
vkCmdDrawIndirectCount(
	VkCommandBuffer commandBuffer,
	VkBuffer buffer,
	VkDeviceSize offset,
	VkBuffer countBuffer,
	VkDeviceSize countBufferOffset,
	uint32_t maxDrawCount,
	uint32_t stride)
{
	/* The renderer's command. */
	command_draw_indirect_count(commandBuffer, GPU_OP_CMD_DRAW_INDIRECT_COUNT, buffer, offset, countBuffer, countBufferOffset, maxDrawCount, stride);
}

/*
 * Records vkCmdDrawIndexedIndirectCount, which the renderer runs (only a
 * device whose renderer reports drawIndirectCount offers it).
 */
VKAPI_ATTR void VKAPI_CALL
vkCmdDrawIndexedIndirectCount(
	VkCommandBuffer commandBuffer,
	VkBuffer buffer,
	VkDeviceSize offset,
	VkBuffer countBuffer,
	VkDeviceSize countBufferOffset,
	uint32_t maxDrawCount,
	uint32_t stride)
{
	/* The renderer's command. */
	command_draw_indirect_count(commandBuffer, GPU_OP_CMD_DRAW_INDEXED_INDIRECT_COUNT, buffer, offset, countBuffer, countBufferOffset, maxDrawCount, stride);
}

/*
 * Sets the device mask of a command buffer.  The device group has one
 * device, whose mask is 1, so every valid mask is the one already in force.
 */
VKAPI_ATTR void VKAPI_CALL
vkCmdSetDeviceMask(
	VkCommandBuffer commandBuffer,
	uint32_t deviceMask)
{
	/* Nothing changes on a group of one device. */
	(void)commandBuffer;
	(void)deviceMask;

	/* Succeeded: the mask in force is the only one. */
	return;
}

/*
 * Starts one ordinary recording call without losing an earlier encoding
 * failure.  The record is encoded straight after the recording's bytes:
 * the writer takes the recording's storage over until
 * command_record_finish() gives it back, which every call that started
 * one does.
 */
static VkBool32
command_record_begin(
	struct VkCommandBuffer_T *command,
	struct vulkan_writer *writer,
	uint32_t opcode)
{
	/* Later void calls cannot clear or hide an earlier command-buffer failure. */
	if (command->error != VK_SUCCESS)
		return VK_FALSE;

	/* Invalid recording state never submits a command to an unrelated native operation. */
	if (command->state != VULKAN_COMMAND_RECORDING) {
		command->error = VK_ERROR_INITIALIZATION_FAILED;
		command->state = VULKAN_COMMAND_INVALID;
		return VK_FALSE;
	}

	/* The recording's storage, its policy and the renderer's native memory type, the record from its end. */
	*writer = command->recording;
	writer->opcode = opcode;
	writer->error = VK_SUCCESS;
	if (command->object.context != NULL)
		writer->external_memory_type = command->object.context->external_memory_type;
	command->record_start = writer->bytes;
	vulkan_record_u32(writer, opcode);
	vulkan_record_u32(writer, 0);
	vulkan_record_u64(writer, command->object.wire_id);

	/* Succeeded: typed argument encoders may append to this recording operation. */
	return VK_TRUE;
}

/*
 * Keeps a complete no-reply record and bounds storage at record
 * boundaries: the recording's storage comes back from the writer, a
 * record that did not encode is cut off, the prefix before a record that
 * would cross the soft limit is decoded first, and a single record over
 * the limit is decoded alone.
 */
static void
command_record_finish(
	struct VkCommandBuffer_T *command,
	struct vulkan_writer *writer)
{
	struct vulkan_reader reader;
	size_t limit;
	size_t start;
	size_t length;
	VkResult status;

	/* The storage, possibly grown, is the recording's again; the record is what follows its start. */
	status = writer->error;
	start = command->record_start;
	command->recording = *writer;
	command->recording.error = VK_SUCCESS;
	memset(writer, 0, sizeof(*writer));
	length = command->recording.bytes - start;
	if (status != VK_SUCCESS)
		command->recording.bytes = start;

	/* The library's own secondary command buffer keeps every record, and where it starts. */
	if (command->local) {
		if (status == VK_SUCCESS)
			status = command_record_start(command, start);
		if (status != VK_SUCCESS) {
			command->recording.bytes = start;
			command->error = status;
			command->state = VULKAN_COMMAND_INVALID;
		}
		return;
	}

	/* Leave space for the final result-bearing End record. */
	limit = command_batch_limit(command);

	/* An unusably small backend cannot retain one complete record and End. */
	if (status == VK_SUCCESS) {
		if (limit < 16) {
			status = VK_ERROR_OUT_OF_DEVICE_MEMORY;
			command->recording.bytes = start;
		} else {
			limit -= 16;
		}
	}

	/* The complete prefix before this record goes (to the recording thread) when the two would cross the soft limit. */
	if (status == VK_SUCCESS && start != 0 && command->recording.bytes > limit)
		status = command_send_later(command, start, length);

	/* A single record over the limit is decoded alone through the existing external-stream transport, after the batches before it. */
	if (status == VK_SUCCESS && length > limit) {
		command_sent_wait(command);
		status = command->error;
	}
	if (status == VK_SUCCESS && length > limit) {
		status = vulkan_context_execute(command->object.context, &command->recording, 0, &reader);
		status = vulkan_reply_finish(command->object.context, &reader, status);
		command->recording.bytes = 0;
	}

	/* A failure is latched on the command buffer. */
	if (status != VK_SUCCESS) {
		command->error = status;
		command->state = VULKAN_COMMAND_INVALID;
		return;
	}

	/* Succeeded: recording is owned locally or its complete prefix was decoded. */
	return;
}

/*
 * Puts one more reply-asking command at the recording's head (its header
 * now; the caller writes its body).
 */
static void
command_head_add(
	struct VkCommandBuffer_T *command,
	uint32_t opcode)
{
	/* The header asks for a reply, which the head's sending reads. */
	vulkan_write_u32(&command->recording, opcode);
	vulkan_write_u32(&command->recording, GPU_OP_FLAG_REPLY);
	command->head_opcodes[command->head_replies] = opcode;
	command->head_replies++;

	/* Succeeded: the command is at the head. */
	return;
}

/*
 * Sends the recording's first bytes in one transaction and reads the
 * replies they ask for: the head's, while it has not travelled, then
 * last's (an opcode, or 0 for none).  Returns the first failure.
 */
static VkResult
command_send(
	struct VkCommandBuffer_T *command,
	size_t bytes,
	uint32_t last)
{
	struct vulkan_context *context;
	struct vulkan_writer part;
	struct vulkan_reader reader;
	uint32_t expected[3];
	uint32_t count;
	uint32_t index;
	VkResult status;
	VkResult result;

	/* The replies in the order their commands lie. */
	context = command->object.context;
	count = 0U;
	for (index = 0U; index < command->head_replies; index++)
		expected[count++] = command->head_opcodes[index];
	if (last != 0U)
		expected[count++] = last;

	/* The bytes, timed under the first command that answers. */
	part = command->recording;
	part.bytes = bytes;
	part.error = VK_SUCCESS;
	if (count != 0U)
		part.opcode = expected[0];
	status = vulkan_context_execute(context, &part, (size_t)count * 8U, &reader);

	/* The head has travelled whatever the result. */
	command->head_replies = 0U;
	command->head_bytes = 0U;

	/* The replies, in order. */
	result = command_replies(context, &reader, status, expected, count);
	if (result != VK_SUCCESS)
		return result;

	/* Succeeded: the bytes ran and every answering command succeeded. */
	return VK_SUCCESS;
}

/*
 * Reads the replies of a transaction that ran with status: each its own
 * opcode (expected, count of them), then its result.  Returns the
 * transport's failure, else the first answering command's failure.
 */
static VkResult
command_replies(
	struct vulkan_context *context,
	struct vulkan_reader *reader,
	VkResult status,
	const uint32_t *expected,
	uint32_t count)
{
	uint32_t index;
	uint32_t opcode;
	VkResult result;

	/* Each reply: its own opcode, then its result; the first failure is kept. */
	result = VK_SUCCESS;
	for (index = 0U; status == VK_SUCCESS && index < count; index++) {
		opcode = vulkan_read_u32(reader);
		if (reader->error != VK_SUCCESS || opcode != expected[index]) {
			reader->error = VK_ERROR_DEVICE_LOST;
			vulkan_context_error(context, VK_ERROR_DEVICE_LOST);
			break;
		}
		status = vulkan_read_result(reader);
		if (status == VK_ERROR_DEVICE_LOST)
			vulkan_context_error(context, VK_ERROR_DEVICE_LOST);
		if (result == VK_SUCCESS)
			result = status;
		status = VK_SUCCESS;
		if (reader->error != VK_SUCCESS)
			break;
	}
	status = vulkan_reply_finish(context, reader, status);
	if (status != VK_SUCCESS)
		return status;

	/* Reports the first answering command's failure, or success. */
	return result;
}

/*
 * Hands the recording's complete prefix (start bytes, the head's replies
 * with it) to the recording thread and keeps recording into a place of
 * its own, the record after the prefix (length bytes) moved there first.
 * Without the thread the prefix is sent now, as before.  Returns the
 * failure of a prefix sent now, or of the move.
 */
static VkResult
command_send_later(
	struct VkCommandBuffer_T *command,
	size_t start,
	size_t length)
{
	struct vulkan_recording_batch *batch;
	struct vulkan_writer spare;
	uint32_t index;
	VkResult status;
	VkBool32 running;

	/* Starts the recording thread once; without it the prefix is sent here. */
	running = vulkan_sender_running();
	if (running == VK_FALSE) {
		status = command_send(command, start, 0U);
		if (status != VK_SUCCESS) {
			command->recording.bytes = 0;
			return status;
		}
		memmove(command->recording.data, command->recording.data + start, length);
		command->recording.bytes = length;

		/* Succeeded: the prefix ran and the record moved to the front. */
		return VK_SUCCESS;
	}

	/* The next place, once the thread has sent what it held. */
	batch = &command->batches[command->batch_next];
	vulkan_sender_lock();

	/* Waits while the thread still sends the batch this place held. */
	while (batch->item.waiting != VK_FALSE)
		vulkan_sender_wait_locked();

	vulkan_sender_unlock();

	/*
	 * The prefix goes to the place, which gives its storage (kept from an
	 * earlier batch, or none yet) to the recording; the record is put at
	 * the recording's start.
	 */
	spare = batch->part;
	batch->part = command->recording;
	batch->part.bytes = start;
	batch->part.error = VK_SUCCESS;
	command->recording = spare;
	command->recording.allocator = command->object.allocator;
	command->recording.scope = VK_SYSTEM_ALLOCATION_SCOPE_OBJECT;
	command->recording.opcode = batch->part.opcode;
	command->recording.external_memory_type = batch->part.external_memory_type;
	command->recording.bytes = 0;
	command->recording.error = VK_SUCCESS;
	vulkan_write_bytes(&command->recording, batch->part.data + start, length);
	status = command->recording.error;
	if (status != VK_SUCCESS) {
		command->recording.bytes = 0;
		command->recording.error = VK_SUCCESS;
		return status;
	}

	/* The replies the head asks for travel with the prefix; the head has travelled. */
	batch->command = command;
	batch->count = command->head_replies;
	for (index = 0U; index < command->head_replies; index++)
		batch->expected[index] = command->head_opcodes[index];
	command->head_replies = 0U;
	command->head_bytes = 0U;

	/* Queued last: the thread sends pieces in the order they were handed over. */
	batch->item.send = command_batch_send;
	batch->item.sent = command_batch_sent;
	vulkan_sender_lock();

	command->sent_pending++;
	vulkan_sender_queue_locked(&batch->item);

	vulkan_sender_unlock();

	command->batch_next = (command->batch_next + 1U) % VULKAN_RECORDING_BATCHES;

	/* Succeeded: the prefix is the thread's to send. */
	return VK_SUCCESS;
}

/*
 * Waits until the recording thread has sent every batch of a command
 * buffer, and makes the first failure they met the command buffer's.
 */
static void
command_sent_wait(
	struct VkCommandBuffer_T *command)
{
	VkResult failure;
	VkBool32 running;

	/* Nothing was ever handed over (a forked child sends its batches itself). */
	running = vulkan_sender_started();
	if (running == VK_FALSE)
		return;

	/* The batches sent, their failure taken. */
	vulkan_sender_lock();

	/* Waits while any batch of the command buffer is still to be sent. */
	while (command->sent_pending != 0U)
		vulkan_sender_wait_locked();
	failure = command->sent_error;
	command->sent_error = VK_SUCCESS;

	vulkan_sender_unlock();

	/* A batch the renderer refused makes the recording invalid. */
	if (failure != VK_SUCCESS && command->error == VK_SUCCESS) {
		command->error = failure;
		command->state = VULKAN_COMMAND_INVALID;
	}
}

/* Waits until the recording thread has sent the batches of every command buffer of a pool. */
static void
command_pool_sent_wait(
	struct vulkan_command_pool *pool)
{
	struct vulkan_object *child;

	/* Each command buffer of the pool (the application keeps the pool to this thread). */
	for (child = pool->object.first_child; child != NULL; child = child->next_sibling)
		command_sent_wait((struct VkCommandBuffer_T *)child);
}

/* Sends a batch on the recording thread: its transaction and its head's replies. */
static VkResult
command_batch_send(
	struct vulkan_sender_item *item)
{
	struct vulkan_recording_batch *batch;
	struct vulkan_context *context;
	struct vulkan_reader reader;
	VkResult status;

	/* The batch's transaction, timed under the first command that answers. */
	batch = (struct vulkan_recording_batch *)item;
	context = batch->command->object.context;
	if (batch->count != 0U)
		batch->part.opcode = batch->expected[0];
	status = vulkan_context_execute(context, &batch->part, (size_t)batch->count * 8U, &reader);
	status = command_replies(context, &reader, status, batch->expected, batch->count);

	/* Succeeded or not, the result is the command buffer's. */
	return status;
}

/* Makes a sent batch's failure its command buffer's; the recording thread's lock is held. */
static void
command_batch_sent(
	struct vulkan_sender_item *item,
	VkResult status)
{
	struct vulkan_recording_batch *batch;
	struct VkCommandBuffer_T *command;

	/* The first failure stays for the next Begin, End or reset; one batch fewer is pending. */
	batch = (struct vulkan_recording_batch *)item;
	command = batch->command;
	if (status != VK_SUCCESS && command->sent_error == VK_SUCCESS)
		command->sent_error = status;
	command->sent_pending--;

	/* Succeeded: the place is free again. */
	return;
}

/* The bytes one transaction of a command buffer's recording may carry. */
static size_t
command_batch_limit(
	struct VkCommandBuffer_T *command)
{
	size_t limit;

	/* One batch, or less when the backend's resources are smaller. */
	limit = VULKAN_RECORDING_BATCH_BYTES;
	if (command->object.context->max_resource_bytes != 0) {
		if (command->object.context->max_resource_bytes < limit)
			limit = (size_t)command->object.context->max_resource_bytes;
	}

	/* Succeeded: the limit is known. */
	return limit;
}

/*
 * Sends a recording whose End waits for a submission in its own
 * transaction, with the head's and End's replies; it has travelled
 * whatever the result.  Returns the first failure.
 */
static VkResult
command_pending_send(
	struct VkCommandBuffer_T *command)
{
	VkResult status;

	/* The recording, End included, and the replies it asks for. */
	status = command_send(command, command->recording.bytes, GPU_OP_END_COMMAND_BUFFER);

	/* The recording has travelled. */
	command->end_pending = VK_FALSE;
	command->recording.bytes = 0;
	command->head_bytes = 0;
	command->head_replies = 0;
	if (status != VK_SUCCESS)
		return status;

	/* Succeeded: the native command buffer ended executable. */
	return VK_SUCCESS;
}

/* Releases retained bytes through the command's effective destruction policy. */
static void
command_buffer_release(
	struct vulkan_object *object)
{
	struct VkCommandBuffer_T *command;
	uint32_t index;

	/* The batches still being sent first; parent destruction may supply compatible callbacks with new user data. */
	command = (struct VkCommandBuffer_T *)object;
	command_sent_wait(command);

	/* The storage each batch's place kept. */
	for (index = 0U; index < VULKAN_RECORDING_BATCHES; index++) {
		command->batches[index].part.allocator = object->allocator;
		vulkan_writer_finish(&command->batches[index].part);
	}

	/* The framebuffers the recording made. */
	command_framebuffers_release(command);

	/* Where the records start, and the event actions. */
	free(command->record_starts);
	command->record_starts = NULL;
	command->record_count = 0U;
	command->record_capacity = 0U;
	free(command->events);
	command->events = NULL;
	command->event_count = 0U;
	command->event_capacity = 0U;
	free(command->pass_clears);
	command->pass_clears = NULL;
	command->pass_clear_count = 0U;
	command->pass_clear_capacity = 0U;

	/* The recording's own storage. */
	command->recording.allocator = object->allocator;
	vulkan_writer_finish(&command->recording);
	command->recording.allocator = object->allocator;
	command->recording.scope = VK_SYSTEM_ALLOCATION_SCOPE_OBJECT;

	/* Succeeded: no separately allocated recording storage remains owned. */
	return;
}

/* Encodes a color union by preserving its bits through the protocol's unsigned variant. */
static void
command_encode_color(
	struct vulkan_writer *writer,
	const VkClearColorValue *color)
{
	uint32_t words[4];
	uint32_t index;

	/* A bit-preserving copy supports float, signed, and unsigned clear values equally. */
	memcpy(words, color, sizeof(words));
	vulkan_write_u32(writer, 2);
	vulkan_write_u64(writer, 4);
	for (index = 0; index < 4; index++) {
		vulkan_write_u32(writer, words[index]);
	}

	/* Succeeded: native format interpretation sees the application's exact clear-value bits. */
	return;
}

/* Encodes only the depth/stencil members used by the requested clear subresource aspects. */
static void
command_encode_depth_ranges(
	struct vulkan_writer *writer,
	const VkClearDepthStencilValue *clear,
	uint32_t count,
	const VkImageSubresourceRange *ranges)
{
	VkImageAspectFlags aspects;
	float depth;
	uint32_t stencil;
	uint32_t index;

	/* Derives active union members from the complete standard subresource-range list. */
	aspects = 0;
	for (index = 0; index < count; index++) {
		aspects |= ranges[index].aspectMask;
	}

	/* Ignored clear members use deterministic values without reading application storage. */
	depth = 0.0f;
	stencil = 0;
	if (aspects & VK_IMAGE_ASPECT_DEPTH_BIT)
		depth = clear->depth;

	/* A stencil-only clear never requires a readable depth member. */
	if (aspects & VK_IMAGE_ASPECT_STENCIL_BIT)
		stencil = clear->stencil;

	/* These fields belong to VkClearDepthStencilValue directly, with no outer union tag. */
	vulkan_write_float(writer, depth);
	vulkan_write_u32(writer, stencil);

	/* Succeeded: only the aspects actually selected by the command affect native clear input. */
	return;
}

/* Selects the correct tagged clear-value payload from a standard clear attachment's aspects. */
static void
command_encode_clear_attachment(
	struct vulkan_writer *writer,
	const VkClearAttachment *attachment)
{
	float depth;
	uint32_t stencil;

	/* Color clears retain their attachment index and full bit-preserving color union. */
	vulkan_write_u32(writer, attachment->aspectMask);
	if (attachment->aspectMask & VK_IMAGE_ASPECT_COLOR_BIT) {
		vulkan_write_u32(writer, attachment->colorAttachment);
		vulkan_write_u32(writer, 0);
		command_encode_color(writer, &attachment->clearValue.color);
		return;
	}

	/* The color attachment index is ignored for a depth/stencil clear. */
	vulkan_write_u32(writer, 0);
	vulkan_write_u32(writer, 1);
	depth = 0.0f;
	stencil = 0;
	if (attachment->aspectMask & VK_IMAGE_ASPECT_DEPTH_BIT)
		depth = attachment->clearValue.depthStencil.depth;

	/* A depth-only attachment does not supply a meaningful stencil member. */
	if (attachment->aspectMask & VK_IMAGE_ASPECT_STENCIL_BIT)
		stencil = attachment->clearValue.depthStencil.stencil;

	/* Encodes the active depth/stencil members without reading ignored color-union bytes. */
	vulkan_write_float(writer, depth);
	vulkan_write_u32(writer, stencil);

	/* Succeeded: the native attachment clear has a type-correct tagged payload. */
	return;
}

/*
 * Encodes render-pass begin using attachment metadata to interpret only
 * meaningful clear values.  An imageless framebuffer is begun as the
 * renderer's framebuffer of the views named now, which the recording keeps.
 * A render pass the library split is begun as its first part, and moving
 * to the next subpass begins the next part (pass_moving): with the
 * framebuffer of that part and the clear values of its attachments.
 */
static void
command_encode_render_begin(
	struct VkCommandBuffer_T *command,
	struct vulkan_writer *writer,
	const VkRenderPassBeginInfo *info)
{
	struct vulkan_command_framebuffer *entry;
	const VkAttachmentDescription *attachment;
	const VkClearValue *clear;
	const uint32_t *members;
	VkRenderPass original;
	VkFramebuffer framebuffer;
	VkBool32 split;
	VkBool32 made;
	VkResult status;
	uint32_t subpass;
	uint32_t count;
	uint32_t index;
	uint32_t item;

	/* The next part of the render pass begun, which is kept. */
	if (command->pass_moving) {
		original = command->pass_begun;
		subpass = command->pass_subpass;
		framebuffer = vulkan_framebuffer_part(command->pass_framebuffer, subpass);
		status = VK_SUCCESS;
		made = VK_FALSE;
	} else {
		/* The framebuffer to begin with, kept by the recording when it is made for it. */
		original = info->renderPass;
		subpass = 0U;
		status = vulkan_framebuffer_for_begin(command->pool->device, info, &framebuffer, &made);
	}
	if (status == VK_SUCCESS && made) {
		entry = malloc(sizeof(*entry));
		if (entry == NULL) {
			vulkan_framebuffer_release(command->pool->device, framebuffer);
			status = VK_ERROR_OUT_OF_HOST_MEMORY;
		} else {
			entry->framebuffer = framebuffer;
			entry->next = command->framebuffers;
			command->framebuffers = entry;
		}
	}
	if (status != VK_SUCCESS && writer->error == VK_SUCCESS)
		writer->error = status;

	/* What moving to the next subpass of a render pass the library split begins again with. */
	if (status == VK_SUCCESS && command->object.context->native && !command->pass_moving)
		command_pass_keep(command, info, framebuffer);

	/* The attachments of the part begun, of a render pass the library split; else all. */
	split = vulkan_render_pass_members(original, subpass, &members, &count);
	if (!split)
		count = info->clearValueCount;

	/* Preserves the standard render area and ordinary object identities in protocol order. */
	vulkan_write_u32(writer, info->sType);
	vulkan_write_u64(writer, 0);
	vulkan_encode_handle(writer, (uint64_t)info->renderPass);
	vulkan_encode_handle(writer, (uint64_t)framebuffer);
	vulkan_encode_VkRect2D(writer, &info->renderArea);
	vulkan_write_u32(writer, count);
	vulkan_write_u64(writer, count);

	/* A valid begin may contain ignored clear entries beyond the last clear attachment. */
	for (index = 0;
	     index < count && writer->error == VK_SUCCESS;
	     index++) {
		item = split ? members[index] : index;
		attachment = vulkan_render_pass_attachment(original, item);
		clear = NULL;

		/* Defers caller clear storage access until a real attachment can make it meaningful. */
		if (attachment != NULL && item < info->clearValueCount)
			clear = &info->pClearValues[item];
		command_encode_render_clear(writer, attachment, clear);
	}

	/* Succeeded: native clear decoding does not depend on unused or uninitialized union members. */
	return;
}

/* Encodes a render-pass attachment's active color/depth/stencil clear union. */
static void
command_encode_render_clear(
	struct vulkan_writer *writer,
	const VkAttachmentDescription *attachment,
	const VkClearValue *clear)
{
	VkClearColorValue empty;
	VkBool32 depth_format;
	VkBool32 stencil_format;
	float depth;
	uint32_t stencil;

	/* Unknown or ignored attachment entries have no application clear-value contents to read. */
	memset(&empty, 0, sizeof(empty));
	if (attachment == NULL) {
		vulkan_write_u32(writer, 0);
		command_encode_color(writer, &empty);
		return;
	}

	/* Classifies only standard depth/stencil formats; every other valid format is color. */
	depth_format = VK_FALSE;
	stencil_format = VK_FALSE;
	switch (attachment->format) {
	case VK_FORMAT_D16_UNORM:
	case VK_FORMAT_X8_D24_UNORM_PACK32:
	case VK_FORMAT_D32_SFLOAT:
		depth_format = VK_TRUE;
		break;
	case VK_FORMAT_S8_UINT:
		stencil_format = VK_TRUE;
		break;
	case VK_FORMAT_D16_UNORM_S8_UINT:
	case VK_FORMAT_D24_UNORM_S8_UINT:
	case VK_FORMAT_D32_SFLOAT_S8_UINT:
		depth_format = VK_TRUE;
		stencil_format = VK_TRUE;
		break;
	default:
		break;
	}

	/* Color attachment load operations determine whether its union value is meaningful. */
	if (!depth_format && !stencil_format) {
		vulkan_write_u32(writer, 0);

		/* Reads the color union only when this attachment will actually clear. */
		if (attachment->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) {
			command_encode_color(writer, &clear->color);
		} else {
			command_encode_color(writer, &empty);
		}

		/* Succeeded: this color attachment needs no depth or stencil payload. */
		return;
	}

	/* Each depth/stencil aspect has its own independent load-operation selection. */
	depth = 0.0f;
	stencil = 0;
	if (depth_format && attachment->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR)
		depth = clear->depthStencil.depth;

	/* Stencil load selection is independent of the depth aspect in combined formats. */
	if (stencil_format && attachment->stencilLoadOp == VK_ATTACHMENT_LOAD_OP_CLEAR)
		stencil = clear->depthStencil.stencil;

	/* The depth/stencil branch contains no color-array tag or unused color words. */
	vulkan_write_u32(writer, 1);
	vulkan_write_float(writer, depth);
	vulkan_write_u32(writer, stencil);

	/* Succeeded: every native clear member corresponds to an actual CLEAR load operation. */
	return;
}

/* Releases an unexposed allocation batch without issuing a native command. */
static void
command_buffers_local_free(
	uint32_t count,
	VkCommandBuffer *buffers)
{
	struct VkCommandBuffer_T *command;
	uint32_t index;

	/* Unallocated or already-null private slots have no local object ownership. */
	for (index = 0; index < count; index++) {
		command = (struct VkCommandBuffer_T *)buffers[index];
		if (command != NULL)
			vulkan_object_free(&command->object);
	}

	/* Succeeded: no unpublished command buffer remains allocated in the failed batch. */
	return;
}

/* Applies the local state guaranteed by a successful native allocation or reset. */
static void
command_buffer_initial(
	struct VkCommandBuffer_T *command)
{
	/* Batches still being sent belong to the discarded recording; they are sent first. */
	command_sent_wait(command);

	/* Recording errors belong to the discarded old recording and cannot survive a successful reset. */
	command->recording.bytes = 0;
	command->recording.error = VK_SUCCESS;
	command->head_bytes = 0;
	command->head_replies = 0;
	command->reset_pending = VK_FALSE;
	command->end_pending = VK_FALSE;
	command->record_count = 0U;
	command->event_count = 0U;
	command->error = VK_SUCCESS;
	command->state = VULKAN_COMMAND_INITIAL;
	command->native_bound.native = VK_FALSE;

	/* The discarded recording's swapchain-image writes are never submitted. */
	vulkan_content_clear(command);

	/* The framebuffers the discarded recording made. */
	command_framebuffers_release(command);

	/* Succeeded: this command buffer is ready for a fresh standard Begin operation. */
	return;
}

/* Destroys the framebuffers a recording made for imageless framebuffers. */
static void
command_framebuffers_release(
	struct VkCommandBuffer_T *command)
{
	struct vulkan_command_framebuffer *entry;

	/* Each, newest first. */
	while (command->framebuffers != NULL) {
		entry = command->framebuffers;
		command->framebuffers = entry->next;
		vulkan_framebuffer_release(command->pool->device, entry->framebuffer);
		free(entry);
	}
}

/* Records one of the indirect draws whose count the renderer reads from a buffer. */
static void
command_draw_indirect_count(
	VkCommandBuffer commandBuffer,
	uint32_t opcode,
	VkBuffer buffer,
	VkDeviceSize offset,
	VkBuffer countBuffer,
	VkDeviceSize countBufferOffset,
	uint32_t maxDrawCount,
	uint32_t stride)
{
	struct VkCommandBuffer_T *command;
	struct vulkan_writer writer;
	VkBool32 active;

	/* Preserves the first recording failure for vkEndCommandBuffer to report. */
	command = (struct VkCommandBuffer_T *)commandBuffer;
	active = command_record_begin(command, &writer, opcode);
	if (!active)
		return;

	/* The draws' buffer, the count's buffer, the most draws and their stride. */
	vulkan_record_handle(&writer, (uint64_t)buffer);
	vulkan_record_u64(&writer, offset);
	vulkan_record_handle(&writer, (uint64_t)countBuffer);
	vulkan_record_u64(&writer, countBufferOffset);
	vulkan_record_u32(&writer, maxDrawCount);
	vulkan_record_u32(&writer, stride);

	/* Retain this complete command independently of caller pointer lifetimes. */
	command_record_finish(command, &writer);
}

/*
 * Allocates a batch's command buffers in the renderer: the pool, the level
 * and the output identities (the local objects of buffers, already
 * reserved).
 */
static VkResult
command_allocate_native(
	struct VkDevice_T *device,
	struct vulkan_command_pool *pool,
	const VkCommandBufferAllocateInfo *info,
	VkCommandBuffer *buffers)
{
	struct VkCommandBuffer_T *command;
	struct vulkan_writer writer;
	struct vulkan_reader reader;
	uint64_t returned;
	uint64_t identity;
	uint32_t count;
	uint32_t index;
	VkResult status;

	/* Sends the exact pool, level, and output identities for this dynamic batch. */
	count = info->commandBufferCount;
	vulkan_writer_init_for_object(&writer, &pool->object);
	vulkan_command_begin(&writer, GPU_OP_ALLOCATE_COMMAND_BUFFERS);
	vulkan_write_u64(&writer, device->object.wire_id);
	vulkan_write_u64(&writer, 1);
	vulkan_encode_VkCommandBufferAllocateInfo(&writer, info);
	vulkan_write_u64(&writer, count);
	for (index = 0; index < count; index++) {
		command = (struct VkCommandBuffer_T *)buffers[index];
		vulkan_write_u64(&writer, command->object.wire_id);
	}

	/* The native API either allocates the whole batch or frees all partial native allocations. */
	status = vulkan_command_execute(device->object.context, &writer, (size_t)count * 8 + 16, &reader, VK_TRUE);
	vulkan_writer_finish(&writer);
	if (status == VK_SUCCESS) {
		/* Requires exactly this batch count before accepting any returned identity. */
		returned = vulkan_read_u64(&reader);
		if (returned != count)
			reader.error = VK_ERROR_DEVICE_LOST;

		/* Rejects foreign native identity mappings before exposing caller handles. */
		for (index = 0;
		     index < count && reader.error == VK_SUCCESS;
		     index++) {
			command = (struct VkCommandBuffer_T *)buffers[index];
			identity = vulkan_read_u64(&reader);
			if (identity != command->object.wire_id)
				reader.error = VK_ERROR_DEVICE_LOST;
		}
	}

	/* Refused, or succeeded: the renderer made every one. */
	return vulkan_reply_finish(device->object.context, &reader, status);
}

/* Keeps where one more record of the library's own secondary command buffer starts. */
static VkResult
command_record_start(
	struct VkCommandBuffer_T *command,
	size_t start)
{
	size_t *starts;
	uint32_t capacity;

	/* Room for one more, doubled when full. */
	if (command->record_count == command->record_capacity) {
		capacity = 64U;
		if (command->record_capacity != 0U)
			capacity = command->record_capacity * 2U;
		if (capacity <= command->record_capacity)
			return VK_ERROR_OUT_OF_HOST_MEMORY;
		starts = realloc(command->record_starts, (size_t)capacity * sizeof(*starts));
		if (starts == NULL)
			return VK_ERROR_OUT_OF_HOST_MEMORY;
		command->record_starts = starts;
		command->record_capacity = capacity;
	}

	/* Succeeded: the record is known. */
	command->record_starts[command->record_count] = start;
	command->record_count++;
	return VK_SUCCESS;
}

/*
 * Keeps one action on a native driver's event in the recording's order,
 * under the same state and earlier-failure checks as every vkCmd* call.
 */
static void
command_event_add(
	struct VkCommandBuffer_T *command,
	uint64_t event,
	enum vulkan_event_action action)
{
	struct vulkan_event_record *events;
	uint32_t capacity;

	/* An earlier failure stays; a recording that is not active fails. */
	if (command->error != VK_SUCCESS)
		return;
	if (command->state != VULKAN_COMMAND_RECORDING) {
		command->error = VK_ERROR_INITIALIZATION_FAILED;
		command->state = VULKAN_COMMAND_INVALID;
		return;
	}

	/* Room for one more, doubled when full. */
	if (command->event_count == command->event_capacity) {
		capacity = 8U;
		if (command->event_capacity != 0U)
			capacity = command->event_capacity * 2U;
		events = NULL;
		if (capacity > command->event_capacity)
			events = realloc(command->events, (size_t)capacity * sizeof(*events));
		if (events == NULL) {
			command->error = VK_ERROR_OUT_OF_HOST_MEMORY;
			command->state = VULKAN_COMMAND_INVALID;
			return;
		}
		command->events = events;
		command->event_capacity = capacity;
	}

	/* Succeeded: the submission will read it. */
	command->events[command->event_count].event = event;
	command->events[command->event_count].action = action;
	command->event_count++;
}

/*
 * Records vkCmdSetEvent or vkCmdResetEvent for a native driver, whose
 * events are the library's: the recording keeps the action and the
 * renderer is told nothing; the batch's completion changes the event
 * (core12.c).  Returns false for a Venus host, whose events are its own.
 */
static VkBool32
command_event_local(
	VkCommandBuffer commandBuffer,
	enum vulkan_event_action action,
	VkEvent event)
{
	struct VkCommandBuffer_T *command;

	/* A Venus host records the command itself. */
	command = (struct VkCommandBuffer_T *)commandBuffer;
	if (!command->object.context->native)
		return VK_FALSE;

	/* Succeeded: the action is kept, or the recording holds its failure. */
	command_event_add(command, (uint64_t)event, action);
	return VK_TRUE;
}

/*
 * Records vkCmdWaitEvents for a native driver: the recording keeps the
 * waits, which hold the batch back until the events are set (core12.c),
 * and the renderer gets a pipeline barrier of the same stages and memory
 * barriers, which orders the commands after the wait behind those before
 * it in submission order, the sets among them.  Returns false for a Venus
 * host.
 *
 * XXX Inside a render pass the barrier is one the renderer may refuse.
 *
 * Procedure referenced: the Vulkan 1.0 specification (section 6.5,
 * vkCmdWaitEvents: its first synchronization scope is the event's set and
 * the commands before it in srcStageMask, its second the commands after it
 * in dstStageMask, with the memory barriers as those of
 * vkCmdPipelineBarrier).
 */
static VkBool32
command_wait_local(
	VkCommandBuffer commandBuffer,
	uint32_t eventCount,
	const VkEvent *pEvents,
	VkPipelineStageFlags srcStageMask,
	VkPipelineStageFlags dstStageMask,
	uint32_t memoryBarrierCount,
	const VkMemoryBarrier *pMemoryBarriers,
	uint32_t bufferMemoryBarrierCount,
	const VkBufferMemoryBarrier *pBufferMemoryBarriers,
	uint32_t imageMemoryBarrierCount,
	const VkImageMemoryBarrier *pImageMemoryBarriers)
{
	struct VkCommandBuffer_T *command;
	uint32_t index;

	/* A Venus host records the command itself. */
	command = (struct VkCommandBuffer_T *)commandBuffer;
	if (!command->object.context->native)
		return VK_FALSE;

	/* Each event waited for. */
	for (index = 0; index < eventCount; index++)
		command_event_add(command, (uint64_t)pEvents[index], VULKAN_EVENT_WAIT);

	/* The barrier. */
	vkCmdPipelineBarrier(
		commandBuffer,
		srcStageMask,
		dstStageMask,
		0,
		memoryBarrierCount,
		pMemoryBarriers,
		bufferMemoryBarrierCount,
		pBufferMemoryBarriers,
		imageMemoryBarrierCount,
		pImageMemoryBarriers);

	/* Succeeded: the waits and the barrier are recorded, or the recording holds its failure. */
	return VK_TRUE;
}

/*
 * Records vkCmdExecuteCommands for a native driver, whose secondary
 * command buffers are the library's: each secondary's records are copied
 * into this recording in order, each as this command buffer's, with its
 * event actions, as if recorded here.  Returns false for a Venus host,
 * which executes its own secondary command buffers.
 */
static VkBool32
command_execute_local(
	VkCommandBuffer commandBuffer,
	uint32_t commandBufferCount,
	const VkCommandBuffer *pCommandBuffers)
{
	struct VkCommandBuffer_T *command;
	struct VkCommandBuffer_T *secondary;
	struct vulkan_writer writer;
	const uint8_t *record;
	uint32_t opcode;
	uint32_t index;
	uint32_t item;
	size_t end;
	size_t start;

	/* A Venus host records the command itself. */
	command = (struct VkCommandBuffer_T *)commandBuffer;
	if (!command->object.context->native)
		return VK_FALSE;

	/* Each secondary in order. */
	for (index = 0; index < commandBufferCount; index++) {
		secondary = (struct VkCommandBuffer_T *)pCommandBuffers[index];
		if (secondary == NULL || !secondary->local) {
			if (command->error == VK_SUCCESS) {
				command->error = VK_ERROR_INITIALIZATION_FAILED;
				command->state = VULKAN_COMMAND_INVALID;
			}
			return VK_TRUE;
		}

		/* Each record: its header made this command buffer's, its body as it is. */
		for (item = 0; item < secondary->record_count; item++) {
			start = secondary->record_starts[item];
			end = secondary->recording.bytes;
			if (item + 1U < secondary->record_count)
				end = secondary->record_starts[item + 1U];
			record = secondary->recording.data + start;
			opcode = (uint32_t)record[0] | (uint32_t)record[1] << 8 | (uint32_t)record[2] << 16 | (uint32_t)record[3] << 24;
			if (!command_record_begin(command, &writer, opcode))
				return VK_TRUE;
			vulkan_write_bytes(&writer, record + 16, end - start - 16U);
			command_record_finish(command, &writer);
		}

		/* Its event actions, after this command buffer's earlier ones. */
		for (item = 0; item < secondary->event_count; item++)
			command_event_add(command, secondary->events[item].event, secondary->events[item].action);
	}

	/* The secondaries' swapchain-image writes become this command buffer's. */
	vulkan_content_note_secondaries(command, commandBufferCount, pCommandBuffers);

	/* Succeeded: the records are copied, or the recording holds its failure. */
	return VK_TRUE;
}

/*
 * Gives the subpass contents a render pass is begun or advanced with: a
 * native driver's secondary command buffers are copied into the primary,
 * so there its subpasses are always inline.
 */
static VkSubpassContents
command_contents(
	struct VkCommandBuffer_T *command,
	VkSubpassContents contents)
{
	/* A Venus host executes its own secondary command buffers. */
	if (!command->object.context->native)
		return contents;

	/* Succeeded: inline. */
	return VK_SUBPASS_CONTENTS_INLINE;
}

/*
 * Keeps the render pass a native driver's recording begins, for
 * vkCmdNextSubpass: the render pass, the renderer's framebuffer, the area
 * and a copy of the clear values, in subpass 0.  A failure to copy the
 * clear values is the recording's.
 */
static void
command_pass_keep(
	struct VkCommandBuffer_T *command,
	const VkRenderPassBeginInfo *info,
	VkFramebuffer framebuffer)
{
	VkClearValue *clears;

	/* Room for the clear values (the move to the next subpass begins with the copy itself). */
	if (info->clearValueCount > command->pass_clear_capacity) {
		clears = realloc(command->pass_clears, (size_t)info->clearValueCount * sizeof(*clears));
		if (clears == NULL) {
			command->error = VK_ERROR_OUT_OF_HOST_MEMORY;
			command->state = VULKAN_COMMAND_INVALID;
			return;
		}
		command->pass_clears = clears;
		command->pass_clear_capacity = info->clearValueCount;
	}
	if (info->clearValueCount != 0U && info->pClearValues != command->pass_clears)
		memcpy(command->pass_clears, info->pClearValues, (size_t)info->clearValueCount * sizeof(*command->pass_clears));

	/* Succeeded: the begin is kept. */
	command->pass_begun = info->renderPass;
	command->pass_framebuffer = framebuffer;
	command->pass_area = info->renderArea;
	command->pass_clear_count = info->clearValueCount;
	command->pass_subpass = 0U;
}

/*
 * Records vkCmdNextSubpass of a render pass the library split for a
 * native driver: the end of the subpass's render pass, the barrier of the
 * dependencies on the next subpass, and the begin of the next subpass's
 * render pass with the same framebuffer, area and clear values.  Returns
 * false for a render pass the renderer keeps whole (a Venus host's).
 */
static VkBool32
command_next_subpass_local(
	VkCommandBuffer commandBuffer)
{
	struct VkCommandBuffer_T *command;
	const struct vulkan_subpass_barrier *barrier;
	VkRenderPassBeginInfo begin;
	VkMemoryBarrier memory;
	VkRenderPass original;
	uint32_t next;
	uint32_t index;

	/* A render pass the renderer keeps whole. */
	command = (struct VkCommandBuffer_T *)commandBuffer;
	if (!command->object.context->native)
		return VK_FALSE;
	next = command->pass_subpass + 1U;
	barrier = vulkan_render_pass_barrier(command->pass_begun, next);
	if (barrier == NULL)
		return VK_FALSE;

	/* The end of this subpass's render pass, and the barrier. */
	vkCmdEndRenderPass(commandBuffer);
	if (barrier->source != 0U && barrier->destination != 0U) {
		memset(&memory, 0, sizeof(memory));
		memory.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
		memory.srcAccessMask = barrier->source_access;
		memory.dstAccessMask = barrier->destination_access;
		vkCmdPipelineBarrier(commandBuffer, barrier->source, barrier->destination, 0, 1U, &memory, 0U, NULL, 0U, NULL);
	}

	/*
	 * The next subpass's render pass, which the render pass's begin is
	 * kept as: the begin encodes that part's framebuffer and clear values
	 * (command_encode_render_begin).
	 */
	original = command->pass_begun;
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
	vulkan_render_pass_part(original, next, &begin.renderPass, &index);
	begin.framebuffer = command->pass_framebuffer;
	begin.renderArea = command->pass_area;
	begin.clearValueCount = command->pass_clear_count;
	begin.pClearValues = command->pass_clears;
	command->pass_subpass = next;
	command->pass_moving = VK_TRUE;
	vkCmdBeginRenderPass(commandBuffer, &begin, VK_SUBPASS_CONTENTS_INLINE);
	command->pass_moving = VK_FALSE;

	/* Succeeded: the next subpass is recorded, or the recording holds its failure. */
	return VK_TRUE;
}
