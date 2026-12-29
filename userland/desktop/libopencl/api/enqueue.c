/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * OpenCL enqueue entry points: buffer reads/writes and NDRange dispatches.
 */

#include "ocl-internal.h"

#include <stdlib.h>
#include <string.h>

static cl_int ocl_attach_wait_list(cl_context ctx, struct ocl_cmd *cmd, cl_uint count, const cl_event *list);
static cl_int ocl_choose_local_size(const struct gpu_native_properties *props, const struct ocl_front_kernel_info *info, cl_uint work_dim, const size_t global_size[3], const size_t *local_arg, uint32_t local_out[3], uint32_t groups_out[3]);

/* Validates and retains every event in an enqueue wait list. */
static cl_int
ocl_attach_wait_list(
	cl_context ctx,
	struct ocl_cmd *cmd,
	cl_uint count,
	const cl_event *list)
{
	cl_uint index;

	if ((list == NULL && count != 0U) || (list != NULL && count == 0U))
		return CL_INVALID_EVENT_WAIT_LIST;
	if (count == 0U)
		return CL_SUCCESS;

	for (index = 0U; index < count; index++) {
		if (list[index] == NULL || list[index]->magic != OCL_MAGIC_EVENT)
			return CL_INVALID_EVENT_WAIT_LIST;
		if (list[index]->context != ctx)
			return CL_INVALID_CONTEXT;
	}

	cmd->wait_events = calloc(count, sizeof(*cmd->wait_events));
	if (cmd->wait_events == NULL)
		return CL_OUT_OF_HOST_MEMORY;
	cmd->wait_count = count;
	for (index = 0U; index < count; index++) {
		cmd->wait_events[index] = list[index];
		(void)clRetainEvent(list[index]);
	}
	return CL_SUCCESS;
}

/* Chooses or validates work-group sizes and computes work-group counts. */
static cl_int
ocl_choose_local_size(
	const struct gpu_native_properties *props,
	const struct ocl_front_kernel_info *info,
	cl_uint work_dim,
	const size_t global_size[3],
	const size_t *local_arg,
	uint32_t local_out[3],
	uint32_t groups_out[3])
{
	uint32_t axis;
	uint64_t inv;
	uint32_t has_req;

	has_req = info->required_local_size[0] | info->required_local_size[1] | info->required_local_size[2];
	inv = 1ULL;
	for (axis = 0U; axis < 3U; axis++) {
		size_t g;
		size_t l;

		g = (axis < work_dim) ? global_size[axis] : 1U;
		if (g == 0U)
			return CL_INVALID_GLOBAL_WORK_SIZE;

		if (local_arg != NULL && axis < work_dim) {
			l = local_arg[axis];
			if (l == 0U)
				return CL_INVALID_WORK_GROUP_SIZE;
			if (l > (size_t)props->max_local_size[axis])
				return CL_INVALID_WORK_ITEM_SIZE;
			if ((g % l) != 0U)
				return CL_INVALID_WORK_GROUP_SIZE;
		} else if (has_req != 0U) {
			l = (size_t)info->required_local_size[axis];
			if (l == 0U || (g % l) != 0U)
				return CL_INVALID_WORK_GROUP_SIZE;
		} else if (axis < work_dim) {
			size_t lim;

			lim = (size_t)props->max_local_size[axis];
			if (lim > (size_t)props->max_local_invocations / (size_t)inv)
				lim = (size_t)props->max_local_invocations / (size_t)inv;
			if (lim == 0U)
				lim = 1U;
			l = lim;
			while (l > 1U && (g % l) != 0U)
				l--;
		} else {
			l = 1U;
		}

		if (has_req != 0U && l != (size_t)info->required_local_size[axis])
			return CL_INVALID_WORK_GROUP_SIZE;
		if (l > (size_t)props->max_local_size[axis])
			return CL_INVALID_WORK_ITEM_SIZE;
		inv *= (uint64_t)l;
		if (inv > (uint64_t)props->max_local_invocations)
			return CL_INVALID_WORK_GROUP_SIZE;
		if (g / l > (size_t)props->max_group_count[axis])
			return CL_INVALID_GLOBAL_WORK_SIZE;

		local_out[axis] = (uint32_t)l;
		groups_out[axis] = (uint32_t)(g / l);
	}
	return CL_SUCCESS;
}

CL_API_ENTRY cl_int CL_API_CALL
clEnqueueWriteBuffer(
	cl_command_queue command_queue,
	cl_mem buffer,
	cl_bool blocking_write,
	size_t offset,
	size_t size,
	const void *ptr,
	cl_uint num_events_in_wait_list,
	const cl_event *event_wait_list,
	cl_event *event)
{
	struct ocl_cmd *cmd;
	cl_event ev;
	cl_int err;

	if (command_queue == NULL || command_queue->magic != OCL_MAGIC_QUEUE)
		return CL_INVALID_COMMAND_QUEUE;
	if (buffer == NULL || buffer->magic != OCL_MAGIC_MEM)
		return CL_INVALID_MEM_OBJECT;
	if (buffer->context != command_queue->context)
		return CL_INVALID_CONTEXT;
	if (ptr == NULL || size == 0U || offset > buffer->size || size > buffer->size - offset)
		return CL_INVALID_VALUE;
	if ((buffer->flags & (CL_MEM_HOST_READ_ONLY | CL_MEM_HOST_NO_ACCESS)) != 0ULL)
		return CL_INVALID_OPERATION;
	if (ocl_context_is_lost(command_queue->context))
		return CL_OUT_OF_RESOURCES;

	cmd = calloc(1U, sizeof(*cmd));
	if (cmd == NULL)
		return CL_OUT_OF_HOST_MEMORY;

	err = ocl_attach_wait_list(command_queue->context, cmd, num_events_in_wait_list, event_wait_list);
	if (err != CL_SUCCESS) {
		ocl_cmd_free(cmd);
		return err;
	}

	ev = ocl_event_create(command_queue->context, command_queue, CL_COMMAND_WRITE_BUFFER);
	if (ev == NULL) {
		ocl_cmd_free(cmd);
		return CL_OUT_OF_HOST_MEMORY;
	}

	cmd->kind = OCL_CMD_WRITE_BUFFER;
	cmd->event = ev;
	cmd->mem = buffer;
	cmd->offset = offset;
	cmd->size = size;
	cmd->host_ptr = (void *)(uintptr_t)ptr;
	(void)clRetainMemObject(buffer);

	if (event != NULL) {
		(void)clRetainEvent(ev);
		*event = ev;
	}
	if (blocking_write != CL_FALSE)
		(void)clRetainEvent(ev);

	(void)ocl_queue_submit_cmd(command_queue, cmd);

	if (blocking_write != CL_FALSE) {
		err = ocl_event_wait_one(ev);
		(void)clReleaseEvent(ev);
		if (err < 0)
			return err;
	}
	return CL_SUCCESS;
}

CL_API_ENTRY cl_int CL_API_CALL
clEnqueueReadBuffer(
	cl_command_queue command_queue,
	cl_mem buffer,
	cl_bool blocking_read,
	size_t offset,
	size_t size,
	void *ptr,
	cl_uint num_events_in_wait_list,
	const cl_event *event_wait_list,
	cl_event *event)
{
	struct ocl_cmd *cmd;
	cl_event ev;
	cl_int err;

	if (command_queue == NULL || command_queue->magic != OCL_MAGIC_QUEUE)
		return CL_INVALID_COMMAND_QUEUE;
	if (buffer == NULL || buffer->magic != OCL_MAGIC_MEM)
		return CL_INVALID_MEM_OBJECT;
	if (buffer->context != command_queue->context)
		return CL_INVALID_CONTEXT;
	if (ptr == NULL || size == 0U || offset > buffer->size || size > buffer->size - offset)
		return CL_INVALID_VALUE;
	if ((buffer->flags & (CL_MEM_HOST_WRITE_ONLY | CL_MEM_HOST_NO_ACCESS)) != 0ULL)
		return CL_INVALID_OPERATION;
	if (ocl_context_is_lost(command_queue->context))
		return CL_OUT_OF_RESOURCES;

	cmd = calloc(1U, sizeof(*cmd));
	if (cmd == NULL)
		return CL_OUT_OF_HOST_MEMORY;

	err = ocl_attach_wait_list(command_queue->context, cmd, num_events_in_wait_list, event_wait_list);
	if (err != CL_SUCCESS) {
		ocl_cmd_free(cmd);
		return err;
	}

	ev = ocl_event_create(command_queue->context, command_queue, CL_COMMAND_READ_BUFFER);
	if (ev == NULL) {
		ocl_cmd_free(cmd);
		return CL_OUT_OF_HOST_MEMORY;
	}

	cmd->kind = OCL_CMD_READ_BUFFER;
	cmd->event = ev;
	cmd->mem = buffer;
	cmd->offset = offset;
	cmd->size = size;
	cmd->host_ptr = ptr;
	(void)clRetainMemObject(buffer);

	if (event != NULL) {
		(void)clRetainEvent(ev);
		*event = ev;
	}
	if (blocking_read != CL_FALSE)
		(void)clRetainEvent(ev);

	(void)ocl_queue_submit_cmd(command_queue, cmd);

	if (blocking_read != CL_FALSE) {
		err = ocl_event_wait_one(ev);
		(void)clReleaseEvent(ev);
		if (err < 0)
			return err;
	}
	return CL_SUCCESS;
}

CL_API_ENTRY cl_int CL_API_CALL
clEnqueueNDRangeKernel(
	cl_command_queue command_queue,
	cl_kernel kernel,
	cl_uint work_dim,
	const size_t *global_work_offset,
	const size_t *global_work_size,
	const size_t *local_work_size,
	cl_uint num_events_in_wait_list,
	const cl_event *event_wait_list,
	cl_event *event)
{
	const struct ocl_program_kernel *pk;
	const struct ocl_front_kernel_info *info;
	const struct gpu_native_properties *props;
	struct ocl_cmd *cmd;
	cl_event ev;
	size_t gsize[3];
	uint64_t goff[3];
	uint32_t local_sz[3];
	uint32_t groups[3];
	uint32_t shared_bytes;
	uint32_t local_align;
	uint32_t local_off;
	uint32_t local_offsets[OCL_FRONT_MAX_ARGS];
	uint32_t index;
	uint64_t inv;
	int zero_work;
	cl_int err;

	if (command_queue == NULL || command_queue->magic != OCL_MAGIC_QUEUE)
		return CL_INVALID_COMMAND_QUEUE;
	if (kernel == NULL || kernel->magic != OCL_MAGIC_KERNEL)
		return CL_INVALID_KERNEL;
	if (kernel->program->context != command_queue->context)
		return CL_INVALID_CONTEXT;
	if (work_dim < 1U || work_dim > 3U)
		return CL_INVALID_WORK_DIMENSION;
	if (global_work_size == NULL)
		return CL_INVALID_GLOBAL_WORK_SIZE;
	if (ocl_context_is_lost(command_queue->context))
		return CL_OUT_OF_RESOURCES;

	pk = &kernel->program->kernels[kernel->kernel_index];
	info = &pk->info;
	props = &command_queue->device->native_props;
	if (pk->pipeline == VK_NULL_HANDLE)
		return CL_INVALID_PROGRAM_EXECUTABLE;

	zero_work = 0;
	for (index = 0U; index < 3U; index++) {
		gsize[index] = (index < work_dim) ? global_work_size[index] : 1U;
		if (gsize[index] == 0U)
			zero_work = 1;
		goff[index] = (global_work_offset != NULL && index < work_dim) ?
		    (uint64_t)global_work_offset[index] : 0ULL;
		if (goff[index] > (uint64_t)UINT32_MAX ||
		    (uint64_t)gsize[index] > (uint64_t)UINT32_MAX - goff[index])
			return CL_INVALID_GLOBAL_OFFSET;
	}

	if (zero_work != 0) {
		inv = 1ULL;
		for (index = 0U; index < 3U; index++) {
			if (local_work_size != NULL && index < work_dim) {
				if (local_work_size[index] == 0U)
					return CL_INVALID_WORK_GROUP_SIZE;
				if (local_work_size[index] > (size_t)props->max_local_size[index])
					return CL_INVALID_WORK_ITEM_SIZE;
				inv *= (uint64_t)local_work_size[index];
				if (inv > (uint64_t)props->max_local_invocations)
					return CL_INVALID_WORK_GROUP_SIZE;
			}
			local_sz[index] = 1U;
			groups[index] = 0U;
		}
	} else {
		err = ocl_choose_local_size(props, info, work_dim, gsize, local_work_size, local_sz, groups);
		if (err != CL_SUCCESS)
			return err;
	}

	/* Snapshots kernel arguments and computes total local memory under kernel->lock. */
	cmd = calloc(1U, sizeof(*cmd));
	if (cmd == NULL)
		return CL_OUT_OF_HOST_MEMORY;

	pthread_mutex_lock(&kernel->lock);
	shared_bytes = info->shared_bytes;
	for (index = 0U; index < info->arg_count; index++) {
		local_offsets[index] = 0U;
		if (kernel->arg_set[index] == 0U) {
			pthread_mutex_unlock(&kernel->lock);
			ocl_cmd_free(cmd);
			return CL_INVALID_KERNEL_ARGS;
		}
		if (info->args[index].kind == OCL_ARG_GLOBAL_PTR &&
		    kernel->bound_mems[index] != NULL) {
			(void)clRetainMemObject(kernel->bound_mems[index]);
			cmd->bound_mems[cmd->bound_mem_count++] = kernel->bound_mems[index];
		}
		if (info->args[index].kind == OCL_ARG_LOCAL_PTR) {
			local_align = info->args[index].align;
			if (local_align < 4U)
				local_align = 4U;
			if (shared_bytes > props->max_shared_bytes ||
			    local_align - 1U > UINT32_MAX - shared_bytes) {
				pthread_mutex_unlock(&kernel->lock);
				ocl_cmd_free(cmd);
				return CL_OUT_OF_RESOURCES;
			}
			local_off = (shared_bytes + local_align - 1U) & ~(local_align - 1U);
			if (local_off > props->max_shared_bytes ||
			    kernel->local_arg_bytes[index] > props->max_shared_bytes - local_off) {
				pthread_mutex_unlock(&kernel->lock);
				ocl_cmd_free(cmd);
				return CL_OUT_OF_RESOURCES;
			}
			local_offsets[index] = local_off;
			shared_bytes = local_off + kernel->local_arg_bytes[index];
		}
	}
	memcpy(cmd->push_data, kernel->push_args, info->push_bytes);
	for (index = 0U; index < info->arg_count; index++) {
		if (info->args[index].kind == OCL_ARG_LOCAL_PTR &&
		    info->args[index].push_offset >= OCL_FRONT_PUSH_ARGS_OFFSET &&
		    info->args[index].push_offset <= info->push_bytes &&
		    4U <= info->push_bytes - info->args[index].push_offset) {
			cmd->push_data[info->args[index].push_offset + 0U] = (uint8_t)(local_offsets[index] & 0xffU);
			cmd->push_data[info->args[index].push_offset + 1U] = (uint8_t)((local_offsets[index] >> 8) & 0xffU);
			cmd->push_data[info->args[index].push_offset + 2U] = (uint8_t)((local_offsets[index] >> 16) & 0xffU);
			cmd->push_data[info->args[index].push_offset + 3U] = (uint8_t)((local_offsets[index] >> 24) & 0xffU);
		}
	}
	pthread_mutex_unlock(&kernel->lock);

	err = ocl_attach_wait_list(command_queue->context, cmd, num_events_in_wait_list, event_wait_list);
	if (err != CL_SUCCESS) {
		ocl_cmd_free(cmd);
		return err;
	}

	ev = ocl_event_create(command_queue->context, command_queue, CL_COMMAND_NDRANGE_KERNEL);
	if (ev == NULL) {
		ocl_cmd_free(cmd);
		return CL_OUT_OF_HOST_MEMORY;
	}

	cmd->kind = OCL_CMD_NDRANGE;
	cmd->event = ev;
	cmd->program = kernel->program;
	cmd->kernel = kernel;
	cmd->pipeline = pk->pipeline;
	for (index = 0U; index < 3U; index++) {
		cmd->local_size[index] = local_sz[index];
		cmd->groups[index] = groups[index];
		cmd->global_offset[index] = goff[index];
		cmd->global_size[index] = (uint64_t)gsize[index];
	}
	cmd->shared_bytes = shared_bytes;
	cmd->push_bytes = info->push_bytes;
	(void)clRetainProgram(kernel->program);
	(void)clRetainKernel(kernel);

	if (event != NULL) {
		(void)clRetainEvent(ev);
		*event = ev;
	}

	(void)ocl_queue_submit_cmd(command_queue, cmd);
	return CL_SUCCESS;
}
