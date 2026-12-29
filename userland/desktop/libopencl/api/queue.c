/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * OpenCL command queue, dedicated worker thread, and adaptive ~8 ms
 * NDRange chunk submission over VK_ZEDBSD_native_compute.
 */

#include "ocl-internal.h"

#include <stdlib.h>
#include <string.h>

static void *ocl_queue_worker(void *arg);
static cl_int ocl_queue_run_ndrange(cl_command_queue queue, struct ocl_cmd *cmd);
static void ocl_write_u32(uint8_t *dst, uint32_t value);
static void ocl_queue_destroy(cl_command_queue command_queue);

static void
ocl_write_u32(
	uint8_t *dst,
	uint32_t value)
{
	memcpy(dst, &value, sizeof(value));
}

/* Releases every retained reference held by one queued command and frees it. */
void
ocl_cmd_free(
	struct ocl_cmd *cmd)
{
	uint32_t index;

	if (cmd == NULL)
		return;
	if (cmd->wait_events != NULL) {
		for (index = 0U; index < cmd->wait_count; index++) {
			if (cmd->wait_events[index] != NULL)
				(void)clReleaseEvent(cmd->wait_events[index]);
		}
		free(cmd->wait_events);
	}
	for (index = 0U; index < cmd->bound_mem_count; index++) {
		if (cmd->bound_mems[index] != NULL)
			(void)clReleaseMemObject(cmd->bound_mems[index]);
	}
	if (cmd->mem != NULL)
		(void)clReleaseMemObject(cmd->mem);
	if (cmd->kernel != NULL)
		(void)clReleaseKernel(cmd->kernel);
	if (cmd->program != NULL)
		(void)clReleaseProgram(cmd->program);
	if (cmd->event != NULL)
		(void)clReleaseEvent(cmd->event);
	free(cmd);
}

/* Enqueues one command onto the queue's FIFO and wakes its worker thread. */
cl_int
ocl_queue_submit_cmd(
	cl_command_queue queue,
	struct ocl_cmd *cmd)
{
	pthread_mutex_lock(&queue->lock);
	cmd->next = NULL;
	if (queue->tail == NULL) {
		queue->head = cmd;
		queue->tail = cmd;
	} else {
		queue->tail->next = cmd;
		queue->tail = cmd;
	}
	pthread_cond_signal(&queue->cond);
	pthread_mutex_unlock(&queue->lock);
	return CL_SUCCESS;
}

/* Executes one NDRange kernel in adaptive ~8 ms chunks along groups[0]. */
static cl_int
ocl_queue_run_ndrange(
	cl_command_queue queue,
	struct ocl_cmd *cmd)
{
	cl_context ctx;
	VkCommandBufferBeginInfo cbbi;
	VkNativeDispatchInfoZEDBSD dinfo;
	VkSubmitInfo si;
	VkResult vres;
	uint32_t gx0;
	uint32_t total_gx;
	uint32_t chunk_x;
	uint8_t push[OCL_MAX_PUSH_BYTES];

	ctx = queue->context;
	total_gx = cmd->groups[0];
	if (total_gx == 0U || cmd->groups[1] == 0U || cmd->groups[2] == 0U)
		return CL_SUCCESS;

	memcpy(push, cmd->push_data, cmd->push_bytes);
	/* Fills constant push header words (local_size, global_offset, global_size, num_groups, group_offset). */
	ocl_write_u32(push + OCL_FRONT_PUSH_LOCAL_SIZE + 0U, cmd->local_size[0]);
	ocl_write_u32(push + OCL_FRONT_PUSH_LOCAL_SIZE + 4U, cmd->local_size[1]);
	ocl_write_u32(push + OCL_FRONT_PUSH_LOCAL_SIZE + 8U, cmd->local_size[2]);
	ocl_write_u32(push + OCL_FRONT_PUSH_GLOBAL_OFFSET + 0U, (uint32_t)cmd->global_offset[0]);
	ocl_write_u32(push + OCL_FRONT_PUSH_GLOBAL_OFFSET + 4U, (uint32_t)cmd->global_offset[1]);
	ocl_write_u32(push + OCL_FRONT_PUSH_GLOBAL_OFFSET + 8U, (uint32_t)cmd->global_offset[2]);
	ocl_write_u32(push + OCL_FRONT_PUSH_GLOBAL_SIZE + 0U, (uint32_t)cmd->global_size[0]);
	ocl_write_u32(push + OCL_FRONT_PUSH_GLOBAL_SIZE + 4U, (uint32_t)cmd->global_size[1]);
	ocl_write_u32(push + OCL_FRONT_PUSH_GLOBAL_SIZE + 8U, (uint32_t)cmd->global_size[2]);
	ocl_write_u32(push + OCL_FRONT_PUSH_NUM_GROUPS + 0U, cmd->groups[0]);
	ocl_write_u32(push + OCL_FRONT_PUSH_NUM_GROUPS + 4U, cmd->groups[1]);
	ocl_write_u32(push + OCL_FRONT_PUSH_NUM_GROUPS + 8U, cmd->groups[2]);
	ocl_write_u32(push + OCL_FRONT_PUSH_GROUP_OFFSET + 0U, 0U);
	ocl_write_u32(push + OCL_FRONT_PUSH_GROUP_OFFSET + 4U, 0U);
	ocl_write_u32(push + OCL_FRONT_PUSH_GROUP_OFFSET + 8U, 0U);
	ocl_write_u32(push + OCL_FRONT_PUSH_GROUP_OFFSET + 12U, 0U);

	/* Starts with a conservative chunk width and adapts to stay near 8 ms per submit. */
	chunk_x = total_gx;
	if (chunk_x > 256U)
		chunk_x = 256U;

	gx0 = 0U;
	while (gx0 < total_gx) {
		uint32_t piece;
		uint64_t t0;
		uint64_t dt;

		if (ocl_context_is_lost(ctx))
			return CL_OUT_OF_RESOURCES;

		piece = total_gx - gx0;
		if (piece > chunk_x)
			piece = chunk_x;

		ocl_write_u32(push + OCL_FRONT_PUSH_GROUP_OFFSET + 0U, gx0);

		pthread_mutex_lock(&ctx->lock);
		if (ctx->lost != 0) {
			pthread_mutex_unlock(&ctx->lock);
			return CL_OUT_OF_RESOURCES;
		}

		vres = vkResetCommandBuffer(queue->cmdbuf, 0U);
		if (vres == VK_SUCCESS) {
			memset(&cbbi, 0, sizeof(cbbi));
			cbbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
			cbbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
			vres = vkBeginCommandBuffer(queue->cmdbuf, &cbbi);
		}
		if (vres == VK_SUCCESS) {
			vkCmdBindPipeline(queue->cmdbuf, VK_PIPELINE_BIND_POINT_COMPUTE, cmd->pipeline);
			memset(&dinfo, 0, sizeof(dinfo));
			dinfo.sType = VK_STRUCTURE_TYPE_NATIVE_DISPATCH_INFO_ZEDBSD;
			dinfo.localSize[0] = cmd->local_size[0];
			dinfo.localSize[1] = cmd->local_size[1];
			dinfo.localSize[2] = cmd->local_size[2];
			dinfo.groupCount[0] = piece;
			dinfo.groupCount[1] = cmd->groups[1];
			dinfo.groupCount[2] = cmd->groups[2];
			dinfo.sharedBytes = cmd->shared_bytes;
			dinfo.pushBytes = cmd->push_bytes;
			dinfo.pPush = push;
			ctx->fn_cmd_dispatch_native(queue->cmdbuf, &dinfo);
			vres = vkEndCommandBuffer(queue->cmdbuf);
		}
		if (vres == VK_SUCCESS)
			vres = vkResetFences(ctx->vk_device, 1U, &queue->fence);
		if (vres == VK_SUCCESS) {
			memset(&si, 0, sizeof(si));
			si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
			si.commandBufferCount = 1U;
			si.pCommandBuffers = &queue->cmdbuf;
			t0 = ocl_now_ns();
			vres = vkQueueSubmit(ctx->vk_queue, 1U, &si, queue->fence);
			if (vres == VK_SUCCESS)
				vres = vkWaitForFences(ctx->vk_device, 1U, &queue->fence, VK_TRUE, UINT64_MAX);
			dt = ocl_now_ns() - t0;
		} else {
			dt = 0ULL;
		}
		if (vres != VK_SUCCESS &&
		    vres != VK_ERROR_OUT_OF_HOST_MEMORY &&
		    vres != VK_ERROR_OUT_OF_DEVICE_MEMORY)
			ctx->lost = 1;
		pthread_mutex_unlock(&ctx->lock);

		if (vres != VK_SUCCESS) {
			if (vres == VK_ERROR_OUT_OF_HOST_MEMORY)
				return CL_OUT_OF_HOST_MEMORY;
			if (vres == VK_ERROR_OUT_OF_DEVICE_MEMORY)
				return CL_MEM_OBJECT_ALLOCATION_FAILURE;
			return CL_OUT_OF_RESOURCES;
		}

		gx0 += piece;
		if (dt > OCL_CHUNK_TARGET_NS && chunk_x > 1U)
			chunk_x = (chunk_x + 1U) / 2U;
		else if (dt > 0ULL && dt < OCL_CHUNK_GROW_NS && chunk_x < 65535U) {
			chunk_x *= 2U;
			if (chunk_x > 65535U)
				chunk_x = 65535U;
		}
	}

	return CL_SUCCESS;
}

/* Worker thread loop processing one command queue's FIFO in order. */
static void *
ocl_queue_worker(
	void *arg)
{
	cl_command_queue queue;

	queue = (cl_command_queue)arg;
	for (;;) {
		struct ocl_cmd *cmd;
		uint32_t index;
		cl_int status;

		pthread_mutex_lock(&queue->lock);
		while (queue->head == NULL && queue->shutdown == 0) {
			queue->active = 0;
			pthread_cond_broadcast(&queue->idle_cond);
			pthread_cond_wait(&queue->cond, &queue->lock);
		}
		if (queue->head == NULL && queue->shutdown != 0) {
			queue->active = 0;
			pthread_cond_broadcast(&queue->idle_cond);
			pthread_mutex_unlock(&queue->lock);
			break;
		}
		cmd = queue->head;
		queue->head = cmd->next;
		if (queue->head == NULL)
			queue->tail = NULL;
		queue->active = 1;
		pthread_mutex_unlock(&queue->lock);

		/* Waits for all prerequisite events before starting this command. */
		status = CL_SUCCESS;
		for (index = 0U; index < cmd->wait_count; index++) {
			if (ocl_event_wait_one(cmd->wait_events[index]) < 0)
				status = CL_EXEC_STATUS_ERROR_FOR_EVENTS_IN_WAIT_LIST;
		}

		if (status == CL_SUCCESS && ocl_context_is_lost(queue->context))
			status = CL_OUT_OF_RESOURCES;

		if (status == CL_SUCCESS) {
			ocl_event_set_status(cmd->event, CL_SUBMITTED);
			ocl_event_set_status(cmd->event, CL_RUNNING);
			if (cmd->kind == OCL_CMD_WRITE_BUFFER) {
				memcpy((uint8_t *)cmd->mem->mapped + cmd->offset, cmd->host_ptr, cmd->size);
				status = ocl_mem_sync_host(queue->context, cmd->mem, 1);
			} else if (cmd->kind == OCL_CMD_READ_BUFFER) {
				status = ocl_mem_sync_host(queue->context, cmd->mem, 0);
				if (status == CL_SUCCESS)
					memcpy(cmd->host_ptr, (const uint8_t *)cmd->mem->mapped + cmd->offset, cmd->size);
			} else if (cmd->kind == OCL_CMD_NDRANGE) {
				status = ocl_queue_run_ndrange(queue, cmd);
			}
		}

		ocl_event_set_status(cmd->event, status == CL_SUCCESS ? CL_COMPLETE : status);
		ocl_cmd_free(cmd);
		if (queue->self_destroy != 0) {
			ocl_queue_destroy(queue);
			return NULL;
		}
	}
	return NULL;
}

/* Releases Vulkan objects, synchronization primitives, and storage of a drained queue. */
static void
ocl_queue_destroy(
	cl_command_queue command_queue)
{
	cl_context ctx;

	ctx = command_queue->context;
	command_queue->magic = 0U;
	pthread_mutex_lock(&ctx->lock);
	if (command_queue->fence != VK_NULL_HANDLE)
		vkDestroyFence(ctx->vk_device, command_queue->fence, NULL);
	if (command_queue->pool != VK_NULL_HANDLE)
		vkDestroyCommandPool(ctx->vk_device, command_queue->pool, NULL);
	pthread_mutex_unlock(&ctx->lock);

	pthread_cond_destroy(&command_queue->idle_cond);
	pthread_cond_destroy(&command_queue->cond);
	pthread_mutex_destroy(&command_queue->lock);
	free(command_queue);
	(void)clReleaseContext(ctx);
}

CL_API_ENTRY cl_command_queue CL_API_CALL
clCreateCommandQueue(
	cl_context context,
	cl_device_id device,
	cl_command_queue_properties properties,
	cl_int *errcode_ret)
{
	cl_command_queue queue;
	VkCommandPoolCreateInfo cpci;
	VkCommandBufferAllocateInfo cbai;
	VkFenceCreateInfo fci;
	VkResult vres;
	cl_command_queue_properties allowed;
	cl_int err;

	if (context == NULL || context->magic != OCL_MAGIC_CONTEXT) {
		if (errcode_ret != NULL)
			*errcode_ret = CL_INVALID_CONTEXT;
		return NULL;
	}
	if (device != context->device) {
		if (errcode_ret != NULL)
			*errcode_ret = CL_INVALID_DEVICE;
		return NULL;
	}
	allowed = CL_QUEUE_PROFILING_ENABLE;
	if ((properties & ~allowed) != 0ULL) {
		if (errcode_ret != NULL)
			*errcode_ret = CL_INVALID_QUEUE_PROPERTIES;
		return NULL;
	}
	if (ocl_context_is_lost(context)) {
		if (errcode_ret != NULL)
			*errcode_ret = CL_OUT_OF_RESOURCES;
		return NULL;
	}

	queue = calloc(1U, sizeof(*queue));
	if (queue == NULL) {
		if (errcode_ret != NULL)
			*errcode_ret = CL_OUT_OF_HOST_MEMORY;
		return NULL;
	}
	queue->magic = OCL_MAGIC_QUEUE;
	queue->refcount = 1U;
	queue->context = context;
	queue->device = device;
	queue->properties = properties;
	pthread_mutex_init(&queue->lock, NULL);
	pthread_cond_init(&queue->cond, NULL);
	pthread_cond_init(&queue->idle_cond, NULL);

	pthread_mutex_lock(&context->lock);
	memset(&cpci, 0, sizeof(cpci));
	cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	cpci.queueFamilyIndex = device->compute_family;
	vres = vkCreateCommandPool(context->vk_device, &cpci, NULL, &queue->pool);
	if (vres == VK_SUCCESS) {
		memset(&cbai, 0, sizeof(cbai));
		cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
		cbai.commandPool = queue->pool;
		cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
		cbai.commandBufferCount = 1U;
		vres = vkAllocateCommandBuffers(context->vk_device, &cbai, &queue->cmdbuf);
	}
	if (vres == VK_SUCCESS) {
		memset(&fci, 0, sizeof(fci));
		fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
		vres = vkCreateFence(context->vk_device, &fci, NULL, &queue->fence);
	}
	if (vres != VK_SUCCESS) {
		if (queue->fence != VK_NULL_HANDLE)
			vkDestroyFence(context->vk_device, queue->fence, NULL);
		if (queue->pool != VK_NULL_HANDLE)
			vkDestroyCommandPool(context->vk_device, queue->pool, NULL);
		pthread_mutex_unlock(&context->lock);
		if (vres == VK_ERROR_DEVICE_LOST) {
			ocl_context_mark_lost(context);
			err = CL_OUT_OF_RESOURCES;
		} else {
			err = (vres == VK_ERROR_OUT_OF_HOST_MEMORY) ? CL_OUT_OF_HOST_MEMORY : CL_OUT_OF_RESOURCES;
		}
		goto fail;
	}
	pthread_mutex_unlock(&context->lock);

	if (pthread_create(&queue->worker, NULL, ocl_queue_worker, queue) != 0) {
		pthread_mutex_lock(&context->lock);
		vkDestroyFence(context->vk_device, queue->fence, NULL);
		vkDestroyCommandPool(context->vk_device, queue->pool, NULL);
		pthread_mutex_unlock(&context->lock);
		err = CL_OUT_OF_HOST_MEMORY;
		goto fail;
	}

	(void)clRetainContext(context);
	if (errcode_ret != NULL)
		*errcode_ret = CL_SUCCESS;
	return queue;

fail:
	pthread_cond_destroy(&queue->idle_cond);
	pthread_cond_destroy(&queue->cond);
	pthread_mutex_destroy(&queue->lock);
	free(queue);
	if (errcode_ret != NULL)
		*errcode_ret = err;
	return NULL;
}

CL_API_ENTRY cl_command_queue CL_API_CALL
clCreateCommandQueueWithProperties(
	cl_context context,
	cl_device_id device,
	const cl_queue_properties *properties,
	cl_int *errcode_ret)
{
	cl_command_queue_properties qprops;
	size_t idx;

	qprops = 0ULL;
	if (properties != NULL) {
		idx = 0U;
		while (properties[idx] != 0ULL) {
			if (properties[idx] == (cl_queue_properties)CL_QUEUE_PROPERTIES) {
				qprops = (cl_command_queue_properties)properties[idx + 1U];
				idx += 2U;
			} else {
				if (errcode_ret != NULL)
					*errcode_ret = CL_INVALID_VALUE;
				return NULL;
			}
		}
	}
	return clCreateCommandQueue(context, device, qprops, errcode_ret);
}

CL_API_ENTRY cl_int CL_API_CALL
clFlush(
	cl_command_queue command_queue)
{
	if (command_queue == NULL || command_queue->magic != OCL_MAGIC_QUEUE)
		return CL_INVALID_COMMAND_QUEUE;
	if (ocl_context_is_lost(command_queue->context))
		return CL_OUT_OF_RESOURCES;

	pthread_mutex_lock(&command_queue->lock);
	pthread_cond_signal(&command_queue->cond);
	pthread_mutex_unlock(&command_queue->lock);
	return CL_SUCCESS;
}

CL_API_ENTRY cl_int CL_API_CALL
clFinish(
	cl_command_queue command_queue)
{
	if (command_queue == NULL || command_queue->magic != OCL_MAGIC_QUEUE)
		return CL_INVALID_COMMAND_QUEUE;

	pthread_mutex_lock(&command_queue->lock);
	while (command_queue->head != NULL || command_queue->active != 0)
		pthread_cond_wait(&command_queue->idle_cond, &command_queue->lock);
	pthread_mutex_unlock(&command_queue->lock);

	if (ocl_context_is_lost(command_queue->context))
		return CL_OUT_OF_RESOURCES;
	return CL_SUCCESS;
}

CL_API_ENTRY cl_int CL_API_CALL
clRetainCommandQueue(
	cl_command_queue command_queue)
{
	if (command_queue == NULL || command_queue->magic != OCL_MAGIC_QUEUE)
		return CL_INVALID_COMMAND_QUEUE;

	pthread_mutex_lock(&command_queue->lock);
	command_queue->refcount++;
	pthread_mutex_unlock(&command_queue->lock);
	return CL_SUCCESS;
}

CL_API_ENTRY cl_int CL_API_CALL
clReleaseCommandQueue(
	cl_command_queue command_queue)
{
	uint32_t remaining;

	if (command_queue == NULL || command_queue->magic != OCL_MAGIC_QUEUE)
		return CL_INVALID_COMMAND_QUEUE;

	pthread_mutex_lock(&command_queue->lock);
	if (command_queue->refcount > 0U)
		command_queue->refcount--;
	remaining = command_queue->refcount;
	pthread_mutex_unlock(&command_queue->lock);

	if (remaining == 0U) {
		if (pthread_equal(pthread_self(), command_queue->worker)) {
			command_queue->self_destroy = 1;
			(void)pthread_detach(pthread_self());
			return CL_SUCCESS;
		}
		pthread_mutex_lock(&command_queue->lock);
		command_queue->shutdown = 1;
		pthread_cond_broadcast(&command_queue->cond);
		pthread_mutex_unlock(&command_queue->lock);
		(void)pthread_join(command_queue->worker, NULL);
		ocl_queue_destroy(command_queue);
	}
	return CL_SUCCESS;
}
