/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Carries VK_ZEDBSD_native_compute to the native renderer: a compute kernel
 * that is already the device's machine code becomes a compute VkPipeline,
 * a buffer's address is asked for, and dispatches of the kernel are
 * recorded.  The records are those of <uapi/gpu-native.h>.
 *
 * The renderer is the authority on the program blob and on every dispatch.
 * A dispatch is also checked here while it is recorded, against the facts of
 * the program of the bound pipeline and the device's limits, so that a wrong
 * one fails vkEndCommandBuffer instead of the submission.
 */

#include <stddef.h>
#include <string.h>
#include "internal.h"

/* The words of the device's report (struct gpu_native_properties is all 32-bit words). */
#define NATIVE_PROPERTIES_WORDS (sizeof(struct gpu_native_properties) / sizeof(uint32_t))

static uint32_t native_blob_word(const void *blob, size_t offset);
static VkResult native_dispatch_check(const struct VkCommandBuffer_T *command, const VkNativeDispatchInfoZEDBSD *dispatch);

/*
 * Asks what native kernels the device takes, when the session's native word
 * promises them, and names the extension when the answer is one this library
 * understands.
 *
 * The extension is optional, so a question that fails only withholds it: a
 * lost device alone is reported.
 */
VkResult
vulkan_native_compute_load(
	struct VkPhysicalDevice_T *physical)
{
	struct vulkan_writer writer;
	struct vulkan_reader reader;
	uint32_t words[NATIVE_PROPERTIES_WORDS];
	VkResult status;
	uint32_t index;

	/* Only the native word's promise makes the question meaningful. */
	if (physical->object.context->native_compute == VK_FALSE)
		return VK_SUCCESS;

	/* Asks for the instruction set and the limits of this device. */
	vulkan_writer_init_for_object(&writer, &physical->object);
	vulkan_command_begin(&writer, GPU_OP_GET_PHYSICAL_DEVICE_NATIVE_COMPUTE_PROPERTIES);
	vulkan_write_u64(&writer, physical->object.wire_id);
	writer.refusable = VK_TRUE;
	status = vulkan_command_execute(physical->object.context, &writer, 8U + sizeof(struct gpu_native_properties), &reader, VK_TRUE);
	vulkan_writer_finish(&writer);
	if (status != VK_SUCCESS) {
		status = vulkan_reply_finish(physical->object.context, &reader, status);

		/* A refusal of any kind withholds the extension and leaves the device usable. */
		if (status != VK_ERROR_DEVICE_LOST)
			return VK_SUCCESS;
		return status;
	}

	/* The report is one run of 32-bit words. */
	for (index = 0; index < NATIVE_PROPERTIES_WORDS; index++)
		words[index] = vulkan_read_u32(&reader);
	status = vulkan_reply_finish(physical->object.context, &reader, VK_SUCCESS);
	if (status != VK_SUCCESS)
		return status;

	/* A report of another version of the records, or of no instruction set, names nothing. */
	if (words[offsetof(struct gpu_native_properties, version) / 4U] != GPU_NATIVE_VERSION)
		return VK_SUCCESS;
	if (words[offsetof(struct gpu_native_properties, isa_family) / 4U] == 0U)
		return VK_SUCCESS;

	/* Keeps the report and names the extension. */
	memcpy(&physical->native_properties, words, sizeof(physical->native_properties));
	physical->supported_extensions |= VULKAN_DEVICE_NATIVE_COMPUTE;

	/* Succeeded: the device takes native kernels. */
	return VK_SUCCESS;
}

/*
 * Keeps the facts of the compute pipeline bound to a command buffer, which
 * its later native dispatches are checked against.
 */
void
vulkan_native_compute_bind(
	struct VkCommandBuffer_T *command,
	VkPipelineBindPoint bind_point,
	VkPipeline pipeline)
{
	const struct vulkan_object *object;
	const struct vulkan_pipeline *bound;

	/* A graphics binding leaves the compute pipeline bound before it. */
	if (bind_point != VK_PIPELINE_BIND_POINT_COMPUTE)
		return;

	/* A handle that is no pipeline binds no native kernel. */
	object = vulkan_nondispatchable_object((uint64_t)pipeline);
	if (object == NULL || object->kind != VULKAN_OBJECT_PIPELINE) {
		command->native_bound.native = VK_FALSE;
		return;
	}

	/* A copy: the pipeline may be destroyed once the recording is done. */
	bound = (const struct vulkan_pipeline *)object;
	command->native_bound = bound->native;

	/* Succeeded: the command buffer knows what a native dispatch would run. */
	return;
}

/*
 * Reports the instruction set and limits native program blobs are made for.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceNativeComputePropertiesZEDBSD(
	VkPhysicalDevice physicalDevice,
	VkPhysicalDeviceNativeComputePropertiesZEDBSD *pProperties)
{
	struct VkPhysicalDevice_T *physical;

	/* A device that does not name the extension has nothing to report. */
	physical = vulkan_physical_device(physicalDevice);
	if ((physical->supported_extensions & VULKAN_DEVICE_NATIVE_COMPUTE) == 0)
		return VK_ERROR_FEATURE_NOT_PRESENT;

	/* The caller's sType and chain stay as they are. */
	pProperties->properties = physical->native_properties;

	/* Succeeded: the report the device gave when it was enumerated. */
	return VK_SUCCESS;
}

/*
 * Makes a compute pipeline of one native program blob.  The pipeline is bound
 * and destroyed as any compute pipeline.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateNativePipelineZEDBSD(
	VkDevice device,
	size_t blobSize,
	const void *pBlob,
	const VkAllocationCallbacks *pAllocator,
	VkPipeline *pPipeline)
{
	struct VkDevice_T *owner;
	struct vulkan_object *object;
	struct vulkan_pipeline *pipeline;
	struct vulkan_writer writer;
	struct vulkan_reader reader;
	struct vulkan_native_facts facts;
	VkResult status;
	VkBool32 enabled;
	VkBool32 present;
	uint64_t identity;
	uint32_t axis;

	/* The output stays null until the whole pipeline exists. */
	*pPipeline = VK_NULL_HANDLE;

	/* Refuses a device that did not enable the extension. */
	owner = vulkan_device(device);
	enabled = vulkan_device_extension(owner, VULKAN_DEVICE_NATIVE_COMPUTE);
	if (!enabled)
		return VK_ERROR_FEATURE_NOT_PRESENT;

	/* A blob holds at least its header. */
	if (pBlob == NULL || blobSize < sizeof(struct gpu_native_program))
		return VK_ERROR_INITIALIZATION_FAILED;

	/* Takes the facts later dispatches are checked against from the header. */
	memset(&facts, 0, sizeof(facts));
	facts.native = VK_TRUE;
	facts.flags = native_blob_word(pBlob, offsetof(struct gpu_native_program, flags));
	facts.shared_bytes = native_blob_word(pBlob, offsetof(struct gpu_native_program, shared_bytes));
	facts.push_bytes = native_blob_word(pBlob, offsetof(struct gpu_native_program, push_bytes));
	for (axis = 0; axis < 3U; axis++)
		facts.required_local_size[axis] = native_blob_word(pBlob, offsetof(struct gpu_native_program, required_local_size) + axis * 4U);

	/* The argument block is whole 32-bit words. */
	if (facts.push_bytes % 4U != 0U)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* The local object and its renderer identity precede the remote creation. */
	status = vulkan_object_alloc(sizeof(struct vulkan_pipeline), sizeof(uint64_t), VULKAN_OBJECT_PIPELINE, &owner->object, owner->object.context, pAllocator, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT, &object);
	if (status != VK_SUCCESS)
		return status;
	status = vulkan_object_reserve_id(object);
	if (status != VK_SUCCESS) {
		vulkan_object_free(object);
		return status;
	}

	/* The blob travels whole; the renderer checks every field of it. */
	vulkan_writer_init_for_object(&writer, object);
	vulkan_command_begin(&writer, GPU_OP_CREATE_NATIVE_PIPELINE);
	vulkan_write_u64(&writer, owner->object.wire_id);
	vulkan_write_u64(&writer, (uint64_t)blobSize);
	vulkan_write_bytes(&writer, pBlob, blobSize);
	vulkan_write_u64(&writer, 1U);
	vulkan_write_u64(&writer, object->wire_id);

	/* A blob the renderer turns down with an errno fails this create alone. */
	writer.refusable = VK_TRUE;
	status = vulkan_command_execute(owner->object.context, &writer, 24U, &reader, VK_TRUE);
	vulkan_writer_finish(&writer);
	if (status != VK_SUCCESS) {
		status = vulkan_reply_finish(owner->object.context, &reader, status);
		vulkan_object_free(object);
		return status;
	}

	/* Rejects a missing or foreign identity before exposing a handle. */
	present = vulkan_reply_pointer(&reader);
	identity = vulkan_read_u64(&reader);
	if (!present || identity != object->wire_id)
		reader.error = VK_ERROR_DEVICE_LOST;
	status = vulkan_reply_finish(owner->object.context, &reader, VK_SUCCESS);
	if (status != VK_SUCCESS) {
		vulkan_object_free(object);
		return status;
	}

	/* An ordinary compute pipeline to the rest of the library, with its facts. */
	pipeline = (struct vulkan_pipeline *)object;
	pipeline->bind_point = VK_PIPELINE_BIND_POINT_COMPUTE;
	pipeline->created = VK_TRUE;
	pipeline->native = facts;

	/* The device owns the pipeline; a publication that fails destroys the renderer's. */
	status = vulkan_object_publish(object);
	if (status != VK_SUCCESS) {
		(void)vulkan_object_destroy_remote(owner, object, GPU_OP_DESTROY_PIPELINE);
		vulkan_object_free(object);
		return status;
	}
	*pPipeline = (VkPipeline)vulkan_nondispatchable_handle(object);

	/* Succeeded: the pipeline is ready to bind. */
	return VK_SUCCESS;
}

/*
 * Gives the address a native kernel's code uses for the first byte of a
 * buffer bound to memory.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetBufferNativeAddressZEDBSD(
	VkDevice device,
	VkBuffer buffer,
	uint64_t *pAddress)
{
	struct VkDevice_T *owner;
	struct vulkan_object *object;
	struct vulkan_writer writer;
	struct vulkan_reader reader;
	VkResult status;
	VkBool32 enabled;
	uint64_t address;

	/* The output is 0 unless the renderer answers. */
	*pAddress = 0U;

	/* Refuses a device that did not enable the extension. */
	owner = vulkan_device(device);
	enabled = vulkan_device_extension(owner, VULKAN_DEVICE_NATIVE_COMPUTE);
	if (!enabled)
		return VK_ERROR_FEATURE_NOT_PRESENT;

	/* Only a buffer of this device has an address. */
	object = vulkan_nondispatchable_object((uint64_t)buffer);
	if (object == NULL || object->kind != VULKAN_OBJECT_BUFFER || object->parent != &owner->object)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* The renderer places the buffer's memory, so only it knows the address. */
	vulkan_writer_init_for_object(&writer, &owner->object);
	vulkan_command_begin(&writer, GPU_OP_GET_NATIVE_BUFFER_ADDRESS);
	vulkan_write_u64(&writer, owner->object.wire_id);
	vulkan_write_u64(&writer, object->wire_id);

	/* A buffer the renderer turns down (not bound yet) fails this query alone. */
	writer.refusable = VK_TRUE;
	status = vulkan_command_execute(owner->object.context, &writer, 16U, &reader, VK_TRUE);
	vulkan_writer_finish(&writer);
	address = 0U;
	if (status == VK_SUCCESS)
		address = vulkan_read_u64(&reader);
	status = vulkan_reply_finish(owner->object.context, &reader, status);
	if (status != VK_SUCCESS)
		return status;
	*pAddress = address;

	/* Succeeded: the address stays until the buffer's memory is freed. */
	return VK_SUCCESS;
}

/*
 * Records a dispatch of the bound native kernel with its argument block.  A
 * dispatch this library finds wrong records nothing and fails the command
 * buffer.
 */
VKAPI_ATTR void VKAPI_CALL
vkCmdDispatchNativeZEDBSD(
	VkCommandBuffer commandBuffer,
	const VkNativeDispatchInfoZEDBSD *pDispatch)
{
	struct VkCommandBuffer_T *command;
	struct vulkan_writer writer;
	VkResult status;
	VkBool32 active;
	uint32_t axis;

	/* A command buffer already failed or not recording keeps nothing. */
	command = (struct VkCommandBuffer_T *)commandBuffer;
	active = vulkan_command_record_begin(command, &writer, GPU_OP_CMD_DISPATCH_NATIVE);
	if (!active)
		return;

	/* A wrong dispatch leaves only the failure, which vkEndCommandBuffer returns. */
	status = native_dispatch_check(command, pDispatch);
	if (status != VK_SUCCESS) {
		writer.error = status;
		vulkan_command_record_finish(command, &writer);
		return;
	}

	/* The words of struct gpu_native_dispatch, then the argument block. */
	for (axis = 0; axis < 3U; axis++)
		vulkan_record_u32(&writer, pDispatch->localSize[axis]);
	for (axis = 0; axis < 3U; axis++)
		vulkan_record_u32(&writer, pDispatch->groupCount[axis]);
	vulkan_record_u32(&writer, pDispatch->sharedBytes);
	vulkan_record_u32(&writer, 0U);
	vulkan_record_u64(&writer, pDispatch->pushBytes);
	if (pDispatch->pushBytes != 0U)
		vulkan_write_bytes(&writer, pDispatch->pPush, pDispatch->pushBytes);
	vulkan_command_record_finish(command, &writer);

	/* Succeeded: the recording holds the dispatch, or its failure. */
	return;
}

/* Reads one little-endian word of a program blob's header at a byte offset. */
static uint32_t
native_blob_word(
	const void *blob,
	size_t offset)
{
	const uint8_t *bytes;
	uint32_t word;

	/* The caller's blob may be unaligned. */
	bytes = (const uint8_t *)blob + offset;
	word = bytes[0];
	word |= (uint32_t)bytes[1] << 8;
	word |= (uint32_t)bytes[2] << 16;
	word |= (uint32_t)bytes[3] << 24;

	/* Succeeded: the header's word. */
	return word;
}

/*
 * Checks a dispatch against the device's limits and the program of the bound
 * pipeline.  The renderer makes the same checks, the shape of the dispatch
 * when it reads it and the rest against the program when it runs it.
 */
static VkResult
native_dispatch_check(
	const struct VkCommandBuffer_T *command,
	const VkNativeDispatchInfoZEDBSD *dispatch)
{
	const struct gpu_native_properties *limits;
	const struct vulkan_native_facts *facts;
	uint64_t invocations;
	uint32_t axis;
	VkBool32 enabled;

	/* The device must have enabled the extension. */
	enabled = vulkan_device_extension(command->pool->device, VULKAN_DEVICE_NATIVE_COMPUTE);
	if (!enabled)
		return VK_ERROR_FEATURE_NOT_PRESENT;

	/* The structure and a bound native kernel. */
	if (dispatch == NULL || dispatch->sType != VK_STRUCTURE_TYPE_NATIVE_DISPATCH_INFO_ZEDBSD)
		return VK_ERROR_INITIALIZATION_FAILED;
	facts = &command->native_bound;
	if (facts->native == VK_FALSE)
		return VK_ERROR_INITIALIZATION_FAILED;
	limits = &command->pool->device->physical->native_properties;

	/* The argument block is exactly the program's, in whole words. */
	if (dispatch->pushBytes % 4U != 0U ||
	    dispatch->pushBytes > limits->max_push_bytes ||
	    dispatch->pushBytes != facts->push_bytes)
		return VK_ERROR_INITIALIZATION_FAILED;
	if (dispatch->pushBytes != 0U && dispatch->pPush == NULL)
		return VK_ERROR_INITIALIZATION_FAILED;

	/*
	 * Every side of a group is at least 1 and the group is within the
	 * device's count, multiplied in 64 bits and checked after each side so
	 * that it cannot overflow.  A group count of 0 runs nothing.
	 */
	invocations = 1U;
	for (axis = 0; axis < 3U; axis++) {
		/* One side of the group and the number of groups along it. */
		if (dispatch->localSize[axis] == 0U || dispatch->localSize[axis] > limits->max_local_size[axis])
			return VK_ERROR_INITIALIZATION_FAILED;
		invocations *= dispatch->localSize[axis];
		if (invocations > limits->max_local_invocations)
			return VK_ERROR_INITIALIZATION_FAILED;
		if (dispatch->groupCount[axis] > limits->max_group_count[axis])
			return VK_ERROR_INITIALIZATION_FAILED;
	}

	/* A program built for one group size takes no other. */
	if (facts->required_local_size[0] != 0U ||
	    facts->required_local_size[1] != 0U ||
	    facts->required_local_size[2] != 0U) {
		for (axis = 0; axis < 3U; axis++) {
			/* Each side as the program requires it. */
			if (dispatch->localSize[axis] != facts->required_local_size[axis])
				return VK_ERROR_INITIALIZATION_FAILED;
		}
	}

	/* Local memory is given only to a program that uses it: some, and at least its fixed part. */
	if ((facts->flags & GPU_NATIVE_PROGRAM_SHARED) != 0U) {
		if (dispatch->sharedBytes == 0U || dispatch->sharedBytes < facts->shared_bytes || dispatch->sharedBytes > limits->max_shared_bytes)
			return VK_ERROR_INITIALIZATION_FAILED;
	} else {
		if (dispatch->sharedBytes != 0U)
			return VK_ERROR_INITIALIZATION_FAILED;
	}

	/* Succeeded: the renderer takes the dispatch. */
	return VK_SUCCESS;
}
